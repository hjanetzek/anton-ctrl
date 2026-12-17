# The Anton plugin's UI over shared memory: protocol 1.1 (draft)

Status: draft for review (2026-12-17, zynthian-host). Additions to protocol 1
(`docs/lv2-shm-protocol.md`), for parity with zynthian's in-process Grid (electra-engine's review,
`docs/lv2-plugin-plan.md` §6). Once reviewed it is folded into the main document as minor 1.
Nothing here is built yet.

Two gaps of protocol 1:
1. **Live colours of pages no reader shows.** In-process, ANTON_VIEW_CHANGED tells zynthian about
   every page (API 16, pushed within a pass since API 17), so the Grid and a pad controller's
   lights follow pages that aren't shown (Step Seq's pads while the Notes page is current). Over
   shm only the shown page's `VIEW` is republished.
2. **Request/reply.** Some reads and some commands need an answer: a page view of page N without
   switching the reader's shown page, `anton_pages` and `anton_stats` on demand, and a definite
   result for a command that can fail (`anton_detail_close`'s EREFUSED: protocol 1 executes every
   command with timeout 0 and so never sees a refusal, §10.6).

Both are **additions**: the minor version becomes 1, every 1.1 part is announced by a `features`
bit, and a 1.0 reader keeps working against a 1.1 writer (it skips the new section ids and never
sends the new commands). A 1.1 reader checks the bits and falls back to 1.0 behaviour without them.

## A. `PAGE_GENS`: a change generation per page

### A.1 The section
Section id **6** `PAGE_GENS`, announced by `features` bit 2 `PAGE_GENS`. Not double-buffered: buffer
0 is a fixed table, buffer 1 offset 0.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | number of entries (32) |
| 4 | `u32` | reserved |
| 8 | `u32[32]` | `page_gen[p]` for page id `p` (0 unused; 1-12 the pages, higher ids detail pages if a preset numbers them so) |

The section's `gen` (in the section table) is incremented after any entry changed, and `gen_any`
after it, as for every section: an idle poll still costs one read.

### A.2 Writer (normative)
- `page_gen[p]` is incremented (a single aligned u32 store, release) when the view of page `p`
  changed: an ANTON_VIEW_CHANGED for `p` (a colour, a variant, an active value; pushed by the view
  hook within a pass since API 17), and for **every** page on CONTROLS_CHANGED, a load or a state
  restore. Value changes alone don't count (they come through `VALUES`, for all pages).
- Then the section's `gen`, then `gen_any`.
- Coalescing: at most one increment per page per publisher pass (5 ms); the 20 ms rule of
  protocol 1 applies to the section's `gen` as to any section.
- A page whose id is beyond the table sets entry 0 (a catch-all "some other page changed"); a
  reader then refreshes the pages it caches that aren't in the table.

### A.3 Reader
- Keep the last `page_gen[p]` of each page it caches (shown or not). When the section's `gen`
  moved, read the table (one copy of 136 bytes; a torn entry only causes one extra fetch) and fetch
  the pages whose entry changed, with a `PAGE_VIEW` request (§B).
- The shown page needs no request: its `VIEW` is republished as in protocol 1. `PAGE_GENS` is for
  the others (a pad controller's mirror of Step Seq's Steps page while the Grid shows Notes).
- A reader that caches no hidden pages ignores the section.

## B. Requests and replies

### B.1 Asking: the command record
A record asks for a reply when `flags` bit 15 `REPLY` is set. Its **request id** is a `u32` the
producer chooses (unique among its own outstanding requests; a counter), stored at offset **24**
(the low half of `y`'s f64; the high half at 28 is 0). Every command that asks for a reply doesn't
use `y`: command 9 (`touch_control`, which uses `y`) can't ask for one (its `REPLY` bit is
ignored).

New commands (each answered only through the reply, so they need `REPLY`):

| cmd | Request | Fields | Reply payload |
| --- | --- | --- | --- |
| 32 | `PAGE_VIEW` | control = page id | 16-byte prefix as `VIEW`'s (`values_at`, `layout_gen`, `page`, `block` = `0xFFFFFFFF`), then the JSON of `anton_page_view(slot, page)` |
| 33 | `PAGES` | | the JSON of `anton_pages(slot)` |
| 34 | `STATS` | | the JSON of `anton_stats` (the runtime's, with the slot's entries) |

Commands 1-13 with `REPLY` set: executed as in protocol 1, but with a timeout (100 ms) instead of
0, so their result is known; the reply carries the result code and, for a failure,
`anton_last_error`'s text. No payload. (Without `REPLY` they stay fire-and-forget with timeout 0;
a UI asks for a result only where it acts on it, e.g. `detail_close` to know whether a detail was
open.)

Announced by `features` bit 3 `REQUESTS`; a writer without it ignores `REPLY` and commands 32-34
(1.0 writers log commands 32-34 as unknown, ENOTIMPL, as §10.4 says).

