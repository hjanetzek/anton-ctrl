/*
 * shm_writer.h - one anton.lv2 instance's two shared memory files, the
 * writer's side of docs/lv2-shm-protocol.md (protocol 1): the state file
 * /dev/shm/anton_<pid>_<slot> and its .cmd file. The mechanics only (§1.3
 * creation, §1.4 cleanup and the sweep, §2.3 double buffers, §3.4 the
 * WIDGETS directory, §3.5 PAGE_GENS, §3.6 the PAGE_VIEWS directory, entry
 * states and pool, §3.7 LANES, §4.2 the value ring, §5.3 the reader blocks, §6.2 the
 * command consumer, the header's words); what is
 * published when is the publisher's and the view worker's
 * (shm_publisher.cpp). Nothing here calls libanton.
 *
 * Each section has one writing thread (§7.2): the publisher writes the
 * header words, PAGES, VALUES, WIDGETS, PAGE_GENS, LANES and the .cmd file's
 * read_index; the view worker VIEW, DETAIL_VIEW and PAGE_VIEWS (the pv*
 * calls). gen_any, the one word both increment, by fetch_add (§2.3).
 * Times are the caller's (nanoseconds of CLOCK_MONOTONIC, or a test's
 * clock): the 20 ms rule of §2.3 is checked against them.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>

namespace antonshm
{

/* the protocol's numbers (docs/lv2-shm-protocol.md) */
enum : uint32_t {
    MAJOR = 1,
    MINOR = 0, /* (no minor versions: always 0) */
    HEADER_LEN = 256,
    SECTION_ENTRY = 32,
    SEC_PAGES = 1,
    SEC_VIEW = 2,
    SEC_DETAIL_VIEW = 3,
    SEC_VALUES = 4,
    SEC_WIDGETS = 5,
    SEC_PAGE_GENS = 6,
    SEC_PAGE_VIEWS = 7,
    SEC_LANES = 8,
    LANES_N = 4,         /* §3.7: the modulation lanes (anton.lv2's four outputs) */
    LANE_ENTRY = 64,
    LANE_ACTIVE = 1,
    LANE_NAME = 48,
    FLAG_ALIVE = 1,
    FLAG_DEVICE_MINI = 2,
    STATUS_RUNTIME_ALIVE = 1,
    STATUS_LOADING = 2,
    STATUS_NO_PRESET = 4,
    PAGE_GENS_N = 32,      /* page_gen entries (§3.5.1); entry 0 the catch-all */
    PV_PAGES = 32,         /* PAGE_VIEWS directory entries (page ids 1-31) */
    PV_LARGE = 256 * 1024, /* §3.6.4: one buffer of a large slot */
    PV_SMALL = 64 * 1024,  /* one buffer of a small slot */
    PV_SMALL_FIT = 32 * 1024, /* a new entry's content up to this: small */
    PV_NLARGE = 12,
    PV_NSMALL = 20,
    VIEW_PREFIX = 16,
    NONE_BLOCK = 0xFFFFFFFFu,
    VALUE_RECORD = 128,
    MAX_WIDGETS = 64,
    ENTRY_STATE = 32,
    DIR_HEADER = 16,
    DIR_ENTRY = 16,
    CMD_LEN = 20480,
    CMD_CAP = 256,
    CMD_RECORD = 64,
    CMD_BLOCKS = 4,
    CMD_BLOCKS_OFF = 64,
    CMD_LISTS_OFF = 320,
    CMD_RECORDS_OFF = 2048,
    BLOCK_SIZE = 64,
    WIDGETS_NONE = 0,
    WIDGETS_PAGE = 1,
    WIDGETS_LIST = 2,
};

/* the commands (§6.3) */
enum : uint16_t {
    CMD_SET_VALUE = 1,
    CMD_STEP_VALUE,
    CMD_RESET_VALUE,
    CMD_TURN_POT,
    CMD_TOUCH_POT,
    CMD_SWITCH_POT,
    CMD_SET_ACTIVE_VALUE,
    CMD_STEP_ACTIVE_VALUE,
    CMD_TOUCH_CONTROL,
    CMD_POT_CONTROL,
    CMD_SWITCH_CONTROL,
    CMD_DETAIL_CLOSE,
    CMD_REQUEST_PAINT,
};

