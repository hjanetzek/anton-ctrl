/*
 * shm_writer.cpp - one anton.lv2 instance's two shared memory files
 * (shm_writer.h; docs/lv2-shm-protocol.md, protocol 1). The spec's C writer
 * sketch, made whole: release stores for every word a reader polls (gen,
 * active, the lengths, seq, gen_any, magic), the content before them.
 *
 * Built with ANTON_SHM_TEST_API it also exports a plain C interface to the
 * files (anton_shmw_*): tests/shm_real_writer.py drives it with ctypes so
 * that tests/shm_reader_test.py runs the reader against this writer.
 */
#include "shm_writer.h"

#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace antonshm
{

namespace
{

const uint32_t PAGE = 4096;
const uint32_t STATE_MAGIC = 'A' | 'N' << 8 | 'T' << 16 | (uint32_t)'N' << 24;
const uint32_t CMD_MAGIC = 'A' | 'N' << 8 | 'T' << 16 | (uint32_t)'C' << 24;

/* header offsets (§2.1) */
enum : uint32_t {
    H_MAGIC = 0,
    H_VERSION = 4,
    H_HDRLEN = 8,
    H_FILELEN = 12,
    H_GEN_ANY = 16,
    H_SLOT = 20,
    H_PID = 24,
    H_FLAGS = 28,
    H_NONCE = 32,
    H_BEAT = 40,
    H_FEATURES = 44,
    H_NSEC = 48,
    H_SECTAB = 52,
    H_STATUS = 56,
    H_PRESENT = 60,
    H_ERROR_GEN = 64,
    H_ERROR = 68,
    H_ERROR_CMD = 72,
    H_ERROR_PID = 76,
    H_ERROR_TEXT = 80,
};

/* .cmd header offsets (§5.1) */
enum : uint32_t {
    C_WRITE = 16,
    C_READ = 20,
};

uint32_t roundUp(uint64_t n)
{
    return (uint32_t)((n + PAGE - 1) / PAGE * PAGE);
}

inline void storeRelease(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
inline void storeRelaxed(uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}
inline uint32_t loadRelaxed(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}
inline uint32_t loadAcquire(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

/* the length of the calling thread's last publish refused for size: the
 * publisher and the view worker publish into one Files (§7.2) */
thread_local uint32_t tooBig = 0;

} // namespace

Files::~Files()
{
    if (state || cmd) {
        cleanup(true);
    }
}

int Files::makeFile(const std::string &path, uint32_t len, unsigned mode, int *fd,
                    std::string *tmp)
{
    *tmp = path + ".tmp";
    int f = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        f = open(tmp->c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, mode);
        if (f >= 0 || errno != EEXIST || attempt) {
            break;
        }
        /* a crash left it (no reader ever maps a .tmp) */
        unlink(tmp->c_str());
    }
    if (f < 0) {
        const int e = errno;
        why = *tmp + ": " + strerror(e);
        return -e;
    }
    if (fchmod(f, mode) != 0 || ftruncate(f, len) != 0) {
        const int e = errno;
        why = *tmp + ": " + strerror(e);
        ::close(f);
        unlink(tmp->c_str());
        return -e;
    }
    *fd = f;
    return 0;
}

int Files::create(const std::string &dir, int pid, int slot, const Sizes &sizes,
                  uint64_t minGapNs, uint64_t nonce, uint32_t status)
{
    if (state || cmd) {
        cleanup(true);
    }
    minGap = minGapNs;
    statePath = dir + "/anton_" + std::to_string(pid) + "_" + std::to_string(slot);
    commandPath = statePath + ".cmd";
    instanceNonce = nonce;
    while (!instanceNonce) {
        if (getrandom(&instanceNonce, sizeof instanceNonce, 0) != (ssize_t)sizeof instanceNonce) {
            instanceNonce = ((uint64_t)getpid() << 32) ^ (uint64_t)(uintptr_t)this
                            ^ (uint64_t)time(nullptr);
        }
    }

    /* the .cmd file first (§1.3): a reader that finds the state file finds
     * its .cmd */
    std::string tmp;
    int result = makeFile(commandPath, CMD_LEN, 0600, &cmdFd, &tmp);
    if (result) {
        return result;
    }
    void *m = mmap(nullptr, CMD_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, cmdFd, 0);
    if (m == MAP_FAILED) {
        result = -errno;
        why = tmp + ": mmap: " + strerror(-result);
        ::close(cmdFd);
        cmdFd = -1;
        unlink(tmp.c_str());
        return result;
    }
    cmd = (uint8_t *)m;
    {
        const uint16_t version[2] = { MAJOR, MINOR };
        memcpy(cmd + 4, version, sizeof version);
        *cmdWord(8) = CMD_CAP;
        *cmdWord(12) = CMD_RECORD;
        memcpy(cmd + 24, &instanceNonce, 8);
        *cmdWord(32) = CMD_LEN;
        *cmdWord(36) = CMD_BLOCKS;
        *cmdWord(40) = CMD_BLOCKS_OFF;
        *cmdWord(44) = CMD_LISTS_OFF;
        *cmdWord(48) = CMD_RECORDS_OFF;
        storeRelease(cmdWord(0), CMD_MAGIC);
    }
    if (rename(tmp.c_str(), commandPath.c_str()) != 0) {
        result = -errno;
        why = commandPath + ": rename: " + strerror(-result);
        unlink(tmp.c_str());
        unmap();
        return result;
    }

    /* the state file: the table's sections from 4096 on, the entry states,
     * the widget pool (§2.2) */
    struct Layout {
        uint32_t sid, index, cap, buffers;
    };
    std::vector<Layout> layout;
    layout.push_back({ SEC_PAGES, 0, sizes.pages, 2 });
    layout.push_back({ SEC_VIEW, 0, sizes.view, 2 });
    layout.push_back({ SEC_DETAIL_VIEW, 0, sizes.detail, 2 });
    layout.push_back({ SEC_VALUES, 0, sizes.values * VALUE_RECORD, 1 });
    layout.push_back({ SEC_WIDGETS, 0, sizes.dir, 2 });
    layout.push_back({ SEC_PAGE_GENS, 0, PAGE, 1 });
    layout.push_back({ SEC_PAGE_VIEWS, 0, PAGE, 2 });
    layout.push_back({ SEC_LANES, 0, PAGE, 1 });
    const uint32_t table = HEADER_LEN;
    uint64_t off = PAGE;
    sections.clear();
    for (const Layout &l : layout) {
        Section s;
        s.sid = l.sid;
        s.index = l.index;
        s.entry = table + (uint32_t)sections.size() * SECTION_ENTRY;
        s.cap = l.cap;
        s.off[0] = (uint32_t)off;
        s.off[1] = l.buffers > 1 ? (uint32_t)(off + l.cap) : 0;
        off += (uint64_t)l.buffers * l.cap;
        sections.push_back(s);
    }
    statesOff = (uint32_t)off;
    off += MAX_WIDGETS * ENTRY_STATE;
    /* the PAGE_VIEWS entry states: state 0 the area's header, state p
     * page id p (§3.6.1) */
    pvStatesOff = (uint32_t)off;
    off += (PV_PAGES + 1) * ENTRY_STATE;
    poolOff = roundUp(off);
    poolLen = sizes.pool;
    uint64_t total = (uint64_t)poolOff + poolLen;
    for (PvSlot &k : pvSlots) {
        k = PvSlot();
    }
    for (PvEntry &e : pv) {
        e = PvEntry();
    }
    /* the PAGE_VIEWS pool (§3.6.4): 12 large slots, then 20 small (tests: fewer), two
     * buffers each, never written but by publishes */
    pvSmallFit = sizes.pvSmallFit;
    pvNLarge = std::min<uint32_t>(sizes.pvNLarge, PV_NLARGE);
    pvNSmall = std::min<uint32_t>(sizes.pvNSmall, PV_NSMALL);
    pvPoolOff = roundUp(total);
    uint64_t o = pvPoolOff;
    for (uint32_t k = 0; k < pvNLarge + pvNSmall; k++) {
        const uint32_t cap = k < pvNLarge ? PV_LARGE : std::min<uint32_t>(sizes.pvSmall, PV_LARGE);
        pvSlots[k].cap = cap;
        pvSlots[k].off[0] = (uint32_t)o;
        pvSlots[k].off[1] = (uint32_t)(o + cap);
        o += 2ull * cap;
    }
    pvPoolLen = (uint32_t)(o - pvPoolOff);
    total = o;
    if (total > 0xFFFFF000u || table + sections.size() * SECTION_ENTRY > PAGE) {
        why = "sizes too large";
        unlink(commandPath.c_str());
        unmap();
        return -EINVAL;
    }
    length = roundUp(total);
    result = makeFile(statePath, length, 0644, &stateFd, &tmp);
    if (result) {
        unlink(commandPath.c_str());
        unmap();
        return result;
    }
    m = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, stateFd, 0);
    if (m == MAP_FAILED) {
        result = -errno;
        why = tmp + ": mmap: " + strerror(-result);
        unlink(tmp.c_str());
        unlink(commandPath.c_str());
        unmap();
        return result;
    }
    state = (uint8_t *)m;
    {
        const uint16_t version[2] = { MAJOR, MINOR };
        memcpy(state + H_VERSION, version, sizeof version);
        *word(H_HDRLEN) = HEADER_LEN;
        *word(H_FILELEN) = length;
        *word(H_SLOT) = (uint32_t)slot;
        *word(H_PID) = (uint32_t)pid;
        *word(H_FLAGS) = FLAG_ALIVE;
        memcpy(state + H_NONCE, &instanceNonce, 8);
        *word(H_FEATURES) = 0; /* (reserved) */
        *word(H_NSEC) = (uint32_t)sections.size();
        *word(H_SECTAB) = table;
        *word(H_STATUS) = status;
        for (const Section &s : sections) {
            const uint16_t ids[2] = { (uint16_t)s.sid, (uint16_t)s.index };
            memcpy(state + s.entry, ids, sizeof ids);
            *word(s.entry + 12) = s.cap;
            *word(s.entry + 16) = s.off[0];
            *word(s.entry + 20) = s.off[1];
        }
    }
    entries.clear();
    for (Seen &s : seen) {
        s = Seen();
    }
    tooBig = 0;
    /* an empty WIDGETS directory, so its entry states' offset is known */
    setWidgets({}, 0);
    /* PAGE_GENS: n entries, all 0 (§3.5.1); gen 1 so a reader takes it */
    Section *g = section(SEC_PAGE_GENS, 0);
    *word(g->off[0]) = PAGE_GENS_N;
    *word(g->entry + 24) = 16 + 4 * PAGE_GENS_N;
    *word(g->entry + 4) = 1;
    /* an empty PAGE_VIEWS directory (the static offsets) */
    pvLayout(0, {}, 0);
    /* LANES: every lane inactive, its range, no name (§3.7); gen 1 */
    {
        Lane lanes[LANES_N];
        for (uint32_t i = 0; i < LANES_N; i++) {
            lanes[i].min = i < 2 ? -1.0f : 0.0f;
            lanes[i].max = 1.0f;
        }
        Section *l = section(SEC_LANES, 0);
        *word(l->off[0] + 4) = LANES_N;
        *word(l->off[0] + 8) = LANE_ENTRY;
        *word(l->entry + 24) = 16 + LANE_ENTRY * LANES_N;
        writeLanes(lanes);
        *word(l->entry + 4) = 1;
    }
    storeRelease(word(H_MAGIC), STATE_MAGIC);
    if (rename(tmp.c_str(), statePath.c_str()) != 0) {
        result = -errno;
        why = statePath + ": rename: " + strerror(-result);
        unlink(tmp.c_str());
        unlink(commandPath.c_str());
        unmap();
        return result;
    }
    return 0;
}

void Files::unmap()
{
    if (state) {
        munmap(state, length);
        state = nullptr;
    }
    if (cmd) {
        munmap(cmd, CMD_LEN);
        cmd = nullptr;
    }
    if (stateFd >= 0) {
        ::close(stateFd);
        stateFd = -1;
    }
    if (cmdFd >= 0) {
        ::close(cmdFd);
        cmdFd = -1;
    }
}

void Files::exitCleanup()
{
    if (state) {
        __atomic_fetch_and(word(H_FLAGS), ~(uint32_t)FLAG_ALIVE, __ATOMIC_RELEASE);
        storeRelease(word(H_MAGIC), 0);
        unlink(statePath.c_str());
    }
    if (cmd) {
        unlink(commandPath.c_str());
    }
}

void Files::cleanup(bool unlinkFiles)
{
    if (state) {
        __atomic_fetch_and(word(H_FLAGS), ~(uint32_t)FLAG_ALIVE, __ATOMIC_RELEASE);
        storeRelease(word(H_MAGIC), 0);
        genAny();
    }
    if (unlinkFiles) {
        if (state) {
            unlink(statePath.c_str());
        }
        if (cmd) {
            unlink(commandPath.c_str());
        }
    }
    unmap();
}

void Files::close()
{
    unmap();
}

std::vector<std::string> Files::sweep(const std::string &dir)
{
    std::vector<std::string> gone;
    DIR *d = opendir(dir.c_str());
    if (!d) {
        return gone;
    }
    const uid_t uid = getuid();
    while (struct dirent *e = readdir(d)) {
        const char *name = e->d_name;
        if (strncmp(name, "anton_", 6) != 0) {
            continue;
        }
        const char *p = name + 6;
        long pid = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9' && digits < 10) {
            pid = pid * 10 + (*p - '0');
            p++;
            digits++;
        }
        if (!digits || (*p != '_' && *p != 0) || pid <= 0) {
            continue;
        }
        const std::string path = dir + "/" + name;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0 || st.st_uid != uid || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (kill((pid_t)pid, 0) == 0 || errno != ESRCH) {
            continue;
        }
        if (unlink(path.c_str()) == 0) {
            gone.push_back(name);
        }
    }
    closedir(d);
    return gone;
}

