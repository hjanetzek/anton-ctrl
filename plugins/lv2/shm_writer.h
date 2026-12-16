/*
 * shm_writer.h - one anton.lv2 instance's two shared memory files, the
 * writer's side of docs/lv2-shm-protocol.md (protocol 1): the state file
 * /dev/shm/anton_<pid>_<slot> and its .cmd file. The mechanics only (§1.3
 * creation, §1.4 cleanup and the sweep, §2.3 double buffers, §3.4 the
 * WIDGETS directory, §4.2 the value ring, §5.3 the reader blocks, §6.2 the
 * command consumer, the header's words); what is published when is the
 * publisher's (shm_publisher.cpp). Nothing here calls libanton.
 *
 * One thread writes (the publisher; the tests' own). Times are the
 * caller's (nanoseconds of CLOCK_MONOTONIC, or a test's clock): the 20 ms
 * rule of §2.3 is checked against them.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace antonshm
{

/* the protocol's numbers (docs/lv2-shm-protocol.md) */
enum : uint32_t {
    MAJOR = 1,
    MINOR = 0,
    HEADER_LEN = 256,
    SECTION_ENTRY = 32,
    SEC_PAGES = 1,
    SEC_VIEW = 2,
    SEC_DETAIL_VIEW = 3,
    SEC_VALUES = 4,
    SEC_WIDGETS = 5,
    FLAG_ALIVE = 1,
    FLAG_DEVICE_MINI = 2,
    STATUS_RUNTIME_ALIVE = 1,
    STATUS_LOADING = 2,
    STATUS_NO_PRESET = 4,
    FEATURE_VIEW_PER_READER = 1,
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
    uint32_t owner, beat, page, mode, caps, rate, major, minor;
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
               uint64_t minGapNs = MIN_GAP_NS, uint64_t nonce = 0, bool viewPerReader = false,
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
    /* VIEW / DETAIL_VIEW (index: the reader block with VIEW_PER_READER,
     * else 0): the prefix (§3.2) and the JSON; json NULL: length 0 (no
     * detail) */
    bool publishView(uint32_t sid, uint32_t index, uint32_t valuesAt, uint32_t layoutGen,
                     uint32_t page, uint32_t block, const void *json, uint32_t n, uint64_t now,
                     bool force = false);
    /* the last publish refused for size: the section and the length (log) */
    uint32_t lastTooBig() const { return tooBig; }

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

    /* the raw words (tests) */
    uint32_t sectionGen(uint32_t sid, uint32_t index = 0) const;

  private:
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
    uint32_t tooBig = 0;
    std::vector<Section> sections;
    std::vector<Entry> entries;
    struct Seen {
        uint32_t owner = 0, beat = 0;
        uint64_t at = 0;
        bool known = false, changed = false;
    } seen[CMD_BLOCKS];
};

} // namespace antonshm
