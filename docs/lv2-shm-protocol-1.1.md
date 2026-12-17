# The Anton plugin's UI over shared memory: protocol 1.1 (draft)

Status: **protocol 1.1, draft revision 2 (2026-12-17), after reviews by plugin-widgets,
anton-zynthian and electra-engine.** Additions to protocol 1 (`docs/lv2-shm-protocol.md`), for
parity with zynthian's in-process Grid (electra-engine's review, `docs/lv2-plugin-plan.md` §6).
Revision 1 (110ea83, zynthian-host) proposed `PAGE_GENS` with fetch-on-change and a
request/reply channel; the reviews replaced fetch-on-change by a **watch set** and dropped
request/reply (§G). Once accepted it is folded into the main document as minor 1. Nothing here
is built yet.

Section numbers like "§2.3" refer to protocol 1; "§A" and so on to this document. Normative
text uses **must**, **must not** and **never**, as protocol 1.

The gap: **live views of pages no reader shows.** In-process, ANTON_VIEW_CHANGED tells zynthian
about every page (API 16, pushed within a pass since API 17): the Grid keeps every page's view
(`anton_page_view` of each page, re-read on its CHANGED), and a pad controller's lights and the
DrivenByMoss host pages follow pages that aren't shown (Step Seq's pads while the Notes page is
current; up to 6 pages at once in the Grid 4x2 layout). Over shm protocol 1 only `VIEW` (one
page, the first present reader's) and `DETAIL_VIEW` are published.

1.1 adds:
- **`PAGE_GENS`** (§A): a change generation per page, a page-list generation and a bulk
  generation, so a reader learns cheaply what changed;
- **the watch set** (§B, §C): each reader block names the pages it mirrors (`watch_pages`); the
  writer publishes the union, plus the current page and the open detail page, as **`PAGE_VIEW`
  entries** in a pool, each double-buffered by protocol 1's rules;
- **a view worker thread** (§D) that makes those page views, so the publisher never waits for
  them.

Everything is an **addition**: minor version 1, every part announced by a `features` bit, a 1.0
reader keeps working against a 1.1 writer and a 1.1 reader against a 1.0 writer (§E).

## A. `PAGE_GENS`: what changed

### A.1 The section
Section id **6** `PAGE_GENS`, announced by `features` bit 2 `PAGE_GENS`. **Single-buffered**:
buffer 0 is the table, buffer 1's offset is 0 (as `VALUES`). Capacity 4096.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `n`: number of `page_gen` entries (32) |
| 4 | `u32` | `pages_gen`: incremented on every change of the page list (§A.2) |
| 8 | `u32` | `all_gen`: incremented with every all-pages bump (the bulk generation, §A.2) |
| 12 | `u32` | reserved (0) |
| 16 | `u32[n]` | `page_gen[p]` for page id `p`; entry 0 is the catch-all for page ids `>= n` |

The content length is `16 + 4 * n`. A reader takes `n` from the section (clamped so the table
fits the capacity), never a hard-coded 32. Page ids are 1-12 in shipped presets, detail pages
among them (step-seq's detail is page 5 on the Mk2, page 9 on the Mini), so 32 entries leave
room.

### A.2 Writer (normative)

The publisher thread writes `PAGE_GENS` (§D.1). It drains `anton_read_view` (§7 step 3) and,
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
- **An all-pages bump** increments every `page_gen[0..n-1]` and then `all_gen`. A reader that
  sees `all_gen` move knows every page changed at once (a load, a restore, CONTROLS_CHANGED) and
  need not compare entries (§A.3, §C.5).
- **`pages_gen`** is incremented when the page list may have changed: CONTROLS_CHANGED (Lua
  shown, hid or renamed a page), the end of a load and a state restore. `PAGES` (§3.1) is
  republished in the same pass. (`PAGES`' own section `gen` also moves on a page switch, for
  `"current"`; `pages_gen` does not.) The writer doesn't compare contents: a CONTROLS_CHANGED
  that left the list as it was still moves it.
- A page id beyond the table increments entry 0.
- At most one increment per entry per pass. Each increment is a single aligned u32 store
  (release). After the pass's increments: the section's `gen` (once), then `gen_any`. No buffer
  is reused, so the 20 ms rule doesn't apply; the section's `gen` moves at most once per pass
  (5 ms).
- While `LOADING` is set nothing is bumped; the load's end is one all-pages bump.

### A.3 Reader (normative)
- Load the section's `gen` g; if it equals the last remembered, skip. Otherwise copy the table,
  compare the entries with the reader's, and **remember g** (the value loaded before the copy,
  never one loaded after it): an increment during the copy moves `gen` again and is seen at the
  next poll, as §2.3's `gen_any`. Entries are single aligned words, so a copy can only mix old
  and new entries, which costs at most one extra refresh.
- Compare with `(a - b) mod 2^32`, as every generation.
- What it is for: with the watch set (§B) the reader gets watched pages' content as `PAGE_VIEW`
  entries anyway, so `PAGE_GENS` is a **cheap "what changed" index** (one 144-byte copy: is my
  cached hidden page stale? did the page list change? was it a bulk change?) and, for watched
  pages, a **staleness check**: a `PAGE_VIEW` entry carries the `page_gen` it reflects (§C.2); an
  entry whose stamp differs from the table's is about to be republished.

## B. The watch set

### B.1 The reader block field
Reader block (§5.2), offset **40**: `u32 watch_pages`, bit p for page id p (bits 1-31; **bit 0
is never set and ignored by the writer**). Written by the block's owner with one aligned store; no
seqlock (a torn or stale mask only publishes a page a pass early or late). It was reserved (0) in
protocol 1, so a 1.0 writer ignores it. A 1.1 reader writes it only when the state file's
`features` has bit 3 `PAGE_VIEWS` (§E).

There is **no bit for "the current page"**: the current page is always published (§B.2), so no
bit has to move with page switches. A reader that follows the current page reads `"current"`
from `PAGES` and takes that page's entry.

### B.2 The served set (normative, writer)
Per slot, the writer publishes a `PAGE_VIEW` entry (§C) for each page of the **served set**:
1. the source's current page (always, also with no block present: as `VIEW` today);
2. the detail page open over it (while the overlay is not null, as `DETAIL_VIEW`);
3. each present block's `page` (§5.2) when not 0;
4. the union of the present blocks' `watch_pages` (presence as §5.3; a block that is not present
   watches nothing).