/* --- sections --- */

Files::Section *Files::section(uint32_t sid, uint32_t index)
{
    for (Section &s : sections) {
        if (s.sid == sid && s.index == index) {
            return &s;
        }
    }
    return nullptr;
}

const Files::Section *Files::section(uint32_t sid, uint32_t index) const
{
    for (const Section &s : sections) {
        if (s.sid == sid && s.index == index) {
            return &s;
        }
    }
    return nullptr;
}

uint32_t Files::sectionGen(uint32_t sid, uint32_t index) const
{
    const Section *s = section(sid, index);
    return s && state ? loadAcquire(word(s->entry + 4)) : 0;
}

bool Files::due(uint32_t sid, uint32_t index, uint64_t now) const
{
    const Section *s = section(sid, index);
    return s && (!s->published || now - s->last >= minGap);
}

void Files::genAny()
{
    /* two threads increment it (§2.3, §7.2): never a load and a store */
    __atomic_fetch_add(word(H_GEN_ANY), 1, __ATOMIC_RELEASE);
}

uint32_t Files::lastTooBig() const
{
    return tooBig;
}

bool Files::publish(Section &s, const void *prefix, uint32_t np, const void *content, uint32_t n,
                    uint64_t now, bool force)
{
    if (!state) {
        return false;
    }
    if (!force && s.published && now - s.last < minGap) {
        return false;
    }
    if ((uint64_t)np + n > s.cap) {
        tooBig = np + n;
        return false;
    }
    const uint32_t b = s.active ^ 1; /* never the active buffer */
    if (np) {
        memcpy(state + s.off[b], prefix, np);
    }
    if (n) {
        memcpy(state + s.off[b] + np, content, n);
    }
    storeRelaxed(word(s.entry + 24 + 4 * b), np + n);
    storeRelease(word(s.entry + 8), b);
    storeRelease(word(s.entry + 4), loadRelaxed(word(s.entry + 4)) + 1);
    genAny();
    s.active = b;
    s.last = now;
    s.published = true;
    return true;
}

