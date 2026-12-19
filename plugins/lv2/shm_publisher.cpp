/*
 * shm_publisher.cpp - anton.lv2's publisher thread and view worker
 * (shm_publisher.h; docs/lv2-shm-protocol.md §7, protocol 1).
 *
 * Two threads per process, started by the first attached instance and
 * stopped (joined, the worker first) by the last one's detach; the runtime
 * outlives them.
 *
 * The publisher, every 5 ms, under the list's mutex, a pass:
 *   1. each instance's command ring consumed (flock NB; executed after the
 *      unlock, every call with timeout 0; a failure into the error fields);
 *   2. anton_read_values drained, each event to its slot's VALUES ring
 *      (this thread is the only caller of anton_read_values and
 *      anton_read_view in the process: the rings are the runtime's);
 *   3. anton_read_view drained: PAGE_GENS' increments by §3.5.2's
 *      attribution (CHANGED its page; PAGE_SWITCHED the old and the new
 *      current page; OVERLAY the current and the detail page; ROW_CHANGED,
 *      SELECTION the current page; CONTROLS_CHANGED, a load's end, a
 *      restore, an overflow every page, all_gen and pages_gen), the layout
 *      counters per page id, widget frames ready noted;
 *   4. the reader blocks: presence (a beat seen within 1 s), the page VIEW
 *      follows (the lowest present block's; none: the source's current
 *      page), the blocks' pages and watch_pages, the union of the present
 *      blocks' widget sets (mode 1: the Lua widgets of the block's page and
 *      its open detail, from the worker's views) watched with
 *      anton_widget_watch, laid out in the WIDGETS directory;
 *   5. PAGE_GENS (nothing while LOADING), then PAGES (anton_pages: the
 *      current page and the page ids), then the page work handed to the
 *      worker (the served set, VIEW's block and page, the layout counters,
 *      the controls with value events, LOADING) and the worker woken;
 *   6. new widget frames (anton_widget_frame) at the readers' rate;
 *   7. status (RUNTIME_ALIVE, LOADING, NO_PRESET), the writer heartbeat.
 * Its only waiting call is anton_pages (a short timeout; one that runs out
 * ends the pass's waiting calls), so the heartbeat keeps its 250 ms.
 *
 * The view worker makes every anton_page_view call of the process (§7):
 * round-robin over the slots, one page per slot per round, the dirty page
 * of the highest priority (§7.4) whose targets are past the 20 ms rule;
 * one call per page writes its PAGE_VIEWS entry (placed, moved or the
 * expired ones released first: §3.6.4), then VIEW and DETAIL_VIEW if they
 * show it; burst_done when every served page was made after an all-pages
 * bump (§3.6.5). Its mutex (Worker::mu) guards the hand-off and is never
 * held across a call into libanton; an instance's detach waits until the
 * worker has left its slot.
 *
 * Environment: ANTON_SHM_STATS=1 (the worker's queue depth, page views a
 * second and bursts as notes in the log: §9's measurements). For tests:
 * ANTON_SHM_RELEASE_MS (the 10 s release of §5.4.2), ANTON_SHM_PV_SMALL and
 * ANTON_SHM_PV_SMALL_FIT (the small class's capacity, 64 KiB, and the
 * largest new entry it takes, half of it), ANTON_SHM_VIEW_DELAY_MS (a
 * sleep after each page view: a firmware thread answering late).
 */
#include "hostlocale.h"
#include "hostnumber.h"
#include "lanes.h"
#include "shm_publisher.h"
#include "shm_writer.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace antonshm
{

namespace
{

const int SLOTS = 72;
const uint64_t MS = 1000000ull;
const uint64_t PASS_NS = 5 * MS;
const int WAIT_MS = 150;              /* anton_pages / anton_page_view */
const uint64_t RETRY_NS = 50 * MS;    /* after a refused or late answer */
const uint64_t SNAPSHOT_NS = 1000 * MS;
const int WIDGET_RATE_CAP = 30;       /* anton_options.widget_rate (the plugin's: the default) */
const uint64_t LANES_NS = 1000 * MS;  /* LANES: anton_lanes at least this often */
const uint64_t LANES_SOON_NS = 100 * MS; /* and at most this often for a lane run() saw fed */

uint64_t nowNs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* --- a small JSON reader: the page views and the page list --- */

struct Json {
    enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    const Json *get(const char *key) const
    {
        if (type != OBJ) {
            return nullptr;
        }
        for (const auto &kv : o) {
            if (kv.first == key) {
                return &kv.second;
            }
        }
        return nullptr;
    }
    double num(const char *key, double fallback = 0) const
    {
        const Json *v = get(key);
        return v && v->type == NUM ? v->n : fallback;
    }
    bool flag(const char *key, bool fallback = false) const
    {
        const Json *v = get(key);
        return v && v->type == BOOL ? v->b : fallback;
    }
};

class Parser
{
  public:
    Parser(const char *text, size_t n) : p(text), end(text + n) {}
    bool parse(Json &out)
    {
        return value(out, 0) && (ws(), p == end);
    }

  private:
    const char *p, *end;
    void ws()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
            p++;
        }
    }
    bool lit(const char *word)
    {
        const size_t n = strlen(word);
        if ((size_t)(end - p) < n || memcmp(p, word, n) != 0) {
            return false;
        }
        p += n;
        return true;
    }
    bool string(std::string &out)
    {
        if (p >= end || *p != '"') {
            return false;
        }
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\') {
                if (++p >= end) {
                    return false;
                }
                switch (*p) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u': {
                        if (end - p < 5) {
                            return false;
                        }
                        unsigned c = (unsigned)strtoul(std::string(p + 1, 4).c_str(), nullptr, 16);
                        p += 4;
                        /* (names only: a code point as UTF-8, surrogates as is) */
                        if (c < 0x80) {
                            out += (char)c;
                        } else if (c < 0x800) {
                            out += (char)(0xC0 | c >> 6);
                            out += (char)(0x80 | (c & 0x3F));
                        } else {
                            out += (char)(0xE0 | c >> 12);
                            out += (char)(0x80 | ((c >> 6) & 0x3F));
                            out += (char)(0x80 | (c & 0x3F));
                        }
                        break;
                    }
                    default: out += *p; break;
                }
                p++;
            } else {
                out += *p++;
            }
        }
        if (p >= end) {
            return false;
        }
        p++;
        return true;
    }
    bool value(Json &out, int depth)
    {
        if (depth > 64) {
            return false;
        }
        ws();
        if (p >= end) {
            return false;
        }
        if (*p == '{') {
            out.type = Json::OBJ;
            p++;
            ws();
            if (p < end && *p == '}') {
                p++;
                return true;
            }
            while (true) {
                ws();
                std::string key;
                if (!string(key)) {
                    return false;
                }
                ws();
                if (p >= end || *p != ':') {
                    return false;
                }
                p++;
                out.o.emplace_back(std::move(key), Json());
                if (!value(out.o.back().second, depth + 1)) {
                    return false;
                }
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') {
                    p++;
                    return true;
                }
                return false;
            }
        }
        if (*p == '[') {
            out.type = Json::ARR;
            p++;
            ws();
            if (p < end && *p == ']') {
                p++;
                return true;
            }
            while (true) {
                out.a.emplace_back();
                if (!value(out.a.back(), depth + 1)) {
                    return false;
                }
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') {
                    p++;
                    return true;
                }
                return false;
            }
        }
        if (*p == '"') {
            out.type = Json::STR;
            return string(out.s);
        }
        if (lit("true")) {
            out.type = Json::BOOL;
            out.b = true;
            return true;
        }
        if (lit("false")) {
            out.type = Json::BOOL;
            return true;
        }
        if (lit("null")) {
            out.type = Json::NUL;
            return true;
        }
        /* not strtod: a JSON number in any locale (strtod reads "0.5" as 0
         * under a host's LC_NUMERIC=de_DE) */
        const char *stop = p;
        out.n = hostParseDouble(p, end, 0, &stop);
        if (stop == p) {
            return false;
        }
        out.type = Json::NUM;
        p = stop;
        return true;
    }
};

