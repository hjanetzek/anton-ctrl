/*
 * anton_lv2.cpp - Anton as an LV2 plugin (anton.lv2; docs/lv2-plugin-plan.md
 * P1): libanton in the host's process, a source slot per instance, its MIDI
 * through libanton's host-I/O backend (include/anton_hostio.h).
 *
 *   - One runtime for the process (libanton.so.1, linked dynamically: every
 *     instance and every plugin in the process that uses it shares it),
 *     created at the first activate() or state restore (a host's scan,
 *     which only instantiates, does not boot the firmware) and never
 *     destroyed by an instance: it lives until the process ends (libanton's
 *     exit hook ends it; a runtime cannot be made again in a process). Its
 *     instance directory is the process's own ($XDG_RUNTIME_DIR/anton-PID,
 *     else /tmp/anton-UID-PID), removed at exit: nothing in it outlives the
 *     process; what an instance keeps is its LV2 state.
 *   - An instance takes a free slot (up to 16, the firmware's limit of
 *     presets) at instantiate and gives it back at cleanup (its source
 *     unloaded, its port closed).
 *   - run(): the input's MIDI to the slot's input at its frames, the input's
 *     time:Position to the transport (jalv writes one at each change; the
 *     library carries it on between them), the slot's output to the output
 *     sequence at its frames. It calls only anton_hostio_cycle (real-time
 *     safe); every other anton_* call (loads, state) is made from
 *     activate(), the state interface and cleanup(), never from run().
 *   - State: the slot's electra-state JSON (anton_state_get / set: the
 *     preset, its script, data and values), "#state"; a shipped preset by
 *     its path in the bundle, "#preset" (the LV2 presets, made from
 *     presets/ by tools/make_lv2_presets.py, carry only that); the output's
 *     port, "#jack_out" (ANTON_PORT_*, the port whose messages the output
 *     carries; default Port 1, as a JACK client's midi_out).
 *   - The UI (P2, docs/lv2-shm-protocol.md): the slot's UI state in shared
 *     memory, /dev/shm/anton_<pid>_<slot> and its .cmd file (commands from
 *     the UIs), written by the process's publisher thread
 *     (shm_publisher.cpp, files in shm_writer.cpp) from the slot's page
 *     views and value and view events. An instance's files are made when it
 *     is activated or its state restored (the runtime is there), removed at
 *     its cleanup; stale ones of processes gone are swept at instantiate.
 *     The output port shm_slot says the slot once its files are ready (-1
 *     before), for UIs of hosts with several instances in a process.
 */
#include "anton.h"
#include "anton_hostio.h"
#include "shm_publisher.h"

#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/log/log.h>
#include <lv2/log/logger.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>

#include <errno.h>
#include <ftw.h>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#define ANTON_URI "urn:anton:lv2"
#define ANTON__state ANTON_URI "#state"
#define ANTON__preset ANTON_URI "#preset"
#define ANTON__jackOut ANTON_URI "#jack_out"

/* a new instance's preset when no state or preset is given */
#define DEFAULT_PRESET "Sequencer/Step_Seq.eproj"