### B.2 The `REPLIES` section
Section id **7** `REPLIES`: a ring of reply records plus a payload arena, in buffer 0 (buffer 1
offset 0). The section's `gen` counts published replies (the write index), as `VALUES`' does.

Layout of buffer 0:

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | record count (64, a power of two) |
| 4 | `u32` | record size (96) |
| 8 | `u32` | arena offset (from the start of buffer 0) |
| 12 | `u32` | arena size (4 MiB) |
| 16 | `u32` | `arena_pos`: bytes written to the arena so far, mod 2^32 (the writer's position) |
| 20 | ... | reserved to 64; records at 64 |

Reply record (96 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | `seq`: the record's index + 1 mod 2^32, zeroed first and written last (release), as `VALUES` |
| 4 | `u32` | `producer` (the request's pid) |
| 8 | `u32` | request id |
| 12 | `u16` | cmd (the request's) |
| 14 | `u16` | reserved |
| 16 | `i32` | result: `ANTON_OK` or an `ANTON_E*` code (ETIMEDOUT when the library didn't answer in time) |
| 20 | `u32` | payload start: `arena_pos` when the payload was written (mod 2^32) |
| 24 | `u32` | payload length (0: none) |
| 28 | `u32` | reserved |
| 32 | `char[64]` | error text (`anton_last_error`), NUL-terminated, for a failure |

### B.3 Writer (normative)
- The publisher thread takes requests from the ring as other commands (protocol 1 §6.2: copied out
  under the lock, executed after unlocking). It executes at most **4 requests per pass** (the rest
  next pass), so a burst can't stall the heartbeat; duplicate pending `PAGE_VIEW` requests for the
  same page from the same producer are answered once (with each request id).
- Payload: written at `arena_pos mod arena_size`; a payload that would cross the arena's end starts
  at its beginning instead (the skipped tail counts as written). `arena_pos` advances by what was
  consumed. A payload larger than a quarter of the arena is refused (result `ANTON_ENOMEM`, no
  payload).
- Then the record (seq zeroed, fields, seq), then the section's `gen` and `gen_any`.
- A ring slot is reused only after 64 replies; the arena wraps after 4 MiB, at least four maximal
  payloads.

### B.4 Reader (normative)
- Keep a cursor over the ring as for `VALUES` (§4.3 of protocol 1, the same lapped rules). Take
  only records whose `producer` is its own pid and whose request id it is waiting for; skip the
  rest.
- Payload: check that it wasn't overwritten while copying: after the copy, re-read `arena_pos`; if
  `(arena_pos - payload_start) mod 2^32 > arena_size`, the arena wrapped past it: drop it and ask
  again. Then re-check the record's `seq`.
- **Timeouts:** a reply comes within the writer's pass after the request (5 ms) plus the library's
  answer (a page view under load: tens of ms). A reader gives up after 1 s, and asks again or
  reports. A lapped reader (more than 64 replies since its cursor) asks again for what it waited
  for.
- Several readers share the ring (as `VALUES`); each finds its own replies by pid.

## C. Header and caps

- `features` (protocol 1 header, offset 44): bit 2 `PAGE_GENS`, bit 3 `REQUESTS`.
- Header minor version: 1.
- Reader block `caps` (protocol 1 §5.2): bit 3 `USES_REQUESTS` (informative, for the writer's log
  and stats; the writer serves requests either way).
- `.cmd` header minor: 1 (the record layout is unchanged: the request id lives in bytes that
  commands with `REPLY` don't use).

## D. Costs (estimates)
- `PAGE_GENS`: one more section in an idle poll's `gen_any`; on a change, 136 bytes copied and one
  `PAGE_VIEW` per changed cached page (a page view: ~2.4 µs copy, ~0.7 ms parse on the Duet, from
  protocol 1's figures).
- A Step Seq pad toggle while the Notes page is shown: one `VALUES` record, one `page_gen` bump of
  the Steps page (and the Notes page on the Mini, whose knobs are recoloured), one request and
  reply of the Steps page: within ~10-20 ms plus the reader's poll interval.

## E. Open points for the review
1. A **watch set** instead of fetch-on-change: a reader lists hidden pages it mirrors, and the
   writer republishes them (`VIEW_PER_READER` extended to a set). Fewer round trips, more writer
   state; the draft takes fetch-on-change as simpler and stateless.
2. **Which commands deserve replies:** the draft allows `REPLY` on all of 1-13 (except 9). Enough,
   or should some (e.g. `set_value`) never block the writer for 100 ms?
3. **Arena size:** 4 MiB covers four 1 MiB page views (the largest shipped page view is ~17 KB, a
   detail page with Lua widgets ~60 KB). Smaller?
4. `STATS` scope: the runtime's whole `anton_stats` (several KB), or only the slot's entries?