/* --- an instance --- */

/* what a page view says about a page: its id, the detail open over it,
 * its Lua widgets and every control's size; allGen: the all_gen the
 * worker read before the call that made it */
struct PageInfo {
    int id = 0;
    int overlay = 0;
    std::vector<Widget> widgets;
    std::map<int32_t, std::pair<uint32_t, uint32_t>> sizes;
    uint32_t allGen = 0;
};

bool pageInfo(const char *json, size_t n, PageInfo &out)
{
    Json v;
    if (!Parser(json, n).parse(v) || v.type != Json::OBJ) {
        return false;
    }
    out = PageInfo();
    if (const Json *page = v.get("page")) {
        out.id = (int)page->num("id");
    }
    const Json *overlay = v.get("overlay");
    if (overlay && overlay->type == Json::OBJ) {
        out.overlay = (int)overlay->num("page");
    }
    const Json *controls = v.get("controls");
    if (controls && controls->type == Json::ARR) {
        for (const Json &c : controls->a) {
            const int32_t id = (int32_t)c.num("id");
            uint32_t w = 146, h = 146;
            const Json *b = c.get("bounds");
            if (b && b->type == Json::ARR && b->a.size() == 4 && b->a[2].type == Json::NUM
                && b->a[3].type == Json::NUM) {
                w = (uint32_t)std::max(0.0, std::min(1024.0, b->a[2].n));
                h = (uint32_t)std::max(0.0, std::min(600.0, b->a[3].n));
            }
            out.sizes[id] = { w, h };
            if (c.flag("custom") && c.flag("hasPaint") && c.flag("visible", true)) {
                out.widgets.push_back({ id, w, h });
            }
        }
    }
    return true;
}

/* page id p's index in the per-page tables: p, or 0 (the catch-all) for
 * ids >= 32 (§3.5.1) */
inline uint32_t idx(int page)
{
    return page > 0 && page < (int)PAGE_GENS_N ? (uint32_t)page : 0;
}

/* the publisher's hand-off to the worker (§7.2), under Worker::mu */
struct Handoff {
    bool loading = true;
    int current = 0;          /* the source's current page (0: not known yet) */
    uint32_t served = 0;      /* bits 1-31: the current page, the present blocks' pages and
                                 watch_pages (§5.4.2; the detail page the worker adds) */
    uint32_t viewBlock = NONE_BLOCK;
    uint32_t viewRequest = 0; /* the page VIEW's block asked for (0: the current one) */
    int viewPage = 0;         /* the page VIEW shows: the request, else the current page */
    uint32_t layout[PAGE_GENS_N] = {}; /* layout events per page id (§3.6.2) */
    uint32_t lost = 0;        /* value events lost (snapshots wanted) */
    std::vector<int32_t> valueControls; /* the controls with value events since */
    bool valueAll = false;    /* (too many to list) */
};

/* the worker's own per page id */
struct WPage {
    uint32_t stamp = 0, allSeen = 0; /* page_gen and all_gen of the last call */
    bool done = false;               /* a call made at that stamp (published or failed) */
    bool failed = false;
    bool noRoom = false;             /* no entry for it (logged) */
    bool valueDirty = false;         /* its controls had value events since */
    bool snap = false;               /* a snapshot wanted (values lost) */
    uint64_t at = 0;                 /* the last call */
    uint32_t size = 0;               /* its last view's length (prefix included) */
    uint64_t servedAt = 0;           /* the last time in the served set */
};

/* the worker's own per slot (§7.2: VIEW, DETAIL_VIEW, PAGE_VIEWS) */
struct WSlot {
    WPage page[PAGE_GENS_N];
    uint32_t lostSeen = 0;
    std::map<int32_t, int> ctlPage; /* each control's page, from the views made */
    int detail = 0;                 /* the detail open (the last view's "overlay") */
    /* VIEW and DETAIL_VIEW as published */
    bool viewKnown = false;
    uint32_t viewBlock = NONE_BLOCK, viewRequest = 0;
    int viewPage = 0;
    uint32_t viewLayoutGen = 0, viewLayoutSeen = 0;
    bool detailOn = false;
    int detailPage = 0;
    uint32_t detailBlock = NONE_BLOCK;
    uint32_t detailLayoutGen = 0, detailLayoutSeen = 0;
    uint64_t retryAt = 0;
    uint32_t burstStored = 0; /* burst_done as stored */
    /* measurements (ANTON_SHM_STATS) */
    uint32_t burstSeen = 0;
    uint64_t burstStart = 0;
    int burstDepth = 0;
    uint32_t burstCalls = 0;
    uint32_t calls = 0, valueCalls = 0;
    int depthMax = 0;
    uint64_t statsAt = 0;
};

struct Inst {
    int slot = -1;
    Link *link = nullptr;
    LogFn log = nullptr;
    void *logCtx = nullptr;
    Files files;

    /* --- the publisher's --- */
    bool pagesDirty = true;
    uint64_t retryAt = 0;
    bool wasLoading = false, wasLoaded = false;
    uint32_t loadsSeen = 0;
    int current = 0;          /* the source's current page (PAGES, PAGE_SWITCHED) */
    bool currentKnown = false;
    uint32_t existing = 0;    /* the page ids PAGES lists (bits 1-31) */
    uint32_t layout[PAGE_GENS_N] = {};
    uint32_t lost = 0;
    /* this pass's PAGE_GENS increments (§3.5.2) */
    uint32_t bump = 0;
    bool bumpAll = false, bumpPages = false;
    /* the worker's page views (their widgets and sizes), copied */
    std::map<int, PageInfo> pages;
    uint32_t pagesSeq = 0;
    std::vector<int32_t> valueControls; /* this pass's */
    bool valueAll = false;
    /* the reader blocks' last whole widget sets */
    uint32_t setMode[CMD_BLOCKS] = { WIDGETS_PAGE, WIDGETS_PAGE, WIDGETS_PAGE, WIDGETS_PAGE };
    std::vector<int32_t> setList[CMD_BLOCKS];
    bool setKnown[CMD_BLOCKS] = {};
    /* widgets: the library's watches, the directory's entries */
    std::vector<int32_t> watched;
    std::vector<Widget> directory;
    std::set<int32_t> pending; /* frames to look at */
    std::map<int32_t, uint32_t> frameSent;
    std::map<int32_t, uint64_t> frameAt;
    std::set<int32_t> tooBig;
    uint32_t presentMask = 0;
    int rate = WIDGET_RATE_CAP;
    std::vector<Value> values; /* this pass's */
    /* LANES (§3.7): when anton_lanes is asked next, the outputs it found
     * fed */
    uint64_t lanesAt = 0;
    uint32_t lanesActive = 0;

    /* --- shared, under Worker::mu --- */
    Handoff handoff;
    std::map<int, PageInfo> results; /* the worker's latest view of each page */
    uint32_t resultsSeq = 0;

    /* --- the worker's --- */
    WSlot ws;

    void logf(int level, const char *format, ...) __attribute__((format(printf, 3, 4)))
    {
        if (!log) {
            return;
        }
        char line[512];
        va_list args;
        va_start(args, format);
        vsnprintf(line, sizeof line, format, args);
        va_end(args);
        log(logCtx, level, line);
    }
    /* a bulk change (§3.5.2): every page bumped, the page list too; every
     * page's layout moves */
    void allChanged()
    {
        bumpAll = bumpPages = true;
        pagesDirty = true;
        for (uint32_t &l : layout) {
            l++;
        }
    }
    void pageChanged(int page, bool layoutEvent)
    {
        if (page <= 0) {
            return;
        }
        bump |= 1u << idx(page);
        if (layoutEvent) {
            layout[idx(page)]++;
        }
    }
};