**Detail pages:** the open detail page is served **automatically**, with the current page,
while the overlay shows it. A detail page is also a page id like any other, so a reader may set
its bit to have it published while closed (a prefetch); the bit has no other meaning. Automatic
because an overlay only ever opens over the current page, which is always served: the writer
learns of it in the pass that drains OVERLAY and publishes the detail page right away (the
current page first, §D.3); a reader that had to set a bit after seeing the overlay would add a
reader tick and a writer pass to every detail opening, and couldn't know which detail page a
script opens before it opens.

A page leaving the served set keeps its entry and its last content for 10 s (a reader switching
back finds it), then the entry is released (§C.4). A page that doesn't exist is never published
(its `anton_page_view` fails; the worker retries it no more often than every 50 ms while it is
watched, as §10.10).

### B.3 Reader
- Set `watch_pages` to the pages the process mirrors (one attachment per process, §5.3: the
  union of its viewers' pages; a pad controller's mirrored pages; optionally the neighbours of
  the shown page for an instant switch). Leave out the current page and the open detail page:
  they are served anyway.
- Take the entries of the pages it shows or mirrors (§C.3); ignore the others.
- A display-only reader (no block, §1.1) can read every served entry, as it reads `VIEW`.

## C. `PAGE_VIEW` entries

### C.1 Why a pool and a directory
A section table entry has a fixed capacity (the table is static, §2.4), so one double-buffered
section per page id would reserve the maximum for every id: 32 x 2 x 256 KiB = 16 MiB of virtual
size per slot for pages of typically 10-20 KB. Instead the page views live in a **pool** laid out
by a **directory**, as `WIDGETS` (§3.4): each served page gets two buffers sized from its content
and grown on demand; tmpfs allocates only the pages written, so the resident size follows what
is published.

