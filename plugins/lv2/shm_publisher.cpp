/*
 * shm_publisher.cpp - anton.lv2's publisher thread (shm_publisher.h;
 * docs/lv2-shm-protocol.md §7, protocol 1).
 *
 * One thread per process, started by the first attached instance and
 * stopped (joined) by the last one's detach; the runtime outlives it. Every
 * 5 ms, under the list's mutex, a pass:
 *   1. each instance's command ring consumed (flock NB; executed after the
 *      unlock, every call with timeout 0; a failure into the error fields);
 *   2. anton_read_values drained, each event to its slot's VALUES ring
 *      (this thread is the only caller of anton_read_values and
 *      anton_read_view in the process: the rings are the runtime's);
 *   3. anton_read_view drained: the slots' sections marked dirty (layout
 *      events noted), widget frames ready noted;
 *   4. the reader blocks: presence (a beat seen within 1 s), the page VIEW
 *      follows (the lowest present block's; none: the source's current
 *      page), the union of the present blocks' widget sets (mode 1: the Lua
 *      widgets of the block's page and its open detail) watched with
 *      anton_widget_watch, laid out in the WIDGETS directory;
 *   5. the dirty sections published when their buffer may be reused (20 ms):
 *      PAGES, VIEW and DETAIL_VIEW (values_at the VALUES gen after step 2,
 *      then anton_page_view; the snapshot refreshed once a second while
 *      the slot's values change);
 *   6. new widget frames (anton_widget_frame) at the readers' rate;
 *   7. status (RUNTIME_ALIVE, LOADING, NO_PRESET), the writer heartbeat.
 * The only calls that wait are anton_pages and anton_page_view (a short
 * timeout; one that runs out ends the pass's waiting calls), so the
 * heartbeat keeps its 250 ms.
 */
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
        char *stop = nullptr;
        const std::string number(p, std::min<size_t>(64, (size_t)(end - p)));
        out.n = strtod(number.c_str(), &stop);
        if (stop == number.c_str()) {
            return false;
        }
        out.type = Json::NUM;
        p += stop - number.c_str();
        return true;
    }
};

/* --- an instance --- */

/* what a page view says about a page: its id, the detail open over it,
 * its Lua widgets and every control's size */
struct PageInfo {
    int id = 0;
    int overlay = 0;
    std::vector<Widget> widgets;
    std::map<int32_t, std::pair<uint32_t, uint32_t>> sizes;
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

struct Inst {
    int slot = -1;
    Link *link = nullptr;
    LogFn log = nullptr;
    void *logCtx = nullptr;
    Files files;