/* the process's publisher (heap-allocated, never destroyed: the thread may
 * outlive static destruction at exit) */
struct Publisher {
    std::mutex life;  /* attach / detach: the threads' start and stop */
    std::mutex pass;  /* the list, a pass */
    std::vector<Inst *> list;
    std::thread *thread = nullptr;
    std::mutex sleepLock;
    std::condition_variable wake;
    bool stop = false; /* under sleepLock */
    anton_runtime *rt = nullptr;
    bool exitHook = false;
    bool exited = false;
    /* scratch of a pass */
    std::vector<anton_view_event> viewEvents = std::vector<anton_view_event>(256);
    std::vector<anton_value_event> valueEvents = std::vector<anton_value_event>(256);
};

Publisher &publisher()
{
    static Publisher *p = new Publisher;
    return *p;
}

/* the process's view worker (§7): every anton_page_view call; VIEW,
 * DETAIL_VIEW and PAGE_VIEWS. mu is held for microseconds, never across a
 * call into libanton */
struct Worker {
    std::mutex mu;
    std::condition_variable cv; /* a kick, the worker leaving a slot */
    std::vector<Inst *> list;   /* under mu */
    Inst *busy = nullptr;       /* the slot the worker is in (under mu) */
    bool stop = false, kick = false;
    std::thread *thread = nullptr; /* (Publisher::life) */
    anton_runtime *rt = nullptr;
    size_t next = 0;
    uint64_t releaseNs = 10000 * MS; /* §5.4.2: a page left served keeps its entry */
    bool stats = false;
    int delayMs = 0; /* (tests: a firmware thread that answers late) */
};

Worker &worker()
{
    static Worker *w = new Worker;
    return *w;
}

std::string lastError(anton_runtime *rt)
{
    char why[256];
    anton_last_error(rt, why, sizeof why);
    return why;
}

uint32_t statusOf(anton_runtime *rt, const Link *link)
{
    uint32_t status = anton_alive(rt) == 1 ? STATUS_RUNTIME_ALIVE : 0;
    if (link->loading.load(std::memory_order_relaxed)) {
        status |= STATUS_LOADING;
    }
    if (!link->loaded.load(std::memory_order_relaxed)) {
        status |= STATUS_NO_PRESET;
    }
    return status;
}

/* the pass's waiting calls: one that ran out ends the others of the pass */
struct Budget {
    bool spent = false;
};

/* anton_pages: the JSON, or an error (a late answer spends the budget) */
int fetchPages(anton_runtime *rt, Inst &x, std::string &out, Budget &budget)
{
    if (budget.spent) {
        return ANTON_ETIMEDOUT;
    }
    char *json = nullptr;
    const int result = anton_pages(rt, x.slot, &json, WAIT_MS);
    if (result == ANTON_ETIMEDOUT) {
        budget.spent = true;
    }
    if (result == ANTON_OK && json) {
        out = json;
    }
    anton_free(json);
    return result == ANTON_OK && !json ? ANTON_EIO : result;
}

/* LANES (§3.7): which of the outputs' lanes ("out1" .. "out4") the slot's
 * preset has and the names their targets gave them, from anton_lanes */
void publishLanes(anton_runtime *rt, Inst &x, uint64_t now, Budget &budget)
{
    const uint32_t fed = x.link->lanesFed.load(std::memory_order_relaxed);
    const bool soon = (fed & ~x.lanesActive) && now >= x.lanesAt - (LANES_NS - LANES_SOON_NS);
    if (budget.spent || (now < x.lanesAt && !soon)) {
        return;
    }
    x.lanesAt = now + LANES_NS;
    char *json = nullptr;
    const int result = anton_lanes(rt, x.slot, &json, WAIT_MS);
    if (result == ANTON_ETIMEDOUT) {
        budget.spent = true;
    }
    Json v;
    const bool parsed = result == ANTON_OK && json && Parser(json, strlen(json)).parse(v)
                        && v.type == Json::ARR;
    anton_free(json);
    if (!parsed) {
        x.lanesAt = now + RETRY_NS;
        return;
    }
    Files::Lane lanes[LANES_N];
    uint32_t active = 0;
    for (uint32_t o = 0; o < LANES_N; o++) {
        lanes[o].min = antonlanes::minimum((int)o);
        lanes[o].max = antonlanes::maximum((int)o);
    }
    for (const Json &lane : v.a) {
        const Json *name = lane.get("name");
        if (lane.type != Json::OBJ || (int)lane.num("slot", -1) != x.slot || !name
            || name->type != Json::STR || name->s.size() != 4 || name->s.compare(0, 3, "out")
            || name->s[3] < '1' || name->s[3] >= '1' + (int)LANES_N) {
            continue;
        }
        const int o = name->s[3] - '1';
        lanes[o].active = true;
        active |= 1u << o;
        const Json *label = lane.get("label");
        if (label && label->type == Json::STR) {
            snprintf(lanes[o].name, sizeof lanes[o].name, "%s", label->s.c_str());
        }
    }
    x.lanesActive = active;
    x.files.publishLanes(lanes);
}

/* a page's view for the widget sets: the worker's latest, if made after
 * the last bulk change (a load's pages are not the old ones) */
const PageInfo *pageFor(Inst &x, int page)
{
    if (page == 0) {
        if (!x.currentKnown) {
            return nullptr;
        }
        page = x.current;
    }
    auto found = x.pages.find(page);
    if (found == x.pages.end() || found->second.allGen != x.files.allGen()) {
        return nullptr;
    }
    return &found->second;
}

/* --- 1. commands --- */

int execute(anton_runtime *rt, Inst &x, const Command &c)
{
    const int s = x.slot;
    const char *vid = c.valueId[0] ? c.valueId : nullptr;
    switch (c.cmd) {
        case 0:
            return ANTON_OK;
        case CMD_SET_VALUE:
            return anton_set_value(rt, s, c.control, vid, c.value, 0);
        case CMD_STEP_VALUE:
            return anton_step_value(rt, s, c.control, vid, c.arg, 0);
        case CMD_RESET_VALUE:
            return anton_reset_value(rt, s, c.control, vid, 0);
        case CMD_TURN_POT:
            return anton_turn_pot(rt, s, c.control, c.arg, c.flags, 0);
        case CMD_TOUCH_POT:
            return anton_touch_pot(rt, s, c.control, c.arg, 0);
        case CMD_SWITCH_POT:
            return anton_switch_pot(rt, s, c.control, c.arg, 0);
        case CMD_SET_ACTIVE_VALUE:
            return anton_set_active_value(rt, s, c.control, vid, 0);
        case CMD_STEP_ACTIVE_VALUE:
            return anton_step_active_value(rt, s, c.control, c.arg, 0);
        case CMD_TOUCH_CONTROL:
            return anton_touch_control(rt, s, c.control, c.arg, (float)c.value, (float)c.y, c.arg2,
                                       0);
        case CMD_POT_CONTROL:
            return anton_pot_control(rt, s, c.control, c.arg2, c.arg3, c.arg, 0);
        case CMD_SWITCH_CONTROL:
            return anton_switch_control(rt, s, c.control, (int)c.flags, c.arg, 0);
        case CMD_DETAIL_CLOSE:
            return anton_detail_close(rt, s, 0);
        case CMD_REQUEST_PAINT: {
            if (c.control) {
                return anton_request_paint(rt, s, c.control, 0);
            }
            int result = ANTON_OK;
            for (int32_t control : x.watched) {
                const int r = anton_request_paint(rt, s, control, 0);
                result = result == ANTON_OK ? r : result;
            }
            return result;
        }
        default:
            return ANTON_ENOTIMPL;
    }
}