const uint64_t MIN_GAP_NS = 20000000; /* §2.3: a buffer is not rewritten sooner */

/* buffer sizes (§2.2, informative: the v1 writer's) */
struct Sizes {
    uint32_t pages = 64 * 1024;
    uint32_t view = 256 * 1024;
    uint32_t detail = 256 * 1024;
    uint32_t values = 512; /* records */
    uint32_t dir = 4096;
    uint32_t pool = 2 * (64 * 65536 + 1024 * 600 * 4); /* 13,303,808 (§3.4) */
    /* PAGE_VIEWS' small class (§3.6.4: 64 KiB, a new entry up to 32 KiB
     * takes one; tests make them smaller) */
    uint32_t pvSmall = PV_SMALL;
    uint32_t pvSmallFit = PV_SMALL_FIT;
    /* the number of large and small slots (at most PV_NLARGE, PV_NSMALL;
     * tests make fewer) */
    uint32_t pvNLarge = PV_NLARGE;
    uint32_t pvNSmall = PV_NSMALL;
};

/* a value event as a VALUES record carries it (§4.1) */
struct Value {
    int32_t control;
    int32_t midi;
    int32_t origin;
    double display;
    char valueId[32]; /* NUL-padded */
    char text[48];    /* NUL-terminated */
};

/* a command record copied out of the ring (§6.1) */
struct Command {
    uint32_t index; /* its ring index (last_error_cmd) */
    uint16_t cmd, flags;
    int32_t control, arg;
    uint32_t producer;
    double value, y;
    char valueId[33]; /* terminated; "" for commands 9 and 10 */
    int32_t arg2, arg3; /* commands 9 and 10 (bytes 32-39) */
};

/* a reader block as the writer sees it (§5.2, §5.3) */
struct Block {
    uint32_t owner, beat, page, mode, caps, rate, major;
    uint32_t watch; /* watch_pages (offset 40), bit 0 cleared */
    bool present;
    bool listValid; /* the widget set read whole (the seqlock even and unmoved) */
    std::vector<int32_t> list;
};

/* a WIDGETS entry's control and its logical size */
struct Widget {
    int32_t control;
    uint32_t w, h;
};

class Files
{
  public:
    Files() = default;
    ~Files();
    Files(const Files &) = delete;
    Files &operator=(const Files &) = delete;

    /* §1.3: .cmd first, then the state file (.tmp with O_EXCL, fchmod,
     * sized, filled, the nonce, magic last, renamed). nonce 0: getrandom.
     * 0, or -errno (what failed in error()) */
    int create(const std::string &dir, int pid, int slot, const Sizes &sizes = Sizes(),
               uint64_t minGapNs = MIN_GAP_NS, uint64_t nonce = 0,
               uint32_t status = STATUS_RUNTIME_ALIVE);
    /* §1.4: ALIVE off, magic 0 (release), the two files unlinked (when
     * unlink), unmapped */
    void cleanup(bool unlink = true);
    /* unmapped and closed, nothing changed in the files (tests) */
    void close();
    /* the same at process exit: ALIVE off, magic 0, unlinked; the mappings
     * stay (another thread may still write into them) */
    void exitCleanup();
    /* §1.4: unlink dir's anton_* files (.cmd, .tmp too) whose pid is gone
     * (kill ESRCH) and whose owner is this uid; the names unlinked */
    static std::vector<std::string> sweep(const std::string &dir);

    bool ready() const { return state != nullptr; }
    const std::string &path() const { return statePath; }
    const std::string &cmdPath() const { return commandPath; }
    const std::string &error() const { return why; }
    uint64_t nonce() const { return instanceNonce; }

    /* §2.3: may a section (or a widget entry) be published at now? */
    bool due(uint32_t sid, uint32_t index, uint64_t now) const;
    /* PAGES: the JSON as is; false: not due (and not force), or too big */
    bool publishPages(const void *json, uint32_t n, uint64_t now, bool force = false);
    /* VIEW / DETAIL_VIEW: the prefix (§3.2) and the JSON; json NULL: length
     * 0 (no detail) */
    bool publishView(uint32_t sid, uint32_t valuesAt, uint32_t layoutGen,
                     uint32_t page, uint32_t block, const void *json, uint32_t n, uint64_t now,
                     bool force = false);
    /* the length of this thread's last publish refused for size (log) */
    uint32_t lastTooBig() const;

