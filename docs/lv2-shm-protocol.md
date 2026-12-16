# The Anton plugin's UI over shared memory (protocol 1, draft)

Status: draft for review (2026-12-16; zynthian-host wrote it, plugin-widgets reviews it as the
reader side, anton-zynthian as the plan's author). Part of P2 of `docs/lv2-plugin-plan.md` §3.
Nothing is built yet.

The plugin (anton.lv2) publishes one slot's UI state in a shared memory file. A UI (zynthian's
uniwidgets widget, Tk or Qt, or uniwidgets' standalone runner) reads it and sends input back
through a second file, a command ring. It is modelled on zynthian-fm1player's
`/dev/shm/fm1player_<pid>`: a magic, a version, a reader word, cheap polls.

Design rules:
- **A poll that finds nothing new costs one 4-byte read** (the header's `gen_any`). Every section
  has its own generation; a reader copies and parses only the sections whose generation moved.
- **No reader ever blocks the writer, no writer ever waits for a reader.** Large sections are
  double-buffered; the value events are a ring with per-record sequence numbers.
- **The content formats are the library's own:** the page view and the page list are the same
  JSON `anton_page_view` and `anton_pages` return; a Lua widget's frame is the display list of
  `docs/display-list.md` (format 1), byte for byte. A reader shares its parsing with the
  in-process engine.
- **Heavy output only while someone looks:** the reader word (§5) says a UI is shown; display
  lists are published only then.

## 1. Files and finding them

| File | Written by | Mode | Content |
| --- | --- | --- | --- |
| `/dev/shm/anton_<pid>_<slot>` | the plugin | 0644 | the state (§2-§5) |
| `/dev/shm/anton_<pid>_<slot>.cmd` | UIs (the plugin consumes) | 0600 | the command ring (§6) |

- `<pid>` is the host process (jalv's pid: uniwidgets' `plugin_pid()`), `<slot>` the libanton
  slot of the instance (0-71), in decimal.
- The plugin publishes its slot on an **output control port `shm_slot`** (an integer, -1 while
  the file isn't ready), so a widget never guesses. In zynthian one jalv hosts one instance, so
  the slot is mostly 0; in Carla several instances share a pid.
- The plugin creates both files at instantiate (sized once, never grown) and unlinks them at
  cleanup and at process exit. A reader that finds `magic` 0 or the file gone treats the
  instance as gone.
- A reader opens the state file read-write to write its reader word (§5); if it can only open it
  read-only (another user), it works without the reader word: display lists then come only at
  the slow rate. A UI that can't open the command file for writing is display-only.

## 2. Layout

Little-endian; all offsets in bytes from the start of the file; `u32`/`u64` fields used
atomically are naturally aligned. Sizes in the header, so a reader doesn't hard-code them.

### Header (256 bytes at 0)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u8[4]` | magic `"ANTN"` |
| 4 | `u16` | major version: **1** (a reader refuses another major) |
| 6 | `u16` | minor version: 0 (additions only: new sections, fields in reserved space) |
| 8 | `u32` | header length (256) |
| 12 | `u32` | file length |
| 16 | `u32` | `gen_any`: incremented after every change of any section (the poll word) |
| 20 | `u32` | slot |
| 24 | `u32` | `writer_pid` (the host process) |
| 28 | `u32` | flags: bit 0 `ALIVE` (cleared at cleanup), bit 1 `DEVICE_MINI` (the preset's layout is the Mini's) |
| 32 | `u64` | **reader word** `reader_ns` (§5): written by readers, CLOCK_MONOTONIC ns |
| 40 | `u32` | `reader_page`: the page the reader shows (§3.2), 0 = the source's current page |
| 44 | `u32` | `reader_widgets_gen`: incremented by a reader after changing `reader_widgets` |
| 48 | `i32[16]` | `reader_widgets`: control ids of the Lua widgets the reader shows (0 = none) |
| 112 | `u32` | number of section entries (N) |
| 116 | `u32` | section table offset |
| 120 | ... | reserved (0) |

Only readers write `reader_ns`, `reader_page`, `reader_widgets_gen` and `reader_widgets`; only the
plugin writes everything else. With several readers the last writer wins for `reader_page` and
`reader_widgets` (in practice one UI shows a slot at a time; §8).

### Section table (N entries of 32 bytes)

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u32` | section id (§3) |
| 4 | `u32` | `gen`: incremented after each publish of this section |
| 8 | `u32` | `active`: the buffer holding the latest content (0 or 1; double-buffered sections) |
| 12 | `u32` | capacity of one buffer |
| 16 | `u32` | offset of buffer 0 |
| 20 | `u32` | offset of buffer 1 (0 for a ring) |
| 24 | `u32` | length of the content in buffer 0 |
| 28 | `u32` | length of the content in buffer 1 |

Section ids: 1 `PAGES`, 2 `VIEW`, 3 `DETAIL_VIEW`, 4 `VALUES` (a ring, §4), 5 `WIDGETS` (a
directory, §3.4). A reader skips an id it doesn't know.

### Double-buffered sections: writer and reader

Writer (one thread in the plugin, §7):
1. write the new content into the buffer that is **not** `active`, and its length;
2. store `active` = that buffer (release);
3. increment the section's `gen` (release), then `gen_any` (release).

Reader:
1. load `gen` (acquire); if it equals the reader's last, skip the section;
2. load `active`, the length, copy the buffer;
3. load `gen` again (acquire): if it moved at all, the writer may have switched twice and
   overwritten the buffer being copied: **drop the copy** and take the section at the next
   poll. Otherwise keep the copy and remember `gen`.

A writer publishes a section at most once per 20 ms (§7), so a copy (a few KB) is overwritten only
if it takes longer than two publishes: practically never, and harmless when it happens.

A content too big for its buffer is not published; the section's lengths stay and the plugin logs
it (buffers are sized for the largest shipped preset with margin: 256 KB for `VIEW`).

## 3. Sections

### 3.1 `PAGES`
The JSON of `anton_pages(slot)`: `{"current":N,"device":"mk2"|"mini","pages":[...]}` with
`"detail":true` for detail pages. Published after a load, a page switch and CONTROLS_CHANGED.

### 3.2 `VIEW`
The JSON of `anton_page_view(slot, page)` for `page` = `reader_page` (0: the source's current
page). It carries the controls with their current values and texts, the groups, the knobs, the
selection and `"overlay"`. Published on every view event of that page (CHANGED, PAGE_SWITCHED,
CONTROLS_CHANGED, OVERLAY, ROW_CHANGED, SELECTION; API 17 pushes them within a pass) and when
`reader_page` changes. Value changes alone don't republish it (they go through `VALUES`), except
that the snapshot is refreshed at most once a second while values change, so a reader that was
lapped (§4) resyncs from a current snapshot.

### 3.3 `DETAIL_VIEW`
While `"overlay"` in `VIEW` is not null: the JSON of `anton_page_view(slot, overlay.page)`, the
detail page's controls in the same grid. Length 0 when no detail shows.

### 3.4 `WIDGETS`
A directory of the Lua widgets the reader shows: 16 entries (one per `reader_widgets` id), each
its own double buffer.

Directory entry (48 bytes; the directory is the section's buffer 0, not double-buffered itself):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `i32` | control id (0 = unused) |
| 4 | `u32` | `gen` |
| 8 | `u32` | `active` |
| 12 | `u32` | capacity |
| 16 | `u32` | offset of buffer 0 |
| 20 | `u32` | offset of buffer 1 |
| 24 | `u32` | length 0 |
| 28 | `u32` | length 1 |
| 32 | `u32` | the library's frame generation (`anton_widget_frame`'s) |
| 36 | ... | reserved |

Content: the display list (`docs/display-list.md`, format 1, header `"ED"`), as
`anton_widget_frame` hands it out. The same double-buffer rules apply per entry. The plugin
watches (`anton_widget_watch`) exactly the widgets in `reader_widgets` while the reader word is
fresh (§5) and unwatches them otherwise; frames come at most `widget_rate` times a second (30).
Capacity per buffer: 64 KB (a frame over the library's op cap is a single bitmap op).

## 4. `VALUES`: the value event ring

A ring of 512 records; buffer 0 is the ring; `gen` counts published records (the write index).

Record (128 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u64` | `seq`: the record's index + 1, written **last** (release) |
| 8 | `i32` | control id |
| 12 | `i32` | midi value (-1: none) |
| 16 | `f64` | display value (a list's: the index) |
| 24 | `i32` | origin (`ANTON_ORIGIN_*`) |
| 28 | `u32` | reserved |
| 32 | `char[32]` | value id (NUL-terminated) |
| 64 | `char[48]` | text, as the screen shows it (NUL-terminated) |
| 112 | ... | reserved |

These are the slot's `anton_value_event`s, as libanton reads them (at most one per value every
20 ms, the last always).

Reader: keeps its own index `r`; while `r < gen`: read record `r % 512`, check its `seq == r + 1`
(acquire) before and after copying; a mismatch means the writer lapped the reader. **Lapped**
(`gen - r > 512`, or a `seq` mismatch): set `r = gen` and resync from the next `VIEW` snapshot
(its values are current within a second, §3.2), or re-read `VIEW` now.

## 5. The reader word

While a UI shows the slot it writes `reader_ns` (CLOCK_MONOTONIC ns) at least every 250 ms, and
keeps `reader_page` and `reader_widgets` (+ `reader_widgets_gen`) up to date.

The plugin treats the reader as **present** while `now - reader_ns < 1 s`:
- present: everything as above;
- absent: `PAGES`, `VIEW` and `VALUES` still publish (cheap, event-driven, needed for a widget
  that comes back), `VIEW` follows the source's current page, and no widgets are watched
  (`WIDGETS` entries stay with their last frame).

## 6. The command ring (UI to plugin)

File `/dev/shm/anton_<pid>_<slot>.cmd`, 0600, created by the plugin.

Header (64 bytes): `u8[4]` magic `"ANTC"`, `u16` major 1, `u16` minor 0, `u32` capacity (256
records), `u32` record size (64), `u64` `write_index` at offset 16 (producers), `u64` `read_index`
at offset 24 (the plugin), reserved to 64. Records follow at 64.

**Several producers** (zynthian's UI and a standalone runner may attach at once):
1. `i = fetch_add(write_index, 1)`; if `i - read_index >= capacity` the ring is full: the command
   is dropped (it can't be unreserved: write the record with `cmd = 0`, a no-op, so the consumer
   isn't stuck);
2. write the record's fields at `i % capacity`, then store its `ready = i + 1` (release).

**One consumer** (the plugin's publisher thread, §7, never `run()`): while record
`read_index % capacity` has `ready == read_index + 1`: execute it, advance `read_index`
(release). A record not yet ready stops the loop until the next pass (a producer between its
fetch_add and its release).

Record (64 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `u64` | `ready` (see above) |
| 8 | `u16` | cmd |
| 10 | `u16` | flags |
| 12 | `i32` | control id or pot |
| 16 | `i32` | arg (steps, delta, event, page, on/down) |
| 20 | `f32` | value or x |
| 24 | `f32` | y |
| 28 | `u32` | reserved |
| 32 | `char[32]` | value id ("" = the control's first/active) |

Commands (each the C API call of the same name, `timeout_ms` 0):

| cmd | Call | Fields |
| --- | --- | --- |
| 0 | no-op | |
| 1 | `anton_set_value` | control, value id, value (display value, absolute) |
| 2 | `anton_step_value` | control, value id, arg = steps |
| 3 | `anton_reset_value` | control, value id |
| 4 | `anton_turn_pot` | control = pot (1-12), arg = delta, flags = ANTON_POT_* |
| 5 | `anton_touch_pot` | pot, arg = on |
| 6 | `anton_switch_pot` | pot, arg = down |
| 7 | `anton_set_active_value` | control, value id |
| 8 | `anton_step_active_value` | control, arg = direction |
| 9 | `anton_touch_control` | control, arg = event (ANTON_TOUCH_*), x, y (the control's logical coordinates) |
| 10 | `anton_pot_control` | control, arg = delta, flags |
| 11 | `anton_switch_control` | control, arg = down, flags = pot |
| 12 | `anton_detail_close` | |
| 13 | `anton_request_paint` | control (0: all watched) |

Pots are relative (deltas, as encoders); `set_value` is absolute. Page navigation that changes
the **source's** current page goes through the preset (its controls or scripts); a UI that only
wants to *show* another page sets `reader_page` (§2), as zynthian's in-process Grid shows any page
through `anton_page_view` without switching.

## 7. The writer in the plugin

- **One publisher thread per process** (not per instance): libanton's view and value rings are
  per runtime, and all instances in a process share one runtime (`docs/lv2-plugin-plan.md` §2). It
  reads `anton_read_view` and `anton_read_values`, sorts events by slot, and publishes each
  instance's sections; it consumes every instance's command ring. It never runs in `run()`.
- It wakes on events (polling the rings at 5 ms, or an event fd if libanton grows one) and
  publishes a section at most every 20 ms (`VIEW`, `DETAIL_VIEW`, `PAGES`), the values as they
  come.
- `ALIVE` is cleared and `magic` zeroed before unlink at cleanup.

## 8. Open points (for the review)

1. Several UIs on one slot: `reader_page`/`reader_widgets` are shared. Enough for zynthian (one UI
   shows a chain at a time); a later version could give each reader its own block.
2. Values outside the shown page: `VALUES` carries the whole slot's events (all pages). Should the
   writer filter to the shown page's controls to save the reader's work, or keep all (pad lights
   for pages not shown, as the Step Seq pads need)? Draft: keep all.
3. Fonts/text in display lists: format 1 carries text ops with sizes; the uniwidgets display-list
   node (plugin-widgets' API 0.8 idea) needs to map them.
4. Whether `VIEW` should also carry a precomputed grid model (cells, spans for the Mini packing) or
   the reader computes it from the JSON (draft: the reader, shared Python module with the Qt Grid).