void commands(anton_runtime *rt, Inst &x)
{
    std::vector<Command> got;
    if (!x.files.consume(got)) {
        return; /* busy: the next pass */
    }
    for (const Command &c : got) {
        const int result = execute(rt, x, c);
        if (result != ANTON_OK) {
            std::string text = result == ANTON_ENOTIMPL && c.cmd > CMD_REQUEST_PAINT
                                   ? "unknown command " + std::to_string(c.cmd)
                                   : lastError(rt);
            x.files.setError(result, c.index, c.producer, text.c_str());
        }
    }
}

/* --- 4. the reader blocks, the widget sets --- */

/* the blocks: VIEW's block and page, the served pages of the blocks (their
 * pages and watch_pages, §5.4.2) */
void readers(anton_runtime *rt, Inst &x, uint64_t now, uint32_t *viewBlock, uint32_t *viewPage,
             uint32_t *servedByBlocks)
{
    Block blocks[CMD_BLOCKS];
    x.files.readBlocks(now, blocks);
    *viewBlock = NONE_BLOCK;
    *viewPage = 0;
    *servedByBlocks = 0;
    uint32_t mask = 0;
    int rate = 0;
    for (uint32_t i = 0; i < CMD_BLOCKS; i++) {
        const Block &b = blocks[i];
        if (b.listValid) {
            x.setMode[i] = b.mode;
            x.setList[i] = b.list;
            x.setKnown[i] = true;
        }
        if (!b.present) {
            continue;
        }
        mask |= 1u << i;
        if (*viewBlock == NONE_BLOCK) {
            *viewBlock = i;
            *viewPage = b.page;
        }
        if (b.page > 0 && b.page < PV_PAGES) {
            *servedByBlocks |= 1u << b.page;
        }
        *servedByBlocks |= b.watch;
        rate = std::max(rate, b.rate ? (int)b.rate : WIDGET_RATE_CAP);
    }
    x.rate = std::min(WIDGET_RATE_CAP, std::max(1, rate ? rate : WIDGET_RATE_CAP));
    x.presentMask = mask;
    if (x.link->loading.load(std::memory_order_relaxed)) {
        return; /* (the sets after the load) */
    }
    /* the union of the present blocks' sets */
    std::vector<Widget> want;
    auto add = [&want](int32_t control, uint32_t w, uint32_t h) {
        if (control <= 0 || want.size() >= MAX_WIDGETS) {
            return;
        }
        for (const Widget &have : want) {
            if (have.control == control) {
                return;
            }
        }
        want.push_back({ control, w, h });
    };
    bool complete = true;
    for (uint32_t i = 0; i < CMD_BLOCKS && mask; i++) {
        if (!(mask & 1u << i) || !x.setKnown[i]) {
            continue;
        }
        const int page = (int)blocks[i].page;
        if (x.setMode[i] == WIDGETS_PAGE) {
            const PageInfo *info = pageFor(x, page);
            if (!info) {
                complete = false; /* (the worker's view to come: a later pass) */
                continue;
            }
            const int overlay = info->overlay;
            for (const Widget &w : info->widgets) {
                add(w.control, w.w, w.h);
            }
            if (overlay) {
                const PageInfo *detail = pageFor(x, overlay);
                if (!detail) {
                    complete = false;
                    continue;
                }
                for (const Widget &w : detail->widgets) {
                    add(w.control, w.w, w.h);
                }
            }
        } else if (x.setMode[i] == WIDGETS_LIST) {
            const PageInfo *info = pageFor(x, page);
            for (int32_t control : x.setList[i]) {
                uint32_t w = 146, h = 146;
                bool sized = false;
                if (info) {
                    auto s = info->sizes.find(control);
                    if (s != info->sizes.end()) {
                        w = s->second.first;
                        h = s->second.second;
                        sized = true;
                    }
                }
                for (auto it = x.pages.begin(); !sized && it != x.pages.end(); ++it) {
                    auto s = it->second.sizes.find(control);
                    if (s != it->second.sizes.end()) {
                        w = s->second.first;
                        h = s->second.second;
                        sized = true;
                    }
                }
                add(control, w, h);
            }
        }
    }
    if (!complete) {
        return;
    }
    std::vector<int32_t> controls;
    for (const Widget &w : want) {
        controls.push_back(w.control);
    }
    /* the library's watches: the union while a reader is present, none
     * without (the entries keep their last frames) */
    if (controls != x.watched) {
        for (int32_t c : x.watched) {
            if (std::find(controls.begin(), controls.end(), c) == controls.end()) {
                anton_widget_watch(rt, x.slot, c, 0, 0);
                x.pending.erase(c);
            }
        }
        for (int32_t c : controls) {
            if (std::find(x.watched.begin(), x.watched.end(), c) == x.watched.end()) {
                anton_widget_watch(rt, x.slot, c, 1, 0);
                x.pending.insert(c);
            }
        }
        x.watched = controls;
    }
    /* the directory: the union, kept while no reader is present */
    if (!mask) {
        return;
    }
    bool same = want.size() == x.directory.size();
    for (size_t k = 0; same && k < want.size(); k++) {
        same = want[k].control == x.directory[k].control && want[k].w == x.directory[k].w
               && want[k].h == x.directory[k].h;
    }
    if (same || !x.files.due(SEC_WIDGETS, 0, now)) {
        return;
    }
    for (int32_t c : x.files.setWidgets(want, now)) {
        x.frameSent.erase(c);
        x.pending.insert(c);
        if (!x.files.entryCapacity(c)) {
            x.logf(1, "anton: slot %d: no room in the widget pool for control %d\n", x.slot, c);
        }
    }
    x.directory = want;
}

/* --- 5. PAGES (PAGE_GENS before it) --- */

void publishPages(anton_runtime *rt, Inst &x, uint64_t now, Budget &budget)
{
    if (x.link->loading.load(std::memory_order_relaxed) || now < x.retryAt || !x.pagesDirty
        || !x.files.due(SEC_PAGES, 0, now)) {
        return;
    }
    std::string json;
    if (fetchPages(rt, x, json, budget) != ANTON_OK) {
        x.retryAt = now + RETRY_NS;
        return;
    }
    if (x.files.publishPages(json.data(), (uint32_t)json.size(), now)) {
        x.pagesDirty = false;
    } else if (x.files.lastTooBig()) {
        x.logf(0, "anton: slot %d: the page list (%zu bytes) does not fit\n", x.slot,
               json.size());
        x.pagesDirty = false;
    } else {
        return;
    }
    Json v;
    if (!Parser(json.data(), json.size()).parse(v)) {
        return;
    }
    const Json *device = v.get("device");
    const bool mini = device && device->type == Json::STR && device->s == "mini";
    x.files.setFlags((x.files.flags() & ~(uint32_t)FLAG_DEVICE_MINI) | (mini ? FLAG_DEVICE_MINI : 0));
    /* the current page and the pages there are (anton_pages is the
     * authority: a load gives no PAGE_SWITCHED) */
    const int current = (int)v.num("current");
    if (current > 0) {
        x.current = current;
        x.currentKnown = true;
    }
    uint32_t existing = 0;
    const Json *list = v.get("pages");
    if (list && list->type == Json::ARR) {
        for (const Json &p : list->a) {
            const int id = (int)p.num("id");
            if (id > 0 && id < (int)PV_PAGES) {
                existing |= 1u << id;
            }
        }
    }
    x.existing = existing;
}

/* --- 6. widget frames --- */