namespace
{

/* --- the process's runtime and slots --- */

const int maxInstances = 16;
const int slots = 72;

std::mutex lock; /* the runtime's creation, the slots */
anton_runtime *runtime = nullptr;
bool runtimeFailed = false;
std::string instanceDir;
bool slotUsed[slots] = {};
int instances = 0;

int removeEntry(const char *path, const struct stat *, int, struct FTW *)
{
    remove(path);
    return 0;
}

/* at exit, after libanton's own exit hook has ended the runtime (handlers
 * registered earlier run later) */
void removeInstanceDir(void)
{
    if (!instanceDir.empty()) {
        nftw(instanceDir.c_str(), removeEntry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

std::string makeInstanceDir(void)
{
    const char *runtimeDir = getenv("XDG_RUNTIME_DIR");
    char name[256];
    if (runtimeDir && runtimeDir[0]) {
        snprintf(name, sizeof name, "%s/anton-%d", runtimeDir, (int)getpid());
    } else {
        snprintf(name, sizeof name, "/tmp/anton-%d-%d", (int)getuid(), (int)getpid());
    }
    return name;
}

/* the process's runtime, created at the first need; null when it cannot
 * be (logged) */
anton_runtime *theRuntime(LV2_Log_Logger *logger)
{
    std::lock_guard<std::mutex> guard(lock);
    if (runtime || runtimeFailed) {
        return runtime;
    }
    instanceDir = makeInstanceDir();
    /* before anton_create: libanton's exit hook (registered by it) then
     * runs first */
    atexit(removeInstanceDir);
    anton_options options;
    anton_options_init(&options);
    options.dir = instanceDir.c_str();
    /* the host's transport (time:Position) through the host-I/O ports; the
     * Lua watchdog and the paint purity check at their defaults (on) */
    options.transport = ANTON_TRANSPORT_HOST;
    runtime = anton_create(&options);
    if (!runtime) {
        char why[512];
        anton_last_error(nullptr, why, sizeof why);
        lv2_log_error(logger, "anton: the runtime could not start: %s\n", why);
        runtimeFailed = true;
    } else {
        lv2_log_note(logger, "anton: %s, the runtime in %s\n", anton_version(),
                     instanceDir.c_str());
    }
    return runtime;
}

/* a call that may find another instance's load under way: again until it
 * is not (ANTON_EBUSY) */
template <typename Call>
int whenFree(Call call)
{
    int result = ANTON_EBUSY;
    for (int attempt = 0; attempt < 3000; attempt++) {
        result = call();
        if (result != ANTON_EBUSY) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return result;
}

std::string lastError(void)
{
    char why[512];
    anton_last_error(nullptr, why, sizeof why);
    return why;
}

/* --- an instance --- */

const int maxIn = 512;
const int maxOut = 512;
const uint32_t outBytes = 32768;

struct Uris {
    LV2_URID atomSequence, atomObject, atomBlank, atomString, atomLiteral, atomInt, atomLong, atomFloat,
        atomDouble, midiEvent, timePosition, timeFrame, timeSpeed, timeBar, timeBarBeat,
        timeBeatUnit, timeBeatsPerBar, timeBeatsPerMinute, state, preset, jackOut, maxBlock,
        nominalBlock;
};

struct Anton {
    LV2_URID_Map *map = nullptr;
    LV2_Log_Logger logger;
    Uris uris;
    double rate = 48000;
    int maxBlock = 4096;
    std::string bundle;
    int slot = -1;

    /* the non-real-time side's (activate, state, cleanup) */
    anton_hostio *io = nullptr;
    bool loaded = false;   /* a source in the slot */
    std::string preset;    /* the shipped preset it was loaded from, "" none */
    int jackOut = ANTON_PORT_PORT1;

    /* the shared memory UI state (the publisher thread's) */
    antonshm::Link link;

    /* ports */
    const LV2_Atom_Sequence *in = nullptr;
    LV2_Atom_Sequence *out = nullptr;
    float *latency = nullptr;
    float *shmSlot = nullptr;

    /* run()'s */
    anton_hostio_event inEvents[maxIn];
    anton_hostio_event outEvents[maxOut];
    uint8_t outData[outBytes];
    anton_hostio_position position = {};
    bool positionKnown = false;
};

bool number(const Anton *self, const LV2_Atom *atom, double *value)
{
    if (!atom) {
        return false;
    }
    const Uris &u = self->uris;
    if (atom->type == u.atomFloat) {
        *value = ((const LV2_Atom_Float *)atom)->body;
    } else if (atom->type == u.atomDouble) {
        *value = ((const LV2_Atom_Double *)atom)->body;
    } else if (atom->type == u.atomInt) {
        *value = ((const LV2_Atom_Int *)atom)->body;
    } else if (atom->type == u.atomLong) {
        *value = (double)((const LV2_Atom_Long *)atom)->body;
    } else {
        return false;
    }
    return *value == *value;
}

/* a time:Position at frame: the fields it has over the last ones */
void takePosition(Anton *self, const LV2_Atom_Object *object, uint32_t frame)
{
    const Uris &u = self->uris;
    const LV2_Atom *bpm = nullptr, *speed = nullptr, *atFrame = nullptr, *bar = nullptr,
                   *barBeat = nullptr, *perBar = nullptr, *unit = nullptr;
    lv2_atom_object_get(object, u.timeBeatsPerMinute, &bpm, u.timeSpeed, &speed, u.timeFrame,
                        &atFrame, u.timeBar, &bar, u.timeBarBeat, &barBeat, u.timeBeatsPerBar,
                        &perBar, u.timeBeatUnit, &unit, 0);
    anton_hostio_position &p = self->position;
    if (!self->positionKnown) {
        p.beats_per_bar = 4;
        p.beat_unit = 4;
        p.bpm = 120;
    }
    double v;
    if (number(self, speed, &v)) {
        p.rolling = v != 0;
    }
    if (number(self, atFrame, &v)) {
        p.frame = v;
    }
    if (number(self, bpm, &v) && v > 0) {
        p.bpm = v;
    }
    if (number(self, perBar, &v) && v > 0) {
        p.beats_per_bar = v;
    }
    if (number(self, unit, &v) && v > 0) {
        p.beat_unit = v;
    }
    double b, bb;
    if (number(self, bar, &b) && number(self, barBeat, &bb)) {
        p.bar = b;
        p.bar_beat = bb;
        p.bbt = 1;
    } else if (!bar && !barBeat) {
        p.bbt = 0;
    }
    p.at_frame = frame;
    self->positionKnown = true;
}

/* the slot's source from a shipped preset (bundle/presets/REL) */
int loadPreset(Anton *self, anton_runtime *rt, const std::string &rel)
{
    if (rel.empty() || rel.find("..") != std::string::npos || rel[0] == '/') {
        lv2_log_warning(&self->logger, "anton: not a shipped preset: \"%s\"\n", rel.c_str());
        return ANTON_EINVAL;
    }
    const std::string path = self->bundle + "presets/" + rel;
    /* (tests: ANTON_LV2_LAYOUT, the project layout a preset is loaded
     * with: "mini" for a Mini preset's many pages; default "auto") */
    const char *layout = getenv("ANTON_LV2_LAYOUT");
    if (layout && layout[0]) {
        anton_source_layout(rt, self->slot, layout);
    }
    self->link.loading.store(true);
    const int result = whenFree([&] {
        return anton_source_load(rt, self->slot, path.c_str(), nullptr, nullptr, self->jackOut,
                                 60000);
    });
    /* (a failed load leaves no source in the slot) */
    self->link.loaded.store(result == ANTON_OK);
    self->link.loads.fetch_add(1);
    self->link.loading.store(false);
    if (result != ANTON_OK) {
        lv2_log_error(&self->logger, "anton: slot %d: %s could not be loaded: %s\n", self->slot,
                      rel.c_str(), lastError().c_str());
        return result;
    }
    self->loaded = true;
    self->preset = rel;
    return ANTON_OK;
}

/* the publisher's log lines through the instance's logger */
void shmLog(void *ctx, int level, const char *message)
{
    LV2_Log_Logger *logger = (LV2_Log_Logger *)ctx;
    if (level == 0) {
        lv2_log_error(logger, "%s", message);
    } else if (level == 1) {
        lv2_log_warning(logger, "%s", message);
    } else {
        lv2_log_note(logger, "%s", message);
    }
}

/* the instance's shared memory UI state (its files, the publisher thread),
 * once the runtime is there */
void attachShm(Anton *self, anton_runtime *rt)
{
    antonshm::attach(rt, self->slot, &self->link, shmLog, &self->logger);
}

/* the slot's host-I/O port, once */
void openPort(Anton *self, anton_runtime *rt)
{
    if (self->io) {
        return;
    }
    anton_hostio_options options;
    anton_hostio_options_init(&options);
    options.rate = self->rate;
    options.max_block = self->maxBlock;
    self->io = anton_hostio_open(rt, self->slot, &options, 5000);
    if (!self->io) {
        lv2_log_error(&self->logger, "anton: slot %d: no host-I/O port: %s\n", self->slot,
                      lastError().c_str());
    }
}

/* the output's port (jack_out) as the slot's port map, for a source made by
 * a state restore (a load takes it as its jack_out) */
void applyJackOut(Anton *self, anton_runtime *rt)
{
    if (self->jackOut == ANTON_PORT_PORT1) {
        return;
    }
    static const char *const ids[] = { "usbdev1", "usbdev2", "ctrl", "midi1", "midi2" };
    std::string map;
    if (self->jackOut == ANTON_JACK_OUT_MERGE) {
        map = "{\"outputs\":{\"usbdev1\":{\"to\":\"chain\"},\"usbdev2\":{\"to\":\"chain\"},"
              "\"midi1\":{\"to\":\"chain\"},\"midi2\":{\"to\":\"chain\"}},\"merge\":true}";
    } else if (self->jackOut >= 0 && self->jackOut <= ANTON_PORT_DIN2) {
        map = std::string("{\"outputs\":{\"usbdev1\":{\"to\":\"port\"},\"")
              + ids[self->jackOut] + "\":{\"to\":\"chain\"}}}";
    } else {
        return;
    }
    if (anton_source_ports(rt, self->slot, map.c_str(), 5000) != ANTON_OK) {
        lv2_log_warning(&self->logger, "anton: slot %d: the output's port not set: %s\n",
                        self->slot, lastError().c_str());
    }
}

LV2_Handle instantiate(const LV2_Descriptor *, double rate, const char *bundlePath,
                       const LV2_Feature *const *features)
{
    Anton *self = new Anton;
    LV2_Log_Log *log = nullptr;
    const LV2_Options_Option *options = nullptr;
    for (int i = 0; features && features[i]; i++) {
        if (!strcmp(features[i]->URI, LV2_URID__map)) {
            self->map = (LV2_URID_Map *)features[i]->data;
        } else if (!strcmp(features[i]->URI, LV2_LOG__log)) {
            log = (LV2_Log_Log *)features[i]->data;
        } else if (!strcmp(features[i]->URI, LV2_OPTIONS__options)) {
            options = (const LV2_Options_Option *)features[i]->data;
        }
    }
    lv2_log_logger_init(&self->logger, self->map, log);
    if (!self->map) {
        lv2_log_error(&self->logger, "anton: the host has no urid:map\n");
        delete self;
        return nullptr;
    }
    LV2_URID_Map *m = self->map;
    Uris &u = self->uris;
    auto map = [m](const char *uri) { return m->map(m->handle, uri); };
    u.atomSequence = map(LV2_ATOM__Sequence);
    u.atomObject = map(LV2_ATOM__Object);
    u.atomBlank = map(LV2_ATOM__Blank);
    u.atomString = map(LV2_ATOM__String);
    u.atomLiteral = map(LV2_ATOM__Literal);
    u.atomInt = map(LV2_ATOM__Int);
    u.atomLong = map(LV2_ATOM__Long);
    u.atomFloat = map(LV2_ATOM__Float);
    u.atomDouble = map(LV2_ATOM__Double);
    u.midiEvent = map(LV2_MIDI__MidiEvent);
    u.timePosition = map(LV2_TIME__Position);
    u.timeFrame = map(LV2_TIME__frame);
    u.timeSpeed = map(LV2_TIME__speed);
    u.timeBar = map(LV2_TIME__bar);
    u.timeBarBeat = map(LV2_TIME__barBeat);
    u.timeBeatUnit = map(LV2_TIME__beatUnit);
    u.timeBeatsPerBar = map(LV2_TIME__beatsPerBar);
    u.timeBeatsPerMinute = map(LV2_TIME__beatsPerMinute);
    u.state = map(ANTON__state);
    u.preset = map(ANTON__preset);
    u.jackOut = map(ANTON__jackOut);
    u.maxBlock = map(LV2_BUF_SIZE__maxBlockLength);
    u.nominalBlock = map(LV2_BUF_SIZE__nominalBlockLength);
    for (int i = 0; options && options[i].key; i++) {
        if ((options[i].key == u.maxBlock || options[i].key == u.nominalBlock)
            && options[i].type == u.atomInt && options[i].size == sizeof(int32_t)) {
            const int32_t block = *(const int32_t *)options[i].value;
            if (options[i].key == u.maxBlock && block > 0 && block <= 65536) {
                self->maxBlock = block;
            }
        }
    }
    self->rate = rate;
    self->bundle = bundlePath ? bundlePath : "";
    if (!self->bundle.empty() && self->bundle.back() != '/') {
        self->bundle += '/';
    }
    {
        std::lock_guard<std::mutex> guard(lock);
        if (instances < maxInstances) {
            for (int slot = 0; slot < slots; slot++) {
                if (!slotUsed[slot]) {
                    slotUsed[slot] = true;
                    self->slot = slot;
                    instances++;
                    break;
                }
            }
        }
    }
    if (self->slot < 0) {
        lv2_log_error(&self->logger, "anton: %d instances in this process already (the most)\n",
                      maxInstances);
        delete self;
        return nullptr;
    }
    /* the shared memory files of processes that are gone */
    antonshm::sweep(shmLog, &self->logger);
    return self;
}

void connectPort(LV2_Handle handle, uint32_t port, void *data)
{
    Anton *self = (Anton *)handle;
    switch (port) {
        case 0:
            self->in = (const LV2_Atom_Sequence *)data;
            break;
        case 1:
            self->out = (LV2_Atom_Sequence *)data;
            break;
        case 2:
            self->latency = (float *)data;
            break;
        case 3:
            self->shmSlot = (float *)data;
            break;
        default:
            break;
    }
}

void activate(LV2_Handle handle)
{
    Anton *self = (Anton *)handle;
    anton_runtime *rt = theRuntime(&self->logger);
    if (!rt) {
        return;
    }
    attachShm(self, rt);
    if (!self->loaded) {
        loadPreset(self, rt, DEFAULT_PRESET);
    }
    openPort(self, rt);
}

void run(LV2_Handle handle, uint32_t nframes)
{
    Anton *self = (Anton *)handle;
    const Uris &u = self->uris;
    if (self->latency) {
        *self->latency = 0;
    }
    if (self->shmSlot) {
        *self->shmSlot = (float)self->link.shmSlot.load(std::memory_order_relaxed);
    }
    LV2_Atom_Sequence *out = self->out;
    uint32_t capacity = 0;
    if (out) {
        capacity = out->atom.size;
        lv2_atom_sequence_clear(out);
        out->atom.type = u.atomSequence;
    }
    if (nframes == 0) {
        return;
    }
    int inCount = 0;
    bool havePosition = false;
    if (self->in) {
        LV2_ATOM_SEQUENCE_FOREACH (self->in, ev) {
            const uint32_t frame = ev->time.frames < 0 ? 0
                                   : (uint32_t)ev->time.frames >= nframes
                                       ? nframes - 1
                                       : (uint32_t)ev->time.frames;
            if (ev->body.type == u.midiEvent) {
                if (inCount < maxIn && ev->body.size > 0) {
                    anton_hostio_event &e = self->inEvents[inCount++];
                    e.frame = frame;
                    e.port = ANTON_PORT_PORT1;
                    e.size = ev->body.size;
                    e.data = (const uint8_t *)LV2_ATOM_BODY_CONST(&ev->body);
                }
            } else if (ev->body.type == u.atomObject || ev->body.type == u.atomBlank) {
                const LV2_Atom_Object *object = (const LV2_Atom_Object *)&ev->body;
                if (object->body.otype == u.timePosition) {
                    takePosition(self, object, frame);
                    havePosition = true;
                }
            }
        }
    }
    if (!self->io) {
        return;
    }
    /* what fits in the output: each event a header and its bytes padded */
    const uint32_t room = capacity > sizeof(LV2_Atom_Sequence_Body)
                              ? capacity - (uint32_t)sizeof(LV2_Atom_Sequence_Body)
                              : 0;
    int outMax = (int)std::min<uint32_t>(maxOut, room / 32);
    const uint64_t overhead = (uint64_t)outMax * (sizeof(LV2_Atom_Event) + 7);
    const uint32_t bytes =
        room > overhead ? (uint32_t)std::min<uint64_t>(outBytes, room - overhead) : 0;
    anton_hostio_cycle_args args;
    memset(&args, 0, sizeof args);
    args.struct_size = (int)sizeof args;
    args.nframes = nframes;
    args.in = self->inEvents;
    args.in_count = inCount;
    args.position = havePosition ? &self->position : nullptr;
    args.out = self->outEvents;
    args.out_max = out ? outMax : 0;
    args.out_bytes = self->outData;
    args.out_bytes_size = out ? bytes : 0;
    if (anton_hostio_cycle(self->io, &args) != ANTON_OK || !out) {
        return;
    }
    for (int i = 0; i < args.out_count; i++) {
        const anton_hostio_event &e = self->outEvents[i];
        const uint32_t need = (uint32_t)lv2_atom_pad_size(sizeof(LV2_Atom_Event) + e.size);
        if (out->atom.size + need > capacity) {
            break;
        }
        LV2_Atom_Event *event = lv2_atom_sequence_end(&out->body, out->atom.size);
        event->time.frames = e.frame;
        event->body.type = u.midiEvent;
        event->body.size = e.size;
        memcpy(event + 1, e.data, e.size);
        out->atom.size += need;
    }
}

void deactivate(LV2_Handle)
{
    /* the port stays open (no cycles meanwhile: the library starts its
     * clock afresh at the next one) */
}

/* the tests' look inside (tests/lv2plugin_test.py): ANTON_LV2_STATS=PATH
 * has an instance write anton_stats to PATH.SLOT at its cleanup */
void writeStats(Anton *self, anton_runtime *rt)
{
    const char *path = getenv("ANTON_LV2_STATS");
    char *json = nullptr;
    if (!path || !path[0] || !rt || anton_stats(rt, &json) != ANTON_OK) {
        return;
    }
    const std::string file = std::string(path) + "." + std::to_string(self->slot);
    if (FILE *f = fopen(file.c_str(), "w")) {
        fputs(json, f);
        fclose(f);
    }
    anton_free(json);
}

void cleanup(LV2_Handle handle)
{
    Anton *self = (Anton *)handle;
    anton_runtime *rt = nullptr;
    {
        std::lock_guard<std::mutex> guard(lock);
        rt = runtime;
    }
    writeStats(self, rt);
    /* out of the publisher's list (its files removed) before the source goes */
    antonshm::detach(self->slot);
    if (self->io) {
        anton_hostio_close(self->io, 5000);
        self->io = nullptr;
    }
    if (rt && self->loaded) {
        whenFree([&] { return anton_source_unload(rt, self->slot, 10000); });
    }
    {
        std::lock_guard<std::mutex> guard(lock);
        slotUsed[self->slot] = false;
        instances--;
    }
    delete self;
}

/* --- state --- */

std::string stateFile(const Anton *self)
{
    return instanceDir + "/lv2-state-" + std::to_string(self->slot) + ".json";
}

LV2_State_Status save(LV2_Handle handle, LV2_State_Store_Function store, LV2_State_Handle state,
                      uint32_t, const LV2_Feature *const *)
{
    Anton *self = (Anton *)handle;
    const Uris &u = self->uris;
    const uint32_t flags = LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE;
    int32_t jackOut = self->jackOut;
    store(state, u.jackOut, &jackOut, sizeof jackOut, u.atomInt, flags);
    if (!self->preset.empty()) {
        store(state, u.preset, self->preset.c_str(), self->preset.size() + 1, u.atomString, flags);
    }
    anton_runtime *rt = nullptr;
    {
        std::lock_guard<std::mutex> guard(lock);
        rt = runtime;
    }
    if (!rt || !self->loaded) {
        return LV2_STATE_SUCCESS;
    }
    const std::string path = stateFile(self);
    if (anton_state_get(rt, self->slot, path.c_str(), 10000) != ANTON_OK) {
        lv2_log_error(&self->logger, "anton: slot %d: the state could not be saved: %s\n",
                      self->slot, lastError().c_str());
        return LV2_STATE_ERR_UNKNOWN;
    }
    std::string json;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        char buffer[65536];
        size_t n;
        while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) {
            json.append(buffer, n);
        }
        fclose(f);
    }
    remove(path.c_str());
    if (json.empty()) {
        return LV2_STATE_ERR_UNKNOWN;
    }
    store(state, u.state, json.c_str(), json.size() + 1, u.atomString, flags);
    return LV2_STATE_SUCCESS;
}

/* a string value (atom:String, or an atom:Literal as a preset's plain
 * literal may come) into *out; false: none. Its size counts a terminating
 * NUL or not (Carla's custom data comes without one) */
bool text(Anton *self, LV2_State_Retrieve_Function retrieve, LV2_State_Handle state, LV2_URID key,
          std::string *out)
{
    size_t size = 0;
    uint32_t type = 0, flags = 0;
    const char *value = (const char *)retrieve(state, key, &size, &type, &flags);
    if (value && type == self->uris.atomLiteral && size > sizeof(LV2_Atom_Literal_Body)) {
        value += sizeof(LV2_Atom_Literal_Body);
        size -= sizeof(LV2_Atom_Literal_Body);
    } else if (value && type != self->uris.atomString) {
        lv2_log_warning(&self->logger, "anton: slot %d: a state value of an unknown type\n",
                        self->slot);
        return false;
    }
    if (!value) {
        return false;
    }
    const char *end = (const char *)memchr(value, 0, size);
    out->assign(value, end ? (size_t)(end - value) : size);
    return !out->empty();
}

LV2_State_Status restore(LV2_Handle handle, LV2_State_Retrieve_Function retrieve,
                         LV2_State_Handle state, uint32_t, const LV2_Feature *const *)
{
    Anton *self = (Anton *)handle;
    const Uris &u = self->uris;
    anton_runtime *rt = theRuntime(&self->logger);
    if (!rt) {
        return LV2_STATE_ERR_UNKNOWN;
    }
    attachShm(self, rt);
    {
        size_t size = 0;
        uint32_t type = 0, flags = 0;
        const void *value = retrieve(state, u.jackOut, &size, &type, &flags);
        if (value && type == u.atomInt && size == sizeof(int32_t)) {
            const int32_t jackOut = *(const int32_t *)value;
            if (jackOut >= ANTON_JACK_OUT_MERGE && jackOut <= ANTON_PORT_DIN2) {
                self->jackOut = jackOut;
            }
        }
    }
    std::string presetText, jsonText;
    const char *preset =
        text(self, retrieve, state, u.preset, &presetText) ? presetText.c_str() : nullptr;
    const char *json = text(self, retrieve, state, u.state, &jsonText) ? jsonText.c_str() : nullptr;
    const size_t jsonLength = jsonText.size();
    bool restored = false;
    if (json) {
        const std::string path = stateFile(self);
        FILE *f = fopen(path.c_str(), "wb");
        if (f && fwrite(json, 1, jsonLength, f) == jsonLength && fclose(f) == 0) {
            f = nullptr;
            self->link.loading.store(true);
            const int result = whenFree(
                [&] { return anton_state_set(rt, self->slot, path.c_str(), 60000); });
            if (result == ANTON_OK) {
                self->link.loaded.store(true);
            }
            self->link.loads.fetch_add(1);
            self->link.loading.store(false);
            if (result == ANTON_OK) {
                restored = true;
                self->loaded = true;
                self->preset = preset ? preset : "";
                applyJackOut(self, rt);
            } else {
                lv2_log_error(&self->logger, "anton: slot %d: the state could not be restored: %s\n",
                              self->slot, lastError().c_str());
            }
        }
        if (f) {
            fclose(f);
        }
        remove(path.c_str());
    }
    if (!restored && preset) {
        restored = loadPreset(self, rt, preset) == ANTON_OK;
    }
    if (!json && !preset) {
        return LV2_STATE_SUCCESS;
    }
    lv2_log_note(&self->logger, "anton: slot %d: %s%s%s\n", self->slot,
                 !restored ? "nothing restored"
                 : json    ? "the state restored"
                           : "the preset loaded",
                 preset ? ", " : "", preset ? preset : "");
    if (!restored) {
        /* an empty state (a host's default state of the plugin): nothing
         * to do */
        return (json || preset) ? LV2_STATE_ERR_UNKNOWN : LV2_STATE_SUCCESS;
    }
    openPort(self, rt);
    return LV2_STATE_SUCCESS;
}

const LV2_State_Interface stateInterface = { save, restore };

const void *extensionData(const char *uri)
{
    return !strcmp(uri, LV2_STATE__interface) ? &stateInterface : nullptr;
}

const LV2_Descriptor descriptor = { ANTON_URI, instantiate, connectPort, activate,
                                    run,       deactivate,  cleanup,     extensionData };

} // namespace

LV2_SYMBOL_EXPORT const LV2_Descriptor *lv2_descriptor(uint32_t index)
{
    return index == 0 ? &descriptor : nullptr;
}