bool Files::publishPages(const void *json, uint32_t n, uint64_t now, bool force)
{
    Section *s = section(SEC_PAGES, 0);
    return s && publish(*s, nullptr, 0, json, n, now, force);
}

bool Files::publishView(uint32_t sid, uint32_t valuesAt, uint32_t layoutGen, uint32_t page,
                        uint32_t block, const void *json, uint32_t n, uint64_t now, bool force)
{
    Section *s = section(sid, 0);
    if (!s || (sid != SEC_VIEW && sid != SEC_DETAIL_VIEW)) {
        return false;
    }
    if (!json) {
        return publish(*s, nullptr, 0, nullptr, 0, now, force);
    }
    const uint32_t prefix[4] = { valuesAt, layoutGen, page, block };
    return publish(*s, prefix, sizeof prefix, json, n, now, force);
}

/* --- PAGE_GENS (§3.5) --- */

void Files::bumpPageGens(uint32_t mask, bool all, bool pages)
{
    Section *s = section(SEC_PAGE_GENS, 0);
    if (!state || !s || (!mask && !all && !pages)) {
        return;
    }
    uint32_t *t = word(s->off[0]);
    if (all) {
        mask = 0xFFFFFFFFu;
    }
    for (uint32_t p = 0; p < PAGE_GENS_N; p++) {
        if (mask & 1u << p) {
            storeRelease(&t[4 + p], loadRelaxed(&t[4 + p]) + 1);
        }
    }
    if (all) {
        /* after every entry: a reader (and the worker) that sees all_gen
         * move sees every page's bump */
        storeRelease(&t[2], loadRelaxed(&t[2]) + 1);
    }
    if (pages) {
        storeRelease(&t[1], loadRelaxed(&t[1]) + 1);
    }
    storeRelease(word(s->entry + 4), loadRelaxed(word(s->entry + 4)) + 1);
    genAny();
}

uint32_t Files::pageGen(uint32_t page) const
{
    const Section *s = section(SEC_PAGE_GENS, 0);
    if (!state || !s) {
        return 0;
    }
    return loadAcquire(word(s->off[0] + 16 + 4 * (page < PAGE_GENS_N ? page : 0)));
}

uint32_t Files::allGen() const
{
    const Section *s = section(SEC_PAGE_GENS, 0);
    return state && s ? loadAcquire(word(s->off[0] + 8)) : 0;
}

uint32_t Files::pagesGen() const
{
    const Section *s = section(SEC_PAGE_GENS, 0);
    return state && s ? loadAcquire(word(s->off[0] + 4)) : 0;
}

/* --- LANES (§3.7) --- */

void Files::writeLanes(const Lane lanes[LANES_N])
{
    Section *s = section(SEC_LANES, 0);
    if (!state || !s) {
        return;
    }
    uint32_t *seq = word(s->off[0]);
    const uint32_t v = loadRelaxed(seq);
    storeRelaxed(seq, v + 1);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (uint32_t i = 0; i < LANES_N; i++) {
        const uint32_t e = s->off[0] + 16 + i * LANE_ENTRY;
        uint32_t words[LANE_ENTRY / 4] = {};
        words[0] = lanes[i].active ? LANE_ACTIVE : 0;
        memcpy(&words[1], &lanes[i].min, 4);
        memcpy(&words[2], &lanes[i].max, 4);
        char name[LANE_NAME] = {};
        strncpy(name, lanes[i].name, LANE_NAME - 1);
        memcpy(&words[4], name, LANE_NAME);
        for (uint32_t k = 0; k < LANE_ENTRY / 4; k++) {
            storeRelaxed(word(e + 4 * k), words[k]);
        }
    }
    storeRelease(seq, v + 2);
    for (uint32_t i = 0; i < LANES_N; i++) {
        lanesShown[i] = lanes[i];
        lanesShown[i].name[LANE_NAME - 1] = 0;
    }
}

