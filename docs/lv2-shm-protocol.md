# The Anton plugin's UI over shared memory (protocol 1, minor 1)

Status: **protocol 1, minor 1 (1.1): final for implementation (2026-12-17); reviews by
plugin-widgets, anton-zynthian, electra-engine.**

- **Protocol 1.0** (§1-§10), final 2026-12-16: zynthian-host wrote the draft (acdf75a); it
  incorporates two reviews, both accepted: plugin-widgets as the reader side (findings F1-F14, the
  flock command ring, the answers to the draft's open points; experiments on x86_64 and the Duet,
  aarch64) and anton-zynthian as the plan's author (the publisher thread, buffer alternation,
  display-only readers, the memory-ordering note). Part of P2 of `docs/lv2-plugin-plan.md` §3.
  Built: the reader (`zynlibs/anton/anton_shm.py`) and the plugin's writer
  (`plugins/lv2/shm_writer.cpp`, `shm_publisher.cpp`; `docs/lv2-plugin-plan.md` §10).
- **Protocol 1.1** (§11-§17, additions only): live views of pages no reader shows, for parity
  with zynthian's in-process Grid. Drafted in `docs/lv2-shm-protocol-1.1.md` (110ea83, revision 2
  4a28d6c) and folded in here as minor 1 after the reviews (Appendix A: what the drafts dropped
  and how the review points were taken). Built: the plugin's writer (2026-12-17, branch
  `wip/lv2-shm11`; `docs/lv2-plugin-plan.md` §11); the reader is plugin-widgets'. Where §1-§10 say how a 1.1 writer
  differs, they say so ("1.1:"); a 1.0 reader can ignore those notes.