    /* VALUES (§4.2): records, then gen_any once */
    void pushValues(const Value *values, int n);
    uint32_t valuesGen() const;

    /* WIDGETS (§3.4): the watched set laid out in the pool (capacity
     * 65536 + 4 w h; one that does not fit gets 0), the changed entries'
     * states reset, the new directory published (forced: the caller
     * checks due(SEC_WIDGETS) first). Returns the controls whose entry was
     * (re)assigned (their frames must be published again) */
    std::vector<int32_t> setWidgets(const std::vector<Widget> &widgets, uint64_t now);
    /* the entry of control: index, or -1 */
    int entryOf(int32_t control) const;
    /* a frame for control's entry (§2.3 on its state); false: no entry, no
     * room (capacity 0 or too small), or not due (20 ms) */
    bool publishFrame(int32_t control, const void *data, uint32_t n, uint32_t frameGen,
                      uint64_t now, bool force = false);
    uint32_t entryCapacity(int32_t control) const;

    /* the header's words */
    void beat();
    void setStatus(uint32_t status);
    uint32_t status() const;
    void setFlags(uint32_t flags);
    uint32_t flags() const;
    /* the error fields under their seqlock (begin: odd, the fields; end:
     * even, gen_any) */
    void setError(int32_t code, uint32_t cmd, uint32_t pid, const char *text);
    void errorBegin(int32_t code, uint32_t cmd, uint32_t pid, const char *text);
    void errorEnd();

    /* §5.3: the reader blocks (presence: the beat seen changing within the
     * last second, by now), readers_present mirrored (gen_any) */
    void readBlocks(uint64_t now, Block out[CMD_BLOCKS]);
    /* §6.2: one pass of the consumer: flock NB (busy: false), the records
     * copied out, read_index advanced, unlocked */
    bool consume(std::vector<Command> &out);

    /* --- the publisher: LANES (§3.7) --- */
    /* the lanes' table under its seqlock (odd while written), then the
     * section's gen and gen_any; nothing when it is what is there
     * (false). name NUL-terminated (cut to 47 bytes) */
    struct Lane {
        bool active = false;
        float min = 0, max = 1;
        char name[LANE_NAME] = "";
    };
    bool publishLanes(const Lane lanes[LANES_N]);

    /* the raw words (tests); an acquire load */
    uint32_t sectionGen(uint32_t sid, uint32_t index = 0) const;

    /* --- the publisher: PAGE_GENS (§3.5.2) --- */
    /* one pass's increments: page_gen[p] for each bit p of mask (bit 0 the
     * catch-all for ids >= 32), every entry then all_gen when all,
     * pages_gen when pages; then the section's gen once and gen_any. At
     * most one increment per entry */
    void bumpPageGens(uint32_t mask, bool all, bool pages);
    /* acquire loads (the worker's stamps): page_gen of page id p (>= 32:
     * entry 0), all_gen, pages_gen */
    uint32_t pageGen(uint32_t page) const;
    uint32_t allGen() const;
    uint32_t pagesGen() const;

