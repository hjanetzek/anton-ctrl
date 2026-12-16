# The Anton plugin's UI over shared memory (protocol 1)

Status: **protocol 1, final for implementation (2026-12-16).** zynthian-host wrote the draft
(acdf75a); it incorporates two reviews, both accepted: plugin-widgets as the reader side
(findings F1-F14, the flock command ring, the answers to the draft's open points; experiments on
x86_64 and the Duet, aarch64) and anton-zynthian as the plan's author (the publisher thread, buffer
alternation, display-only readers, the memory-ordering note). Part of P2 of
`docs/lv2-plugin-plan.md` §3. Built: the reader (`zynlibs/anton/anton_shm.py`) and the
plugin's writer (`plugins/lv2/shm_writer.cpp`, `shm_publisher.cpp`; `docs/lv2-plugin-plan.md`
§10).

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
   **instance nonce** (a random u64 from `getrandom`, the same in both files);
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
| 6 | `u16` | minor version: 0 (additions only: new sections, fields in reserved space) |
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

`features` bits (a reader tests the bit it needs rather than the minor version):
- bit 0 `VIEW_PER_READER`: one `VIEW`/`DETAIL_VIEW` pair per reader block (§3.2); **not set by the
  v1 writer**;
- bit 1 `BITMAP_ONLY`: the writer honours caps bit 1 (§5.2); not set by the v1 writer (it needs a
  per-watch bitmap option in libanton, which API 17 hasn't).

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
directory, §3.4). A reader skips an id it doesn't know.

The v1 writer's table: `PAGES`, `VIEW` (index 0), `DETAIL_VIEW` (index 0), `VALUES`, `WIDGETS`.
With `VIEW_PER_READER` the table has a `VIEW` and a `DETAIL_VIEW` for each index 0-3.

Informative sizes of the v1 writer (only the table is normative): header and table in the first
4096 bytes; `PAGES` 2 x 64 KiB; `VIEW` and `DETAIL_VIEW` 2 x 256 KiB each; `VALUES` 512 x 128 bytes
= 64 KiB; the `WIDGETS` directory 2 x 4 KiB and its entry states 4 KiB; the widget pool 13,303,808
bytes (§3.4). About 14.6 MB of virtual size; tmpfs allocates only the pages written.

### 2.3 Double-buffered sections

**Writer** (normative; one thread in the plugin, §7):
1. write the new content into the buffer that is **not** `active`, and that buffer's length;
2. store `active` = that buffer (release);
3. increment the section's `gen` (release), then `gen_any` (release).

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
- **v1 (built first): one `VIEW` follows the first present reader**: the page of the
  lowest-numbered present reader block (§5.3), 0 there meaning the source's current page; with no
  reader present, the source's current page. Other readers see that page. **A reader is served iff the
  prefix's `block` equals its block index** (comparing pages is ambiguous, since page 0 means the
  current page); one that isn't served can say so.
- **With `VIEW_PER_READER`** (a later writer; readers must handle both): one `VIEW` (and
  `DETAIL_VIEW`) per reader block, `index` = the block; published only while that block is present.
  Two blocks on the same page may share one `anton_page_view` call. A reader takes the entries whose
  `index` is its block. Index 0 is always published: the lowest present block's page, else (no block
  present) the source's current page; display-only readers and readers without a block take index 0.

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
the directory section's `gen`: if either moved, drop the copy. Never cache the offsets across a
directory change. Length 0 means no frame yet: keep showing the last.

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
before it calls `anton_page_view`, so `values_at` is a true lower bound.

At attach: `r` = `gen`, then take the snapshot (which rewinds `r` as above).

## 5. Reader blocks (in the `.cmd` file)

### 5.1 The `.cmd` file

Header (64 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u8[4]` | magic `"ANTC"` |
| 4 | `u16` | major 1 |
| 6 | `u16` | minor 0 |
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
| 28 | `u32` | `reader_minor` (0) |
| 32 | `u32` | `caps` |
| 36 | `u32` | `widget_rate`: frames per second this reader wants at most (0 = the default, 30) |
| 40 | ... | reserved (0) |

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
     `DETAIL_VIEW` with `values_at` = the `VALUES` `gen` after step 2, then `anton_page_view`;
  6. publish new widget frames (`anton_widget_frame`) at the readers' rate;
  7. update `status`, `readers_present`, the error fields; increment `writer_beat` (at least every
     250 ms).

### Sketch: the writer (C)

```c
/* double-buffered section; the caller defers unless now - s->last_ns >= 20 ms */
static void publish(struct sec *s, const void *c, uint32_t n, uint64_t now_ns) {
    uint32_t b = s->active ^ 1;                      /* never the active buffer */
    memcpy(file + s->off[b], c, n);
    __atomic_store_n(&s->ent->len[b], n, __ATOMIC_RELAXED);
    __atomic_store_n(&s->ent->active, b, __ATOMIC_RELEASE);
    __atomic_store_n(&s->ent->gen, s->ent->gen + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr->gen_any, hdr->gen_any + 1, __ATOMIC_RELEASE);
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
   the first present reader (v1) or one `VIEW` per present reader (`VIEW_PER_READER`, later).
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
   (the block's page 0, or no block present).
9. **`LOADING` (§2.1):** while a preset or state load runs, `PAGES`, `VIEW`, `DETAIL_VIEW` and
   the widget sets wait; when it ends everything is published afresh with a new `layout_gen`.
10. **A page that does not exist:** a block asking for one is never served; the writer retries
    `anton_page_view` every 50 ms and `VIEW` keeps its last content (its prefix's `block` is
    not the asking block's).

And: the `page` of `VIEW`'s and `DETAIL_VIEW`'s prefix is always the real page id (the view's
`page.id`), never 0, also when the block asked for page 0.