Context for P2: the reader is a uniwidgets declaration, and uniwidgets 0.7 lacks what it needs.
plugin-widgets builds these for **uniwidgets API 0.8**: a tick hook for declarations
(`Widget.tick`), data-driven redraw (`invalidate` / a `gen` callable), virtual controllers (Anton's
controls are not LV2 ports: `zw.Virtual`, bound like zctrls, set and stepped through the command
ring) and a display-list node with coordinate touches (`zw.DisplayList`, ED format 1 to the
backends' graphics). A reader on uniwidgets 0.7 has no display-list node: see caps bit 1 (§5.2).

Normative text uses **must**, **must not** and **never**; the rest explains.

The plugin (anton.lv2) publishes one slot's UI state in a shared memory file. A UI (zynthian's
uniwidgets widget in Tk or Qt, or uniwidgets' standalone runner) reads it and writes everything it
has to say into a second file: its reader block (what it shows) and the command ring (input). It is
modelled on zynthian-fm1player's `/dev/shm/fm1player_<pid>`: a magic, a version, a heartbeat, cheap
polls.

Design rules:
- **A poll that finds nothing new costs one 4-byte read** (the header's `gen_any`). Every section
  has its own generation; a reader copies and parses only the sections whose generation moved.
- **No reader ever blocks the writer, no writer ever waits for a reader.** Large sections are
  double-buffered; the value events are a ring with per-record sequence numbers. The only lock is
  the command file's flock, held for microseconds, never across a call into libanton, and always
  taken non-blocking.
- **One writer per file.** The plugin is the only writer of the state file; readers map it
  read-only. Everything a reader writes lives in the `.cmd` file.
- **The content formats are the library's own:** the page view and the page list are the same
  JSON `anton_page_view` and `anton_pages` return; a Lua widget's frame is the display list of
  `docs/display-list.md` (format 1), byte for byte. A reader shares its parsing with the in-process
  engine.
- **Heavy output only while someone looks:** a reader's heartbeat (§5) says a UI is shown; display
  lists are published only then.

## 1. Files, finding them, their lifecycle

| File | Written by | Mode | Content |
| --- | --- | --- | --- |
| `/dev/shm/anton_<pid>_<slot>` | the plugin only | 0644 | the state (§2-§4) |
| `/dev/shm/anton_<pid>_<slot>.cmd` | UIs and the plugin, under flock | 0600 | reader blocks (§5), the command ring (§6) |

- `<pid>` is the host process (jalv's pid: uniwidgets' `plugin_pid()`), `<slot>` the libanton
  slot of the instance (0-71), in decimal.
- Both files have lengths that are multiples of 4096, fixed at creation; they never grow or shrink.

### 1.1 Who may do what (normative)

- Readers open the state file `O_RDONLY` and map it read-only (Python: `mmap.ACCESS_READ`).
- A UI that can open the `.cmd` file `O_RDWR` is a **full UI**: presence, its page, its widgets,
  commands.
- Otherwise it is **display-only**: it shows the page `VIEW` follows (§3.2), `PAGES` and `VALUES`,
  no widget frames unless another reader has them watched, and it sends nothing.
- So the same permission decides presence and input. The modes mean: another user than the
  plugin's can display the slot and nothing more. On ZynthianOS (UI and jalv both root) and on a
  desktop where one user runs both, zynthian and the standalone runner are full UIs.

### 1.2 Finding the slot

- A reader lists `/dev/shm/anton_<pid>_*`, leaving out names ending in `.cmd` or `.tmp`. If there
  is exactly one, it is the instance (jalv always hosts one).
- Only with several (Carla and other multi-instance hosts) does it read the plugin's **output
  control port `shm_slot`** (an integer, -1 while the files aren't ready). In zynthian a port read
  is a synchronous jalv round trip on the UI thread, so the glob comes first.
- A reader checks the header's `slot` and `writer_pid` against the name before using the file.

### 1.3 Creation (normative, writer)

For each file, `.cmd` first, then the state file (so a reader that finds the state file finds its
`.cmd`):
1. open `<name>.tmp` with `O_RDWR | O_CREAT | O_EXCL`. If it exists (a crash left it; no reader
   ever maps a `.tmp`), unlink it and retry once;
2. `fchmod` it to its mode (0644 state, 0600 `.cmd`): the umask must not decide;
3. `ftruncate` the new file to its length (only this new, unmapped file is ever sized);
4. write the header (with `magic` still 0), the section table, the initial sections; store the
   **instance nonce** (a random u64 from `getrandom`, the same in both files). The widget pool
   and (1.1) the `PAGE_VIEWS` pool are **not** written here (§13.4): `ftruncate` already reads as
   zeros, and tmpfs allocates only the pages written;
5. store `magic` last (release);
6. `rename()` it to the final name. This replaces a leftover file of that name atomically; readers
   that still map the old inode keep it intact.

**An existing file is never truncated or shrunk**: a reader with the file mapped would die of
SIGBUS, and in zynthian that reader is the whole UI process.

### 1.4 Liveness and stale files

- **Writer heartbeat:** the publisher thread increments the header's `writer_beat` at least every
  250 ms. A reader that sees it unchanged for 2 s shows the instance as not responding (a crashed
  or SIGKILLed plugin leaves `magic` and `ALIVE` set).
- **Sweep at instantiate:** the plugin unlinks `/dev/shm/anton_*` files (including `.cmd` and
  `.tmp`) whose pid part names no live process (`kill(pid, 0)` failing with `ESRCH`) and whose owner
  is the plugin's uid. Unlinking doesn't truncate: a reader still mapping one keeps it.
- **Cleanup:** an instance's cleanup clears `ALIVE`, zeroes `magic` (release), and unlinks **its
  own two files only**. At process exit (atexit) the same for every instance left.

### 1.5 Attaching and re-attaching (normative, reader)

- `fstat` the opened file, map exactly `st_size` bytes, and before using any offset verify:
  `magic`, the major version, header length >= 256, header `file_length <= st_size`, and every
  offset rule of §2.4.
- Remember the **instance nonce** and the inode.
- Re-attach when `plugin_pid()` changes, when `stat(path).st_ino` differs from the mapped file's
  (checked once a second, and while the writer heartbeat is stopped), or when the file is gone. A
  different nonce means a new instance: drop everything taken from the old one (values, section
  generations, the VALUES cursor) and claim a reader block in the new `.cmd`.
- The `.cmd` file's nonce must equal the state file's; otherwise the reader retries the pair later
  (it caught a re-creation in between). A display-only reader (it can't open the 0600 `.cmd`) skips
  this check and relies on the state file's nonce and inode alone.
- Python: unmap in the order `memoryview.release()`, then `mmap.close()` (else `BufferError`).

## 2. The state file

Little-endian; all offsets in bytes from the start of the file. Every u32/u64 field that changes
after creation is naturally aligned (the mapping is page-aligned), so a reader loads it in one
access. Sizes and offsets are in the header and the table, so a reader doesn't hard-code them.

### 2.1 Header (256 bytes at 0)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u8[4]` | magic `"ANTN"`, written last at creation, zeroed at cleanup |
| 4 | `u16` | major version: **1** (a reader refuses another major) |
| 6 | `u16` | minor version: 0 (protocol 1.0) or **1** (1.1, §11-§15); minors are additions only: new sections, fields in reserved space |
| 8 | `u32` | header length (256) |
| 12 | `u32` | file length (a multiple of 4096) |
| 16 | `u32` | `gen_any`: incremented after every change of any section or of the header words marked (g) (the poll word) |
| 20 | `u32` | slot |
| 24 | `u32` | `writer_pid` (the host process) |
| 28 | `u32` | flags: bit 0 `ALIVE` (cleared at cleanup), bit 1 `DEVICE_MINI` (the preset's layout is the Mini's) (g) |
| 32 | `u64` | instance nonce (random at creation, never changes) |
| 40 | `u32` | `writer_beat`: incremented at least every 250 ms (§1.4); does **not** move `gen_any` |
| 44 | `u32` | `features`: writer feature bits (below) |
| 48 | `u32` | number of section entries (N) |
| 52 | `u32` | section table offset |
| 56 | `u32` | `status` (g): bit 0 `RUNTIME_ALIVE` (`anton_alive`; cleared when the runtime or its firmware watchdog stopped), bit 1 `LOADING` (a preset or state load in progress), bit 2 `NO_PRESET` |
| 60 | `u32` | `readers_present` (g): bit i set while reader block i is present (§5.3) |
| 64 | `u32` | `error_gen` (g): a seqlock: odd while the four error fields below are written, even after |
| 68 | `i32` | `last_error`: the `ANTON_E*` code of the last failed command (0 none) |
| 72 | `u32` | `last_error_cmd`: that command's ring index (§6) |
| 76 | `u32` | `last_error_pid`: its producer's pid |
| 80 | `char[64]` | `last_error_text`: `anton_last_error`'s text, NUL-terminated |
| 144 | ... | reserved (0) |

The error fields are one buffer, so they use a seqlock (normative): the writer makes `error_gen`
odd, writes the fields, then makes it even. A reader loads `error_gen`, skips if it is odd, copies
the fields, loads it again; if it moved, it takes them at the next poll.

`features` bits (a reader tests the bit it needs rather than the minor version; `features` is
static after creation, read once at attach):
- bit 0 `VIEW_PER_READER`: one `VIEW`/`DETAIL_VIEW` pair per reader block (§3.2); **superseded by
  1.1's watch set (§15): no writer sets it**, readers need not implement it;
- bit 1 `BITMAP_ONLY`: the writer honours caps bit 1 (§5.2); not set by the v1 writer (it needs a
  per-watch bitmap option in libanton, which API 17 hasn't);
- bit 2 `PAGE_GENS` (1.1): the `PAGE_GENS` section (§11);
- bit 3 `PAGE_VIEWS` (1.1): the watch set and the `PAGE_VIEWS` section with its view worker
  (§12-§14). **A 1.1 writer sets bits 2 and 3 together** (a reader checks a `PAGE_VIEWS` entry's
  stamp against `PAGE_GENS`, §13.3).

### 2.2 Section table (N entries of 32 bytes)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u16` | section id |
| 2 | `u16` | `index`: the reader block a per-reader section serves (§3.2); 0 otherwise |
| 4 | `u32` | `gen`: incremented after each publish of this section |
| 8 | `u32` | `active`: the buffer holding the latest content (0 or 1; double-buffered sections) |
| 12 | `u32` | capacity of one buffer |
| 16 | `u32` | offset of buffer 0 |
| 20 | `u32` | offset of buffer 1 (0 for the ring) |
| 24 | `u32` | length of the content in buffer 0 |
| 28 | `u32` | length of the content in buffer 1 |

Section ids: 1 `PAGES`, 2 `VIEW`, 3 `DETAIL_VIEW`, 4 `VALUES` (the ring, §4), 5 `WIDGETS` (a
directory, §3.4); 1.1: 6 `PAGE_GENS` (single-buffered, §11), 7 `PAGE_VIEWS` (a directory, §13).
A reader **must** skip an id it doesn't know, **before** validating the entry's buffers (§2.4): a
single-buffered section's buffer 1 offset is 0.

Single-buffered sections (buffer 1's offset is 0): `VALUES` (4) and `PAGE_GENS` (6).

The v1 writer's table: `PAGES`, `VIEW` (index 0), `DETAIL_VIEW` (index 0), `VALUES`, `WIDGETS`.
The 1.1 writer's table: those five, then `PAGE_GENS`, `PAGE_VIEWS`. (With the superseded
`VIEW_PER_READER` the table would have had a `VIEW` and a `DETAIL_VIEW` for each index 0-3.)

Informative sizes of the v1 writer (only the table is normative): header and table in the first
4096 bytes; `PAGES` 2 x 64 KiB; `VIEW` and `DETAIL_VIEW` 2 x 256 KiB each; `VALUES` 512 x 128 bytes
= 64 KiB; the `WIDGETS` directory 2 x 4 KiB and its entry states 4 KiB; the widget pool 13,303,808
bytes (§3.4). About 14.6 MB of virtual size; tmpfs allocates only the pages written. 1.1 adds
`PAGE_GENS` (4 KiB), the `PAGE_VIEWS` directory and states (about 12 KiB) and its pool
(8,912,896 bytes, §13.4): about 23.5 MB of virtual size, of which only what was written is
resident.

### 2.3 Double-buffered sections

**Writer** (normative; one thread writes each section: in 1.0 the publisher, §7; in 1.1 see
§14.1):
1. write the new content into the buffer that is **not** `active`, and that buffer's length;
2. store `active` = that buffer (release);
3. increment the section's `gen` (release), then `gen_any` (release; an atomic fetch_add, below).

**Every increment of `gen_any`, by any thread, is an atomic read-modify-write**
(`__atomic_fetch_add(&hdr->gen_any, 1, __ATOMIC_RELEASE)`), also the `VALUES`, `WIDGETS` and
header paths. Readers are unaffected (they only compare it for change). Note: the v1 writer as
built (one thread) increments with load+store; the 1.1 writer, with two threads incrementing it
(§14.1), must change that, or an increment can be lost and a reader misses a publish until the
next one.

- The writer **never** writes into the active buffer, not even to republish within 20 ms: it
  always alternates.
- The writer **never** starts writing into a buffer less than 20 ms after the publish that made it
  inactive. In practice: a section is published at most once per 20 ms, and a change that comes
  sooner is merged into the next publish. A value ring slot is never reused within 512 records (the
  ring's size).

**Reader:**
1. load `gen`; if it equals the reader's last, skip the section;
2. load `active`, the length (clamped to the capacity), copy the buffer;
3. load `gen` again: if it moved at all, **drop the copy** and take the section at the next poll.
   Otherwise keep the copy and remember `gen`.

Remember `gen_any` *before* scanning the sections, so a publish during the scan isn't lost: the
next poll sees `gen_any` moved again.

**What protects the reader is "`gen` before == `gen` after the copy, else drop", not memory
ordering.** The writer writes only into the inactive buffer, and that buffer became inactive with a
`gen` increment; so a copy overlapping a write saw `gen` move. CPython's mmap reads have no acquire
barriers; that's acceptable because of the re-check and the 20 ms / 512 rules, which make the
reuse gap orders of magnitude longer than any reorder window (nanoseconds). The realistic hazard,
a reader descheduled or stalled on the GIL for more than 20 ms mid-copy, is what the re-check
catches. **A C reader must use acquire loads** (`gen`, `active`, the lengths, `seq`) and an
acquire fence before the re-check. A torn content may parse fine (an ED display list does), so the
re-check is the guard, not the parser.

A content too big for its buffer is not published; the section's lengths stay and the plugin logs
it (buffers are sized for the largest shipped preset with margin).

### 2.4 Reader rules (normative)

- Every offset and length read from the file is untrusted. Clamp a length to the buffer's capacity;
  ignore a section whose `offset + capacity` exceeds the file length, and an entry whose buffers
  overlap the header or table.
- The section table and its buffer offsets are static (written before `magic`): read them once at
  attach. Only `gen`, `active` and the lengths change. The `WIDGETS` directory is the exception
  (§3.4): its entries' offsets are read anew each time.
- Read polled words with single aligned loads. Python: through `memoryview(mm).cast("I")` (verified
  as one 4-byte load on x86_64 and aarch64, no tearing in millions of reads against a concurrent
  writer; `struct.unpack_from("<I")` likewise; never `">I"`, which reads bytes in a loop).
- Indices and generations are u32 and wrap. Compare with `(a - b) mod 2^32`, never `<`. Python's
  ints don't wrap: every index arithmetic masks with `0xFFFFFFFF`.
- A content that fails to parse *after* a passing `gen` re-check is final for that `gen`: remember
  it, log once, don't retry each poll.

## 3. Sections

### 3.1 `PAGES`
The JSON of `anton_pages(slot)`: `{"current":N,"device":"mk2"|"mini","pages":[...]}` with
`"detail":true` for detail pages. Published after a load, a page switch and CONTROLS_CHANGED. No
prefix: the buffer is the JSON.

### 3.2 `VIEW`
Content: a 16-byte prefix, then the JSON of `anton_page_view(slot, page)`, byte-identical to the
in-process call. The length counts the prefix.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `values_at`: `VALUES`' `gen` when the snapshot was taken (§4.3) |
| 4 | `u32` | `layout_gen` |
| 8 | `u32` | `page`: the page this snapshot shows |
| 12 | `u32` | `block`: the reader block it follows, `0xFFFFFFFF` = none (the source's current page) |

**Which page** (normative):
- **One `VIEW` follows the first present reader** (1.0 and 1.1): the page of the
  lowest-numbered present reader block (§5.3), 0 there meaning the source's current page; with no
  reader present, the source's current page. Other readers see that page. **A reader is served iff the
  prefix's `block` equals its block index** (comparing pages is ambiguous, since page 0 means the
  current page); one that isn't served can say so.
- **`VIEW_PER_READER` (superseded, §15; no writer sets it):** one `VIEW` (and `DETAIL_VIEW`) per
  reader block, `index` = the block; published only while that block is present. Two blocks on the
  same page may share one `anton_page_view` call. A reader takes the entries whose `index` is its
  block. Index 0 is always published: the lowest present block's page, else (no block present) the
  source's current page; display-only readers and readers without a block take index 0. In 1.1 a
  reader that wants its own page served sets its block's `page` (served, §12.2) and takes that
  page's `PAGE_VIEWS` entry.
- **1.1:** `VIEW` and `DETAIL_VIEW` are written by the view worker (§14.1), from the same
  `anton_page_view` call that makes the page's `PAGE_VIEWS` entry; their content and rules are
  unchanged.

The JSON carries the controls with their current values and texts, the groups, the knobs, the
selection and `"overlay"`. Published on every view event of the shown page (CHANGED, PAGE_SWITCHED,
CONTROLS_CHANGED, OVERLAY, ROW_CHANGED, SELECTION; API 17 pushes them within a pass) and when the
shown page changes. Value changes alone don't republish it (they go through `VALUES`), except that
the snapshot is refreshed once a second (no more often) while values of the slot change, so a
reader that was lapped (§4) resyncs from a current snapshot.

**`layout_gen`:** the writer increments it when PAGE_SWITCHED, CONTROLS_CHANGED, OVERLAY or
ROW_CHANGED was among the events merged into this publish, or when the shown page changed. A reader
seeing it unchanged diffs the controls by id and refreshes only the nodes whose entries changed (a
Step Seq recolouring its pads on every step must not rebuild the widget tree); a changed
`layout_gen` means rebuild (and recompute the grid model, §8).

### 3.3 `DETAIL_VIEW`
While `"overlay"` in `VIEW` is not null: the same prefix and the JSON of
`anton_page_view(slot, overlay.page)`, the detail page's controls in the same grid; its own
`values_at` and `layout_gen`. Length 0 when no detail shows.

### 3.4 `WIDGETS`

The Lua widgets the present readers watch (their union, §5.3), up to 64. Three parts:
- the **directory**, a double-buffered section like the others (its `gen` moves on every
  reassignment): which control each entry is and where its frame buffers are;
- the **entry states**, 64 x 32 bytes at a static offset: each entry's own `gen`, `active` and
  lengths, changing with every frame;
- the **pool**, from which each entry gets its two frame buffers.

Directory content (each directory buffer):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | number of entries (n <= 64) |
| 4 | `u32` | offset of the entry states (static) |
| 8 | `u32[2]` | reserved |
| 16 | n x 16 | entries: `i32` control id, `u32` capacity of one buffer, `u32` offset of buffer 0, `u32` offset of buffer 1 |

Entry state k (32 bytes, belongs to directory entry k):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `i32` | control id (the one the entry is currently assigned to) |
| 4 | `u32` | `gen` |
| 8 | `u32` | `active` |
| 12 | `u32` | length in buffer 0 |
| 16 | `u32` | length in buffer 1 |
| 20 | `u32` | the library's frame generation (`anton_widget_frame`'s) |
| 24 | ... | reserved |

Content: the display list (`docs/display-list.md`, format 1, header `"ED"`), as
`anton_widget_frame` hands it out.

**Sizing (F8):** a frame over the library's op cap is one `BITMAP` of the control's 1x area in
ARGB32 (a 146x146 pad is already 85 KB). So an entry's capacity is `65536 + 4 * w * h` for its
control's logical size `w x h`, assigned from a per-slot **pool** of
`2 * (64 * 65536 + 1024 * 600 * 4)` = 13,303,808 bytes: two buffers each for 64 vector frames plus
one screen's worth of bitmaps (a page's widgets can't cover more than the screen). An entry that
doesn't fit gets capacity 0 and the plugin logs it.

**Writer** (normative):
- On a change of the watched set: lay the entries out in the pool, set each changed entry's state
  (control id, lengths 0, `gen` + 1), then publish the new directory (§2.3). It **must not** write a
  frame into a reassigned region before that directory is published.
- Per frame: the §2.3 steps on the entry state (inactive buffer, length, `active`, the entry's
  `gen`, then `gen_any`), with the same 20 ms rule (frames come at most `widget_rate`, 30, times a
  second per widget).

**Reader** (normative): take the directory as a double buffer. For a watched entry k whose
directory control id is c: load the state's `gen`; if new, check the state's control id is c, load
`active` and the length, copy from the directory's offsets, then re-load the state's `gen` **and**
the directory section's `gen`: drop the copy if the state's `gen` moved, or if the directory's
`gen` **differs from the `gen` of the directory content whose offsets were used** (the reader's
last taken directory, not the value loaded at the start of this copy: a reader whose last
directory take was dropped still holds older offsets). Never cache the offsets across a directory
change. Length 0 means no frame yet: keep showing the last.

## 4. `VALUES`: the value event ring

A ring of 512 records of 128 bytes; buffer 0 is the ring; the section's `gen` counts published
records (the write index, u32, wrapping).

### 4.1 Record (128 bytes)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `seq`: `(index + 1) mod 2^32`; 0 = being written or never written |
| 4 | `i32` | control id |
| 8 | `i32` | midi value (-1: none) |
| 12 | `i32` | origin (`ANTON_ORIGIN_*`) |
| 16 | `f64` | display value (a list's: the index) |
| 24 | `char[32]` | value id (UTF-8, NUL-padded) |
| 56 | `char[48]` | text, as the screen shows it (UTF-8, NUL-terminated) |
| 104 | ... | reserved |

These are the slot's `anton_value_event`s, as libanton reads them (at most one per value every
20 ms, the last always), for **all pages** of the slot (§8).

### 4.2 Writer (normative)

For record index i, in slot `i mod 512`: store `seq` = 0, a release fence, write the fields, store
`seq` = i + 1 (release), store `gen` = i + 1 (release); after a batch, increment `gen_any`
(release). The one-in-2^32 alias of `seq` at the wrap is harmless with the reader's `gen`
re-check.

### 4.3 Reader (normative)

The reader keeps its own index `r` (u32). While `r != gen`:
1. if `(gen - r) mod 2^32 >= 512`: **lapped**;
2. copy record `r mod 512`;
3. check `seq == (r + 1) mod 2^32`, then re-load `gen`: if `(gen - r) mod 2^32 >= 512`, the slot may
   have been overwritten during the copy: **lapped**. (When the writer starts writing record
   `r + 512`, `gen` is already `r + 512`.)
4. apply the record, `r = r + 1`.

**Lapped:** resume at `r = (gen - 384) mod 2^32`, with `gen` re-read after the copy (not the
value loaded before it); if that resume fails at once (fewer than 384 records ever written, or
lapped again right away), set `r = gen` instead, so the cursor always moves on: inside the ring, with room for the writer, so
the newest records (newer than any snapshot that made the reader rewind) are still applied; the
per-record checks above keep it safe and re-applying an old record is harmless. Values older than
those come back with the next snapshot (refreshed within a second while values change, §3.2) or
their next event. (Jumping to `r = gen` would drop records newer than a snapshot ≥ 512 behind,
reverting values to the snapshot's for up to a second.)

**Snapshots and the stream (F2):** a `VIEW` or `DETAIL_VIEW` snapshot can be older than records the
reader already applied. After taking one: set the values from its JSON, then, if `values_at` is
before `r` (`(r - values_at) mod 2^32` in 1..2^31-1), set `r = values_at`, and run the loop above.
Records `values_at .. gen - 1` are thereby re-applied on top of the snapshot (they are newer or the
same). If `values_at` is after `r`, keep `r`: the records in between also carry other pages'
values, and re-applying an older record is harmless because the last change of every value is
always a record. The writer drains `anton_read_values` up to "now" (publishing those records)
before it calls `anton_page_view`, so `values_at` is a true lower bound. (1.1: the worker loads
`VALUES`' `gen` (acquire) before its call instead, which is a true lower bound as well, §13.2.)

At attach: `r` = `gen`, then take the snapshot (which rewinds `r` as above).

## 5. Reader blocks (in the `.cmd` file)

### 5.1 The `.cmd` file

Header (64 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u8[4]` | magic `"ANTC"` |
| 4 | `u16` | major 1 |
| 6 | `u16` | minor 0 (1.1: **1**) |
| 8 | `u32` | ring capacity (256, a power of two) |
| 12 | `u32` | record size (64) |
| 16 | `u32` | `write_index` (producers, under the lock) |
| 20 | `u32` | `read_index` (the plugin, under the lock) |
| 24 | `u64` | instance nonce (the state file's) |
| 32 | `u32` | file length |
| 36 | `u32` | number of reader blocks (4) |
| 40 | `u32` | reader blocks offset (64) |
| 44 | `u32` | widget lists offset (320): block i's list at `+ 256 * i`, `i32[64]` |
| 48 | `u32` | records offset (2048) |
| 52 | ... | reserved (0) |

v1 lengths: records end at 2048 + 256 x 64 = 18432; the file is 20480 bytes.

### 5.2 Reader block (64 bytes, 4 of them)

All fields u32, written by the block's owner only (claiming and freeing under the lock):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `owner_pid` (0 = free) |
| 4 | `u32` | `beat`: incremented at least every 250 ms while the UI shows the slot |
| 8 | `u32` | `page` (0 = the source's current page) |
| 12 | `u32` | `widgets_gen`: a seqlock: the owner makes it odd before changing `widgets_mode`, `widgets_n` or the list and even after |
| 16 | `u32` | `widgets_mode`: 0 none, **1 all Lua widgets of `page` and its open detail page (the default)**, 2 the list |
| 20 | `u32` | `widgets_n`: entries of the list used (mode 2, <= 64) |
| 24 | `u32` | `reader_major` (1) |
| 28 | `u32` | `reader_minor` (0; a 1.1 reader: 1) |
| 32 | `u32` | `caps` |
| 36 | `u32` | `widget_rate`: frames per second this reader wants at most (0 = the default, 30) |
| 40 | `u32` | 1.1: `watch_pages`, bit p for page id p (§12.1); reserved (0) in 1.0 |
| 44 | ... | reserved (0) |

- **Mode 1** is the default: the writer knows the page's controls from the view it publishes, the
  reader sends no list, and nothing goes stale on CONTROLS_CHANGED. **Mode 2** is for a reader that
  shows a subset (zynthian's Grid shows a window of a page); the list holds up to 64 control ids (a
  Mk2 page has up to 36 controls, plus the detail overlay).
- `caps`: bit 0 renders ED vector ops; bit 1 wants `BITMAP`-only frames (a reader without a
  display-list node, e.g. uniwidgets 0.7, showing them through `zw.Image`); bit 2 wants `VALUES` for
  all pages (protocol 1 writers always publish all; readers set it). A writer with
  `features.BITMAP_ONLY` publishes bitmap-only frames while any present block sets bit 1 or lacks
  bit 0; the v1 writer doesn't (§2.1), and such a reader shows only the frames that are bitmaps.
- `widget_rate`: the writer publishes each widget at most at the highest rate a present reader
  asks for, capped by `anton_options.widget_rate`.

### 5.3 Claiming, presence, serving (normative)

- **One attachment per process:** all widget instances of a process share one attachment (a
  module-level cache keyed by (pid, slot), refcounted), so a process uses one block and sends the
  union of what its instances show.
- **Claiming:** under the lock (§6.2, non-blocking with retry), take a block with `owner_pid` 0, or
  one whose `owner_pid` names no live process (`kill` with `ESRCH`; readers and the plugin share a
  pid namespace, as `plugin_pid()` already assumes). If all four are taken by live processes, a
  reader may take one whose `beat` it has seen unchanged for more than 5 s. Write `owner_pid` last.
  Free the block at detach (under the lock: zero the block, `owner_pid` last).
- Each tick the owner checks that `owner_pid` is still its pid; if not (evicted), it claims again or
  goes display-only.
- **Presence:** the plugin treats block i as present while its `beat` changed within the last 1 s
  (it remembers when it last saw the word change; a torn store still counts as a change). A hidden
  UI stops beating and keeps its block.
- The plugin reads the blocks without the lock: single words, one owner per block. It reads
  `widgets_gen` (skipping the block's set this pass if it is odd), then mode, n and the list, then
  `widgets_gen` again; if it moved, it takes the set at its next pass.
- **Serving:** `WIDGETS` holds the union of the present blocks' widget sets (watched with
  `anton_widget_watch`, unwatched when no present block wants them; entries stay with their last
  frame). `VIEW` follows §3.2. With no block present, `PAGES`, `VIEW` (the source's current page)
  and `VALUES` still publish (cheap, event-driven, needed for a UI that comes back) and no widgets
  are watched. The plugin mirrors presence in the state header's `readers_present`.
- **1.1:** the present blocks' `page` and `watch_pages` also make the served set of `PAGE_VIEWS`
  (§12.2).

## 6. The command ring (UI to plugin)

### 6.1 Record (64 bytes, at the records offset)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u16` | cmd (0 reserved: ignored) |
| 2 | `u16` | flags |
| 4 | `i32` | control id or pot |
| 8 | `i32` | arg (steps, delta, event, on/down) |
| 12 | `u32` | `producer`: the producer's pid (for the plugin's log and `last_error_pid`) |
| 16 | `f64` | value or x |
| 24 | `f64` | y |
| 32 | `char[32]` | value id: UTF-8, NUL-padded ("" = the control's first/active); a longer id is refused by the producer, never truncated. **Commands without a value id** (9, 10) use these bytes as `i32 arg2` at 32 and `i32 arg3` at 36 (the rest zero) |

### 6.2 Locking (normative)

- Every access to `write_index`, `read_index`, the records and a block's claim happens under
  `flock(fd, LOCK_EX | LOCK_NB)` on the `.cmd` file. Kernel lock operations order the stores before
  the unlock against the loads after the next lock: no fences, from Python or C.
- flock belongs to the **open file description**: each producer process opens its own descriptor,
  and threads of one process sharing a descriptor also take a mutex around the lock (in zynthian the
  Tk main thread, the CUIA path and Qt's model may all send).
- Nobody executes anything or blocks while holding the lock. Nobody takes it blocking (a stopped
  jalv holding it must not freeze zynthian's UI thread).
- A process dying with the lock held releases it with its descriptor. A record written but not yet
  published (`write_index` not advanced) is simply invisible.

**Producer:** `flock(LOCK_EX | LOCK_NB)`; if busy, retry for up to 2 ms (0.2 ms sleeps), else keep
the command queued locally and try again at the next tick. Under the lock: `w = write_index`,
`r = read_index`; if `(w - r) mod 2^32 >= capacity` the ring is full: keep it queued. Else write the
record at `w mod capacity`, then `write_index = (w + 1) mod 2^32`; unlock. In the local queue a
`turn_pot` or `pot_control` adds its delta to a queued one for the same pot or control (with the
same flags). The record's ring index is `w`, which `last_error_cmd` reports.

**Consumer** (the publisher thread, each pass): `flock(LOCK_EX | LOCK_NB)`; if busy, the next pass.
Copy the records `read_index .. write_index - 1` out, set `read_index = write_index`, unlock, then
execute the copies in order. A failed call sets the state header's error fields (§2.1). If the
plugin dies, the ring fills up and producers keep commands queued; the writer heartbeat tells the
reader why.

The capacity is a power of two, so `i mod capacity` stays continuous across the u32 wrap.

### 6.3 Commands

Each the C API call of the same name, `timeout_ms` 0:

| cmd | Call | Fields |
| --- | --- | --- |
| 0 | (reserved, ignored) | |
| 1 | `anton_set_value` | control, value id, value (display value, absolute) |
| 2 | `anton_step_value` | control, value id, arg = steps |
| 3 | `anton_reset_value` | control, value id |
| 4 | `anton_turn_pot` | control = pot (1-12), arg = delta, flags = ANTON_POT_* |
| 5 | `anton_touch_pot` | pot, arg = on |
| 6 | `anton_switch_pot` | pot, arg = down |
| 7 | `anton_set_active_value` | control, value id |
| 8 | `anton_step_active_value` | control, arg = direction |
| 9 | `anton_touch_control` | control, arg = event (ANTON_TOUCH_*), x, y (the control's logical coordinates), arg2 = touch id |
| 10 | `anton_pot_control` | control, arg = delta, arg2 = pot, arg3 = event (ANTON_POT_*) |
| 11 | `anton_switch_control` | control, arg = down, flags = pot |
| 12 | `anton_detail_close` | |
| 13 | `anton_request_paint` | control (0: all watched) |

Pots are relative (deltas, as encoders); `set_value` is absolute (f64, so a VALUES display value
round-trips). Page navigation that changes the **source's** current page goes through the preset
(its controls or scripts); a UI that only wants to *show* another page sets its block's `page`, as
zynthian's in-process Grid shows any page through `anton_page_view` without switching.

## 7. The writer in the plugin (normative)

This section is the **1.0 writer**: one publisher thread. A **1.1 writer** has the same publisher
with the page work taken out: every `anton_page_view` call (`VIEW`, `DETAIL_VIEW` and the
`PAGE_VIEWS` entries) moves to a second thread, the **view worker** (§14). The differences are
marked "1.1:" below; §14.1 says who writes which section.

- **One publisher thread per process**, not per instance: libanton's view and value rings are per
  runtime, and all instances in a process share one runtime (`docs/lv2-plugin-plan.md` §2).
  - It is the **only caller of `anton_read_view` and `anton_read_values`** in the process (they are
    single-consumer rings per runtime); nothing else in the plugin may call them. Lanes have
    independent readers (API 14): P3 opens its own lane reader.
  - It is refcounted with the runtime: started by the first instance's instantiate, stopped (and
    joined) by the last instance's cleanup before the runtime is destroyed. An instance's cleanup
    first removes the instance from the thread's list (under a mutex), then unlinks its own files.
  - It never runs in `run()`.
- **Each pass** (a 5 ms poll, or an event fd if libanton grows one):
  1. consume each instance's command ring (§6.2), executing after unlocking;
  2. drain `anton_read_values`, sort by slot, append to each slot's `VALUES` (§4.2);
  3. drain `anton_read_view`, mark the slots' sections dirty, noting layout events (§3.2);
  4. read the reader blocks: presence, pages, widget sets; update the watches and the `WIDGETS`
     directory (§3.4);
  5. publish each dirty section whose buffer may be reused (§2.3): `PAGES`, and `VIEW` /
     `DETAIL_VIEW` with `values_at` = the `VALUES` `gen` after step 2, then `anton_page_view`.
     **1.1:** the publisher bumps `PAGE_GENS` for the pass's events (§11.2) and publishes it
     **before** `PAGES`, then hands the page work to the worker (the served sets, the pages
     `VIEW` and `DETAIL_VIEW` show, the layout flags, `LOADING`; §14.1) and wakes it; it calls
     `anton_page_view` no more;
  6. publish new widget frames (`anton_widget_frame`) at the readers' rate;
  7. update `status`, `readers_present`, the error fields; increment `writer_beat` (at least every
     250 ms).

So in 1.1 the publisher drains the event rings (`anton_read_values`, `anton_read_view`) and the
command rings, publishes `VALUES`, `PAGES`, `PAGE_GENS`, the widget frames and the header fields,
and never waits for a page view.

### Sketch: the writer (C)

```c
/* double-buffered section; the caller defers unless now - s->last_ns >= 20 ms */
static void publish(struct sec *s, const void *c, uint32_t n, uint64_t now_ns) {
    uint32_t b = s->active ^ 1;                      /* never the active buffer */
    memcpy(file + s->off[b], c, n);
    __atomic_store_n(&s->ent->len[b], n, __ATOMIC_RELAXED);
    __atomic_store_n(&s->ent->active, b, __ATOMIC_RELEASE);
    __atomic_store_n(&s->ent->gen, s->ent->gen + 1, __ATOMIC_RELEASE);  /* one writer per section */
    __atomic_fetch_add(&hdr->gen_any, 1, __ATOMIC_RELEASE);  /* every increment, any thread (§2.3) */
    s->active = b;
    s->last_ns = now_ns;
}

/* one VALUES record; gen_any is incremented once after the batch */
static void push_value(struct vring *v, const struct value_rec *src) {
    uint32_t i = v->ent->gen;
    struct value_rec *rec = &v->rec[i & 511];
    __atomic_store_n(&rec->seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);         /* seq 0 before the fields */
    memcpy((char *)rec + 4, (const char *)src + 4, sizeof *rec - 4);
    __atomic_store_n(&rec->seq, i + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&v->ent->gen, i + 1, __ATOMIC_RELEASE);
}
```

### Sketch: the reader (Python)

```python
M = 0xFFFFFFFF                                    # u32 arithmetic everywhere

def poll(self):
    g = self.w[GEN_ANY]                           # self.w = memoryview(mm).cast("I")
    if g == self.gen_any:
        return                                    # idle: one 0.2 us read
    self.gen_any = g                              # before the scan
    for s in self.sections:                       # the table, read once at attach
        sg = self.w[s.gen_w]
        if sg == s.seen:
            continue
        a = self.w[s.active_w] & 1
        n = min(self.w[s.len_w + a], s.cap)
        data = self.mm[s.off[a]:s.off[a] + n]
        if self.w[s.gen_w] != sg:
            continue                              # moved during the copy: next poll
        s.seen = sg
        try:
            s.take(data)                          # VIEW: values from the JSON, then self.rewind(values_at)
        except ValueError:
            s.log_once(sg)                        # final for this gen
    self.read_values()

def rewind(self, values_at):
    if 0 < (self.r - values_at) & M < 0x80000000:
        self.r = values_at                        # re-apply values_at .. gen-1 on top of the snapshot

def read_values(self):
    while True:
        g = self.w[VALUES_GEN]
        if self.r == g:
            return
        if (g - self.r) & M >= 512:
            break
        off = VALUES_OFF + (self.r & 511) * 128
        rec = self.mm[off:off + 128]
        if (int.from_bytes(rec[0:4], "little") != (self.r + 1) & M
                or (self.w[VALUES_GEN] - self.r) & M >= 512):
            break
        self.apply(rec)                           # all pages: one dict lookup per record
        self.r = (self.r + 1) & M
        self.resumed = False
    g = self.w[VALUES_GEN]                        # the gen re-read after the copy, not the one before
    if self.resumed and self.r == self.resume_at: # the last resume failed at once (gen < 384, or
        self.r = g                                # lapped again): give up and start at gen
    else:
        self.r = self.resume_at = (g - 384) & M   # lapped: resume inside the ring (§4.3)
    self.resumed = True                           # cleared after a record is applied
```

## 8. Decisions on the draft's open points

1. **Several UIs on one slot:** reader blocks in `.cmd` (§5), claimed under the flock, one
   attachment per process; the writer serves the union of the watched widgets, and `VIEW` follows
   the first present reader. (One `VIEW` per present reader, `VIEW_PER_READER`, was planned for
   later; 1.1's watch set supersedes it: every reader's page is a `PAGE_VIEWS` entry, §12.)
2. **Values outside the shown page:** `VALUES` carries all pages. A reader filters with one dict
   lookup per record; pads and lights of pages not shown (the Step Seq) come free, and a page switch
   needs no resync beyond the snapshot. A writer-side filter would have to follow each reader's page.
3. **Text in display lists:** no format change. Format 1 carries all a vector replayer needs; the
   uniwidgets display-list node maps text per **word** (a run of bytes 0x21-0x7E) at the op's pen
   positions, families to installed faces with the theme font as the fallback.
4. **The grid model:** the reader computes it from the JSON (cells, spans, the Mini packing), with a
   pure-Python module from this repository (`zynlibs/anton/`) shared by zynthian-ui (its Qt Grid
   included) and the anton.lv2 bundle. `VIEW` stays byte-identical to `anton_page_view`;
   `layout_gen` tells the reader when to recompute.

## 9. Costs

Measured by the reader review on the Duet (MT8183, aarch64, Pi 4 class; Python 3.14):
- An idle poll (`gen_any` through `memoryview`): 0.2 µs (`struct`: about 1 µs).
- Copying the largest shipped page view (16.8 KB, step-seq Mini): 2.4 µs.
- Parsing it (`json.loads`): 0.69 ms; at the 20 ms publish limit at worst 3.5 % of a core, and only
  while the page changes.
- A command through the flock ring (the review's `ring.py`, three Python producers): about 1.5 µs
  median for lock and write; the consumer found the lock busy on 5 of 133 passes with two producers
  spinning flat out, and lost or duplicated no record.

## 10. Clarifications (protocol 1, the writer as built)

What the text above left open, as the plugin's writer (`plugins/lv2/shm_publisher.cpp`,
`shm_writer.cpp`) and the fake writer (`zynlibs/anton/anton_shm_writer.py`,
`anton_shm_fake.py`) do it. No format change; readers that followed §1-§6 need nothing new.

1. **When the files and the thread come (§1.3, §7):** at an instance's first `activate()` or
   state restore, where the runtime is made, not at instantiate: a host's scan (instantiate,
   cleanup) makes no files and starts no thread. The thread stops with the last instance's
   cleanup; the sweep of stale files still runs at every instantiate.
2. **Presence (§5.3):** a block is present while its `beat` was seen changing within the last
   second. A block seen for the first time, or one whose `owner_pid` changed (a claim), counts
   from its first beat after that: an owner change is not a beat. A reader is served up to one
   beat interval after it claims.
3. **The `WIDGETS` directory (§3.4, §5.3):** while blocks are present it holds the union of
   their sets (unchanged entries keep their place and frames; changed ones are reset). With no
   block present nothing is watched and the directory stays as it was, the entries with their
   last frames, until a present block's set changes it.
4. **Unknown commands (§6.3):** a `cmd` above 13 sets the error fields with `ANTON_ENOTIMPL`
   (-8) and the text `unknown command N`; cmd 0 is ignored.
5. **Command 13 with control 0:** `anton_request_paint` for each widget the writer watches
   (the library itself refuses control 0).
6. **What the error fields can say (§2.1, §6.2):** every command is the C call with
   `timeout_ms` 0, queued; only what the call checks before queueing fails (`ANTON_EINVAL`,
   `ANTON_ENOSOURCE`, `ANTON_EDEAD`, ...). A refusal by the firmware (`ANTON_EREFUSED`: no
   such control, no callback) is not reported: the library gives queued calls no result.
7. **An empty value id (§4.1):** a value event without one is published with `"value"`.
8. **`VIEW` and page switches (§3.2):** `VIEW` is published again on every `PAGE_SWITCHED`,
   also when it shows a page by its number (that page's `"knobs"` and `"overlay"` depend on
   which page is current); `layout_gen` moves for it only when `VIEW` follows the current page
   (the block's page 0, or no block present). (The 1.1 writer, as built, no longer does the
   former: §14.6 item 5.)
9. **`LOADING` (§2.1):** while a preset or state load runs, `PAGES`, `VIEW`, `DETAIL_VIEW` and
   the widget sets wait (1.1: and `PAGE_GENS` and `PAGE_VIEWS`, §11.2, §14.3); when it ends
   everything is published afresh with a new `layout_gen`.
10. **A page that does not exist:** a block asking for one is never served; the writer retries
    `anton_page_view` every 50 ms and `VIEW` keeps its last content (its prefix's `block` is
    not the asking block's).

And: the `page` of `VIEW`'s and `DETAIL_VIEW`'s prefix is always the real page id (the view's
`page.id`), never 0, also when the block asked for page 0.

# Protocol 1.1 additions (minor 1)

§11-§17 are protocol 1.1: additions only, every part announced by a `features` bit (§2.1). A 1.0
reader keeps working against a 1.1 writer, and a 1.1 reader against a 1.0 writer (§15).

The gap they close: **live views of pages no reader shows.** In-process, ANTON_VIEW_CHANGED tells
zynthian about every page (API 16, pushed within a pass since API 17): the Grid keeps every page's
view (`anton_page_view` of each page, re-read on its CHANGED), and a pad controller's lights and
the DrivenByMoss host pages follow pages that aren't shown (Step Seq's pads while the Notes page
is current; up to 6 pages at once in the Grid 4x2 layout). Protocol 1.0 publishes only `VIEW` (one
page, the first present reader's) and `DETAIL_VIEW` (`docs/lv2-plugin-plan.md` §6).

1.1 adds:
- **`PAGE_GENS`** (§11): a change generation per page, a page-list generation and a bulk
  generation, so a reader learns cheaply what changed;
- **the watch set** (§12, §13): each reader block names the pages it mirrors (`watch_pages`); the
  writer publishes the union, plus the current page and the open detail page, as **`PAGE_VIEWS`
  entries** in a pool, each double-buffered by §2.3's rules;
- **a view worker thread** (§14) that makes every page view (`VIEW`, `DETAIL_VIEW` and the
  entries), so the publisher never waits for one.

## 11. `PAGE_GENS`: what changed

### 11.1 The section
Section id **6** `PAGE_GENS`, announced by `features` bit 2. **Single-buffered**: buffer 0 is the
table, buffer 1's offset is 0 (as `VALUES`). Capacity 4096.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `n`: number of `page_gen` entries (32) |
| 4 | `u32` | `pages_gen`: incremented on every change of the page list (§11.2) |
| 8 | `u32` | `all_gen`: incremented with every all-pages bump (the bulk generation, §11.2) |
| 12 | `u32` | reserved (0) |
| 16 | `u32[n]` | `page_gen[p]` for page id `p`; entry 0 is the catch-all for page ids `>= n` |

The content length is `16 + 4 * n`. A reader takes `n` from the section (clamped so the table
fits the capacity), never a hard-coded 32. Page ids are 1-12 in shipped presets, detail pages
among them (step-seq's detail is page 5 on the Mk2, page 9 on the Mini), so 32 entries leave
room.

### 11.2 Writer (normative)

The publisher thread writes `PAGE_GENS` (§14.1). It drains `anton_read_view` (§7 step 3) and,
for the events of the pass:

- **`page_gen[p]` is incremented for every event that would republish `VIEW` if `VIEW` showed
  p**, that is when what `anton_page_view(slot, p)` returns may have changed:
  - CHANGED for p;
  - PAGE_SWITCHED: the previous and the new current page (their `"knobs"` and `"overlay"`
    depend on which page is current, §10.8);
  - OVERLAY: the current page and the detail page opened or closed;
  - ROW_CHANGED and SELECTION: the current page;
  - CONTROLS_CHANGED, the end of a load (`LOADING` clearing, §10.9) and a state restore: every
    page (an **all-pages bump**).
  Value changes alone don't count: they come through `VALUES`, for all pages.
- **An overflow of `anton_read_view`'s ring** (events lost, so their pages unknown) counts as an
  all-pages bump with `pages_gen`, as CONTROLS_CHANGED.
- **An all-pages bump** increments every `page_gen[0..n-1]` and then `all_gen`. A reader that
  sees `all_gen` move knows every page changed at once (a load, a restore, CONTROLS_CHANGED) and
  need not compare entries (§11.3, §13.5).
- **`pages_gen`** is incremented when the page list may have changed: CONTROLS_CHANGED (Lua
  shown, hid or renamed a page), the end of a load and a state restore. `PAGES` (§3.1) is
  republished in the same pass. (`PAGES`' own section `gen` also moves on a page switch, for
  `"current"`; `pages_gen` does not.) The writer doesn't compare contents: a CONTROLS_CHANGED
  that left the list as it was still moves it.
- A page id beyond the table increments entry 0.
- At most one increment per entry per pass. Each increment is a single aligned u32 store
  (release). After the pass's increments: the section's `gen` (once), then `gen_any` (fetch_add,
  §2.3). No buffer is reused, so the 20 ms rule doesn't apply; the section's `gen` moves at most
  once per pass (5 ms).
- **Order in the pass:** `PAGE_GENS` is published **before** `PAGES`, so a reader that sees a new
  `"current"` already sees that page's bump (§12.3).
- While `LOADING` is set nothing is bumped; the load's end is one all-pages bump.

### 11.3 Reader (normative)
- Load the section's `gen` g; if it equals the last remembered, skip. Otherwise copy the table,
  compare the entries with the reader's, and **remember g** (the value loaded before the copy,
  never one loaded after it): an increment during the copy moves `gen` again and is seen at the
  next poll, as §2.3's `gen_any`. Entries are single aligned words, so a copy can only mix old
  and new entries, which costs at most one extra refresh.
- Compare with `(a - b) mod 2^32`, as every generation.
- What it is for: with the watch set (§12) the reader gets watched pages' content as `PAGE_VIEWS`
  entries anyway, so `PAGE_GENS` is a **cheap "what changed" index** (one 144-byte copy: is my
  cached hidden page stale? did the page list change? was it a bulk change?) and, for every entry,
  a **staleness check**: an entry carries the `page_gen` it reflects (§13.2); an entry whose stamp
  differs from the table's is stale, and a republish follows while it is served (§13.3).

## 12. The watch set

### 12.1 The reader block field
Reader block (§5.2), offset **40**: `u32 watch_pages`, bit p for page id p (bits 1-31; **bit 0
is never set and ignored by the writer**). Written by the block's owner with one aligned store; no
seqlock (a torn or stale mask only publishes a page a pass early or late). It was reserved (0) in
protocol 1.0, so a 1.0 writer ignores it. A 1.1 reader writes it only when the state file's
`features` has bit 3 `PAGE_VIEWS` (§15).

There is **no bit for "the current page"**: the current page is always served (§12.2), so no
bit has to move with page switches. How a reader follows the current page: §12.3.

### 12.2 The served set (normative, writer)
Per slot, the writer publishes a `PAGE_VIEWS` entry (§13) for each page of the **served set**:
1. the source's current page (always, also with no block present: as `VIEW`);
2. the detail page open over it (while the overlay is not null, as `DETAIL_VIEW`);
3. each present block's `page` (§5.2) when not 0;
4. the union of the present blocks' `watch_pages` (presence as §5.3; a block that is not present
   watches nothing).

The pages `VIEW` and `DETAIL_VIEW` show are always in it (items 1-3), so one `anton_page_view`
call per page serves the entry and those sections (§14.1).

**Detail pages:** the open detail page is served **automatically**, with the current page,
while the overlay shows it. A detail page is also a page id like any other, so a reader may set
its bit to have it published while closed (a prefetch); the bit has no other meaning. Automatic
because an overlay only ever opens over the current page, which is always served: the writer
learns of it in the pass that drains OVERLAY and publishes the detail page right away (the
current page first, §14.3); a reader that had to set a bit after seeing the overlay would add a
reader tick and a writer pass to every detail opening, and couldn't know which detail page a
script opens before it opens.

A page leaving the served set keeps its entry and its last content for 10 s (a reader switching
back finds it; it is stale by its stamp until republished, §13.3), then the entry is released
(§13.4). A page that doesn't exist is never published (its `anton_page_view` fails; the worker
retries it no more often than every 50 ms while it is served, as §10.10).

### 12.3 Reader
- Set `watch_pages` to the pages the process mirrors (one attachment per process, §5.3: the
  union of its viewers' pages; a pad controller's mirrored pages; optionally the neighbours of
  the shown page for an instant switch). Leave out the current page and the open detail page:
  they are served anyway.
- Take the entries of the pages it shows or mirrors (§13.3); ignore the others.
- A display-only reader (no block, §1.1) can read every served entry, as it reads `VIEW`.
- **Following the current page** (normative): `PAGES`' `"current"` moves in the publisher's pass
  that drains PAGE_SWITCHED, before the worker has made a fresh view of the new current page, and
  that page's kept entry (above) may be stale. So a reader that follows the source's current page
  follows it by **`VIEW`'s prefix `page`**, not by `PAGES`' `"current"` alone: the worker
  publishes `VIEW` with the fresh view, after that page's entry (§14.1), so when `VIEW`'s page
  becomes q, entry q is already fresh and the reader never shows a stale kept entry.
  `"current"` is for navigation (which page the page list marks, where a "next page" starts).
  This holds while `VIEW` follows the current page: its prefix `block` is `0xFFFFFFFF`, or it is
  the reader's own block and that block's `page` is 0. A reader for which `VIEW` shows another block's page takes
  q from `"current"` and keeps showing the page it showed until entry q's stamp equals
  `page_gen[q]` (or for 1 s at most); `PAGE_GENS` is published before `PAGES` (§11.2), so the
  bump of q is already visible.
- **Read order** (normative): in a poll a reader copies **`PAGES` before `PAGE_GENS`**, the
  reverse of the writer's order (`PAGE_GENS` before `PAGES`, §11.2). The writer's order then
  guarantees that the table a reader holds is at least as new as the `"current"` it holds. A
  reader that copied `PAGE_GENS` first could take the old table, then a `PAGES` with the new
  `"current"` q published in between: the fallback above would compare entry q's kept, stale
  stamp with the old `page_gen[q]`, find them equal and call the entry fresh. The same holds for
  §13.5's fill completion (the pages `PAGES` lists against the table).

## 13. `PAGE_VIEWS`: page view entries

### 13.1 Why a pool and a directory
A section table entry has a fixed capacity (the table is static, §2.4), so one double-buffered
section per page id would reserve the maximum for every id: 32 x 2 x 256 KiB = 16 MiB of virtual
size per slot for pages of typically 10-20 KB. Instead the page views live in a **pool** laid out
by a **directory**, as `WIDGETS` (§3.4): each served page gets two buffers of a size class (§13.4)
in a pool that is never written except by publishes, so tmpfs allocates only what is published.

Section id **7** `PAGE_VIEWS`, announced by `features` bit 3, has three parts:
- the **directory**, a double-buffered section (§2.3; its `gen` moves on every re-layout):
  each page id's capacity and buffer offsets;
- the **entry states**, `33 x 32` bytes at a static offset: state 0 is the area's header, state
  p belongs to page id p (1-31), with its own `gen`, `active` and lengths, changing with every
  publish;
- the **pool**, from which each served page gets its two buffers.

Directory content (each directory buffer; 528 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | number of entries (32; entry p is page id p, entry 0 unused) |
| 4 | `u32` | offset of the entry states (static) |
| 8 | `u32` | offset of the pool (static) |
| 12 | `u32` | size of the pool (static) |
| 16 | 32 x 16 | entry p: `u32` page id (p, or 0 = no buffers), `u32` capacity of one buffer (0 = none), `u32` offset of buffer 0, `u32` offset of buffer 1 |

State 0, the area header (32 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `burst_done`: the `all_gen` (§11.1) of the last bulk change whose burst is complete (§13.5) |
| 4 | ... | reserved (0) |

State p, page id p (32 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | page id (p while the entry has buffers, 0 otherwise) |
| 4 | `u32` | `gen`: incremented after each publish, and on a reset (§13.4) |
| 8 | `u32` | `active` (0 or 1) |
| 12 | `u32` | length in buffer 0 |
| 16 | `u32` | length in buffer 1 |
| 20 | ... | reserved (0) |

A publish of page p's content moves state p's `gen`, then `gen_any`; the directory's section
`gen` moves only on a re-layout. So an idle poll still costs one read, and a reader that sees
`gen_any` move scans 31 state `gen` words besides the table's sections.

### 13.2 Content
The same 16-byte prefix as `VIEW` with the last word redefined, then the JSON of
`anton_page_view(slot, p)`, byte-identical to the in-process call. The length counts the prefix.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `values_at`: `VALUES`' `gen` when the snapshot was taken (§4.3) |
| 4 | `u32` | `layout_gen`: page p's, moving as `VIEW`'s (§3.2) for page p: when a layout event for p (PAGE_SWITCHED, CONTROLS_CHANGED, OVERLAY, ROW_CHANGED; §11.2's attribution) was merged into this publish, or after a load or restore. The writer keeps it **per page id**, counting layout events of every page whether served or not; a reset, move or release of the entry alone **never** moves it (§13.4) |
| 8 | `u32` | `page`: p (the real page id, never 0) |
| 12 | `u32` | `page_gen`: `page_gen[p]` (§11.1) as the worker read it **before** it called `anton_page_view` |

`page_gen` is read before the call: an event drained after that read is either already in this
content (its bump then only costs one redundant refresh) or comes after it (and the stamp then
differs from the table, so the reader knows the entry is stale). The reader stores the stamp,
never a later table read.

`values_at` is the `VALUES` `gen` loaded (acquire) by the worker before it calls
`anton_page_view`. It is a true lower bound, although the publisher fills `VALUES` concurrently:
every record below it was published before the call, so its change is in the snapshot; records
from `values_at` on, also those drained after the call, are newer or the same and are re-applied
on top (§4.3). The same holds for `VIEW` and `DETAIL_VIEW` made by the worker.

### 13.3 Reader (normative)
Take the directory as a double buffer (§2.3); call `d.seen` the `gen` of the directory content
the reader holds. For page p with directory capacity c > 0 and offsets o0, o1:
1. load state p's `gen`; if it equals the last remembered for p, skip;
2. check state p's page id is p; load `active` and the length (clamped to c); copy from the
   directory's offset;
3. re-load state p's `gen` and the directory section's `gen`. The copy is valid only if state
   p's `gen` is unchanged **and** the directory's `gen` **equals the gen of the directory whose
   offsets were used** (`d.seen`), not merely "unchanged since step 1" (a reader whose last
   directory take was dropped still holds older offsets, which another entry may own 20 ms after
   a re-layout). Otherwise drop the copy and take it at the next poll;
4. length 0 means no content yet (a fresh or reset entry): keep showing the last;
5. otherwise take it as a `VIEW` snapshot: the values from its JSON, then the `VALUES` rewind of
   §4.3 with its `values_at`; `layout_gen` as §3.2 (unchanged: diff the controls by id; changed:
   rebuild). **An entry whose stamp (`page_gen`) differs from `page_gen[p]` in `PAGE_GENS` is
   stale: show it; a republish follows while p is served.** (This is how a display-only reader,
   which can't see the served set, tells a kept entry of an unserved page.)

Never cache the offsets across a directory change. Every offset and capacity from the directory is
untrusted (§2.4): ignore an entry whose buffers leave the pool or overlap each other. A C reader
uses acquire loads and a fence before the re-check, as §2.3. After a release the reader sees
capacity 0 or page id 0 and keeps its last content.

**Values of hidden watched pages after a lap.** A reader whose `VALUES` cursor was lapped resumes
at `gen - 384` (§4.3); values whose records it skipped come back with the next snapshot. For
hidden watched pages the writer refreshes the snapshot as it does `VIEW`'s (§14.3, priority 5):
at most once a second per page while values of that page change. So a lapped reader is repaired
within about a second on every page it watches, as on the shown page. A reader applies
`values_at` per protocol 1 for each entry; a late snapshot's rewind is safe there too (§4.3:
lapped again, it resumes inside the ring).

### 13.4 Pool, size classes and the budget (normative, writer)
- **Two size classes** (one buffer): **small, 64 KiB**, and **large, 256 KiB** (`VIEW`'s
  capacity; a larger content couldn't be published as `VIEW` either: it isn't published, and the
  plugin logs it, as §2.3).
- **The pool** is cut into fixed slots per class: **12 large slots** (2 x 256 KiB each) and
  **20 small slots** (2 x 64 KiB each): `2 x (12 x 256 KiB + 20 x 64 KiB)` = **8,912,896 bytes**
  (8.5 MiB) per slot. A slot's two buffers are at fixed offsets in the pool.
- **Assignment:** a page that enters the served set gets a free slot: a small one when its
  content is at most 32 KiB (half a small buffer, room to grow), else a large one. With no small
  slot free it takes a free large slot. (A writer that assigns before it has the content
  chooses by the last known size: §14.6 item 3.) A page that can't get one (more than 12 pages above
  32 KiB, which no preset has) gets capacity 0 and the plugin logs it.
- **No compaction.** An entry moves only when **it** changes class (its content outgrows its
  small buffer: it moves to a large slot) or is released; never because another entry moved, and
  a capacity never shrinks before a release.
- **The budget for "all pages watched":** 32 slots for page ids 1-31, of which any 12 may be
  large. A shipped preset has page ids 1-12, its detail pages among them, on the Mk2 and the Mini
  alike: **every watch set of every shipped preset always fits**, even with every page large.
  Shipped page views are at most ~17 KB (step-seq Mini page 7: small) and a detail page with Lua
  widgets ~60 KB (large). A reader never has to wonder whether its watch set fits.
- **Lazy, sparse pool:** the writer lays the pool out lazily and **never** writes pool bytes
  except as the content of a publish: no memset or initialisation at creation (§1.3), at an
  assignment, a reset or a release. tmpfs then allocates only the pages written: an instance with
  three watched pages costs a few hundred KB at most (2 x 64 KiB per page if filled, typically
  2 x 10-20 KB), not 8.5 MiB.
- **Releasing:** an entry whose page has not been in the served set for 10 s is released at the
  next re-layout (capacity 0, page id 0 in its state). A re-layout for a release alone may wait
  until one is needed for an assignment or a move.
- **Re-layout steps** (as §3.4's): compute the new layout; reset each changed entry's state (page
  id, lengths 0, `active` 0, `gen` + 1); publish the new directory (§2.3); only then publish
  content into the changed entries, and **never into a region that belonged to another entry, or
  to this entry at other offsets, less than 20 ms after that directory publish**. A reset entry
  is republished with priority (§14.3). **A reset or move alone never moves `layout_gen`** (it is
  kept per page id and moves only when that page's layout really changed, §13.2), so the reader
  doesn't rebuild a page whose layout didn't change.
- Per publish of page p: the §2.3 steps on state p (inactive buffer, length, `active`, state p's
  `gen`, then `gen_any`), with the 20 ms rule per entry.

Virtual size of a 1.1 state file: about 23.5 MB (§2.2). Resident: what was written; typically
2 x 10-20 KB per served page (12 pages: under 0.5 MB).

### 13.5 Bursts and completion
**Bulk changes.** After a load, a restore or CONTROLS_CHANGED every served page changes at once
(`all_gen` moves, §11.2). The worker republishes them in priority order (§14.3, the current page
first) and, **when every page of the served set (as it is at that moment) has been published from
a `page_gen` stamp taken after that all-pages bump** (or has failed: a page that doesn't exist
counts as done), stores `burst_done = all_gen` (release), then `gen_any`. The writer never stores
a `burst_done` newer than `all_gen`. A page added to the served set during the burst is part of
it and can delay completion; the reader's 1 s cap bounds that.

Reader (normative): with `seen` the `all_gen` it saw, a burst is in progress while
`(burst_done - seen) mod 2^32 >= 2^31` (that is, until `(burst_done - seen) mod 2^32 < 2^31`).
Meanwhile it takes the entries as they come; **the shown page rebuilds as soon as its entry
arrives** (it comes first). A reader that **builds from several pages** (a grid model over
pages, pad mirrors) rebuilds that **once**, when the burst completes or after 1 s, whichever
comes first. A further bulk change during the burst moves `all_gen` again; the reader then waits
for that one.

**Completion without a bulk change** (reader, normative). A watch-all initial build, or a UI
coming back after its entries were released (§12.2), fills many pages with no `all_gen` move, so
`burst_done` says nothing. Such a fill is complete when **every watched page that `PAGES` lists
has content (length > 0) whose stamp equals `page_gen[p]`**, or after 1 s. No writer change.

"Complete" (a reader's `settled`) means **every watched page has fresh content by its stamp**,
not "every watched page was published again". A kept entry (§12.2) whose stamp equals
`page_gen[p]` is valid content, as is what the reader kept of a released entry with such a stamp
(§13.3); so a fill after a hidden spell can be complete at once, and only the pages that changed
meanwhile wait for their publish. (`PAGES` and `PAGE_GENS` in the order of §12.3.)

### 13.6 Reader guidance (informative)
At idle the worker publishes about one page a millisecond, so a watch-all fill lands within one
Tk tick (given the writer assigns the new entries in one re-layout: §14.6 item 4). Parsing it costs on the Duet ~3.8 ms for the 9 step-seq Mini pages and ~8 ms for 12 Mk2
pages plus a ~60 KB Lua detail page (~2.5 ms alone), on top of the shown page's rebuild in the
same tick: it fits a 32 ms tick but is a visible hitch. So:
- copy every changed entry at once (microseconds) and keep the raw bytes with their `values_at`;
- parse the current (shown) page at once, the hidden ones lazily (when needed) or at most ~2 per
  tick;
- apply each entry's `values_at` rewind (§4.3) when it is parsed, not when it was copied; a lap
  meanwhile is repaired by the per-page refresh (§13.3).

Reader costs (plugin-widgets' review, `bench11.py`; Duet scaled from x86_64 by protocol 1's
`json.loads` ratio, ~4.7):

| Operation | Duet |
| --- | --- |
| `PAGE_GENS` table copy and compare (32 entries) | ~5 µs |
| copying a 9.2 KB page view | ~1 µs |
| parsing a 9.2 KB page view | ~0.35 ms |
| parsing the 16.8 KB step-seq Mini page 7 | 0.69 ms (measured, §9) |
| parsing all 9 step-seq Mini pages (94 KB), a burst | ~3.8 ms |
| parsing 12 Mk2 pages and a ~60 KB Lua detail page | ~8 ms |

Watching the two other Steps pages of the Step Seq at 8 steps a second costs a reader about
5 ms of CPU a second. A reader that watches all pages while a sequencer runs (every served page
refreshed once a second, §14.3) parses ~5-8 ms a second.

### 13.7 Sketch: taking an entry (Python)

```python
def poll_pages(self):                                 # after the sections, in poll()
    d = self.pv_dir                                   # the directory, taken as a double buffer
    for p in self.wanted:                             # pages shown or mirrored
        cap, off = d.cap[p], d.off[p]
        if not cap:
            continue
        st = self.pv_states + 32 * p
        g = self.w[st // 4 + 1]
        if g == self.pv_seen.get(p):
            continue
        if self.w[st // 4] != p:
            continue
        a = self.w[st // 4 + 2] & 1
        n = min(self.w[st // 4 + 3 + a], cap)
        data = self.mm[off[a]:off[a] + n]
        if self.w[st // 4 + 1] != g or self.w[d.gen_w] != d.seen:
            continue                                  # republished, or not the directory whose offsets we used
        self.pv_seen[p] = g
        if n >= 16:
            self.pv_raw[p] = data                     # parsed now (shown page) or lazily (§13.6):
                                                      # values, rewind(values_at), layout_gen, stamp
```

## 14. The 1.1 writer: threads, scheduling, latency

### 14.1 Threads and who writes what (normative)
A 1.1 writer has two threads per process, both refcounted with the runtime (started by the first
instance's activate or restore, §10.1; stopped and joined by the last instance's cleanup, the
worker before the publisher):

| Thread | Writes | Calls into libanton |
| --- | --- | --- |
| **publisher** (§7) | the header fields, `PAGES`, `VALUES`, `PAGE_GENS`, `WIDGETS` and its entry states and pool; the `.cmd` file's `read_index` | the command calls (timeout 0), `anton_read_values`, `anton_read_view` (still their only caller), `anton_pages`, `anton_widget_*` |
| **view worker** | `VIEW`, `DETAIL_VIEW`, `PAGE_VIEWS`: the directory, the entry states (`burst_done` included), the pool | `anton_page_view`: **every call of it** in the process |

- **All `anton_page_view` calls are on the worker.** The publisher drains the event rings and the
  command rings, publishes `VALUES`, `PAGES`, `PAGE_GENS`, the widget frames and the header
  fields, and hands the page work to the worker; it never waits for a page view.
- **One call per page serves all its sections:** the worker's call for page p publishes the
  content into p's `PAGE_VIEWS` entry first, then into `VIEW` if `VIEW` shows p (with `VIEW`'s
  prefix and `layout_gen`, §3.2), then into `DETAIL_VIEW` if p is the detail page `VIEW`'s
  overlay shows (§3.3). The worker calls for p only when each of those targets may be written
  (§2.3's 20 ms rule); otherwise p stays dirty this round. When the overlay closes the worker
  publishes `DETAIL_VIEW` with length 0. `VIEW`'s once-a-second refresh while values change
  (§3.2) is the value refresh of its page (§14.3, priority 5).
- **Each section has exactly one writing thread.** The only word both write is `gen_any`: every
  increment of it is an atomic fetch_add (§2.3).
- The worker gets its work from the publisher through writer-private state under a mutex held for
  microseconds and **never across a call into libanton** (by either thread): per slot the served
  set, the current page, the open detail page, the page `VIEW` shows and the block it follows
  (§3.2), the per-page layout flags (§13.2) and the slots' `LOADING`. The dirty pages it derives
  itself: page p of a slot is **dirty** while p is served and `page_gen[p]` differs from the stamp
  of p's last publish, or `all_gen` from the one the entry saw, or the entry was reset, or `VIEW`
  or `DETAIL_VIEW` changed to p, or the value refresh (§14.3) is due.
- The publisher wakes the worker (a condition variable or an eventfd) after a pass that bumped a
  `page_gen` or changed a served set or `VIEW`'s page; the worker also wakes every 20 ms while
  dirty pages wait for their 20 ms rule or a retry.
- **An instance's cleanup** removes the instance from the publisher's list and from the worker's
  (each under its mutex), and waits until the worker is not in a call for that slot, before it
  unlinks its files.
- `anton_page_view` is thread-safe (`include/anton.h`); the worker's calls queue to the firmware
  thread. Their timeout is 150 ms; a timed-out call delays only the worker (that slot is retried
  after 50 ms), never the publisher's pass, so the heartbeat, `VALUES`, `PAGES` and the frames of
  every slot keep their pace.

### 14.2 Why a worker
`anton_page_view` waits for the firmware thread: about 1 ms when it is idle, tens of ms under
load (a load, heavy Lua), which is exactly when a bulk change makes every served page dirty. Done
in the publisher's pass, 12 page views of a slot after a load (and as many for each other slot in
a multi-instance host) would hold up the values, the frames and the heartbeat of every slot in
the process. The worker takes that waiting out of the pass, `VIEW`'s and `DETAIL_VIEW`'s
included: they show pages that are served anyway, so moving them costs no extra call, and the
publisher's pass no longer has a page-view budget at all.

### 14.3 Scheduling (normative, worker)
- **Fair across slots:** the worker goes round-robin over the slots, one `anton_page_view` per
  slot per round, so a slot with a burst can't starve the others.
- **Per slot, the dirty page with the highest priority first:**
  1. the source's current page, then the page `VIEW` shows if it is another;
  2. the open detail page (`DETAIL_VIEW`'s);
  3. pages dirty by their own events (§11.2: CHANGED, the pages of a switch or an overlay);
  4. pages dirty only through an all-pages bump, newly served pages and reset entries (lowest
     page id first);
  5. value refreshes: a served page whose controls had value events since its snapshot (the
     writer knows each control's page from the views it published; when it doesn't, any value
     event of the slot counts), **at most once a second per page**.
- A page published less than 20 ms ago is skipped this round and stays dirty (its next publish
  merges what came in between).
- **Bounded:** a slot's dirty set is a 32-bit mask over its served pages; nothing queues beyond
  it. A page dirty again before its publish is still one publish.
- **`LOADING`:** while a slot's `LOADING` is set, the worker publishes nothing for it; dirty
  marks stay in the mask. The load's end is an all-pages bump (§11.2), and the burst of §13.5
  follows, the current page first.

### 14.4 Latency
A change on a hidden, watched page (a Step Seq pad recoloured while Notes shows) reaches a
watching reader within **one writer pass + the worker's `anton_page_view` + one reader tick**:
the publisher drains the CHANGED and bumps `page_gen` within its 5 ms pass, the worker (woken at
once) takes the page view (~1 ms idle, tens of ms under load, plus any higher-priority pages of
the same slot ahead of it) and publishes, and the reader sees it at its next tick (Tk 32 ms, Qt
50 ms at most): typically ~10-60 ms, the same as `VIEW`. The first draft's fetch-on-change needed
two reader ticks and a request round trip (~40-110 ms; a mirrored Step Seq playhead at 120 BPM in
16ths, a step every 125 ms, would have lagged nearly a step).

### 14.5 Sketch: the worker (C)

```c
/* one round: one page per slot, round-robin; called while any slot has dirty pages */
static void worker_round(struct worker *w, uint64_t now) {
    for (int k = 0; k < w->nslots; k++) {
        struct wslot *s = w->slot[(w->next + k) % w->nslots];
        struct served sv;
        lock(&w->mu); sv = s->served; unlock(&w->mu);       /* snapshot, microseconds */
        if (sv.loading || now < s->retry_at) continue;
        int p = pick_dirty(s, &sv, now);                    /* §14.3 priorities; every target past 20 ms */
        if (p < 0) { maybe_burst_done(s, &sv); continue; }  /* §13.5 */
        uint32_t ag = load_acq(&s->page_gens->all_gen);    /* all_gen first (§14.6 item 1) */
        uint32_t pg = load_acq(&s->page_gens->page_gen[p]); /* the stamp, before the call */
        uint32_t va = load_acq(&s->values_ent->gen);        /* values_at */
        char *json = NULL;
        int r = anton_page_view(w->rt, s->slot, p, &json, 150);
        if (r == ANTON_OK && json) {
            publish_page(s, &sv, p, va, pg, ag, json, now); /* entry p (moved first if it outgrew
                                                               its class, §13.4), then VIEW and
                                                               DETAIL_VIEW if they show p */
        } else if (r == ANTON_ETIMEDOUT) {
            s->retry_at = now + 50 * MS;
        } else {
            mark_failed(s, p, pg, ag, now);                 /* retried after 50 ms while served */
        }
        anton_free(json);
    }
    w->next = (w->next + 1) % w->nslots;
}
```

### 14.6 Clarifications (the 1.1 writer as built)

What §11-§14 left open or got wrong, as the plugin's 1.1 writer (`plugins/lv2/shm_publisher.cpp`,
`shm_writer.cpp`; `docs/lv2-plugin-plan.md` §11) does it. No format change; a reader that
followed §11-§13 needs nothing new.

1. **The worker reads `all_gen` before `page_gen[p]`** (§14.5's sketch had them the other way
   round). An all-pages bump stores every `page_gen` and then `all_gen` (§11.2), so a worker
   that loads `all_gen` first (acquire) and sees the new value also sees the new `page_gen[p]`.
   Loaded the other way, a bump between the two loads pairs the old `page_gen[p]` with the new
   `all_gen`: the publish counts as made after the bump (it isn't dirty again, and §13.5's
   `burst_done` may come too early) while its stamp is from before it.
2. **An overflow of `anton_read_view`'s ring** is an all-pages bump with `pages_gen` (§11.2):
   the lost events' pages are unknown.
3. **The size class (§13.4)** is chosen when the entry is assigned, which (item 4) is before the
   worker has its content: by the page's last known size (unknown: small). A fresh small entry
   (never published) whose first content is above 32 KiB moves to a large slot: one more reset
   and directory publish, no `layout_gen` change (§13.2).
4. **Assignments are batched:** the pages newly in the served set get their entries in one
   re-layout. Without that, the directory's 20 ms rule (§2.3) allows one new entry per 20 ms and
   a watch-all fill of 8 new entries took ~170 ms on x86_64 instead of 7.4 ms; §13.6's "within one Tk tick" depends on it.
5. **`VIEW` and page switches (§10.8 vs §11.2):** a `VIEW` that shows a page by its number is no
   longer published again on every PAGE_SWITCHED, only when its page is bumped (§11.2's
   attribution: a switch bumps the previous and the new current page). ROW_CHANGED moves
   `VIEW`'s `layout_gen` only when `VIEW` shows the current page.
6. **After a load** (or a restore, or an overflow, item 2) the current page is unknown until
   `anton_pages` answers (a load gives no PAGE_SWITCHED); the worker stores `burst_done` (§13.5)
   only once it is known.
7. **A page that doesn't exist** (its `anton_page_view` fails) counts as done (§13.5) and is
   tried again only after its next bump (`VIEW`'s and `DETAIL_VIEW`'s page: every 50 ms,
   §10.10). Watch bits for page ids that `PAGES` doesn't list are ignored (not served).
8. **`PAGE_GENS` is created with section `gen` 1** (the table all zeros), so a reader takes it at
   its first poll as any published section.

## 15. Compatibility (1.0 and 1.1)

- **Header:** minor version 1. `features` (§2.1): bit 2 `PAGE_GENS` (§11), bit 3 `PAGE_VIEWS`
  (§12-§14: the watch set, `PAGE_VIEWS` and its worker). Bit 1 keeps its meaning. A 1.1 writer
  **must** set bits 2 and 3 together.
- **`.cmd` header** minor 1; a 1.1 reader's block says `reader_minor` 1. The writer must not rely
  on `reader_minor`: a 1.0 reader's block simply has `watch_pages` 0.
- **1.0 reader, 1.1 writer:** works. `VIEW`, `DETAIL_VIEW` and everything else of protocol 1.0
  are published as before (`VIEW` keeps following the first present reader, §3.2; now made by the
  worker). The reader never writes offset 40 (it is reserved and zero) and skips the section ids
  6 and 7.
- **1.1 reader, 1.0 writer:** without `features` bit 3 the reader uses protocol 1.0 (its block's
  `page`, `VIEW`) and never writes `watch_pages`; without bit 2 it has no `PAGE_GENS`. A 1.0
  writer would ignore the mask anyway (reserved space).
- **`VIEW_PER_READER` (bit 0) is superseded.** A reader that wants its own page served sets its
  block's `page` (served, §12.2) or watches it and takes that page's `PAGE_VIEWS` entry. No writer
  sets bit 0; readers need not implement it. `VIEW` itself stays, unchanged, for 1.0 readers.
- **Reader note:** a reader **must** skip a section id it doesn't know **before** validating the
  entry's buffers (§2.2, §2.4). The 1.0 reader `zynlibs/anton/anton_shm.py` (`_read_table`)
  checks the offsets first and so would log "section 6/0: buffers outside the file, ignored" at
  every attach against a 1.1 writer (buffer 1's offset 0 is below the table's end); harmless but
  to be fixed with the 1.1 reader.

## 16. Tests (informative)

The fake writer (`zynlibs/anton/anton_shm_writer.py`, `anton_shm_fake.py`) gets the 1.1
features as options (`page_gens=`, `page_views=`, as it has `view_per_reader=`), so
`tests/shm_reader_test.py` covers every combination: a 1.1 reader against a 1.0 writer (no mask
written, no new section expected), a 1.0 reader against a 1.1 writer (sections 6 and 7 skipped,
no warning), and 1.1 against 1.1, with the `_after_copy` hook for the interleavings: a
`PAGE_GENS` increment during the table copy (§11.3), a re-layout during an entry copy, also after
a dropped directory take (§13.3), an entry republished during the copy, a burst with a second
bulk change in it (§13.5), a watch-all fill without a bulk change (§13.5), a page switch with a
stale kept entry (§12.3), a lapped `VALUES` cursor with a late hidden-page snapshot (§13.3).
`tests/shm_reader_test.py --writer real` runs the same tests against the plugin's writer
(`plugins/lv2/shm_writer.cpp` through its test C interface, `tests/shm_real_writer.py`), 1.1
included; only `PAGE_GENS` alone is skipped (the plugin sets bits 2 and 3 together).

## 17. To measure on the Duet during implementation

**Measured on x86_64** (a stand-in for the Duet; **the Duet runs are still to do**):
- **Page view sizes** (plugin-widgets, every preset): the largest shipped page view 25,132 bytes
  (Step Seq mk2 page 4: small, §13.4), 46,766 bytes overall (CARTESIAN 1.0 mk2: large); detail
  pages at most 7.2 KB; at most 9 pages per preset.
- **`anton_page_view`** (plugin-widgets): median 0.22-0.24 ms, max 1.4 ms on an idle firmware
  thread.
- **Reader** (plugin-widgets, `zynlibs/anton/anton_shm.py`): an idle poll 1.5 µs; parsing the
  16.8 KB Step Seq Mini page 7 0.21 ms, all 9 Mini pages 1.06 ms; a watch-all fill from writing
  `watch_pages` to `settled` 9.2 ms.
- **Writer** (`ANTON_SHM_STATS`, `docs/lv2-plugin-plan.md` §11): `burst_done` ~2.5 ms after the
  all-pages bump of a load of the 9-page Mini Step Seq (9 page views, queue depth 9); with the
  shipped presets the value refresh load while a sequencer runs is zero (their playheads are
  widget frames and their modulation makes no value events).

Still to measure on the Duet:

1. **The per-page value refresh load (§14.3, priority 5):** the writer maps controls to pages
   from the views it published; whether the fallback (any value event of the slot refreshes
   every served page once a second, up to 12 page views a second per slot with a sequencer
   running) is acceptable on the firmware thread.
2. **The worker's queue depth after an `all_gen` burst** on a 12-page Mini preset: how long until
   `burst_done`, and how far the slot's other work waits behind it.
3. (From the drafts) the 10 s release delay and the size classes are estimates from the shipped
   presets (~17 KB pages, ~60 KB Lua detail pages); to be confirmed against the largest Lua detail
   page once the writer logs capacities. (On x86_64, above: detail pages at most 7.2 KB, the
   largest page 46,766 bytes.)

## Appendix A. The 1.1 drafts: what was dropped, how the reviews were taken

Drafted in `docs/lv2-shm-protocol-1.1.md`: revision 1 (110ea83, zynthian-host) proposed
`PAGE_GENS` with fetch-on-change and a request/reply channel; revision 2 (4a28d6c) replaced
fetch-on-change by the watch set and dropped request/reply; this version applies the reviews of
revision 2.

### A.1 Dropped from the first draft

- **Request/reply (revision 1's B)**: the `REPLY` flag, commands 32-34 (`PAGE_VIEW`, `PAGES`,
  `STATS`), the `REPLIES` ring and its payload arena, and `REPLY` on commands 1-13. Reasons:
  - its arena check was unsound: the payload was written before `arena_pos` moved, so a
    half-overwritten payload passed the check (plugin-widgets' G1, modelled in `arena.py`), and
    the arena had no reuse floor: four maximal payloads in one pass rewrote it within 5 ms,
    against protocol 1's 20 ms rule (G2);
  - `flags` bit 15 is not free: command 4 passes `flags` to `anton_turn_pot` (`ANTON_POT_*`) and
    command 11 uses it as the pot, so a 1.0 writer would pass the bit into the library (G4);
  - commands waiting 100 ms in the publisher thread stall every slot's values, frames and
    heartbeat, and ETIMEDOUT can't say whether the command failed (G3);
  - the replies aren't needed: `anton_detail_close`'s outcome is known beforehand from the
    overlay (as the in-process Grid and `anton.h` do it, timeout 0); `PAGES` is already a
    section (and `pages_gen` now says when the list changed); `STATS` is shown by no UI, and
    the page views come through the watch set.
  So G1-G6 (arena, flag, request ids, the reply ring's size) and G11-G12's request parts are moot;
  G11's scheduling is answered for the worker (§14.3), G15 (`STATS`) is dropped (if a diagnostics
  page ever wants it: a section of the slot's own entry at most once a second while a block
  asks, never the runtime's whole `anton_stats`).
- **Fetch-on-change** (revision 1's A.3 with `PAGE_VIEW` requests): replaced by the watch set
  (plugin-widgets' §E.1): one reader tick instead of two plus a round trip, one `anton_page_view`
  per page for all readers instead of one per asking reader, served to display-only readers too,
  and protocol 1's proven double-buffer rules instead of request bookkeeping.
- Section id 7 and `features` bit 3 meant `REPLIES` and `REQUESTS` in revision 1; nothing was
  built, and they are reassigned to `PAGE_VIEWS`.
- **Compaction of the pool** (revision 2's C.4): an entry's capacity `max(64 KiB, 2 x` its
  content`)` and a re-layout that could move any entry, resetting it and moving its `layout_gen`;
  one page's growth made the reader rebuild every moved page, the shown one included. Replaced
  by the two size classes (§13.4, R3).
- **`VIEW` and `DETAIL_VIEW` in the publisher** (revision 2's open point 1): settled, all page
  views on the worker (§14.1).

### A.2 How the review points were taken

Revision 1 (plugin-widgets G1-G16, anton-zynthian, electra-engine):
- plugin-widgets G1-G6, G12: moot (A.1). G7: the stamp in the prefix, read before the call
  (§13.2). G8: the bump rule (§11.2). G9: the per-page value refresh (§13.3, §14.3). G10: §11.3.
  G11: §14.3. G13: §15 and §2.2 (single-buffered ids, the reader note). G14: §16. G15: dropped.
  G16: `n` from the section (§11.1).
- anton-zynthian: the view worker (§14.1-§14.2); the pool instead of fixed buffers (§13.4); the
  bulk generation `all_gen` (§11.1).
- electra-engine: `pages_gen` with `PAGES` republished (§11.2); the budget for all pages watched
  (§13.4); bursts current page first, and `burst_done` so a reader rebuilds once (§13.5).

Revision 2 (plugin-widgets R1-R8, anton-zynthian):
- R1, `gen_any` by fetch_add: §2.3 (every increment, any thread; the note on the v1 writer as
  built), §7's sketch, §14.1.
- R2, the directory re-check against the directory whose offsets were used: §13.3 step 3, and
  §3.4 for `WIDGETS` (the same wording).
- R3, no compaction: two size classes with per-class slots, an entry moves only when it changes
  class or is released, `layout_gen` per page id and never moved by a reset or move (§13.2,
  §13.4).
- R4, completion without a bulk change: §13.5.
- R5, the `burst_done` comparison, "every served page" as the served set at completion, "rebuild
  once" for readers that build from several pages: §13.5.
- R6, a stale entry by its stamp; bits 2 and 3 set together: §13.3 step 5, §2.1, §15.
- R7, following the current page by `VIEW`'s prefix page, `PAGES.current` for navigation: §12.3
  (with `PAGE_GENS` published before `PAGES`, §11.2, for readers `VIEW` doesn't follow).
- R8, the reader's lazy parsing and the Duet costs: §13.6 (informative).
- anton-zynthian: all `anton_page_view` calls on the view worker, `VIEW` and `DETAIL_VIEW`
  included (§7, §14.1; settles open point 1); the lazy, sparse pool (§13.4, §1.3).
- Open point 3 of revision 2 (the value refresh by page): kept as a measurement (§17).