bool Files::publishLanes(const Lane lanes[LANES_N])
{
    Section *s = section(SEC_LANES, 0);
    if (!state || !s) {
        return false;
    }
    bool same = true;
    for (uint32_t i = 0; i < LANES_N && same; i++) {
        same = lanes[i].active == lanesShown[i].active && lanes[i].min == lanesShown[i].min
               && lanes[i].max == lanesShown[i].max
               && strncmp(lanes[i].name, lanesShown[i].name, LANE_NAME - 1) == 0;
    }
    if (same) {
        return false;
    }
    writeLanes(lanes);
    storeRelease(word(s->entry + 4), loadRelaxed(word(s->entry + 4)) + 1);
    genAny();
    return true;
}

/* --- PAGE_VIEWS (§3.6) --- */

void Files::pvReset(uint32_t page, uint32_t id)
{
    const uint32_t sw = pvStatesOff + page * ENTRY_STATE;
    storeRelaxed(word(sw), id);
    storeRelaxed(word(sw + 12), 0);
    storeRelaxed(word(sw + 16), 0);
    storeRelaxed(word(sw + 8), 0);
    storeRelease(word(sw + 4), loadRelaxed(word(sw + 4)) + 1);
}

/* the re-layout of §3.6.4: the entries of release freed, each of moves'
 * pages given its slot (moved off its old one), the changed states reset,
 * then the directory published (forced: the caller checked it is due). A
 * slot freed now may be written by its next owner 20 ms after this
 * publish */
bool Files::pvLayout(uint32_t release, const std::vector<std::pair<uint32_t, int>> &moves,
                     uint64_t now)
{
    Section *dir = section(SEC_PAGE_VIEWS, 0);
    if (!state || !dir) {
        return false;
    }
    auto freeSlot = [&](uint32_t p) {
        PvEntry &e = pv[p];
        if (e.slot >= 0) {
            pvSlots[e.slot].page = 0;
            pvSlots[e.slot].freeAt = now;
        }
        e = PvEntry();
    };
    uint32_t moving = 0;
    for (const auto &m : moves) {
        moving |= 1u << m.first;
    }
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if ((release & 1u << p) && !(moving & 1u << p) && pv[p].slot >= 0) {
            freeSlot(p);
            pvReset(p, 0);
        }
    }
    for (const auto &m : moves) {
        freeSlot(m.first);
    }
    for (const auto &m : moves) {
        PvSlot &k = pvSlots[m.second];
        PvEntry &e = pv[m.first];
        e.slot = m.second;
        /* a region another entry (or this one) had: not before 20 ms after
         * the directory publish that took it from its owner (now, for one
         * freed in this re-layout) */
        e.notBefore = k.used ? k.freeAt + minGap : 0;
        k.page = (int)m.first;
        k.used = true;
        pvReset(m.first, m.first);
    }
    uint8_t content[DIR_HEADER + PV_PAGES * DIR_ENTRY];
    memset(content, 0, sizeof content);
    const uint32_t head[4] = { PV_PAGES, pvStatesOff, pvPoolOff, pvPoolLen };
    memcpy(content, head, sizeof head);
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if (pv[p].slot < 0) {
            continue;
        }
        const PvSlot &k = pvSlots[pv[p].slot];
        const uint32_t e[4] = { p, k.cap, k.off[0], k.off[1] };
        memcpy(content + DIR_HEADER + p * DIR_ENTRY, e, sizeof e);
    }
    return publish(*dir, nullptr, 0, content, sizeof content, now, true);
}

int Files::pvPlace(uint32_t page, uint32_t bytes, uint32_t release, uint64_t now)
{
    const std::pair<uint32_t, uint32_t> one(page, bytes);
    const int placed = pvPlaceAll(&one, 1, release, now);
    return placed < 0 ? -1 : placed > 0 && pvCapacity(page) ? 1 : 0;
}

int Files::pvPlaceAll(const std::pair<uint32_t, uint32_t> *want, int n, uint32_t release,
                      uint64_t now)
{
    if (!state) {
        return 0;
    }
    bool taken[PV_NLARGE + PV_NSMALL] = {};
    std::vector<std::pair<uint32_t, int>> moves;
    int placed = 0;
    auto ready = [&](int k) { return !pvSlots[k].used || now - pvSlots[k].freeAt >= minGap; };
    auto isFree = [&](int k) {
        return !taken[k] && (!pvSlots[k].page || (release & 1u << pvSlots[k].page));
    };
    for (int i = 0; i < n; i++) {
        const uint32_t page = want[i].first, bytes = want[i].second;
        if (page == 0 || page >= PV_PAGES) {
            continue;
        }
        if (bytes > PV_LARGE) {
            tooBig = bytes;
            continue;
        }
        const int cur = pv[page].slot;
        const bool curSmall = cur >= (int)pvNLarge;
        /* it fits where it is: no move (§3.6.4); a fresh small entry (never
         * published) whose first content is above 32 KiB: a large one */
        if (cur >= 0 && bytes <= pvSlots[cur].cap
            && (!curSmall || pv[page].published || bytes <= pvSmallFit)) {
            placed++;
            continue;
        }
        /* a free slot of the class: small for a new entry up to 32 KiB (no
         * small one free: a large one), else large; one ready to be written
         * (never used, or freed 20 ms ago) before one that is not; the
         * slots of release are free (the re-layout frees them first) */
        const bool small = (cur < 0 || !pv[page].published) && bytes <= pvSmallFit
                           && pvNSmall && bytes <= pvSlots[pvNLarge].cap;
        int pick = -1;
        auto choose = [&](int from, int to) {
            for (int k = from; k < to; k++) {
                if (isFree(k) && (pick < 0 || (ready(k) && !ready(pick)))) {
                    pick = k;
                }
            }
        };
        if (small) {
            choose((int)pvNLarge, (int)(pvNLarge + pvNSmall));
        }
        if (pick < 0) {
            choose(0, (int)pvNLarge);
        }
        if (pick < 0) {
            continue; /* no room: capacity 0 (the caller logs) */
        }
        taken[pick] = true;
        moves.emplace_back(page, pick);
        placed++;
    }
    if (moves.empty()) {
        return placed;
    }
    if (!due(SEC_PAGE_VIEWS, 0, now)) {
        return -1;
    }
    return pvLayout(release, moves, now) ? placed : -1;
}