void frames(anton_runtime *rt, Inst &x, uint64_t now)
{
    if (!x.presentMask || x.pending.empty()) {
        return;
    }
    const uint64_t interval = std::max<uint64_t>(MIN_GAP_NS, 1000000000ull / (uint64_t)x.rate);
    for (auto it = x.pending.begin(); it != x.pending.end();) {
        const int32_t c = *it;
        if (x.files.entryOf(c) < 0) {
            it = x.pending.erase(it);
            continue;
        }
        auto at = x.frameAt.find(c);
        if (at != x.frameAt.end() && now - at->second < interval) {
            ++it;
            continue;
        }
        const void *ops = nullptr;
        int len = 0;
        uint32_t generation = 0;
        if (anton_widget_frame(rt, x.slot, c, &ops, &len, &generation) != ANTON_OK || !ops
            || len <= 0) {
            it = x.pending.erase(it); /* (none yet: its FRAME_READY comes) */
            continue;
        }
        auto sent = x.frameSent.find(c);
        if (sent != x.frameSent.end() && sent->second == generation) {
            it = x.pending.erase(it);
            continue;
        }
        if (x.files.publishFrame(c, ops, (uint32_t)len, generation, now)) {
            x.frameSent[c] = generation;
            x.frameAt[c] = now;
            it = x.pending.erase(it);
        } else if ((uint32_t)len > x.files.entryCapacity(c)) {
            if (x.tooBig.insert(c).second) {
                x.logf(1, "anton: slot %d: control %d's frame (%d bytes) does not fit its entry "
                       "(%u)\n", x.slot, c, len, x.files.entryCapacity(c));
            }
            it = x.pending.erase(it);
        } else {
            ++it;
        }
    }
}

/* --- the hand-off to the worker --- */

/* the slot's served set and VIEW's page to the worker, with the pass's
 * layout counters and value controls, and the worker's page views back;
 * true: the worker has something new */
bool handOff(Worker &wk, Inst &x, uint32_t viewBlock, uint32_t viewRequest, uint32_t byBlocks)
{
    const bool loading = x.link->loading.load(std::memory_order_relaxed);
    const int current = x.currentKnown ? x.current : 0;
    uint32_t served = byBlocks;
    if (x.existing) {
        served &= x.existing; /* (a page that isn't there is never served) */
    }
    if (current > 0 && current < (int)PV_PAGES) {
        served |= 1u << current;
    }
    served &= ~1u;
    const int viewPage = viewRequest ? (int)viewRequest : current;
    std::lock_guard<std::mutex> lock(wk.mu);
    Handoff &h = x.handoff;
    bool changed = h.loading != loading || h.current != current || h.served != served
                   || h.viewBlock != viewBlock || h.viewRequest != viewRequest
                   || h.viewPage != viewPage || h.lost != x.lost
                   || memcmp(h.layout, x.layout, sizeof h.layout) != 0;
    h.loading = loading;
    h.current = current;
    h.served = served;
    h.viewBlock = viewBlock;
    h.viewRequest = viewRequest;
    h.viewPage = viewPage;
    memcpy(h.layout, x.layout, sizeof h.layout);
    h.lost = x.lost;
    if (x.valueAll || h.valueControls.size() + x.valueControls.size() > 512) {
        h.valueAll = true;
        h.valueControls.clear();
    } else if (!h.valueAll) {
        h.valueControls.insert(h.valueControls.end(), x.valueControls.begin(),
                               x.valueControls.end());
    }
    x.valueControls.clear();
    x.valueAll = false;
    if (x.resultsSeq != x.pagesSeq) {
        x.pages = x.results;
        x.pagesSeq = x.resultsSeq;
    }
    return changed;
}

/* --- the pass --- */

void runPass(Publisher &p, uint64_t now)
{
    anton_runtime *rt = p.rt;
    Worker &wk = worker();
    Inst *bySlot[SLOTS] = {};
    for (Inst *x : p.list) {
        bySlot[x->slot] = x;
        x->files.beat();
    }
    /* 1. commands */
    for (Inst *x : p.list) {
        commands(rt, *x);
    }
    /* 2. values, to each slot's ring */
    bool lost = false;
    for (int round = 0; round < 64; round++) {
        int overflow = 0;
        const int n = anton_read_values(rt, p.valueEvents.data(), (int)p.valueEvents.size(),
                                        &overflow);
        lost = lost || overflow;
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; i++) {
            const anton_value_event &e = p.valueEvents[i];
            if (e.slot < 0 || e.slot >= SLOTS || !bySlot[e.slot]) {
                continue;
            }
            Value v;
            memset(&v, 0, sizeof v);
            v.control = e.control;
            v.midi = e.midi_value;
            v.origin = e.origin;
            v.display = e.value;
            if (e.value_id[0]) {
                memcpy(v.valueId, e.value_id, sizeof v.valueId);
            } else {
                memcpy(v.valueId, "value", 5);
            }
            memcpy(v.text, e.text, sizeof v.text - 1);
            bySlot[e.slot]->values.push_back(v);
        }
        if (n < (int)p.valueEvents.size()) {
            break;
        }
    }
    for (Inst *x : p.list) {
        if (!x->values.empty()) {
            x->files.pushValues(x->values.data(), (int)x->values.size());
            for (const Value &v : x->values) {
                if (x->valueControls.size() >= 512) {
                    x->valueAll = true;
                    break;
                }
                if (std::find(x->valueControls.begin(), x->valueControls.end(), v.control)
                    == x->valueControls.end()) {
                    x->valueControls.push_back(v.control);
                }
            }
            x->values.clear();
        }
        if (lost) {
            x->lost++; /* values lost: snapshots */
        }
    }
    /* 3. view events: PAGE_GENS' bumps and the layout counters by §3.5.2's
     * attribution */
    for (int round = 0; round < 64; round++) {
        int overflow = 0;
        const int n = anton_read_view(rt, p.viewEvents.data(), (int)p.viewEvents.size(),
                                      &overflow);
        if (overflow) {
            for (Inst *x : p.list) {
                x->allChanged();
                x->currentKnown = false;
                x->pending.insert(x->watched.begin(), x->watched.end());
            }
        }
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; i++) {
            const anton_view_event &e = p.viewEvents[i];
            if (e.slot < 0 || e.slot >= SLOTS || !bySlot[e.slot]) {
                continue;
            }
            Inst &x = *bySlot[e.slot];
            const int current = x.currentKnown ? x.current : 0;
            switch (e.kind) {
                case ANTON_VIEW_CHANGED:
                    x.pageChanged(e.page, false);
                    break;
                case ANTON_VIEW_PAGE_SWITCHED:
                    /* the previous and the new current page (their knobs
                     * and overlay depend on which is current) */
                    x.pageChanged(current, true);
                    x.pageChanged(e.page, true);
                    if (e.page > 0) {
                        x.current = e.page;
                        x.currentKnown = true;
                    }
                    x.pagesDirty = true; /* ("current") */
                    break;
                case ANTON_VIEW_CONTROLS_CHANGED:
                    x.allChanged();
                    break;
                case ANTON_VIEW_ROW_CHANGED:
                    x.pageChanged(current, true);
                    break;
                case ANTON_VIEW_SELECTION:
                    x.pageChanged(current, false);
                    break;
                case ANTON_VIEW_FRAME_READY:
                    x.pending.insert(e.arg);
                    break;
                case ANTON_VIEW_OVERLAY:
                    x.pageChanged(current, true);
                    x.pageChanged(e.page, true);
                    break;
                default:
                    break;
            }
        }
        if (n < (int)p.viewEvents.size()) {
            break;
        }
    }
    Budget budget;
    for (Inst *x : p.list) {
        /* a load's (or a restore's) end: everything afresh, one all-pages
         * bump; nothing bumped while it runs (§3.5.2) */
        const bool loading = x->link->loading.load(std::memory_order_relaxed);
        const bool loaded = x->link->loaded.load(std::memory_order_relaxed);
        const uint32_t loads = x->link->loads.load(std::memory_order_relaxed);
        if (loading) {
            x->bump = 0;
            x->bumpAll = x->bumpPages = false;
        } else if (x->wasLoading || loaded != x->wasLoaded || loads != x->loadsSeen) {
            x->allChanged();
            x->currentKnown = false; /* (anton_pages says which) */
            x->pending.insert(x->watched.begin(), x->watched.end());
            /* the lanes afresh: run() says again which get samples */
            x->link->lanesFed.store(0, std::memory_order_relaxed);
            x->lanesAt = 0;
        }
        x->wasLoading = loading;
        x->wasLoaded = loaded;
        x->loadsSeen = loads;
        const bool bumped = x->bump || x->bumpAll || x->bumpPages;
        /* 5a. PAGE_GENS, before PAGES (§3.5.2) */
        if (bumped) {
            x->files.bumpPageGens(x->bump, x->bumpAll, x->bumpPages);
        }
        x->bump = 0;
        x->bumpAll = x->bumpPages = false;
        /* 4. the readers */
        uint32_t block, page, byBlocks;
        readers(rt, *x, now, &block, &page, &byBlocks);
        /* 5b. PAGES */
        publishPages(rt, *x, now, budget);
        /* 5c. the page work to the worker (it makes VIEW, DETAIL_VIEW and
         * PAGE_VIEWS: §7.2) */
        if (handOff(wk, *x, block, page, byBlocks) || bumped) {
            std::lock_guard<std::mutex> lock(wk.mu);
            wk.kick = true;
            wk.cv.notify_all();
        }
        /* 6. frames */
        frames(rt, *x, now);
        /* LANES (not while a load runs) */
        if (!loading) {
            publishLanes(rt, *x, now, budget);
        }
        /* 7. status, heartbeat */
        x->files.setStatus(statusOf(rt, x->link));
        x->files.beat();
    }
}