    /* --- the view worker: PAGE_VIEWS (§3.6) --- */
    /* the entry of page (1-31) fit for a content of bytes (prefix
     * included): kept if it has one that holds it, else a free slot (a
     * new entry: small up to 32 KiB, else large; one outgrowing small: a
     * large one; no small free: a large one), the entries of release
     * freed in the same re-layout, the changed states reset, the new
     * directory published. A fresh small entry (never published) whose
     * content is above 32 KiB moves to a large one. 1: the entry is there
     * (see pvDue), 0: no room or too big (capacity 0), -1: a re-layout
     * needed and the directory not due (20 ms) */
    int pvPlace(uint32_t page, uint32_t bytes, uint32_t release, uint64_t now);
    /* the same for n pages at once, in one re-layout (a fill: one directory
     * publish, not one each 20 ms): the number of pages with an entry,
     * or -1 */
    int pvPlaceAll(const std::pair<uint32_t, uint32_t> *want, int n, uint32_t release,
                   uint64_t now);
    /* a re-layout that only frees the entries of release (false: the
     * directory not due) */
    bool pvRelease(uint32_t release, uint64_t now);
    /* may page's entry be written at now: it has one, 20 ms since its last
     * publish, and 20 ms since the directory publish that gave its region
     * to it from another (or itself at other offsets) */
    bool pvDue(uint32_t page, uint64_t now) const;
    /* page's content (the 16-byte prefix, the JSON) to its entry (§2.3 on
     * its state); false: no entry, too big or not due */
    bool pvPublish(uint32_t page, const uint32_t prefix[4], const void *json, uint32_t n,
                   uint64_t now);
    uint32_t pvCapacity(uint32_t page) const;
    bool pvHasContent(uint32_t page) const;
    /* the pages that have an entry (bit p) */
    uint32_t pvEntries() const;
    /* state 0's burst_done (release), then gen_any */
    void setBurstDone(uint32_t allGen);

  private:
    friend struct TestApi; /* the tests' C interface (ANTON_SHM_TEST_API) */
    struct Section {
        uint32_t sid = 0, index = 0;
        uint32_t entry = 0; /* the table entry's offset */
        uint32_t cap = 0, off[2] = { 0, 0 };
        uint32_t active = 0;
        uint64_t last = 0;
        bool published = false;
    };
    struct Entry {
        int32_t control = 0;
        uint32_t cap = 0, off[2] = { 0, 0 };
        uint64_t last = 0;
        bool published = false;
    };

    int makeFile(const std::string &path, uint32_t length, unsigned mode, int *fd,
                 std::string *tmp);
    Section *section(uint32_t sid, uint32_t index);
    const Section *section(uint32_t sid, uint32_t index) const;
    bool publish(Section &s, const void *prefix, uint32_t np, const void *content, uint32_t n,
                 uint64_t now, bool force);
    void genAny();
    uint32_t *word(uint32_t offset) const { return (uint32_t *)(state + offset); }
    uint32_t *cmdWord(uint32_t offset) const { return (uint32_t *)(cmd + offset); }
    void unmap();

    std::string statePath, commandPath, why;
    uint8_t *state = nullptr;
    uint8_t *cmd = nullptr;
    uint32_t length = 0;
    int stateFd = -1, cmdFd = -1;
    uint64_t instanceNonce = 0;
    uint64_t minGap = MIN_GAP_NS;
    uint32_t statesOff = 0, poolOff = 0, poolLen = 0;
    uint32_t pvSmallFit = PV_SMALL_FIT;
    uint32_t pvNLarge = PV_NLARGE, pvNSmall = PV_NSMALL;
    /* PAGE_VIEWS (the worker's): the states' offset, the pool, its slots
     * (large ones first) and each page id's entry */
    uint32_t pvStatesOff = 0, pvPoolOff = 0, pvPoolLen = 0;
    struct PvSlot {
        uint32_t cap = 0, off[2] = { 0, 0 };
        int page = 0;        /* 0: free */
        bool used = false;   /* ever given to an entry */
        uint64_t freeAt = 0; /* the directory publish that took it from its last owner */
    };
    struct PvEntry {
        int slot = -1;
        uint64_t last = 0, notBefore = 0;
        bool published = false;
    };
    PvSlot pvSlots[PV_NLARGE + PV_NSMALL];
    PvEntry pv[PV_PAGES];
    bool pvLayout(uint32_t release, const std::vector<std::pair<uint32_t, int>> &moves,
                  uint64_t now);
    void pvReset(uint32_t page, uint32_t id);
    std::vector<Section> sections;
    std::vector<Entry> entries;
    Lane lanesShown[LANES_N];
    void writeLanes(const Lane lanes[LANES_N]);
    struct Seen {
        uint32_t owner = 0, beat = 0;
        uint64_t at = 0;
        bool known = false, changed = false;
    } seen[CMD_BLOCKS];
};

} // namespace antonshm