Section id **7** `PAGE_VIEWS`, announced by `features` bit 3 `PAGE_VIEWS`, has three parts:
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
| 0 | `u32` | `burst_done`: the `all_gen` (§A.1) of the last bulk change whose burst is complete (§C.5) |
| 4 | ... | reserved (0) |

State p, page id p (32 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | page id (p while the entry has buffers, 0 otherwise) |
| 4 | `u32` | `gen`: incremented after each publish, and on a reset (§C.4) |
| 8 | `u32` | `active` (0 or 1) |
| 12 | `u32` | length in buffer 0 |
| 16 | `u32` | length in buffer 1 |
| 20 | ... | reserved (0) |

A publish of page p's content moves state p's `gen`, then `gen_any`; the directory's section
`gen` moves only on a re-layout. So an idle poll still costs one read, and a reader that sees
`gen_any` move scans 31 state `gen` words besides the table's sections.

### C.2 Content
The same 16-byte prefix as `VIEW` with the last word redefined, then the JSON of
`anton_page_view(slot, p)`, byte-identical to the in-process call. The length counts the prefix.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `values_at`: `VALUES`' `gen` when the snapshot was taken (§4.3) |
| 4 | `u32` | `layout_gen`: this entry's, moving as `VIEW`'s (§3.2) for page p: when a layout event for p (PAGE_SWITCHED, CONTROLS_CHANGED, OVERLAY, ROW_CHANGED; §A.2's attribution) was merged into this publish, after a load or restore, and on the entry's first publish after a reset |
| 8 | `u32` | `page`: p (the real page id, never 0) |
| 12 | `u32` | `page_gen`: `page_gen[p]` (§A.1) as the worker read it **before** it called `anton_page_view` |

`page_gen` is read before the call (G7): an event drained after that read is either already in
this content (its bump then only costs one redundant refresh) or comes after it (and the stamp
then differs from the table, so the reader knows the entry is about to be republished). The
reader stores the stamp, never a later table read.

`values_at` is the `VALUES` `gen` loaded (acquire) by the worker before it calls
`anton_page_view`. It is a true lower bound, although the publisher fills `VALUES` concurrently:
every record below it was published before the call, so its change is in the snapshot; records
from `values_at` on, also those drained after the call, are newer or the same and are re-applied
on top (§4.3).

### C.3 Reader (normative)
Take the directory as a double buffer (§2.3). For page p with directory capacity c > 0 and
offsets o0, o1:
1. load state p's `gen`; if it equals the last remembered for p, skip;
2. check state p's page id is p; load `active` and the length (clamped to c); copy from the
   directory's offset;
3. re-load state p's `gen` **and** the directory section's `gen`: if either moved, drop the copy
   and take it at the next poll;
4. length 0 means no content yet (a fresh or reset entry): keep showing the last;
5. otherwise take it as a `VIEW` snapshot: the values from its JSON, then the `VALUES` rewind of
   §4.3 with its `values_at`; `layout_gen` as §3.2 (unchanged: diff the controls by id; changed:
   rebuild).

Never cache the offsets across a directory change. Every offset and capacity from the directory is
untrusted (§2.4): ignore an entry whose buffers leave the pool or overlap each other. A C reader
uses acquire loads and a fence before the re-check, as §2.3.

**Values of hidden watched pages after a lap (G9).** A reader whose `VALUES` cursor was lapped
resumes at `gen - 384` (§4.3); values whose records it skipped come back with the next snapshot.
For hidden watched pages the writer refreshes the snapshot as it does `VIEW`'s (§D.3, priority
5): at most once a second per page while values of that page change. So a lapped reader is
repaired within about a second on every page it watches, as on the shown page. A reader applies
`values_at` per protocol 1 for each entry; a late snapshot's rewind is safe there too (§4.3:
lapped again, it resumes inside the ring).