void loop(void)
{
    Publisher &p = publisher();
    while (true) {
        {
            std::lock_guard<std::mutex> guard(p.pass);
            if (p.exited) {
                return;
            }
            runPass(p, nowNs());
        }
        std::unique_lock<std::mutex> sleep(p.sleepLock);
        if (p.wake.wait_for(sleep, std::chrono::nanoseconds(PASS_NS), [&p] { return p.stop; })) {
            return;
        }
    }
}

/* --- the view worker (§7) --- */

/* what one slot's turn did */
struct Turn {
    bool called = false;  /* an anton_page_view call */
    bool waiting = false; /* dirty pages wait (20 ms, a re-layout) */
    bool info = false;    /* a page view for the publisher */
    PageInfo pageInfo;
};

uint32_t servedSet(const Handoff &h, const WSlot &w)
{
    uint32_t served = h.served;
    if (w.detail > 0 && w.detail < (int)PV_PAGES) {
        served |= 1u << w.detail; /* the open detail page, automatically (§5.4.2) */
    }
    if (h.viewPage > 0 && h.viewPage < (int)PV_PAGES) {
        served |= 1u << h.viewPage;
    }
    return served & ~1u;
}

/* §3.6.5: burst_done = all_gen once every served page was made (or failed)
 * from a stamp taken after that all-pages bump */
void burstCheck(Worker &wk, Inst &x, const Handoff &h, uint32_t served, int viewPage,
                uint64_t now)
{
    WSlot &w = x.ws;
    const uint32_t ag = x.files.allGen();
    if (ag == w.burstStored || !h.current) {
        return; /* (the current page not known yet: the publisher asks anton_pages) */
    }
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if ((served & 1u << p) && (!w.page[p].done || w.page[p].allSeen != ag)) {
            return;
        }
    }
    if (viewPage >= (int)PV_PAGES && (!w.page[0].done || w.page[0].allSeen != ag)) {
        return;
    }
    x.files.setBurstDone(ag);
    w.burstStored = ag;
    if (wk.stats) {
        /* (floats as text: the host's log formats in the host's locale) */
        x.logf(2, "anton: slot %d: shm stats: burst %u done in %s ms: %u page views, "
               "queue depth %d\n", x.slot, ag,
               hostFixed((double)(now - w.burstStart) / 1e6, 1).c_str(), w.burstCalls,
               w.burstDepth);
    }
}

/* one slot's turn: at most one anton_page_view (§7.4: the dirty page of
 * the highest priority whose targets may all be written), published into
 * its PAGE_VIEWS entry, then VIEW and DETAIL_VIEW if they show it */