bool Files::pvRelease(uint32_t release, uint64_t now)
{
    if (!state || !(release & pvEntries())) {
        return true;
    }
    if (!due(SEC_PAGE_VIEWS, 0, now)) {
        return false;
    }
    return pvLayout(release, {}, now);
}

bool Files::pvDue(uint32_t page, uint64_t now) const
{
    if (!state || page == 0 || page >= PV_PAGES || pv[page].slot < 0) {
        return false;
    }
    const PvEntry &e = pv[page];
    return now >= e.notBefore && (!e.published || now - e.last >= minGap);
}

bool Files::pvPublish(uint32_t page, const uint32_t prefix[4], const void *json, uint32_t n,
                      uint64_t now)
{
    if (!pvDue(page, now)) {
        return false;
    }
    PvEntry &e = pv[page];
    const PvSlot &k = pvSlots[e.slot];
    if ((uint64_t)n + VIEW_PREFIX > k.cap) {
        tooBig = n + VIEW_PREFIX;
        return false;
    }
    const uint32_t sw = pvStatesOff + page * ENTRY_STATE;
    const uint32_t b = (loadRelaxed(word(sw + 8)) & 1) ^ 1; /* never the active buffer */
    memcpy(state + k.off[b], prefix, VIEW_PREFIX);
    if (n) {
        memcpy(state + k.off[b] + VIEW_PREFIX, json, n);
    }
    storeRelaxed(word(sw + 12 + 4 * b), n + VIEW_PREFIX);
    storeRelease(word(sw + 8), b);
    storeRelease(word(sw + 4), loadRelaxed(word(sw + 4)) + 1);
    genAny();
    e.last = now;
    e.published = true;
    return true;
}

uint32_t Files::pvCapacity(uint32_t page) const
{
    return page && page < PV_PAGES && pv[page].slot >= 0 ? pvSlots[pv[page].slot].cap : 0;
}

bool Files::pvHasContent(uint32_t page) const
{
    return page && page < PV_PAGES && pv[page].slot >= 0 && pv[page].published;
}

uint32_t Files::pvEntries() const
{
    uint32_t m = 0;
    for (uint32_t p = 1; p < PV_PAGES; p++) {
        if (pv[p].slot >= 0) {
            m |= 1u << p;
        }
    }
    return m;
}

void Files::setBurstDone(uint32_t allGen)
{
    if (!state) {
        return;
    }
    storeRelease(word(pvStatesOff), allGen);
    genAny();
}

/* --- VALUES --- */

uint32_t Files::valuesGen() const
{
    return sectionGen(SEC_VALUES, 0);
}

void Files::pushValues(const Value *values, int n)
{
    Section *s = section(SEC_VALUES, 0);
    if (!state || !s || n <= 0) {
        return;
    }
    const uint32_t ring = s->cap / VALUE_RECORD;
    uint32_t *gen = word(s->entry + 4);
    for (int k = 0; k < n; k++) {
        const Value &v = values[k];
        const uint32_t i = loadRelaxed(gen);
        uint8_t *rec = state + s->off[0] + (i % ring) * VALUE_RECORD;
        storeRelaxed((uint32_t *)rec, 0); /* seq 0 before the fields */
        __atomic_thread_fence(__ATOMIC_RELEASE);
        uint8_t body[VALUE_RECORD - 4];
        memset(body, 0, sizeof body);
        memcpy(body + 0, &v.control, 4);
        memcpy(body + 4, &v.midi, 4);
        memcpy(body + 8, &v.origin, 4);
        memcpy(body + 12, &v.display, 8);
        memcpy(body + 20, v.valueId, 32);
        memcpy(body + 52, v.text, 47); /* (48: the last stays NUL) */
        memcpy(rec + 4, body, sizeof body);
        storeRelease((uint32_t *)rec, i + 1);
        storeRelease(gen, i + 1);
    }
    genAny();
}

/* --- WIDGETS --- */

std::vector<int32_t> Files::setWidgets(const std::vector<Widget> &widgets, uint64_t now)
{
    std::vector<int32_t> reassigned;
    Section *dir = section(SEC_WIDGETS, 0);
    if (!state || !dir) {
        return reassigned;
    }
    std::vector<Entry> next;
    uint64_t off = poolOff;
    const uint64_t end = (uint64_t)poolOff + poolLen;
    for (const Widget &w : widgets) {
        if (next.size() >= MAX_WIDGETS) {
            break;
        }
        Entry e;
        e.control = w.control;
        const uint64_t cap = 65536 + 4ull * w.w * w.h;
        if (off + 2 * cap <= end) {
            e.cap = (uint32_t)cap;
            e.off[0] = (uint32_t)off;
            e.off[1] = (uint32_t)(off + cap);
            off += 2 * cap;
        }
        next.push_back(e);
    }
    for (size_t k = 0; k < next.size(); k++) {
        Entry &e = next[k];
        if (k < entries.size() && entries[k].control == e.control && entries[k].cap == e.cap
            && entries[k].off[0] == e.off[0]) {
            e.last = entries[k].last;
            e.published = entries[k].published;
            continue;
        }
        /* reassigned: its state reset before the directory names it */
        const uint32_t sw = statesOff + (uint32_t)k * ENTRY_STATE;
        storeRelaxed(word(sw), (uint32_t)e.control);
        storeRelaxed(word(sw + 12), 0);
        storeRelaxed(word(sw + 16), 0);
        storeRelaxed(word(sw + 20), 0);
        storeRelaxed(word(sw + 8), 0);
        storeRelease(word(sw + 4), loadRelaxed(word(sw + 4)) + 1);
        reassigned.push_back(e.control);
    }
    entries = next;
    std::vector<uint8_t> content(DIR_HEADER + entries.size() * DIR_ENTRY, 0);
    const uint32_t head[2] = { (uint32_t)entries.size(), statesOff };
    memcpy(content.data(), head, sizeof head);
    for (size_t k = 0; k < entries.size(); k++) {
        const uint32_t e[4] = { (uint32_t)entries[k].control, entries[k].cap, entries[k].off[0],
                                entries[k].off[1] };
        memcpy(content.data() + DIR_HEADER + k * DIR_ENTRY, e, sizeof e);
    }
    publish(*dir, nullptr, 0, content.data(), (uint32_t)content.size(), now, true);
    return reassigned;
}