### C.4 Pool, sizes and the budget (normative, writer)
- **An entry's capacity** (one buffer): `max(64 KiB, 2 x` the page's last content length`)`,
  rounded up to 4096, at most **256 KiB** (`VIEW`'s capacity; a larger content couldn't be
  published as `VIEW` either: it isn't published, and the plugin logs it, as §2.3).
- **The pool**: `2 x (12 x 256 KiB + 20 x 64 KiB)` = **8,912,896 bytes** (8.5 MiB) per slot.
- **The budget for "all pages watched":** any 12 page ids at the maximum 256 KiB and all others
  at 64 KiB fit at once. A shipped preset has page ids 1-12, its detail pages among them, on the
  Mk2 and the Mini alike: **every watch set of every shipped preset always fits**, even with
  every page at the maximum. Shipped page views are at most ~17 KB (step-seq Mini page 7; 64 KiB
  each) and a detail page with Lua widgets ~60 KB (128 KiB each). The pool is sized so a
  reader never has to wonder whether its watch set fits; a page id that can't get buffers
  (more than 12 above 64 KiB, which no preset has) gets capacity 0 and the plugin logs it.
- **Growing:** a content longer than its entry's capacity is published after a re-layout that
  gives the entry the new capacity. A re-layout may move any entry (the writer compacts the
  pool); every entry whose buffers moved or changed size is **reset**.
- **Releasing:** an entry whose page has not been in the served set for 10 s is released at the
  next re-layout (capacity 0, page id 0 in its state). A re-layout for a release alone may wait
  until one is needed for a growth or a new entry.
- **Re-layout steps** (as §3.4's): compute the new layout; reset each changed entry's state (page
  id, lengths 0, `active` 0, `gen` + 1); publish the new directory (§2.3); only then publish
  content into the changed entries, and **never into a region that belonged to another entry, or
  to this entry at other offsets, less than 20 ms after that directory publish**. A reset entry
  is republished with priority (§D.3).
- Per publish of page p: the §2.3 steps on state p (inactive buffer, length, `active`, state p's
  `gen`, then `gen_any`), with the 20 ms rule per entry.

Virtual size of a 1.1 state file: protocol 1's ~14.6 MB plus 8.5 MiB of pool and 12 KiB of
directory and states: **about 23.5 MB**. Resident: what was written; typically 2 x 10-20 KB per
served page (12 pages: under 0.5 MB).

### C.5 Bursts: a bulk change seen as one
After a load, a restore or CONTROLS_CHANGED every served page changes at once (`all_gen` moves,
§A.2). The worker republishes them in priority order (§D.3, the current page first, as at the
initial fill) and, **when every served page has been published from a `page_gen` stamp taken
after that all-pages bump** (or has failed: a page that doesn't exist counts as done), stores
`burst_done = all_gen` (release), then `gen_any`. The writer never stores a `burst_done` newer
than `all_gen`.

A reader that sees `all_gen != burst_done` knows a burst is in progress: it takes the entries as
they come (the current page arrives first and may be shown at once) but **rebuilds once**, when
`burst_done` reaches the `all_gen` it saw, or after 1 s, whichever comes first. A further bulk
change during the burst moves `all_gen` again; the reader then waits for that one.

## D. The writer: threads, scheduling, latency

### D.1 Threads and who writes what (normative)
A 1.1 writer has two threads per process, both refcounted with the runtime (started by the first
instance's activate or restore, §10.1; stopped and joined by the last instance's cleanup, the
worker before the publisher):

| Thread | Writes | Calls into libanton |
| --- | --- | --- |
| **publisher** (§7) | the header (except `gen_any`'s shared increments, below), `PAGES`, `VIEW`, `DETAIL_VIEW`, `VALUES`, `WIDGETS` and its entry states and pool, `PAGE_GENS`; the `.cmd` file's `read_index` | the command calls (timeout 0), `anton_read_values`, `anton_read_view` (still their only caller), `anton_pages` and `anton_page_view` for `VIEW`/`DETAIL_VIEW` (protocol 1, under its pass budget), `anton_widget_*` |
| **view worker** | `PAGE_VIEWS`: the directory, the entry states (`burst_done` included), the pool | `anton_page_view` only |

- **Each section has exactly one writing thread.** The only word both write is `gen_any`: from
  1.1 on every increment of it **must** be an atomic read-modify-write (`__atomic_fetch_add`,
  release). Readers are unaffected.
- The worker gets its work from the publisher through writer-private state under a mutex held for
  microseconds and **never across a call into libanton** (by either thread): per slot the served
  set, the current page, the open detail page, the per-page layout flags (§C.2) and the slots'
  `LOADING`. The dirty pages it derives itself: page p of a slot is **dirty** while p is served
  and `page_gen[p]` differs from the stamp of p's last publish, or `all_gen` from the one the
  entry saw, or the entry was reset, or the value refresh (§D.3) is due.
- The publisher wakes the worker (a condition variable or an eventfd) after a pass that bumped a
  `page_gen` or changed a served set; the worker also wakes every 20 ms while dirty pages wait
  for their 20 ms rule or a retry.
- **An instance's cleanup** removes the instance from the publisher's list and from the worker's
  (each under its mutex), and waits until the worker is not in a call for that slot, before it
  unlinks its files.
- `anton_page_view` is thread-safe (`include/anton.h`); the worker's calls queue to the firmware
  thread like the publisher's. Their timeout is 150 ms as the publisher's; a timed-out call
  delays only the worker (that slot is retried after 50 ms), never the publisher's pass, so the
  heartbeat, `VALUES`, `VIEW` and the frames of every slot keep their pace.

### D.2 Why a worker
`anton_page_view` waits for the firmware thread: about 1 ms when it is idle, tens of ms under
load (a load, heavy Lua), which is exactly when a bulk change makes every served page dirty. Done
in the publisher's pass, 12 page views of a slot after a load (and as many for each other slot in
a multi-instance host) would hold up the values, the frames and the heartbeat of every slot in
the process. The worker takes that waiting out of the pass; `VIEW` and `DETAIL_VIEW` stay where
protocol 1 has them (one page each per slot, under the pass budget).

### D.3 Scheduling (normative, worker)
- **Fair across slots:** the worker goes round-robin over the slots, one `anton_page_view` per
  slot per round, so a slot with a burst can't starve the others.
- **Per slot, the dirty page with the highest priority first:**
  1. the source's current page;
  2. the open detail page;
  3. pages dirty by their own events (§A.2: CHANGED, the pages of a switch or an overlay);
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
  marks stay in the mask. The load's end is an all-pages bump (§A.2), and the burst of §C.5
  follows, the current page first.

### D.4 Latency
A change on a hidden, watched page (a Step Seq pad recoloured while Notes shows) reaches a
watching reader within **one writer pass + the worker's `anton_page_view` + one reader tick**:
the publisher drains the CHANGED and bumps `page_gen` within its 5 ms pass, the worker (woken at
once) takes the page view (~1 ms idle, tens of ms under load, plus any higher-priority pages of
the same slot ahead of it) and publishes, and the reader sees it at its next tick (Tk 32 ms, Qt
50 ms at most): typically ~10-60 ms, the same as the shown page's `VIEW`. Revision 1's
fetch-on-change needed two reader ticks and a request round trip (~40-110 ms; a mirrored Step Seq
playhead at 120 BPM in 16ths, a step every 125 ms, would have lagged nearly a step).

Reader costs (plugin-widgets' review, `bench11.py`; Duet scaled from x86_64 by protocol 1's
`json.loads` ratio, ~4.7):

| Operation | Duet |
| --- | --- |
| `PAGE_GENS` table copy and compare (32 entries) | ~5 µs |
| copying a 9.2 KB page view | ~1 µs |
| parsing a 9.2 KB page view | ~0.35 ms |
| parsing the 16.8 KB step-seq Mini page 7 | 0.69 ms (measured, §9) |
| parsing all 9 step-seq Mini pages (94 KB), a burst | ~3.8 ms |

Watching the two other Steps pages of the Step Seq at 8 steps a second costs a reader about
5 ms of CPU a second; a burst of 9 watched pages ~4 ms of parsing, spread over the worker's
publishes. Everything fits a 32 ms Tk tick.

## E. Compatibility

- **Header:** minor version 1. `features` (§2.1): bit 2 `PAGE_GENS` (§A), bit 3 `PAGE_VIEWS`
  (§B, §C: the watch set, `PAGE_VIEWS` and its worker). Bits 0 and 1 keep their protocol 1
  meaning. A 1.1 writer sets both new bits; `features` is static after creation (read once at
  attach).
- **`.cmd` header** minor 1; a 1.1 reader's block says `reader_minor` 1. The writer must not rely
  on `reader_minor`: a 1.0 reader's block simply has `watch_pages` 0.
- **1.0 reader, 1.1 writer:** works. `VIEW`, `DETAIL_VIEW` and everything else of protocol 1 are
  published as before (`VIEW` keeps following the first present reader, §3.2). The reader never
  writes offset 40 (it is reserved and zero) and skips the section ids 6 and 7.
- **1.1 reader, 1.0 writer:** without `features` bit 3 the reader uses protocol 1 (its block's
  `page`, `VIEW`) and never writes `watch_pages`; without bit 2 it has no `PAGE_GENS`. A 1.0
  writer would ignore the mask anyway (reserved space).
- **`VIEW_PER_READER` (bit 0) is superseded.** A reader that wants its own page served sets its
  block's `page` (served, §B.2) or watches it and takes that page's `PAGE_VIEW` entry. No writer
  sets bit 0; readers need not implement it. `VIEW` itself stays, unchanged, for 1.0 readers.
- **Single-buffered sections** (buffer 1's offset is 0): `VALUES` (4) and `PAGE_GENS` (6). The
  1.1 writer's table: `PAGES`, `VIEW` (index 0), `DETAIL_VIEW` (index 0), `VALUES`, `WIDGETS`,
  `PAGE_GENS`, `PAGE_VIEWS`.
- **Reader note:** a reader **must** skip a section id it doesn't know **before** validating the
  entry's buffers (§2.2, §2.4). The 1.0 reader `zynlibs/anton/anton_shm.py` (`_read_table`)
  checks the offsets first and so would log "section 6/0: buffers outside the file, ignored" at
  every attach against a 1.1 writer (buffer 1's offset 0 is below the table's end); harmless but
  to be fixed with the 1.1 reader.

## F. Tests (informative)

The fake writer (`zynlibs/anton/anton_shm_writer.py`, `anton_shm_fake.py`) gets the 1.1
features as options (`page_gens=`, `page_views=`, as it has `view_per_reader=`), so
`tests/shm_reader_test.py` covers every combination: a 1.1 reader against a 1.0 writer (no mask
written, no new section expected), a 1.0 reader against a 1.1 writer (sections 6 and 7 skipped,
no warning), and 1.1 against 1.1, with the `_after_copy` hook for the interleavings: a
`PAGE_GENS` increment during the table copy (§A.3), a re-layout during an entry copy (§C.3), an
entry republished during the copy, a burst with a second bulk change in it (§C.5), a lapped
`VALUES` cursor with a late hidden-page snapshot (§C.3).

## G. Dropped from the first draft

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
  G11's scheduling is answered for the worker (§D.3), G15 (`STATS`) is dropped (if a diagnostics
  page ever wants it: a section of the slot's own entry at most once a second while a block
  asks, never the runtime's whole `anton_stats`).
- **Fetch-on-change** (revision 1's A.3 with `PAGE_VIEW` requests): replaced by the watch set
  (plugin-widgets' §E.1): one reader tick instead of two plus a round trip, one `anton_page_view`
  per page for all readers instead of one per asking reader, served to display-only readers too,
  and protocol 1's proven double-buffer rules instead of request bookkeeping.
- Section id 7 and `features` bit 3 meant `REPLIES` and `REQUESTS` in revision 1; nothing was
  built, and they are reassigned to `PAGE_VIEWS`.

### How the review points were taken
- plugin-widgets G1-G6, G12: moot (§G). G7: the stamp in the prefix, read before the call
  (§C.2). G8: the bump rule (§A.2). G9: the per-page value refresh (§C.3, §D.3). G10: §A.3.
  G11: §D.3. G13: §E (single-buffered ids, the reader note). G14: §F. G15: dropped. G16: `n`
  from the section (§A.1).
- anton-zynthian: the view worker (§D.1-§D.2); the pool instead of fixed buffers (§C.4); the
  bulk generation `all_gen` (§A.1).
- electra-engine: `pages_gen` with `PAGES` republished (§A.2); the budget for all pages watched
  (§C.4); bursts current page first, and `burst_done` so a reader rebuilds once (§C.5).

## H. Sketches

### The worker (C)

```c
/* one round: one page per slot, round-robin; called while any slot has dirty pages */
static void worker_round(struct worker *w, uint64_t now) {
    for (int k = 0; k < w->nslots; k++) {
        struct wslot *s = w->slot[(w->next + k) % w->nslots];
        struct served sv;
        lock(&w->mu); sv = s->served; unlock(&w->mu);       /* snapshot, microseconds */
        if (sv.loading || now < s->retry_at) continue;
        int p = pick_dirty(s, &sv, now);                    /* §D.3 priorities, 20 ms rule */
        if (p < 0) { maybe_burst_done(s, &sv); continue; }  /* §C.5 */
        uint32_t pg = load_acq(&s->page_gens->page_gen[p]); /* the stamp, before the call */
        uint32_t ag = load_acq(&s->page_gens->all_gen);
        uint32_t va = load_acq(&s->values_ent->gen);        /* values_at */
        char *json = NULL;
        int r = anton_page_view(w->rt, s->slot, p, &json, 150);
        if (r == ANTON_OK && json) {
            publish_page(s, p, va, pg, ag, json, now);      /* re-layout first if it grows (§C.4) */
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

### Taking an entry (Python)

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
            continue                                  # republished or re-laid during the copy
        self.pv_seen[p] = g
        if n >= 16:
            self.take_page(p, data)                   # values, rewind(values_at), layout_gen, stamp
```

## Open points

1. **`VIEW` and `DETAIL_VIEW` in the publisher.** With the worker serving the current page and
   the open detail page as `PAGE_VIEW` entries, the publisher's `VIEW`/`DETAIL_VIEW` calls
   duplicate that work and still wait (under the pass budget) in the publisher. Left as in
   protocol 1 for 1.0 readers; whether the publisher may instead copy the worker's result into
   `VIEW` when they show the same page (one call, no wait in the pass) is for the implementation
   to show.
2. **The 10 s release delay and the 8.5 MiB pool** are estimates from the shipped presets
   (~17 KB pages, ~60 KB Lua detail pages); to be confirmed against the largest Lua detail page
   once the writer logs capacities.
3. **The value refresh by page (§D.3, 5)** needs the writer to map controls to pages from the
   views it published; whether the fallback (any value event of the slot refreshes every served
   page once a second, up to 12 page views a second per slot with a sequencer running) is
   acceptable on the firmware thread should be measured on the Duet.