Turn serveSlot(Worker &wk, Inst &x, Handoff &h, uint64_t now)
{
    Turn t;
    WSlot &w = x.ws;
    Files &f = x.files;
    if (h.loading) {
        return t; /* (the marks stay; the load's end bumps all) */
    }
    /* value events: the pages of their controls (unknown: every page) */
    if (h.lost != w.lostSeen) {
        w.lostSeen = h.lost;
        for (WPage &p : w.page) {
            p.snap = true;
        }
    }
    for (int32_t c : h.valueControls) {
        auto it = w.ctlPage.find(c);
        if (it == w.ctlPage.end()) {
            h.valueAll = true;
            break;
        }
        w.page[idx(it->second)].valueDirty = true;
    }
    if (h.valueAll) {
        for (WPage &p : w.page) {
            p.valueDirty = true;
        }
    }
    const int viewPage = h.viewPage;
    const uint32_t served = servedSet(h, w);
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if (served & 1u << p) {
            w.page[p].servedAt = now;
        }
    }
    /* entries out of the served set for 10 s released (§5.4.2) */
    uint32_t release = 0;
    const uint32_t entries = f.pvEntries();
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if ((entries & 1u << p) && !(served & 1u << p) && now - w.page[p].servedAt >= wk.releaseNs) {
            release |= 1u << p;
        }
    }
    /* the served pages without an entry get theirs in one re-layout (a
     * watch-all fill: one directory publish, not one every 20 ms), sized
     * by their last view (unknown: small; a first content above 32 KiB
     * moves it to a large one, §3.6.4); the expired ones released in it */
    std::pair<uint32_t, uint32_t> want[PV_PAGES];
    int wants = 0;
    const uint32_t listed = (h.served | (w.detail > 0 && w.detail < (int)PV_PAGES ? 1u << w.detail : 0))
                            & ~1u;
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if ((listed & 1u << p) && !f.pvCapacity(p) && !w.page[p].noRoom) {
            want[wants++] = { p, w.page[p].size ? w.page[p].size : VIEW_PREFIX };
        }
    }
    if (wants) {
        if (f.pvPlaceAll(want, wants, release, now) < 0) {
            t.waiting = true;
        }
    }
    if (release && !f.pvRelease(release, now)) {
        t.waiting = true;
    }
    if (wk.stats && now - w.statsAt >= 1000 * MS) {
        if (w.calls) {
            x.logf(2, "anton: slot %d: shm stats: %u page views in %s s (%u value refreshes), "
                   "queue depth max %d\n", x.slot, w.calls,
                   hostFixed((double)(now - w.statsAt) / 1e9, 2).c_str(),
                   w.valueCalls, w.depthMax);
        }
        w.calls = w.valueCalls = 0;
        w.depthMax = 0;
        w.statsAt = now;
    }
    if (now < w.retryAt) {
        t.waiting = true;
        return t;
    }
    /* the detail closed: DETAIL_VIEW length 0 (§3.3) */
    if (w.detailOn && !w.detail) {
        if (f.due(SEC_DETAIL_VIEW, 0, now)) {
            f.publishView(SEC_DETAIL_VIEW, f.valuesGen(), w.detailLayoutGen, 0, h.viewBlock,
                          nullptr, 0, now);
            w.detailOn = false;
            w.detailPage = 0;
        } else {
            t.waiting = true;
        }
    }
    /* the dirty page to make (§7.4) */
    const uint32_t ag = f.allGen();
    if (ag != w.burstSeen) {
        w.burstSeen = ag;
        w.burstStart = now;
        w.burstCalls = 0;
        w.burstDepth = 0;
    }
    int best = -1, bestPrio = 9, depth = 0;
    int bestValue = 0;
    auto consider = [&](int p) {
        WPage &wp = w.page[idx(p)];
        const uint32_t pg = f.pageGen((uint32_t)p);
        const bool isView = p == viewPage;
        const bool isDetail = w.detail && p == w.detail;
        const bool viewNeeds = isView
                               && (!w.viewKnown || w.viewPage != p || w.viewBlock != h.viewBlock
                                   || w.viewRequest != h.viewRequest);
        const bool detailNeeds = isDetail
                                 && (!w.detailOn || w.detailPage != p || w.detailBlock != h.viewBlock);
        const bool stale = !wp.done || wp.stamp != pg || wp.allSeen != ag;
        const bool content = p >= (int)PV_PAGES || wp.noRoom || f.pvHasContent((uint32_t)p);
        const bool value = wp.valueDirty && now - wp.at >= SNAPSHOT_NS;
        bool dirty;
        if (wp.failed && !stale) {
            /* (a page that isn't there: again after a bump; VIEW's and
             * DETAIL_VIEW's every 50 ms, §10.10) */
            dirty = (isView || isDetail) && now - wp.at >= RETRY_NS;
        } else {
            dirty = stale || !content || viewNeeds || detailNeeds || value || wp.snap;
        }
        if (!dirty) {
            return;
        }
        depth++;
        bool ok = now - wp.at >= MIN_GAP_NS;
        if (p < (int)PV_PAGES && f.pvCapacity((uint32_t)p)) {
            ok = ok && f.pvDue((uint32_t)p, now);
        }
        if (isView) {
            ok = ok && f.due(SEC_VIEW, 0, now);
        }
        if (isDetail) {
            ok = ok && f.due(SEC_DETAIL_VIEW, 0, now);
        }
        if (!ok) {
            t.waiting = true;
            return;
        }
        int prio;
        if (p == h.current || isView) {
            prio = 1;
        } else if (isDetail) {
            prio = 2;
        } else if (wp.done && stale && pg - wp.stamp > ag - wp.allSeen) {
            prio = 3; /* its own events */
        } else if (stale || !content || wp.snap) {
            prio = 4; /* an all-pages bump, newly served, reset */
        } else {
            prio = 5; /* the value refresh */
        }
        if (prio < bestPrio || (prio == bestPrio && p < best)) {
            best = p;
            bestPrio = prio;
            bestValue = prio == 5;
        }
    };
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if (served & 1u << p) {
            consider((int)p);
        }
    }
    if (viewPage >= (int)PV_PAGES) {
        consider(viewPage);
    }
    w.depthMax = std::max(w.depthMax, depth);
    w.burstDepth = std::max(w.burstDepth, depth);
    if (best < 0) {
        burstCheck(wk, x, h, served, viewPage, now);
        return t;
    }
    /* the call: all_gen before the stamp (so a stamp taken after a bump
     * is seen with that bump's all_gen), the stamp before the call
     * (§3.6.2), values_at (acquire) before it too */
    const uint32_t ag2 = f.allGen();
    const uint32_t pg = f.pageGen((uint32_t)best);
    const uint32_t va = f.valuesGen();
    char *json = nullptr;
    const int r = anton_page_view(wk.rt, x.slot, best, &json, WAIT_MS);
    if (wk.delayMs > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(wk.delayMs));
    }
    now = nowNs();
    t.called = true;
    w.calls++;
    w.burstCalls++;
    w.valueCalls += bestValue;
    WPage &wp = w.page[idx(best)];
    wp.at = now;
    if (r == ANTON_ETIMEDOUT) {
        anton_free(json);
        w.retryAt = now + RETRY_NS; /* (the slot, not the publisher's pass) */
        return t;
    }
    PageInfo info;
    const uint32_t n = r == ANTON_OK && json ? (uint32_t)strlen(json) : 0;
    if (n) {
        wp.size = n + VIEW_PREFIX;
    }
    if (r != ANTON_OK || !json || !pageInfo(json, n, info)) {
        if (r == ANTON_OK && json) {
            x.logf(1, "anton: slot %d: page %d's view is not JSON\n", x.slot, best);
        }
        anton_free(json);
        wp.stamp = pg;
        wp.allSeen = ag2;
        wp.done = wp.failed = true;
        burstCheck(wk, x, h, servedSet(h, w), viewPage, now);
        return t;
    }
    /* the detail open over the current page: every view of the source says
     * (its "overlay") */
    w.detail = info.overlay;
    for (const auto &s : info.sizes) {
        w.ctlPage[s.first] = best;
    }
    info.allGen = ag2;
    if (!info.id) {
        info.id = best;
    }
    t.info = true;
    t.pageInfo = info;
    if (best < (int)PV_PAGES) {
        /* the entry first (§7.2), placed or moved if it doesn't fit */
        const int placed = f.pvPlace((uint32_t)best, n + VIEW_PREFIX, release, now);
        if (placed < 0 || (placed > 0 && !f.pvDue((uint32_t)best, now))) {
            anton_free(json);
            t.waiting = true; /* (a re-layout or its 20 ms first: the page stays dirty) */
            return t;
        }
        if (placed == 0) {
            if (!wp.noRoom) {
                x.logf(0, "anton: slot %d: no PAGE_VIEWS entry for page %d (%u bytes)\n", x.slot,
                       best, n + VIEW_PREFIX);
            }
            wp.noRoom = true;
        } else {
            wp.noRoom = false;
            const uint32_t prefix[4] = { va, h.layout[idx(best)], (uint32_t)best, pg };
            f.pvPublish((uint32_t)best, prefix, json, n, now);
        }
    }
    wp.stamp = pg;
    wp.allSeen = ag2;
    wp.done = true;
    wp.failed = wp.valueDirty = wp.snap = false;
    /* then VIEW (§3.2) */
    if (best == viewPage) {
        const bool newPage = !w.viewKnown || w.viewPage != best || w.viewBlock != h.viewBlock
                             || w.viewRequest != h.viewRequest;
        const uint32_t seq = h.layout[idx(best)];
        const uint32_t lg = w.viewLayoutGen + ((newPage || seq != w.viewLayoutSeen) ? 1 : 0);
        const bool done = f.publishView(SEC_VIEW, va, lg, (uint32_t)best, h.viewBlock, json, n,
                                        now);
        if (!done && f.lastTooBig()) {
            x.logf(0, "anton: slot %d: page %d's view (%u bytes) does not fit\n", x.slot, best, n);
        }
        if (done || f.lastTooBig()) {
            w.viewKnown = true;
            w.viewPage = best;
            w.viewBlock = h.viewBlock;
            w.viewRequest = h.viewRequest;
            w.viewLayoutGen = lg;
            w.viewLayoutSeen = seq;
        }
    }
    /* and DETAIL_VIEW (§3.3) */
    if (w.detail && best == w.detail) {
        const bool newDetail = !w.detailOn || w.detailPage != best;
        const uint32_t seq = h.layout[idx(best)];
        const uint32_t lg = w.detailLayoutGen + ((newDetail || seq != w.detailLayoutSeen) ? 1 : 0);
        const bool done = f.publishView(SEC_DETAIL_VIEW, va, lg, (uint32_t)best, h.viewBlock,
                                        json, n, now);
        if (!done && f.lastTooBig()) {
            x.logf(0, "anton: slot %d: detail page %d's view (%u bytes) does not fit\n", x.slot,
                   best, n);
        }
        if (done || f.lastTooBig()) {
            w.detailOn = true;
            w.detailPage = best;
            w.detailBlock = h.viewBlock;
            w.detailLayoutGen = lg;
            w.detailLayoutSeen = seq;
        }
    }
    anton_free(json);
    burstCheck(wk, x, h, servedSet(h, w), viewPage, now);
    return t;
}