    /* what is to be published */
    bool pagesDirty = true, viewDirty = true, layoutDirty = true;
    uint64_t retryAt = 0;
    bool wasLoading = false, wasLoaded = false;
    /* the VIEW published last */
    bool viewKnown = false;
    uint32_t viewBlock = NONE_BLOCK;
    uint32_t viewRequest = 0; /* the page asked for (0: the current one) */
    int shownPage = -1;       /* its page id */
    uint32_t layoutGen = 0;
    bool detailOn = false;
    int detailPage = 0;
    uint32_t detailLayoutGen = 0;
    uint64_t viewAt = 0;
    bool valuesSince = false; /* values of the slot since the snapshot */
    /* page views asked for the widget sets (key: the page asked for) */
    std::map<uint32_t, PageInfo> pages;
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
    void allDirty()
    {
        pagesDirty = viewDirty = layoutDirty = true;
        pages.clear();
    }
};

/* the process's publisher (heap-allocated, never destroyed: the thread may
 * outlive static destruction at exit) */
struct Publisher {
    std::mutex life;  /* attach / detach: the thread's start and stop */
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

/* anton_pages / anton_page_view: the JSON, or an error (a late answer
 * spends the budget) */
int fetch(anton_runtime *rt, Inst &x, int page, bool pages, std::string &out, Budget &budget)
{
    if (budget.spent) {
        return ANTON_ETIMEDOUT;
    }
    char *json = nullptr;
    const int result = pages ? anton_pages(rt, x.slot, &json, WAIT_MS)
                             : anton_page_view(rt, x.slot, page, &json, WAIT_MS);
    if (result == ANTON_ETIMEDOUT) {
        budget.spent = true;
    }
    if (result == ANTON_OK && json) {
        out = json;
    }
    anton_free(json);
    return result == ANTON_OK && !json ? ANTON_EIO : result;
}

/* a page's view for the widget sets, cached until a view event changes it */
const PageInfo *pageFor(anton_runtime *rt, Inst &x, uint32_t page, Budget &budget)
{
    auto found = x.pages.find(page);
    if (found != x.pages.end()) {
        return &found->second;
    }
    std::string json;
    PageInfo info;
    if (fetch(rt, x, (int)page, false, json, budget) != ANTON_OK
        || !pageInfo(json.data(), json.size(), info)) {
        return nullptr;
    }
    return &(x.pages[page] = info);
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

void readers(anton_runtime *rt, Inst &x, uint64_t now, Budget &budget, uint32_t *viewBlock,
             uint32_t *viewPage)
{
    Block blocks[CMD_BLOCKS];
    x.files.readBlocks(now, blocks);
    *viewBlock = NONE_BLOCK;
    *viewPage = 0;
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
        const uint32_t page = blocks[i].page;
        if (x.setMode[i] == WIDGETS_PAGE) {
            const PageInfo *info = pageFor(rt, x, page, budget);
            if (!info) {
                complete = false;
                continue;
            }
            const int overlay = info->overlay;
            for (const Widget &w : info->widgets) {
                add(w.control, w.w, w.h);
            }
            if (overlay) {
                const PageInfo *detail = pageFor(rt, x, (uint32_t)overlay, budget);
                if (!detail) {
                    complete = false;
                    continue;
                }
                for (const Widget &w : detail->widgets) {
                    add(w.control, w.w, w.h);
                }
            }
        } else if (x.setMode[i] == WIDGETS_LIST) {
            const PageInfo *info = pageFor(rt, x, page, budget);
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
        return; /* (a page view to come: the next pass) */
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

/* --- 5. PAGES, VIEW, DETAIL_VIEW --- */

void publishSections(anton_runtime *rt, Inst &x, uint64_t now, Budget &budget, uint32_t block,
                     uint32_t request)
{
    if (x.link->loading.load(std::memory_order_relaxed) || now < x.retryAt) {
        return;
    }
    if (x.pagesDirty && x.files.due(SEC_PAGES, 0, now)) {
        std::string json;
        const int result = fetch(rt, x, 0, true, json, budget);
        if (result == ANTON_OK) {
            if (x.files.publishPages(json.data(), (uint32_t)json.size(), now)) {
                x.pagesDirty = false;
                Json v;
                if (Parser(json.data(), json.size()).parse(v)) {
                    const Json *device = v.get("device");
                    const bool mini = device && device->type == Json::STR && device->s == "mini";
                    x.files.setFlags((x.files.flags() & ~(uint32_t)FLAG_DEVICE_MINI)
                                     | (mini ? FLAG_DEVICE_MINI : 0));
                }
            } else if (x.files.lastTooBig()) {
                x.logf(0, "anton: slot %d: the page list (%zu bytes) does not fit\n", x.slot,
                       json.size());
                x.pagesDirty = false;
            }
        } else {
            x.retryAt = now + RETRY_NS;
            return;
        }
    }
    if (!x.viewKnown || block != x.viewBlock || request != x.viewRequest) {
        x.viewDirty = x.layoutDirty = true;
    }
    if (x.valuesSince && now - x.viewAt >= SNAPSHOT_NS) {
        x.viewDirty = true; /* the snapshot refreshed (§3.2) */
    }
    if (!x.viewDirty || !x.files.due(SEC_VIEW, 0, now) || !x.files.due(SEC_DETAIL_VIEW, 0, now)) {
        return;
    }
    /* values_at: the records drained up to now (step 2) are in the ring */
    const uint32_t valuesAt = x.files.valuesGen();
    std::string json;
    if (fetch(rt, x, (int)request, false, json, budget) != ANTON_OK) {
        x.retryAt = now + RETRY_NS;
        return;
    }
    PageInfo info;
    if (!pageInfo(json.data(), json.size(), info)) {
        x.logf(1, "anton: slot %d: a page view that is not JSON\n", x.slot);
        x.viewDirty = false;
        return;
    }
    std::string detail;
    PageInfo detailInfo;
    if (info.overlay) {
        if (fetch(rt, x, info.overlay, false, detail, budget) != ANTON_OK
            || !pageInfo(detail.data(), detail.size(), detailInfo)) {
            x.retryAt = now + RETRY_NS;
            return;
        }
    }
    const bool newPage = !x.viewKnown || info.id != x.shownPage || block != x.viewBlock
                         || request != x.viewRequest;
    const uint32_t layoutGen = x.layoutGen + ((x.layoutDirty || newPage) ? 1 : 0);
    if (!x.files.publishView(SEC_VIEW, 0, valuesAt, layoutGen, (uint32_t)info.id, block,
                             json.data(), (uint32_t)json.size(), now)) {
        if (x.files.lastTooBig()) {
            x.logf(0, "anton: slot %d: page %d's view (%zu bytes) does not fit\n", x.slot,
                   info.id, json.size());
            x.viewDirty = false;
        }
        return;
    }
    x.layoutGen = layoutGen;
    x.pages[request] = info;
    if (info.overlay) {
        const bool newDetail = !x.detailOn || info.overlay != x.detailPage;
        const uint32_t g = x.detailLayoutGen + ((x.layoutDirty || newPage || newDetail) ? 1 : 0);
        if (x.files.publishView(SEC_DETAIL_VIEW, 0, valuesAt, g, (uint32_t)info.overlay, block,
                                detail.data(), (uint32_t)detail.size(), now)) {
            x.detailLayoutGen = g;
            x.detailOn = true;
            x.detailPage = info.overlay;
            x.pages[(uint32_t)info.overlay] = detailInfo;
        } else if (x.files.lastTooBig()) {
            x.logf(0, "anton: slot %d: detail page %d's view (%zu bytes) does not fit\n", x.slot,
                   info.overlay, detail.size());
        }
    } else if (x.detailOn) {
        x.files.publishView(SEC_DETAIL_VIEW, 0, valuesAt, x.detailLayoutGen, 0, block, nullptr, 0,
                            now);
        x.detailOn = false;
        x.detailPage = 0;
    }
    x.viewKnown = true;
    x.viewBlock = block;
    x.viewRequest = request;
    x.shownPage = info.id;
    x.viewDirty = x.layoutDirty = false;
    x.viewAt = now;
    x.valuesSince = false;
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

/* --- the pass --- */

void runPass(Publisher &p, uint64_t now)
{
    anton_runtime *rt = p.rt;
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
            x->values.clear();
            x->valuesSince = true;
        }
        if (lost) {
            x->viewDirty = true; /* values lost: a snapshot */
        }
    }
    /* 3. view events */
    for (int round = 0; round < 64; round++) {
        int overflow = 0;
        const int n = anton_read_view(rt, p.viewEvents.data(), (int)p.viewEvents.size(),
                                      &overflow);
        if (overflow) {
            for (Inst *x : p.list) {
                x->allDirty();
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
            switch (e.kind) {
                case ANTON_VIEW_CHANGED:
                    if (x.shownPage < 0 || e.page == x.shownPage
                        || (x.detailOn && e.page == x.detailPage)) {
                        x.viewDirty = true;
                    }
                    break;
                case ANTON_VIEW_PAGE_SWITCHED:
                    /* (a page shown by its number changes too: its knobs
                     * and overlay are the current page's only) */
                    x.pagesDirty = x.viewDirty = true;
                    x.pages.clear();
                    if (x.viewRequest == 0) {
                        x.layoutDirty = true;
                    }
                    break;
                case ANTON_VIEW_CONTROLS_CHANGED:
                    x.allDirty();
                    break;
                case ANTON_VIEW_ROW_CHANGED:
                    x.viewDirty = x.layoutDirty = true;
                    break;
                case ANTON_VIEW_SELECTION:
                    x.viewDirty = true;
                    break;
                case ANTON_VIEW_FRAME_READY:
                    x.pending.insert(e.arg);
                    break;
                case ANTON_VIEW_OVERLAY:
                    x.viewDirty = x.layoutDirty = true;
                    x.pages.clear();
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
        /* a load's end: everything afresh */
        const bool loading = x->link->loading.load(std::memory_order_relaxed);
        const bool loaded = x->link->loaded.load(std::memory_order_relaxed);
        if ((x->wasLoading && !loading) || loaded != x->wasLoaded) {
            x->allDirty();
            x->pending.insert(x->watched.begin(), x->watched.end());
        }
        x->wasLoading = loading;
        x->wasLoaded = loaded;
        /* 4. the readers */
        uint32_t block, page;
        readers(rt, *x, now, budget, &block, &page);
        /* 5. the sections */
        publishSections(rt, *x, now, budget, block, page);
        /* 6. frames */
        frames(rt, *x, now);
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

/* at exit: every instance's files cleaned up and unlinked (the mappings
 * kept: the thread may still be in a pass) */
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
    const int result = x->files.create(shmDir(), (int)getpid(), slot, Sizes(), MIN_GAP_NS, 0,
                                       false, statusOf(rt, link));
    if (result != 0) {
        x->logf(0, "anton: slot %d: no shared memory UI state: %s\n", slot,
                x->files.error().c_str());
        delete x;
        return result;
    }
    link->shmSlot.store(slot);
    {
        std::lock_guard<std::mutex> guard(p.pass);
        p.rt = rt;
        p.list.push_back(x);
    }
    if (!p.exitHook) {
        p.exitHook = true;
        atexit(atExit);
    }
    if (!p.thread) {
        {
            std::lock_guard<std::mutex> sleep(p.sleepLock);
            p.stop = false;
        }
        p.thread = new std::thread(loop);
    }
    return 0;
}

void detach(int slot)
{
    Publisher &p = publisher();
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
    if (last && p.thread) {
        {
            std::lock_guard<std::mutex> sleep(p.sleepLock);
            p.stop = true;
        }
        p.wake.notify_all();
        p.thread->join();
        delete p.thread;
        p.thread = nullptr;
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