int Files::entryOf(int32_t control) const
{
    for (size_t k = 0; k < entries.size(); k++) {
        if (entries[k].control == control) {
            return (int)k;
        }
    }
    return -1;
}

uint32_t Files::entryCapacity(int32_t control) const
{
    const int k = entryOf(control);
    return k < 0 ? 0 : entries[k].cap;
}

bool Files::publishFrame(int32_t control, const void *data, uint32_t n, uint32_t frameGen,
                         uint64_t now, bool force)
{
    const int k = entryOf(control);
    if (!state || k < 0) {
        return false;
    }
    Entry &e = entries[k];
    if (n > e.cap) {
        tooBig = n;
        return false;
    }
    if (!force && e.published && now - e.last < minGap) {
        return false;
    }
    const uint32_t sw = statesOff + (uint32_t)k * ENTRY_STATE;
    const uint32_t b = (loadRelaxed(word(sw + 8)) & 1) ^ 1;
    memcpy(state + e.off[b], data, n);
    storeRelaxed(word(sw + 12 + 4 * b), n);
    storeRelaxed(word(sw + 20), frameGen);
    storeRelease(word(sw + 8), b);
    storeRelease(word(sw + 4), loadRelaxed(word(sw + 4)) + 1);
    genAny();
    e.last = now;
    e.published = true;
    return true;
}

/* --- header words --- */

void Files::beat()
{
    if (state) {
        storeRelease(word(H_BEAT), loadRelaxed(word(H_BEAT)) + 1); /* (the publisher's only) */
    }
}

void Files::setStatus(uint32_t status)
{
    if (state && loadRelaxed(word(H_STATUS)) != status) {
        storeRelease(word(H_STATUS), status);
        genAny();
    }
}

uint32_t Files::status() const
{
    return state ? loadRelaxed(word(H_STATUS)) : 0;
}

void Files::setFlags(uint32_t flags)
{
    if (state && loadRelaxed(word(H_FLAGS)) != flags) {
        storeRelease(word(H_FLAGS), flags);
        genAny();
    }
}

uint32_t Files::flags() const
{
    return state ? loadRelaxed(word(H_FLAGS)) : 0;
}

