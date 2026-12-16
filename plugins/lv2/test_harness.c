/*
 * test_harness.c - a minimal LV2 host for anton.lv2 (docs/lv2-plugin-plan.md
 * P1), as zynthian-fm1player's test/harness.c is for its plugin: loads the
 * bundle's binary with dlopen, instantiates it as a host does, drives its
 * ports at real time with time:Position and MIDI as atom sequences, and
 * checks what comes out. No JACK, no lilv: runs in CI.
 *
 *   build/lv2_harness build/anton.lv2 [--quick]
 *   build/lv2_harness build/anton.lv2 --serve
 *
 * Checks:
 *   - a scan: instantiate and cleanup without activate do not boot the
 *     runtime (no instance directory made);
 *   - presets as a host applies them (state restore of
 *     <urn:anton:lv2#preset>): Step Seq and Euclid Drums, two instances in
 *     this one process, run in the same cycles: each one's note ons after
 *     the roll's first beat within a frame of the transport's grid (an
 *     eighth of a beat at 120 BPM), at blocks of 256, 1000 and varying
 *     lengths; the position given once at the start (as jalv does);
 *   - a stop: every note on its note off;
 *   - the same two run on parallel threads within each cycle (Ardour,
 *     Carla's patchbay): both on the grid;
 *   - the state: saved (<urn:anton:lv2#state>, the electra-state JSON, and
 *     the preset's name), restored into a new instance, saved again: the
 *     same values; the restored instance plays on the grid;
 *   - cleanup of every instance, and an instance made again afterwards (the
 *     runtime kept).
 * Exit status 1 on a failed check.
 *
 * --serve (tests/lv2shm_test.py): a host driven over stdin, one command a
 * line, each answered by a line "done ..." on stdout; its instances run in
 * cycles of 256 frames at real time on a thread of their own meanwhile
 * (the position in every cycle), so the plugin's UI state (shared memory,
 * docs/lv2-shm-protocol.md) can be read from another process:
 *   new                 an instance: "done inst I" (or "done fail")
 *   preset I REL        the shipped preset REL applied (state restore)
 *   activate I          activated
 *   roll 0|1            the transport stopped or rolling
 *   slot I              "done slot I S": its shm_slot output port
 *   free I              deactivated, cleaned up
 *   quit                every instance left cleaned up; exit 0
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/state/state.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RATE 48000
#define BPM 120.0
#define GRID 0.125 /* beats */
#define MAXBLOCK 4096
#define OUTSIZE 65536

static int fails;
#define CHECK(c, ...)                                                                              \
    do {                                                                                           \
        if (c)                                                                                     \
            printf("ok   ");                                                                       \
        else {                                                                                     \
            printf("FAIL ");                                                                       \
            fails++;                                                                               \
        }                                                                                          \
        printf(__VA_ARGS__);                                                                       \
        printf("\n");                                                                              \
        fflush(stdout);                                                                            \
    } while (0)

/* --- urid:map --- */