void workerLoop(void)
{
    Worker &wk = worker();
    while (true) {
        bool called = false, waiting = false;
        size_t n;
        {
            std::lock_guard<std::mutex> lock(wk.mu);
            if (wk.stop) {
                return;
            }
            n = wk.list.size();
        }
        /* a round: one page view per slot (§7.4) */
        for (size_t k = 0; k < n; k++) {
            Inst *x;
            Handoff h;
            {
                std::lock_guard<std::mutex> lock(wk.mu);
                if (wk.stop) {
                    return;
                }
                if (wk.list.empty()) {
                    break;
                }
                x = wk.list[(wk.next + k) % wk.list.size()];
                wk.busy = x;
                h = x->handoff;
                x->handoff.valueControls.clear();
                x->handoff.valueAll = false;
            }
            Turn t = serveSlot(wk, *x, h, nowNs());
            {
                std::lock_guard<std::mutex> lock(wk.mu);
                if (t.info) {
                    x->results[t.pageInfo.id] = std::move(t.pageInfo);
                    x->resultsSeq++;
                }
                wk.busy = nullptr;
            }
            wk.cv.notify_all();
            called = called || t.called;
            waiting = waiting || t.waiting;
        }
        std::unique_lock<std::mutex> lock(wk.mu);
        wk.next = wk.list.empty() ? 0 : (wk.next + 1) % wk.list.size();
        if (!called) {
            /* idle: woken by the publisher, every 20 ms while dirty pages
             * wait, else every 100 ms (the value refreshes, releases) */
            wk.cv.wait_for(lock, std::chrono::milliseconds(waiting ? 20 : 100),
                           [&wk] { return wk.stop || wk.kick; });
        }
        wk.kick = false;
    }
}

/* at exit: every instance's files cleaned up and unlinked (the mappings
 * kept: the threads may still be in a pass or a page) */
void atExit(void)
{
    Publisher &p = publisher();
    for (int i = 0; i < 200; i++) {
        if (p.pass.try_lock()) {
            for (Inst *x : p.list) {
                x->files.exitCleanup();
            }
            p.exited = true;
            p.pass.unlock();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    {
        Worker &wk = worker();
        std::lock_guard<std::mutex> lock(wk.mu);
        wk.stop = true;
        wk.cv.notify_all();
    }
    std::lock_guard<std::mutex> sleep(p.sleepLock);
    p.stop = true;
    p.wake.notify_all();
}

} // namespace

std::string shmDir(void)
{
    const char *dir = getenv("ANTON_SHM_DIR");
    return dir && dir[0] ? dir : "/dev/shm";
}

void sweep(LogFn log, void *ctx)
{
    for (const std::string &name : Files::sweep(shmDir())) {
        if (log) {
            const std::string line = "anton: a stale file removed: " + shmDir() + "/" + name + "\n";
            log(ctx, 2, line.c_str());
        }
    }
}

int attach(anton_runtime *rt, int slot, Link *link, LogFn log, void *ctx)
{
    if (!rt || slot < 0 || slot >= SLOTS || !link) {
        return -22;
    }
    Publisher &p = publisher();
    Worker &wk = worker();
    std::lock_guard<std::mutex> life(p.life);
    {
        std::lock_guard<std::mutex> guard(p.pass);
        if (p.exited) {
            return -1;
        }
        for (Inst *x : p.list) {
            if (x->slot == slot) {
                return 0;
            }
        }
    }
    Inst *x = new Inst;
    x->slot = slot;
    x->link = link;
    x->log = log;
    x->logCtx = ctx;
    x->wasLoading = link->loading.load();
    x->wasLoaded = link->loaded.load();
    x->loadsSeen = link->loads.load();
    Sizes sizes;
    if (const char *small = getenv("ANTON_SHM_PV_SMALL")) {
        sizes.pvSmall = (uint32_t)strtoul(small, nullptr, 10);
        sizes.pvSmallFit = sizes.pvSmall / 2;
    }
    if (const char *fit = getenv("ANTON_SHM_PV_SMALL_FIT")) {
        sizes.pvSmallFit = (uint32_t)strtoul(fit, nullptr, 10);
    }
    const int result = x->files.create(shmDir(), (int)getpid(), slot, sizes, MIN_GAP_NS, 0,
                                       statusOf(rt, link));
    if (result != 0) {
        x->logf(0, "anton: slot %d: no shared memory UI state: %s\n", slot,
                x->files.error().c_str());
        delete x;
        return result;
    }
    link->shmSlot.store(slot);
    {
        std::lock_guard<std::mutex> lock(wk.mu);
        if (!wk.rt) {
            wk.rt = rt; /* (the process's one runtime; set before the worker starts) */
        }
        wk.list.push_back(x);
    }
    {
        std::lock_guard<std::mutex> guard(p.pass);
        p.rt = rt;
        p.list.push_back(x);
    }
    if (!p.exitHook) {
        p.exitHook = true;
        atexit(atExit);
    }
    if (!wk.thread) {
        const char *release = getenv("ANTON_SHM_RELEASE_MS");
        if (release && release[0]) {
            wk.releaseNs = (uint64_t)strtoull(release, nullptr, 10) * MS;
        }
        const char *delay = getenv("ANTON_SHM_VIEW_DELAY_MS");
        wk.delayMs = delay && delay[0] ? atoi(delay) : 0;
        const char *stats = getenv("ANTON_SHM_STATS");
        wk.stats = stats && stats[0] && strcmp(stats, "0") != 0;
        {
            std::lock_guard<std::mutex> lock(wk.mu);
            wk.stop = false;
        }
        wk.thread = new std::thread(hostThread(workerLoop));
    }
    if (!p.thread) {
        {
            std::lock_guard<std::mutex> sleep(p.sleepLock);
            p.stop = false;
        }
        p.thread = new std::thread(hostThread(loop));
    }
    return 0;
}

void detach(int slot)
{
    Publisher &p = publisher();
    Worker &wk = worker();
    std::lock_guard<std::mutex> life(p.life);
    Inst *x = nullptr;
    bool last = false;
    {
        std::lock_guard<std::mutex> guard(p.pass);
        for (auto it = p.list.begin(); it != p.list.end(); ++it) {
            if ((*it)->slot == slot) {
                x = *it;
                p.list.erase(it);
                break;
            }
        }
        last = p.list.empty();
    }
    if (x) {
        /* out of the worker's list, and the worker out of the slot (§7.2)
         * before the files go */
        std::unique_lock<std::mutex> lock(wk.mu);
        wk.list.erase(std::remove(wk.list.begin(), wk.list.end(), x), wk.list.end());
        wk.cv.wait(lock, [&wk, x] { return wk.busy != x; });
    }
    if (last) {
        /* the worker first, then the publisher (§7.2) */
        if (wk.thread) {
            {
                std::lock_guard<std::mutex> lock(wk.mu);
                wk.stop = true;
            }
            wk.cv.notify_all();
            wk.thread->join();
            delete wk.thread;
            wk.thread = nullptr;
        }
        if (p.thread) {
            {
                std::lock_guard<std::mutex> sleep(p.sleepLock);
                p.stop = true;
            }
            p.wake.notify_all();
            p.thread->join();
            delete p.thread;
            p.thread = nullptr;
        }
    }
    if (!x) {
        return;
    }
    x->link->shmSlot.store(-1);
    if (!x->watched.empty() && p.rt) {
        anton_widget_watch(p.rt, slot, 0, 0, 0);
    }
    x->files.cleanup(true);
    delete x;
}

} // namespace antonshm