void Files::errorBegin(int32_t code, uint32_t command, uint32_t pid, const char *text)
{
    if (!state) {
        return;
    }
    uint32_t g = loadRelaxed(word(H_ERROR_GEN));
    if (!(g & 1)) {
        storeRelaxed(word(H_ERROR_GEN), g + 1);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    storeRelaxed(word(H_ERROR), (uint32_t)code);
    storeRelaxed(word(H_ERROR_CMD), command);
    storeRelaxed(word(H_ERROR_PID), pid);
    char buffer[64];
    memset(buffer, 0, sizeof buffer);
    if (text) {
        strncpy(buffer, text, sizeof buffer - 1);
    }
    memcpy(state + H_ERROR_TEXT, buffer, sizeof buffer);
}

void Files::errorEnd()
{
    if (!state) {
        return;
    }
    const uint32_t g = loadRelaxed(word(H_ERROR_GEN));
    storeRelease(word(H_ERROR_GEN), (g & 1) ? g + 1 : g + 2);
    genAny();
}

void Files::setError(int32_t code, uint32_t command, uint32_t pid, const char *text)
{
    errorBegin(code, command, pid, text);
    errorEnd();
}

/* --- the .cmd file --- */

void Files::readBlocks(uint64_t now, Block out[CMD_BLOCKS])
{
    uint32_t mask = 0;
    for (uint32_t i = 0; i < CMD_BLOCKS; i++) {
        Block &b = out[i];
        b = Block();
        if (!cmd) {
            continue;
        }
        const uint32_t base = CMD_BLOCKS_OFF + i * BLOCK_SIZE;
        b.owner = loadRelaxed(cmdWord(base + 0));
        b.beat = loadRelaxed(cmdWord(base + 4));
        b.page = loadRelaxed(cmdWord(base + 8));
        b.major = loadRelaxed(cmdWord(base + 24));
        b.caps = loadRelaxed(cmdWord(base + 32));
        b.rate = loadRelaxed(cmdWord(base + 36));
        b.watch = loadRelaxed(cmdWord(base + 40)) & ~1u; /* (bit 0 never set, ignored) */
        /* presence (§5.3): the beat seen changing within the last second
         * (a torn store still counts as a change); a new owner starts
         * unseen */
        Seen &s = seen[i];
        if (!s.known || s.owner != b.owner) {
            s.known = true;
            s.owner = b.owner;
            s.beat = b.beat;
            s.changed = false;
            s.at = now;
        } else if (s.beat != b.beat) {
            s.beat = b.beat;
            s.changed = true;
            s.at = now;
        }
        b.present = b.owner != 0 && s.changed && now - s.at < 1000000000ull;
        if (b.present) {
            mask |= 1u << i;
        }
        /* the widget set under its seqlock: odd or moved, next pass */
        const uint32_t g1 = loadAcquire(cmdWord(base + 12));
        if (g1 & 1) {
            continue;
        }
        b.mode = loadRelaxed(cmdWord(base + 16));
        uint32_t n = loadRelaxed(cmdWord(base + 20));
        if (n > MAX_WIDGETS) {
            n = MAX_WIDGETS;
        }
        b.list.resize(n);
        for (uint32_t k = 0; k < n; k++) {
            b.list[k] = (int32_t)loadRelaxed(cmdWord(CMD_LISTS_OFF + i * 256 + 4 * k));
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        b.listValid = loadRelaxed(cmdWord(base + 12)) == g1;
        if (!b.listValid) {
            b.list.clear();
        }
    }
    if (state && loadRelaxed(word(H_PRESENT)) != mask) {
        storeRelease(word(H_PRESENT), mask);
        genAny();
    }
}

bool Files::consume(std::vector<Command> &out)
{
    if (cmdFd < 0 || !cmd) {
        return false;
    }
    if (flock(cmdFd, LOCK_EX | LOCK_NB) != 0) {
        return false; /* busy (or interrupted): the next pass */
    }
    const uint32_t w = loadRelaxed(cmdWord(C_WRITE));
    uint32_t r = loadRelaxed(cmdWord(C_READ));
    if (w - r > CMD_CAP) {
        /* (more than the ring holds: a producer broke the rule; the last
         * CMD_CAP are what is there) */
        r = w - CMD_CAP;
    }
    for (; r != w; r++) {
        const uint8_t *rec = cmd + CMD_RECORDS_OFF + (r % CMD_CAP) * CMD_RECORD;
        Command c;
        memset(&c, 0, sizeof c);
        c.index = r;
        memcpy(&c.cmd, rec + 0, 2);
        memcpy(&c.flags, rec + 2, 2);
        memcpy(&c.control, rec + 4, 4);
        memcpy(&c.arg, rec + 8, 4);
        memcpy(&c.producer, rec + 12, 4);
        memcpy(&c.value, rec + 16, 8);
        memcpy(&c.y, rec + 24, 8);
        if (c.cmd == CMD_TOUCH_CONTROL || c.cmd == CMD_POT_CONTROL) {
            memcpy(&c.arg2, rec + 32, 4);
            memcpy(&c.arg3, rec + 36, 4);
        } else {
            memcpy(c.valueId, rec + 32, 32);
            c.valueId[32] = 0;
        }
        out.push_back(c);
    }
    storeRelaxed(cmdWord(C_READ), r);
    flock(cmdFd, LOCK_UN);
    return true;
}

} // namespace antonshm

#ifdef ANTON_SHM_TEST_API
/* --- the tests' C interface (tests/shm_real_writer.py) --- */

namespace antonshm
{

/* what the tests reach past the writer's interface for: the raw publish of
 * a section's content (a broken directory), gen_any alone, the offsets of
 * the entry states, a page's slot */
struct TestApi {
    static bool publishRaw(Files &f, uint32_t sid, uint32_t index, const void *data, uint32_t n,
                           uint64_t now, bool force)
    {
        Files::Section *s = f.section(sid, index);
        return s && f.publish(*s, nullptr, 0, data, n, now, force);
    }
    static void genAny(Files &f) { f.genAny(); }
    static void offsets(const Files &f, uint32_t out[4])
    {
        out[0] = f.statesOff;
        out[1] = f.pvStatesOff;
        out[2] = f.pvPoolOff;
        out[3] = f.pvPoolLen;
    }
    /* page's slot: its index (-1: none), out: cap, off0, off1, large */
    static int slot(const Files &f, uint32_t page, uint32_t out[4])
    {
        if (!page || page >= PV_PAGES || f.pv[page].slot < 0) {
            return -1;
        }
        const int k = f.pv[page].slot;
        out[0] = f.pvSlots[k].cap;
        out[1] = f.pvSlots[k].off[0];
        out[2] = f.pvSlots[k].off[1];
        out[3] = k < (int)f.pvNLarge;
        return k;
    }
    static uint32_t burstDone(const Files &f)
    {
        return f.state ? loadAcquire(f.word(f.pvStatesOff)) : 0;
    }
};

} // namespace antonshm

using namespace antonshm;

extern "C" {

struct anton_shmw_sizes {
    uint32_t pages, view, detail, values, dir, pool;
    /* PAGE_VIEWS' small class and the slot counts; 0: the default */
    uint32_t pv_small, pv_small_fit, pv_nlarge, pv_nsmall;
};

__attribute__((visibility("default"))) void *anton_shmw_create(const char *dir, int pid,
                                                               int slot,
                                                               const anton_shmw_sizes *sz,
                                                               uint64_t min_gap_ns,
                                                               uint64_t nonce,
                                                               char *why, int why_len)
{
    Sizes sizes;
    if (sz) {
        sizes.pages = sz->pages;
        sizes.view = sz->view;
        sizes.detail = sz->detail;
        sizes.values = sz->values;
        sizes.dir = sz->dir;
        sizes.pool = sz->pool;
        if (sz->pv_small) {
            sizes.pvSmall = sz->pv_small;
            sizes.pvSmallFit = sz->pv_small / 2;
        }
        if (sz->pv_small_fit) {
            sizes.pvSmallFit = sz->pv_small_fit;
        }
        if (sz->pv_nlarge) {
            sizes.pvNLarge = sz->pv_nlarge;
        }
        if (sz->pv_nsmall) {
            sizes.pvNSmall = sz->pv_nsmall;
        }
    }
    Files *f = new Files;
    if (f->create(dir, pid, slot, sizes, min_gap_ns, nonce) != 0) {
        if (why && why_len > 0) {
            snprintf(why, (size_t)why_len, "%s", f->error().c_str());
        }
        delete f;
        return nullptr;
    }
    return f;
}

__attribute__((visibility("default"))) uint64_t anton_shmw_nonce(void *f)
{
    return ((Files *)f)->nonce();
}

__attribute__((visibility("default"))) void anton_shmw_cleanup(void *f, int unlink_files)
{
    ((Files *)f)->cleanup(unlink_files != 0);
    delete (Files *)f;
}

__attribute__((visibility("default"))) void anton_shmw_close(void *f)
{
    ((Files *)f)->close();
    delete (Files *)f;
}

/* the names swept, '\n'-separated into out; their number */
__attribute__((visibility("default"))) int anton_shmw_sweep(const char *dir, char *out, int len)
{
    std::vector<std::string> gone = Files::sweep(dir);
    std::string all;
    for (const std::string &g : gone) {
        all += g + "\n";
    }
    if (out && len > 0) {
        snprintf(out, (size_t)len, "%s", all.c_str());
    }
    return (int)gone.size();
}

__attribute__((visibility("default"))) int anton_shmw_publish_pages(void *f, const void *data,
                                                                    uint32_t n, uint64_t now,
                                                                    int force)
{
    return ((Files *)f)->publishPages(data, n, now, force != 0);
}

__attribute__((visibility("default"))) int
anton_shmw_publish_view(void *f, uint32_t sid, uint32_t values_at, uint32_t layout_gen,
                        uint32_t page, uint32_t block, const void *data, uint32_t n, uint64_t now,
                        int force)
{
    return ((Files *)f)->publishView(sid, values_at, layout_gen, page, block, data, n, now,
                                     force != 0);
}

__attribute__((visibility("default"))) void anton_shmw_push_values(void *f, const Value *values,
                                                                   int n)
{
    ((Files *)f)->pushValues(values, n);
}

__attribute__((visibility("default"))) uint32_t anton_shmw_section_gen(void *f, uint32_t sid,
                                                                       uint32_t index)
{
    return ((Files *)f)->sectionGen(sid, index);
}

/* widgets: n (control, w, h) triples */
__attribute__((visibility("default"))) int anton_shmw_set_widgets(void *f, const int32_t *triples,
                                                                  int n, uint64_t now)
{
    std::vector<Widget> list;
    for (int i = 0; i < n; i++) {
        list.push_back({ triples[3 * i], (uint32_t)triples[3 * i + 1], (uint32_t)triples[3 * i + 2] });
    }
    return (int)((Files *)f)->setWidgets(list, now).size();
}

__attribute__((visibility("default"))) int anton_shmw_publish_frame(void *f, int32_t control,
                                                                    const void *data, uint32_t n,
                                                                    uint32_t frame_gen,
                                                                    uint64_t now, int force)
{
    return ((Files *)f)->publishFrame(control, data, n, frame_gen, now, force != 0);
}

__attribute__((visibility("default"))) void anton_shmw_beat(void *f)
{
    ((Files *)f)->beat();
}

__attribute__((visibility("default"))) void anton_shmw_set_status(void *f, uint32_t status)
{
    ((Files *)f)->setStatus(status);
}

__attribute__((visibility("default"))) void anton_shmw_set_flags(void *f, uint32_t flags)
{
    ((Files *)f)->setFlags(flags);
}

__attribute__((visibility("default"))) void anton_shmw_error_begin(void *f, int32_t code,
                                                                   uint32_t command, uint32_t pid,
                                                                   const char *text)
{
    ((Files *)f)->errorBegin(code, command, pid, text);
}

__attribute__((visibility("default"))) void anton_shmw_error_end(void *f)
{
    ((Files *)f)->errorEnd();
}

/* a block as 11 u32 (owner, beat, page, mode, caps, rate, major, 0 (the
 * reserved word at offset 28), present | listValid << 1, n, watch)
 * followed by its list (64 i32) */
__attribute__((visibility("default"))) void anton_shmw_read_blocks(void *f, uint64_t now,
                                                                   uint32_t *out)
{
    Block blocks[CMD_BLOCKS];
    ((Files *)f)->readBlocks(now, blocks);
    for (uint32_t i = 0; i < CMD_BLOCKS; i++) {
        uint32_t *o = out + i * (11 + MAX_WIDGETS);
        const Block &b = blocks[i];
        o[0] = b.owner;
        o[1] = b.beat;
        o[2] = b.page;
        o[3] = b.mode;
        o[4] = b.caps;
        o[5] = b.rate;
        o[6] = b.major;
        o[7] = 0;
        o[8] = (b.present ? 1 : 0) | (b.listValid ? 2 : 0);
        o[9] = (uint32_t)b.list.size();
        o[10] = b.watch;
        for (size_t k = 0; k < b.list.size(); k++) {
            o[11 + k] = (uint32_t)b.list[k];
        }
    }
}

/* the commands into out (max records of Command); -1: the lock busy */
__attribute__((visibility("default"))) int anton_shmw_consume(void *f, Command *out, int max)
{
    std::vector<Command> got;
    if (!((Files *)f)->consume(got)) {
        return -1;
    }
    const int n = (int)got.size() < max ? (int)got.size() : max;
    for (int i = 0; i < n; i++) {
        out[i] = got[i];
    }
    return n;
}

/* --- PAGE_GENS (the publisher's), PAGE_VIEWS (the view worker's) --- */

__attribute__((visibility("default"))) void anton_shmw_bump_page_gens(void *f, uint32_t mask,
                                                                      int all, int pages)
{
    ((Files *)f)->bumpPageGens(mask, all != 0, pages != 0);
}

/* which: 0 page_gen[page], 1 all_gen, 2 pages_gen, 3 burst_done */
__attribute__((visibility("default"))) uint32_t anton_shmw_page_gen(void *f, int which,
                                                                    uint32_t page)
{
    const Files &x = *(Files *)f;
    switch (which) {
    case 0:
        return x.pageGen(page);
    case 1:
        return x.allGen();
    case 2:
        return x.pagesGen();
    default:
        return TestApi::burstDone(x);
    }
}

__attribute__((visibility("default"))) int anton_shmw_pv_place(void *f, uint32_t page,
                                                               uint32_t bytes, uint32_t release,
                                                               uint64_t now)
{
    return ((Files *)f)->pvPlace(page, bytes, release, now);
}

/* n (page, bytes) pairs in one re-layout */
__attribute__((visibility("default"))) int anton_shmw_pv_place_all(void *f, const uint32_t *pairs,
                                                                   int n, uint32_t release,
                                                                   uint64_t now)
{
    std::vector<std::pair<uint32_t, uint32_t>> want;
    for (int i = 0; i < n; i++) {
        want.emplace_back(pairs[2 * i], pairs[2 * i + 1]);
    }
    return ((Files *)f)->pvPlaceAll(want.data(), n, release, now);
}

__attribute__((visibility("default"))) int anton_shmw_pv_release(void *f, uint32_t release,
                                                                 uint64_t now)
{
    return ((Files *)f)->pvRelease(release, now);
}

__attribute__((visibility("default"))) int anton_shmw_pv_due(void *f, uint32_t page, uint64_t now)
{
    return ((Files *)f)->pvDue(page, now);
}

__attribute__((visibility("default"))) int anton_shmw_pv_publish(void *f, uint32_t page,
                                                                 const uint32_t *prefix,
                                                                 const void *data, uint32_t n,
                                                                 uint64_t now)
{
    return ((Files *)f)->pvPublish(page, prefix, data, n, now);
}

__attribute__((visibility("default"))) uint32_t anton_shmw_pv_entries(void *f)
{
    return ((Files *)f)->pvEntries();
}

__attribute__((visibility("default"))) int anton_shmw_pv_slot(void *f, uint32_t page,
                                                              uint32_t *out)
{
    return TestApi::slot(*(Files *)f, page, out);
}

__attribute__((visibility("default"))) void anton_shmw_set_burst_done(void *f, uint32_t all_gen)
{
    ((Files *)f)->setBurstDone(all_gen);
}

/* --- past the interface (tests) --- */

__attribute__((visibility("default"))) int anton_shmw_publish_raw(void *f, uint32_t sid,
                                                                  uint32_t index,
                                                                  const void *data, uint32_t n,
                                                                  uint64_t now, int force)
{
    return TestApi::publishRaw(*(Files *)f, sid, index, data, n, now, force != 0);
}

__attribute__((visibility("default"))) void anton_shmw_gen_any(void *f)
{
    TestApi::genAny(*(Files *)f);
}

/* out: the WIDGETS entry states' offset, PAGE_VIEWS' states, pool, pool length */
__attribute__((visibility("default"))) void anton_shmw_offsets(void *f, uint32_t *out)
{
    TestApi::offsets(*(Files *)f, out);
}

__attribute__((visibility("default"))) int anton_shmw_command_size(void)
{
    return (int)sizeof(Command);
}

__attribute__((visibility("default"))) int anton_shmw_value_size(void)
{
    return (int)sizeof(Value);
}

} // extern "C"
#endif