static char *uris[256];
static LV2_URID map_uri(LV2_URID_Map_Handle h, const char *uri)
{
    int i;
    (void)h;
    for (i = 0; i < 256 && uris[i]; i++)
        if (!strcmp(uris[i], uri))
            return (LV2_URID)(i + 1);
    if (i == 256)
        return 0;
    uris[i] = strdup(uri);
    return (LV2_URID)(i + 1);
}
static LV2_URID u(const char *uri)
{
    return map_uri(NULL, uri);
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

/* --- an instance and its ports --- */

typedef struct {
    LV2_Handle h;
    struct {
        LV2_Atom_Sequence seq;
        uint8_t buf[4096];
    } in;
    union {
        LV2_Atom_Sequence seq;
        uint8_t buf[OUTSIZE];
    } out;
    float latency;
    float shm_slot;
    /* note ons, offs seen: transport frames */
    long ons[4096];
    int nons;
    int noffs;
} Inst;

static const LV2_Descriptor *desc;
static const LV2_State_Interface *state_if;
static LV2_Feature *features[4];

static Inst *make(void)
{
    Inst *x = calloc(1, sizeof *x);
    x->h = desc->instantiate(desc, RATE, getenv("BUNDLE"), (const LV2_Feature *const *)features);
    if (!x->h) {
        free(x);
        return NULL;
    }
    desc->connect_port(x->h, 0, &x->in);
    desc->connect_port(x->h, 1, &x->out);
    desc->connect_port(x->h, 2, &x->latency);
    x->shm_slot = -2;
    desc->connect_port(x->h, 3, &x->shm_slot);
    return x;
}

static void destroy(Inst *x)
{
    desc->cleanup(x->h);
    free(x);
}

/* --- state --- */

typedef struct {
    LV2_URID key, type;
    size_t size;
    void *value;
} Item;
typedef struct {
    Item items[16];
    int n;
} Store;

static LV2_State_Status put(LV2_State_Handle sh, uint32_t key, const void *value, size_t size,
                            uint32_t type, uint32_t flags)
{
    Store *s = sh;
    (void)flags;
    if (s->n >= 16)
        return LV2_STATE_ERR_NO_SPACE;
    Item *it = &s->items[s->n++];
    it->key = key;
    it->type = type;
    it->size = size;
    it->value = malloc(size);
    memcpy(it->value, value, size);
    return LV2_STATE_SUCCESS;
}

static const void *get(LV2_State_Handle sh, uint32_t key, size_t *size, uint32_t *type,
                       uint32_t *flags)
{
    Store *s = sh;
    for (int i = 0; i < s->n; i++)
        if (s->items[i].key == key) {
            *size = s->items[i].size;
            *type = s->items[i].type;
            *flags = LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE;
            return s->items[i].value;
        }
    return NULL;
}

static const Item *find(const Store *s, const char *key)
{
    for (int i = 0; i < s->n; i++)
        if (s->items[i].key == u(key))
            return &s->items[i];
    return NULL;
}

static void store_free(Store *s)
{
    for (int i = 0; i < s->n; i++)
        free(s->items[i].value);
    s->n = 0;
}

static void store_string(Store *s, const char *key, const char *text)
{
    put(s, u(key), text, strlen(text) + 1, u(LV2_ATOM__String), 0);
}

/* --- the transport and the cycles --- */

static double host_frame;
static int rolling;

static void in_clear(Inst *x)
{
    x->in.seq.atom.type = u(LV2_ATOM__Sequence);
    x->in.seq.atom.size = sizeof(LV2_Atom_Sequence_Body);
    x->in.seq.body.unit = 0;
    x->in.seq.body.pad = 0;
}

/* a time:Position at frame 0, as jalv writes it */
static void in_position(Inst *x)
{
    struct {
        LV2_Atom_Event ev;
        LV2_Atom_Object_Body body;
        struct {
            LV2_URID key, context;
            LV2_Atom atom;
            union {
                int64_t l;
                float f;
                double d;
            } v;
        } p[6];
    } e;
    double beats = host_frame / RATE * BPM / 60.0;
    memset(&e, 0, sizeof e);
    e.ev.time.frames = 0;
    e.ev.body.type = u(LV2_ATOM__Object);
    e.ev.body.size = sizeof e - sizeof e.ev;
    e.body.id = 0;
    e.body.otype = u(LV2_TIME__Position);
    LV2_URID keys[6] = { u(LV2_TIME__frame), u(LV2_TIME__speed), u(LV2_TIME__bar),
                         u(LV2_TIME__barBeat), u(LV2_TIME__beatsPerBar),
                         u(LV2_TIME__beatsPerMinute) };
    for (int i = 0; i < 6; i++) {
        e.p[i].key = keys[i];
        e.p[i].atom.size = 8;
    }
    e.p[0].atom.type = u(LV2_ATOM__Long);
    e.p[0].v.l = (int64_t)host_frame;
    e.p[1].atom.type = u(LV2_ATOM__Float);
    e.p[1].atom.size = 4;
    e.p[1].v.f = rolling ? 1.0f : 0.0f;
    e.p[2].atom.type = u(LV2_ATOM__Long);
    e.p[2].v.l = (int64_t)floor(beats / 4);
    e.p[3].atom.type = u(LV2_ATOM__Float);
    e.p[3].atom.size = 4;
    e.p[3].v.f = (float)(beats - 4 * floor(beats / 4));
    e.p[4].atom.type = u(LV2_ATOM__Float);
    e.p[4].atom.size = 4;
    e.p[4].v.f = 4;
    e.p[5].atom.type = u(LV2_ATOM__Float);
    e.p[5].atom.size = 4;
    e.p[5].v.f = (float)BPM;
    lv2_atom_sequence_append_event(&x->in.seq, sizeof x->in.buf, &e.ev);
}

static void collect(Inst *x, uint32_t nframes)
{
    LV2_ATOM_SEQUENCE_FOREACH (&x->out.seq, ev) {
        if (ev->body.type != u(LV2_MIDI__MidiEvent) || ev->body.size != 3)
            continue;
        const uint8_t *m = (const uint8_t *)(ev + 1);
        if ((m[0] & 0xF0) == 0x90 && m[2] > 0) {
            if (rolling && x->nons < 4096)
                x->ons[x->nons++] = (long)host_frame + (long)ev->time.frames;
        } else if ((m[0] & 0xF0) == 0x80 || (m[0] & 0xF0) == 0x90) {
            x->noffs++;
        }
    }
    (void)nframes;
}

static double t0;
static double elapsed; /* frames of real time */

/* cycles of blocks[k] frames (count of them) for every instance at real
 * time; the position at the first cycle when given */
/* one instance's cycle k */
static void cycle_one(Inst *x, const int *blocks, int k, int position)
{
    in_clear(x);
    if (position && k == 0)
        in_position(x);
    x->out.seq.atom.size = OUTSIZE - sizeof(LV2_Atom);
    desc->run(x->h, (uint32_t)blocks[k]);
    collect(x, (uint32_t)blocks[k]);
}

/* the instances on parallel threads within each cycle (Ardour, Carla's
 * patchbay): a thread each, the cycles in step through two barriers */
static int parallel;
typedef struct {
    Inst *x;
    const int *blocks;
    int count, position;
    pthread_barrier_t *start, *done;
} Worker;

static void *worker(void *arg)
{
    Worker *w = arg;
    for (int k = 0; k < w->count; k++) {
        pthread_barrier_wait(w->start);
        cycle_one(w->x, w->blocks, k, w->position);
        pthread_barrier_wait(w->done);
    }
    return NULL;
}

static void pace(void)
{
    const double due = t0 + elapsed / RATE;
    const double wait = due - now_s();
    if (wait > 0) {
        struct timespec ts = { (time_t)wait, (long)((wait - (time_t)wait) * 1e9) };
        nanosleep(&ts, NULL);
    }
}

/* cycles of blocks[k] frames (count of them) for every instance at real
 * time; the position at the first cycle when given */
static void cycles(Inst **xs, int n, const int *blocks, int count, int position)
{
    if (parallel && n > 1) {
        pthread_barrier_t start, done;
        pthread_barrier_init(&start, NULL, (unsigned)n + 1);
        pthread_barrier_init(&done, NULL, (unsigned)n + 1);
        pthread_t threads[8];
        Worker workers[8];
        for (int i = 0; i < n; i++) {
            workers[i] = (Worker){ xs[i], blocks, count, position, &start, &done };
            pthread_create(&threads[i], NULL, worker, &workers[i]);
        }
        for (int k = 0; k < count; k++) {
            pace();
            pthread_barrier_wait(&start);
            pthread_barrier_wait(&done);
            elapsed += blocks[k];
            if (rolling)
                host_frame += blocks[k];
        }
        for (int i = 0; i < n; i++)
            pthread_join(threads[i], NULL);
        pthread_barrier_destroy(&start);
        pthread_barrier_destroy(&done);
        return;
    }
    for (int k = 0; k < count; k++) {
        pace();
        for (int i = 0; i < n; i++)
            cycle_one(xs[i], blocks, k, position);
        elapsed += blocks[k];
        if (rolling)
            host_frame += blocks[k];
    }
}

static int *fixed(int len, double seconds, int *count)
{
    *count = (int)(seconds * RATE / len);
    int *b = malloc(sizeof(int) * (size_t)*count);
    for (int i = 0; i < *count; i++)
        b[i] = len;
    return b;
}

static int *varying(double seconds, int *count)
{
    static const int choice[] = { 32, 64, 100, 128, 256, 333, 512, 1000, 1024 };
    int cap = (int)(seconds * RATE / 32) + 1, total = 0, n = 0;
    int *b = malloc(sizeof(int) * (size_t)cap);
    unsigned seed = 7;
    while (total < seconds * RATE && n < cap) {
        seed = seed * 1103515245u + 12345u;
        b[n] = choice[(seed >> 16) % 9];
        total += b[n++];
    }
    *count = n;
    return b;
}

/* the worst offset (frames) of the note ons after the first beat from the
 * grid, and how many */
static double grid_worst(const Inst *x, long start, int *count)
{
    double worst = 0;
    *count = 0;
    for (int i = 0; i < x->nons; i++) {
        const double beats = (x->ons[i] - start) / (double)RATE * BPM / 60.0;
        if (beats < 1.0)
            continue;
        const double off = (beats - round(beats / GRID) * GRID) * 60.0 / BPM * RATE;
        if (fabs(off) > worst)
            worst = fabs(off);
        (*count)++;
    }
    return worst;
}

static void roll(Inst **xs, int n, const char *label, const int *blocks, int count,
                 const char *const *names)
{
    int stopped_count;
    int *stopped = fixed(256, 0.1, &stopped_count);
    /* real time from here (a state restore before took its time: no
     * cycles to catch up in a burst) */
    t0 = now_s();
    elapsed = 0;
    host_frame = 0;
    rolling = 0;
    cycles(xs, n, stopped, stopped_count, 1);
    for (int i = 0; i < n; i++)
        xs[i]->nons = xs[i]->noffs = 0;
    rolling = 1;
    cycles(xs, n, blocks, count, 1);
    for (int i = 0; i < n; i++) {
        int c;
        const double worst = grid_worst(xs[i], 0, &c);
        /* the roll's first beat: made once the plugin saw the roll start
         * (LV2 has no starting state), so at most a cycle late */
        int first = 0, late_ok = 1, maxblock = 0;
        for (int k = 0; k < count; k++)
            maxblock = blocks[k] > maxblock ? blocks[k] : maxblock;
        char list[256] = "";
        for (int j = 0; j < xs[i]->nons; j++) {
            const double beats = xs[i]->ons[j] / (double)RATE * BPM / 60.0;
            if (beats >= 1.0)
                break;
            const double late = xs[i]->ons[j] - round(beats / GRID) * GRID * 60.0 / BPM * RATE;
            if (late < -1 || late > maxblock + 1)
                late_ok = 0;
            if (strlen(list) < sizeof list - 16)
                snprintf(list + strlen(list), sizeof list - strlen(list), "%s%.0f", first ? ", " : "",
                         late);
            first++;
        }
        CHECK(first >= 1 && late_ok, "%s, blocks %s: the roll's first beat: %d note ons, %s frames "
              "late (at most a cycle)", names[i], label, first, list);
        CHECK(c >= 8 && worst <= 1.0,
              "%s, blocks %s: %d note ons after the first beat, each within %.2f frames of the "
              "grid (at most 1)",
              names[i], label, c, worst);
    }
    rolling = 0;
    int tail_count;
    int *tail = fixed(256, 0.3, &tail_count);
    cycles(xs, n, tail, tail_count, 1);
    for (int i = 0; i < n; i++)
        CHECK(xs[i]->noffs >= xs[i]->nons, "%s, blocks %s: stopped, every note on its off (%d, %d)",
              names[i], label, xs[i]->nons, xs[i]->noffs);
    free(stopped);
    free(tail);
}

static void apply_preset(Inst *x, const char *rel)
{
    Store s = { .n = 0 };
    store_string(&s, "urn:anton:lv2#preset", rel);
    const LV2_State_Status st = state_if->restore(x->h, get, &s, 0, NULL);
    CHECK(st == LV2_STATE_SUCCESS, "the preset %s applied as a host does (state restore)", rel);
    store_free(&s);
}

/* --- --serve --- */

#define SERVED 16
static Inst *served[SERVED];
static pthread_mutex_t serve_lock = PTHREAD_MUTEX_INITIALIZER;
static int serving = 1; /* (atomic) */

static void *serve_cycles(void *arg)
{
    (void)arg;
    const int block = 256;
    t0 = now_s();
    elapsed = 0;
    while (__atomic_load_n(&serving, __ATOMIC_RELAXED)) {
        pace();
        pthread_mutex_lock(&serve_lock);
        for (int i = 0; i < SERVED; i++) {
            if (served[i]) {
                in_clear(served[i]);
                in_position(served[i]);
                served[i]->out.seq.atom.size = OUTSIZE - sizeof(LV2_Atom);
                desc->run(served[i]->h, block);
            }
        }
        elapsed += block;
        if (rolling)
            host_frame += block;
        pthread_mutex_unlock(&serve_lock);
    }
    return NULL;
}

static int serve(void)
{
    pthread_t cycler;
    pthread_create(&cycler, NULL, serve_cycles, NULL);
    char line[1024];
    while (fgets(line, sizeof line, stdin)) {
        char word[32] = "", rel[512] = "";
        int i = -1;
        sscanf(line, "%31s %d %511s", word, &i, rel);
        const int ok = i >= 0 && i < SERVED;
        pthread_mutex_lock(&serve_lock);
        if (!strcmp(word, "new")) {
            int k = 0;
            while (k < SERVED && served[k])
                k++;
            Inst *x = k < SERVED ? make() : NULL;
            if (x) {
                served[k] = x;
                printf("done inst %d\n", k);
            } else {
                printf("done fail\n");
            }
        } else if (!strcmp(word, "preset") && ok && served[i]) {
            apply_preset(served[i], rel);
            printf("done preset\n");
        } else if (!strcmp(word, "activate") && ok && served[i]) {
            desc->activate(served[i]->h);
            printf("done activate\n");
        } else if (!strcmp(word, "roll")) {
            rolling = i > 0;
            printf("done roll %d\n", rolling);
        } else if (!strcmp(word, "slot") && ok && served[i]) {
            printf("done slot %d %d\n", i, (int)served[i]->shm_slot);
        } else if (!strcmp(word, "free") && ok && served[i]) {
            desc->deactivate(served[i]->h);
            destroy(served[i]);
            served[i] = NULL;
            printf("done free\n");
        } else if (!strcmp(word, "quit")) {
            pthread_mutex_unlock(&serve_lock);
            break;
        } else {
            printf("done unknown\n");
        }
        fflush(stdout);
        pthread_mutex_unlock(&serve_lock);
    }
    __atomic_store_n(&serving, 0, __ATOMIC_RELAXED);
    pthread_join(cycler, NULL);
    for (int k = 0; k < SERVED; k++) {
        if (served[k]) {
            desc->deactivate(served[k]->h);
            destroy(served[k]);
            served[k] = NULL;
        }
    }
    printf("done quit\n");
    return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s BUNDLE [--quick]\n", argv[0]);
        return 2;
    }
    const int quick = argc > 2 && !strcmp(argv[2], "--quick");
    const int serving_mode = argc > 2 && !strcmp(argv[2], "--serve");
    static char bundle[4096];
    snprintf(bundle, sizeof bundle, "%s/", argv[1]);
    setenv("BUNDLE", bundle, 1);
    char so[4200];
    snprintf(so, sizeof so, "%santon.so", bundle);
    void *lib = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "dlopen %s: %s\n", so, dlerror());
        return 2;
    }
    const LV2_Descriptor *(*descriptor)(uint32_t) =
        (const LV2_Descriptor *(*)(uint32_t))dlsym(lib, "lv2_descriptor");
    desc = descriptor ? descriptor(0) : NULL;
    CHECK(desc && !strcmp(desc->URI, "urn:anton:lv2") && !descriptor(1),
          "the binary's one descriptor: urn:anton:lv2");
    if (!desc)
        return 1;
    state_if = desc->extension_data(LV2_STATE__interface);
    CHECK(state_if != NULL, "the state interface");

    static LV2_URID_Map map = { NULL, map_uri };
    static LV2_Feature map_feature = { LV2_URID__map, &map };
    static int32_t max_block = MAXBLOCK;
    static LV2_Options_Option options[2];
    options[0].context = LV2_OPTIONS_INSTANCE;
    options[0].key = u(LV2_BUF_SIZE__maxBlockLength);
    options[0].size = sizeof max_block;
    options[0].type = u(LV2_ATOM__Int);
    options[0].value = &max_block;
    static LV2_Feature options_feature = { LV2_OPTIONS__options, options };
    features[0] = &map_feature;
    features[1] = &options_feature;
    features[2] = NULL;

    if (serving_mode)
        return serve();

    /* a scan: no runtime */
    char dir[512];
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && *xdg)
        snprintf(dir, sizeof dir, "%s/anton-%d", xdg, (int)getpid());
    else
        snprintf(dir, sizeof dir, "/tmp/anton-%d-%d", (int)getuid(), (int)getpid());
    Inst *scan = make();
    CHECK(scan != NULL, "instantiate");
    destroy(scan);
    struct stat st;
    CHECK(stat(dir, &st) != 0, "a scan (instantiate, cleanup) boots no runtime (no %s)", dir);

    /* two instances, a preset each */
    Inst *a = make(), *b = make();
    CHECK(a && b, "two instances in one process");
    if (!a || !b)
        return 1;
    apply_preset(a, "Sequencer/Step_Seq.eproj");
    apply_preset(b, "Sequencer/Euclid_Drums.eproj");
    CHECK(stat(dir, &st) == 0, "the runtime's instance directory %s", dir);
    desc->activate(a->h);
    desc->activate(b->h);
    t0 = now_s();
    elapsed = 0;
    Inst *both[2] = { a, b };
    const char *names[2] = { "Step Seq", "Euclid Drums" };
    const double seconds = quick ? 3.0 : 4.5;
    int count;
    int *blocks = fixed(256, seconds, &count);
    roll(both, 2, "256", blocks, count, names);
    free(blocks);
    if (!quick) {
        blocks = fixed(1000, seconds, &count);
        roll(both, 2, "1000", blocks, count, names);
        free(blocks);
    }
    blocks = varying(seconds, &count);
    roll(both, 2, "varying 32-1024", blocks, count, names);
    free(blocks);
    /* the two on parallel threads in each cycle */
    parallel = 1;
    blocks = fixed(256, seconds, &count);
    roll(both, 2, "256, parallel threads", blocks, count, names);
    free(blocks);
    parallel = 0;
    CHECK(a->latency == 0, "latency reported: 0");

    /* the state round trip */
    Store saved = { .n = 0 };
    CHECK(state_if->save(a->h, put, &saved, 0, NULL) == LV2_STATE_SUCCESS, "state saved");
    const Item *json = find(&saved, "urn:anton:lv2#state");
    const Item *preset = find(&saved, "urn:anton:lv2#preset");
    CHECK(json && json->size > 100 && ((const char *)json->value)[0] == '{',
          "the state: the electra-state JSON (%zu bytes)", json ? json->size : 0);
    CHECK(preset && !strcmp(preset->value, "Sequencer/Step_Seq.eproj"),
          "the state: the preset's name (%s)", preset ? (const char *)preset->value : "none");
    desc->deactivate(a->h);
    destroy(a);
    Inst *c = make();
    CHECK(c != NULL, "a new instance after one's cleanup");
    CHECK(state_if->restore(c->h, get, &saved, 0, NULL) == LV2_STATE_SUCCESS,
          "the saved state restored into it");
    desc->activate(c->h);
    Store again = { .n = 0 };
    state_if->save(c->h, put, &again, 0, NULL);
    const Item *json2 = find(&again, "urn:anton:lv2#state");
    /* the JSON's values and preset compared (the files' bytes; the order
     * of a state's keys is the library's own, stable) */
    CHECK(json2 && json2->size == json->size && !memcmp(json2->value, json->value, json->size),
          "saved again: the same state (%zu and %zu bytes)", json->size, json2 ? json2->size : 0);
    Inst *pair[2] = { c, b };
    const char *names2[2] = { "Step Seq (restored)", "Euclid Drums" };
    blocks = fixed(128, seconds, &count);
    roll(pair, 2, "128", blocks, count, names2);
    free(blocks);
    store_free(&saved);
    store_free(&again);
    desc->deactivate(c->h);
    desc->deactivate(b->h);
    destroy(c);
    destroy(b);
    Inst *d = make();
    CHECK(d != NULL, "an instance made again after all were cleaned up (the runtime kept)");
    if (d) {
        desc->activate(d->h);
        desc->deactivate(d->h);
        destroy(d);
    }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
