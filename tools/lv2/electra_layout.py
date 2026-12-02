"""electra_layout.py - zynthian controller pages as an Electra One mk2 project
(docs/lv2-to-electra.md).

The mapping and layout rules, apart from where the controls come from: the
input is zynthian's controller pages ("screens") of neutral Control objects,
so the LV2 converter (lv2_to_electra.py, from TTL ports) and a zynthian-side
driver (from zctrls, docs/zynthian-integration.md) share them:

    screens = [(page name, group key, group name, [Control, ...]), ...]
    projects = electra_layout.build_projects(title, uri, screens, Options())
    for title, project, lua, mapping in projects: ...

`project` is an editor project (.eproj, schemaVersion 3, mk2 layout) with the
Lua in it; tools/eproj_convert.py makes the preset (.epr) from it. More than
MAX_PAGES pages give several projects ("<title> 1", "<title> 2", ...).

The rules:

- groups whose names share a prefix ("Filter 1 - Main", "Filter 1 - Mod";
  else the first word: "Osc Tune", "Osc Waveform") are a section; sections
  are packed onto pages in order, one that fits a page is not split (one
  that doesn't fit the rest of a page starts a new one; one larger than a
  page fills pages, "Name 2", ...), the page is named after its sections
  (name_pages); a label over each run of a group's cells;
- packing "blocks" (pages_of's default, the LV2 converter's): each zynthian
  page (up to 4 controls) is a 2 x 2 block of the mk2 grid, its controls in
  zynthian's V4/V5 order (top left, bottom left, top right, bottom right): a
  control set (2 rows of 6 knobs) holds 3 zynthian pages, an Electra page 9;
- packing "rows" (pack_rows; zynthian's Electra-like pages, a row of
  encoders drives a row): the controls fill rows of `columns` cells in
  zynthian's order, a page `rows` rows (mk2 6 x 6; Mini 4 x 2); a section
  starts a new row, except a short one (one row of at most half the columns)
  that the rest of the current row holds; a control with a span
  (Control.span, a Lua widget) is a cell that many columns wide (on a row
  with room) and, taller than a row, starts a row and takes its rows whole;
- a list for 2 or more labelled values, a pad for a toggle (momentary for a
  trigger), a fader otherwise (integer steps for integers, a formatter for
  units, fractions and logarithmic values); a zynthian page that is exactly
  an envelope (attack, decay, sustain, release, or attack, decay, release)
  one adsr / adr control, a knob per stage: over its 2 x 2 block, or (rows)
  one cell spanning a column per stage in one row;
- addressing: NRPN number Control.address (Options.midi "zynthian"), or CCs
  allocated channel by channel ("cc"); the value encoding of
  docs/lv2-to-electra.md.

Standard library only; nothing here reads TTL.
"""
import math
import re


class Control:
    """One controller, whatever it comes from.

    name, symbol: as zynthian shows and stores it
    kind: "float", "integer", "list", "toggle", "trigger" ("path" is skipped)
    minimum, maximum, default: in the controller's own unit
    points: [(value, label)] sorted by value, for a list
    logarithmic: bool; unit: suffix ("Hz", "dB", "%", ...)
    envelope: None or "attack", "decay", "sustain", "release" (also "delay",
      "hold", "fade": not mapped to an Electra envelope)
    group_name: the zynthian group (envelope detection by name)
    address: the NRPN number (Options.midi "zynthian")
    cc_hint: a CC the plugin itself suggests (LV2 midi:binding), or None
    index: the LV2 port index, for the map (None when it has none)
    span: (columns, rows) the control takes in a row-packed page (a Lua
      widget's, from its Electra bounds; (1, 1) for anything else): wider
      than 1 it goes on a row with room, taller than 1 it starts a row at
      column 0 and the rows under it are reserved (pack_rows); the 2 x 2
      blocks ignore it
    """

    def __init__(self, name, symbol, kind, minimum=0.0, maximum=1.0, default=None,
                 points=(), logarithmic=False, unit="", envelope=None, group_name=None,
                 address=None, cc_hint=None, index=None, span=(1, 1)):
        self.name, self.symbol, self.kind = name, symbol, kind
        columns, rows = span or (1, 1)
        self.span = (max(1, int(columns)), max(1, int(rows)))
        self.minimum, self.maximum = minimum, maximum
        self.default = minimum if default is None else default
        self.points = list(points)
        self.logarithmic, self.unit, self.envelope = logarithmic, unit or "", envelope
        self.group_name, self.address, self.cc_hint, self.index = group_name, address, cc_hint, index

    def __repr__(self):
        return "Control(%s %s %s)" % (self.address, self.symbol, self.kind)


class Options:
    def __init__(self, midi="zynthian", channel=1, colors=None, color_by="group",
                 packing="blocks"):
        self.midi, self.channel, self.colors, self.color_by = midi, channel, colors, color_by
        self.packing = packing   # "blocks" or "rows" (PACKINGS)


PALETTE = ["529DEC", "F49500", "03A598", "C44795", "F45C51"]
KIND_COLORS = {"float": "529DEC", "integer": "03A598", "list": "F49500", "toggle": "C44795",
               "trigger": "F45C51", "envelope": "F49500"}

CONTROL_NAME = 14   # what a 146 px control shows in its font
PAGE_NAME = 20      # Preset::MaxNameLength
LABEL_NAME = 18     # a label over a 2-cell block
ITEM_NAME = 14
MAX_PAGES = 12      # Preset::MaxNumPages
BLOCKS = 9          # 2 x 2 blocks a page: 3 control sets of 3
ROWS = COLUMNS = 6  # the mk2 grid of a page (packing "rows": 36 controls a page)
PACKINGS = ("blocks", "rows")
NRPN_MAX = 16383

SYSEX_HEAD = [0x7D, 0x5A, 0x45]   # non-commercial id, "ZE" (zynthian / Electra)
# binding kinds, as sent in the SysEx binding (docs/lv2-to-electra.md)
K_LINEAR, K_LOG, K_INTEGER, K_INDEX, K_TOGGLE, K_TRIGGER = range(6)

SEPARATORS = (" - ", ": ", " | ")
ABBREVIATIONS = [
    ("Frequency", "Freq"), ("frequency", "freq"), ("Resonance", "Reso"), ("Envelope", "Env"),
    ("envelope", "env"), ("Oscillator", "Osc"), ("oscillator", "osc"), ("Amount", "Amt"),
    ("amount", "amt"), ("Velocity", "Vel"), ("velocity", "vel"), ("Modulation", "Mod"),
    ("modulation", "mod"), ("Attack", "Att"), ("Release", "Rel"), ("Sustain", "Sus"),
    ("Decay", "Dec"), ("Feedback", "Fdbk"), ("Volume", "Vol"), ("Filter", "Flt"),
    ("Keyboard", "Kbd"), ("Tracking", "Trk"), ("Distortion", "Dist"), ("Position", "Pos"),
    ("Detune", "Det"), ("Waveform", "Wave"), ("Portamento", "Porta"), ("Sensitivity", "Sens"),
    ("Level", "Lvl"), ("Delay", "Dly"), ("Reverb", "Rev"), ("Number", "Num"),
    ("Control", "Ctl"), ("Threshold", "Thresh"), ("Amplitude", "Amp"),
]


# -- names -------------------------------------------------------------------

def split_prefix(name):
    """("Filter 1", "Main") for "Filter 1 - Main"; (None, name) without a
    separator."""
    for sep in SEPARATORS:
        if sep in name:
            head, rest = name.split(sep, 1)
            if head.strip() and rest.strip():
                return head.strip(), rest.strip()
    return None, name


def section_key(name):
    prefix, _ = split_prefix(name)
    if prefix:
        return ("prefix", prefix.lower())
    words = name.split()
    return ("word", words[0].lower() if words else "")


def common_words(names):
    split = [n.split() for n in names]
    common = []
    for words in zip(*split):
        if all(w.lower() == words[0].lower() for w in words):
            common.append(words[0])
        else:
            break
    return " ".join(common)


def shorten(text, limit):
    text = re.sub(r"\s+", " ", text).strip()
    if len(text) <= limit:
        return text
    for long, short in ABBREVIATIONS:
        text = re.sub(r"\b%s\b" % long, short, text)
        if len(text) <= limit:
            return text
    text = text.replace(" - ", " ").replace(" & ", "&")
    # then the longest word cut to 4 letters, word by word
    words = text.split(" ")
    while len(" ".join(words)) > limit:
        longest = max(range(len(words)), key=lambda i: len(words[i]))
        if len(words[longest]) <= 4:
            break
        words[longest] = words[longest][:4]
    text = " ".join(words)
    if len(text) <= limit:
        return text
    return text[:limit].rstrip()


def control_name(port, strip):
    """The port's name without a leading group or section name it repeats
    ("Amp Attack" under "Amp Env" -> "Attack"), shortened."""
    name = port.name.strip()
    for prefix in strip:
        if not prefix:
            continue
        for candidate in (prefix, prefix.rstrip("s")):
            rest = name[len(candidate) + 1:].lstrip(" -:")
            # not when only a number would be left ("Step 1" under "Steps")
            if name.lower().startswith(candidate.lower() + " ") and rest \
                    and not re.fullmatch(r"[0-9]+", rest):
                name = rest
                break
        else:
            continue
        break
    return shorten(name, CONTROL_NAME)


# -- values ------------------------------------------------------------------

def is_log(port):
    return port.logarithmic and port.minimum > 0 and port.maximum > port.minimum


def binding_kind(port):
    if port.kind == "list":
        return K_INDEX
    if port.kind == "toggle":
        return K_TOGGLE
    if port.kind == "trigger":
        return K_TRIGGER
    if port.kind == "integer" and 0 < port.maximum - port.minimum <= NRPN_MAX:
        return K_INTEGER
    return K_LOG if is_log(port) else K_LINEAR


def normalized(port, x):
    lo, hi = port.minimum, port.maximum
    if hi <= lo:
        return 0.0
    x = min(max(x, lo), hi)
    if is_log(port):
        return math.log(x / lo) / math.log(hi / lo)
    return (x - lo) / (hi - lo)


def nearest_index(port, x):
    values = [v for v, _ in port.points]
    return min(range(len(values)), key=lambda i: abs(values[i] - x))


def decimals(port):
    """Decimals a formatter shows: from the size of the range."""
    span = abs(port.maximum - port.minimum)
    top = max(abs(port.maximum), abs(port.minimum))
    if span == 0:
        return 2
    if is_log(port):
        return 2 if top < 10 else 1 if top < 100 else 0
    if span >= 100:
        return 0
    if span >= 10:
        return 1
    if span >= 1:
        return 2
    return 3


# -- layout ------------------------------------------------------------------

class Block:
    """One zynthian page: up to 4 ports in zynthian's order."""

    def __init__(self, page_name, group_key, group_name, ports, section):
        self.page_name = page_name
        self.group_key = group_key
        self.group_name = group_name
        self.ports = ports
        self.section = section
        self.envelope = envelope_type(ports)


def envelope_stage(port, group_is_env):
    if port.envelope:
        return port.envelope
    if not group_is_env or port.kind not in ("float", "integer"):
        return None
    words = re.findall(r"[a-z]+", port.name.lower())
    for stage, keys in (("attack", ("attack", "att", "a")), ("decay", ("decay", "dec", "d")),
                        ("sustain", ("sustain", "sus", "s")), ("release", ("release", "rel", "r"))):
        if any(w in keys for w in words[-1:]) or any(w in keys[:2] for w in words):
            return stage
    return None


ENVELOPES = {("attack", "decay", "sustain", "release"): "adsr",
             ("attack", "decay", "release"): "adr"}


def envelope_type(ports):
    """adsr / adr when the ports of a zynthian page are exactly the stages of
    one (by designation, or by name in an envelope group), else None."""
    if not ports:
        return None
    group_is_env = any(w in (ports[0].group_name or "").lower() for w in ("env", "adsr", "eg"))
    stages = [envelope_stage(p, group_is_env) for p in ports]
    if None in stages or len(set(stages)) != len(stages):
        return None
    order = ["attack", "decay", "sustain", "release"]
    if any(s not in order for s in stages):
        return None
    key = tuple(sorted(stages, key=order.index))
    return ENVELOPES.get(key)


def sections_of(screens):
    """[(section name, prefixed, [Block])]: zynthian's pages (screens: [(page
    name, group key, group name, [Control])]) as blocks, consecutive groups
    with a common prefix together."""
    sections = []
    for page_name, gkey, gname, ports in screens:
        key = section_key(gname)
        if not sections or sections[-1][0] != key:
            sections.append([key, [], []])
        if not sections[-1][1] or sections[-1][1][-1] != gname:
            sections[-1][1].append(gname)
        sections[-1][2].append(Block(page_name, gkey, gname, ports, len(sections) - 1))
    result = []
    for key, names, blocks in sections:
        if key[0] == "prefix":
            name = split_prefix(names[0])[0]
        elif len(names) == 1:
            name = names[0]
        else:
            name = common_words(names) or names[0]
        result.append((name, key[0] == "prefix", blocks))
    return result


def label_text(block, section_name, prefixed, alone=True):
    """A group's label: without the section's prefix when the page is named
    after that section alone ("Main" on page "Filter 1"), else whole
    ("Filter 1 Main")."""
    name = block.group_name
    if prefixed:
        head, rest = split_prefix(name)
        return shorten(rest if alone else "%s %s" % (head, rest), LABEL_NAME)
    return shorten(name, LABEL_NAME)


def page_title(names):
    """The name of a page with several sections: their names joined with
    "/", else their first words, else as many first words as fit and "+"."""
    joined = "/".join(names)
    if len(joined) <= PAGE_NAME:
        return joined
    words = []
    for n in names:
        w = n.split()[0] if n.split() else n
        if not words or words[-1] != w:
            words.append(w)
    joined = "/".join(words)
    if len(joined) <= PAGE_NAME:
        return joined
    title = words[0]
    for w in words[1:]:
        if len(title) + len(w) + 3 > PAGE_NAME:
            return title + " +"
        title += "/" + w
    return title


def pack_blocks(sections):
    """Packing "blocks": [(names, [Cell], [Label])], 9 blocks a page; a
    section that does not fit the rest of a page starts a new one. names:
    [(section name, part)], what name_pages() takes."""
    pages = []
    current, names = [], []

    def flush():
        if current:
            pages.append([names[:], current[:]])
        current.clear()
        names.clear()

    for name, prefixed, blocks in sections:
        n = len(blocks)
        if n > BLOCKS - len(current) and current:
            flush()
        part = 1
        for block in blocks:
            if len(current) == BLOCKS:
                flush()
                part += 1
            if not names or names[-1][0] != name:
                names.append((name, part))
            current.append((block, name, prefixed))
    flush()
    result = []
    for names, blocks in pages:
        alone = len({b.section for b, _, _ in blocks}) == 1
        cells, labels = [], []
        for b, (block, section_name, prefixed) in enumerate(blocks):
            cs, j = divmod(b, 3)
            text = label_text(block, section_name, prefixed, alone)
            last = labels[-1] if labels else None
            if last and last.row == 2 * cs and last.text == text \
                    and last.block.group_key == block.group_key and last.col + last.span == 2 * j:
                last.span += 2
            else:
                labels.append(Label(2 * cs, 2 * j, 2, text, block))
            spots = [(2 * cs, 2 * j), (2 * cs + 1, 2 * j), (2 * cs, 2 * j + 1), (2 * cs + 1, 2 * j + 1)]
            if block.envelope:
                r, c = spots[0]
                cells.append(Cell(r, c, block.ports, block, section_name, prefixed, text,
                                  span=2, vspan=1, envelope=block.envelope,
                                  spots=spots[:len(block.ports)]))
                continue
            for port, (r, c) in zip(block.ports, spots):
                cells.append(Cell(r, c, [port], block, section_name, prefixed, text))
        result.append((names, cells, labels))
    return result


def name_pages(pages):
    """Page names, for both packings: pages [[(section name, part)]] ->
    [name] (a page of one section its name, "Name 2" for its second part;
    several: page_title(); same names numbered)"""
    result = []
    for names in pages:
        if len(names) == 1:
            name, part = names[0]
            title = name if part == 1 else "%s %d" % (name, part)
        else:
            title = page_title([n for n, _ in names])
        result.append(shorten(title, PAGE_NAME))
    seen = {}
    for name in result:
        seen[name] = seen.get(name, 0) + 1
    count = {}
    final = []
    for name in result:
        if seen[name] > 1:
            count[name] = count.get(name, 0) + 1
            if count[name] > 1:
                name = shorten(name, PAGE_NAME - 3) + " %d" % count[name]
        final.append(name)
    return final


# -- layout: rows (docs/zynthian-page-model.md §10) -----------------------------
#
# Next to the 2 x 2 blocks: a page is `rows` rows of `columns` cells (the mk2's
# 6 x 6, the Mini's 4 x 2), and a row of encoders drives one row. The rules,
# the same for LV2 ports and zctrls:
#
# - controls fill rows in zynthian's order (its pages of 4 are no blocks);
# - a section (sections_of: groups sharing a prefix, else the first word)
#   starts on a new row; a section that fits on a page is not split (it starts
#   a new page when it doesn't fit in what is left); a bigger one fills pages
#   and goes on ("Name 2", ...); pages are named by name_pages();
# - short sections share a row: a section that is one row of at most half the
#   columns (3 of 6, 2 of the Mini's 4) goes on the current row when the rest
#   of the row holds it, whole and after what is there; otherwise it starts a
#   new row. Engines without zctrl groups (ZynAddSubFX, the mixer) take their
#   groups from the screen titles, so each small screen is a section of its
#   own: this keeps them from leaving half-empty rows;
# - a zynthian page that is exactly an envelope (envelope_type) is one
#   envelope cell spanning one column per stage (stages in order: attack,
#   decay, sustain, release), so each stage keeps its own encoder; it starts
#   the next row when it doesn't fit in what is left of the row, and stays
#   plain controls when a row is narrower than its stages;
# - a control with a span (Control.span: a Lua widget) wider than one column
#   is placed like an envelope (on the row when the rest of it holds it, else
#   on the next row); one taller than one row starts a row at column 0 and
#   takes its rows whole: the rows under its first are ReservedRows (no
#   cells, nothing joins them, no labels), and a page break never falls
#   inside them. Spans are clamped to the grid;
# - "path" controls are left out unless keep_paths (zynthian keeps them: a
#   file selector on press);
# - labels: a run of one group's cells in a row gets label_text().

class RowCell:
    """A cell of a row-packed page: column, span (columns: 1; an envelope its
    stages; a control its Control.span), controls (one; an envelope's in
    stage order), kind (the control's, or "adsr" / "adr"), name
    (control_name(); an envelope its group's label), group_key, group_name,
    section (its index in sections_of()), section_name, prefixed (the section
    is named by its groups' prefix), block (the zynthian page it comes from),
    rows (the rows it spans, its own included: 1, or a tall control's height; the
    rows under it are ReservedRows)."""

    def __init__(self, column, span, controls, kind, name, group_key, group_name, section, section_name,
                 prefixed=False, block=None, rows=1):
        self.column, self.span, self.controls, self.kind, self.name = column, span, controls, kind, name
        self.group_key, self.group_name = group_key, group_name
        self.section, self.section_name, self.prefixed = section, section_name, prefixed
        self.block = block
        self.rows = rows

    def __repr__(self):
        return "RowCell(%d+%d%s %s %s)" % (self.column, self.span, "x%d" % self.rows if self.rows > 1 else "",
                                         self.kind, self.name)


class ReservedRow(list):
    """A row under a tall cell (RowCell.rows > 1): empty (iterating it gives
    no cells), and full: nothing joins it."""

    def __repr__(self):
        return "ReservedRow()"


class RowPage:
    """A row-packed page: name, rows ([[RowCell]] in column order, at most
    `rows` of them, each at most `columns` wide; the rows a tall cell
    reaches into are empty ReservedRows, so a row's index is its grid row),
    labels ([(row, first column, last column, text, group key)]), sections
    (their names, in order)."""

    def __init__(self, name, rows, labels, sections):
        self.name, self.rows, self.labels, self.sections = name, rows, labels, sections

    def __repr__(self):
        return "RowPage(%s, %d rows)" % (self.name, len(self.rows))


ENVELOPE_ORDER = ["attack", "decay", "sustain", "release"]


def _section_rows(name, prefixed, blocks, section, columns, grid_rows=ROWS):
    """The rows of one section: [[RowCell] or ReservedRow]"""
    rows = [[]]
    used = [0]

    def place(width):
        if used[0] + width > columns and rows[-1]:
            rows.append([])
            used[0] = 0
        column = used[0]
        used[0] += width
        return column

    for block in blocks:
        strip = [block.group_name, split_prefix(block.group_name)[1], name]
        if block.envelope and len(block.ports) <= columns:
            stages = [envelope_stage(p, True) for p in block.ports]
            ports = [p for _, p in sorted(zip(stages, block.ports), key=lambda sp: ENVELOPE_ORDER.index(sp[0]))]
            column = place(len(ports))
            text = shorten(label_text(block, name, prefixed), CONTROL_NAME)
            rows[-1].append(RowCell(column, len(ports), ports, block.envelope, text, block.group_key,
                                    block.group_name, section, name, prefixed, block))
            continue
        for port in block.ports:
            span, height = getattr(port, "span", (1, 1))
            span, height = min(span, columns), min(height, grid_rows)
            if height > 1:
                # a tall control: a row of its own from column 0, the rows under it reserved
                if rows[-1]:
                    rows.append([])
                rows[-1].append(RowCell(0, span, [port], port.kind, control_name(port, strip), block.group_key,
                                        block.group_name, section, name, prefixed, block, rows=height))
                rows.extend(ReservedRow() for _ in range(height - 1))
                rows.append([])
                used[0] = 0
                continue
            column = place(span)
            rows[-1].append(RowCell(column, span, [port], port.kind, control_name(port, strip), block.group_key,
                                    block.group_name, section, name, prefixed, block))
    return [r for r in rows if r or isinstance(r, ReservedRow)]


def _row_height(row):
    """The rows a row needs on its page: its own and the ones its tall cell
    reserves"""
    return max([1] + [cell.rows for cell in row])


def _row_width(row, columns):
    """The columns a row uses; a tall cell's rows are full"""
    if isinstance(row, ReservedRow) or _row_height(row) > 1:
        return columns
    return sum(cell.span for cell in row)


def _row_labels(rows, single_section):
    """[(row, first column, last column, text, group key)]: a run of one
    group's cells in a row"""
    labels = []
    for r, row in enumerate(rows):
        for cell in row:
            text = label_text(cell.block, cell.section_name, cell.prefixed, single_section)
            last = cell.column + cell.span - 1
            if labels and labels[-1][0] == r and labels[-1][4] == cell.group_key and labels[-1][3] == text:
                labels[-1][2] = last
            else:
                labels.append([r, cell.column, last, text, cell.group_key])
    return [tuple(lab) for lab in labels]


def pack_rows(screens, columns=COLUMNS, rows=ROWS, keep_paths=False):
    """zynthian's screens ([(page name, group key, group name, [Control])])
    as row-packed pages: [RowPage]."""
    if columns < 1 or rows < 1:
        raise ValueError("pack_rows: %d x %d" % (columns, rows))
    screens = [(n, k, g, [c for c in cs if keep_paths or c.kind != "path"]) for n, k, g, cs in screens]
    screens = [s for s in screens if s[3]]
    short = columns // 2
    pages = []      # [[(section name, part)], [rows]]

    def new_page():
        pages.append([[], []])

    for section, (name, prefixed, blocks) in enumerate(sections_of(screens)):
        srows = _section_rows(name, prefixed, blocks, section, columns, rows)
        if pages and pages[-1][1] and len(srows) == 1 and _row_width(srows[0], columns) <= short \
                and _row_width(pages[-1][1][-1], columns) + _row_width(srows[0], columns) <= columns:
            # a short section on the rest of the current row
            row, used = pages[-1][1][-1], _row_width(pages[-1][1][-1], columns)
            for cell in srows[0]:
                cell.column += used
            row.extend(srows[0])
            if pages[-1][0][-1][0] != name:
                pages[-1][0].append((name, 1))
            continue
        if not pages or (len(srows) > rows - len(pages[-1][1]) and pages[-1][1]):
            new_page()
        part = 1
        for row in srows:
            # (a tall cell and its reserved rows on one page: its height is at most `rows`)
            if len(pages[-1][1]) + _row_height(row) > rows:
                new_page()
                part += 1
            names = pages[-1][0]
            if not names or names[-1][0] != name:
                names.append((name, part))
            pages[-1][1].append(row)
    titles = name_pages([names for names, _ in pages])
    result = []
    for title, (names, prows) in zip(titles, pages):
        result.append(RowPage(title, prows, _row_labels(prows, len(names) == 1), [n for n, _ in names]))
    return result


class Cell:
    """A control placed on a page: grid row and column (0-5), span (columns)
    and vspan (extra rows; rows: the rows it spans, vspan + 1); its ports (one, or an envelope's stages with the
    grid cell, row and column, of each in spots); the block (zynthian page)
    and section it comes from; text: its group's label; name: what the
    control shows (None: the builder names it, control_name(), or an
    envelope after its label)."""

    def __init__(self, row, col, ports, block, section_name, prefixed, text, span=1, vspan=0,
                 envelope=None, spots=None, name=None):
        self.row, self.col, self.span, self.vspan = row, col, span, vspan
        self.ports, self.block, self.envelope, self.spots = ports, block, envelope, spots
        self.section_name, self.prefixed, self.text, self.name = section_name, prefixed, text, name

    @property
    def rows(self):
        return self.vspan + 1


class Label:
    """A group label over the cells row..., col..col+span-1 (above the row)."""

    def __init__(self, row, col, span, text, block):
        self.row, self.col, self.span, self.text, self.block = row, col, span, text, block


class Page:
    def __init__(self, name, cells, labels):
        self.name, self.cells, self.labels = name, cells, labels


def paginate(sections):
    """[Page]: the sections packed in 2 x 2 blocks (pack_blocks), named by
    name_pages()."""
    pages = pack_blocks(sections)
    names = name_pages([names for names, _, _ in pages])
    return [Page(name, cells, labels) for name, (_, cells, labels) in zip(names, pages)]


def row_page(page):
    """A RowPage as a Page of Cells and Labels (what Builder and
    layout_json take)."""
    alone = len(page.sections) == 1
    cells, at = [], {}
    for r, row in enumerate(page.rows):
        for rc in row:
            envelope = rc.kind if rc.kind in ENVELOPES.values() else None
            spots = [(r, rc.column + i) for i in range(rc.span)] if envelope else None
            text = label_text(rc.block, rc.section_name, rc.prefixed, alone)
            cells.append(Cell(r, rc.column, rc.controls, rc.block, rc.section_name, rc.prefixed, text,
                              span=rc.span, vspan=rc.rows - 1, envelope=envelope, spots=spots, name=rc.name))
            at[(r, rc.column)] = rc.block
    labels = [Label(r, first, last - first + 1, text, at[(r, first)])
              for r, first, last, text, _ in page.labels]
    return Page(page.name, cells, labels)


# -- the project -------------------------------------------------------------

class Builder:
    def __init__(self, title, uri, options):
        self.uri = uri
        self.args = options
        self.title = title
        self.tiles = []
        self.slots = []
        self.reference = 0
        self.formats = {}     # NRPN/CC number -> formatter entry
        self.bindings = []    # (number, kind, symbol)
        self.mapping = []     # for the .map.json
        self.cc_next = None
        self.cc_used = set()
        colors = options.colors
        self.colors = (colors.split(",") if isinstance(colors, str) else colors) or PALETTE
        self.color_index = {}

    # numbers ---------------------------------------------------------------
    def next_cc(self, hint=None):
        """(channel, cc) for --midi cc: the port's own midi:binding CC on the
        first channel when it has one still free, else CC 1-119 without the
        bank select, data entry and (N)RPN controllers, channel after
        channel."""
        skip = {0, 6, 32, 38, 96, 97, 98, 99, 100, 101}
        if hint is not None and hint not in skip and 0 < hint < 120 \
                and (self.args.channel, hint) not in self.cc_used:
            self.cc_used.add((self.args.channel, hint))
            return (self.args.channel, hint)
        if self.cc_next is None:
            self.cc_next = [self.args.channel, 0]
        while True:
            self.cc_next[1] += 1
            if self.cc_next[1] > 119:
                self.cc_next = [self.cc_next[0] + 1, 1]
            if self.cc_next[1] not in skip and tuple(self.cc_next) not in self.cc_used:
                break
        if self.cc_next[0] > 16:
            raise SystemExit("%s: more controls than 16 channels of CCs hold" % self.title)
        self.cc_used.add(tuple(self.cc_next))
        return tuple(self.cc_next)

    def color(self, block, section_index):
        by = self.args.color_by
        if by == "kind":
            return None
        key = block.group_key if by == "group" else section_index
        key = (key, block.group_name) if by == "group" else key
        if key not in self.color_index:
            self.color_index[key] = len(self.color_index)
        return self.colors[self.color_index[key] % len(self.colors)]

    # values ----------------------------------------------------------------
    def message(self, port, number, lo=0, hi=NRPN_MAX):
        if self.args.midi == "cc":
            channel, cc = number
            return {"deviceId": channel - self.args.channel + 1, "type": "cc7",
                    "parameterNumber": cc, "min": lo, "max": min(hi, 127)}
        return {"deviceId": 1, "type": "nrpn", "parameterNumber": number,
                "min": lo, "max": hi, "lsbFirst": False, "resetRpn": False}

    def value(self, port, number, value_id="value"):
        """The value of a fader or envelope stage, and its formatter."""
        cc = self.args.midi == "cc"
        top = 127 if cc else NRPN_MAX
        kind = binding_kind(port)
        lo, hi = port.minimum, port.maximum
        if kind == K_INTEGER and (not cc or hi - lo <= 127):
            vmin, vmax = int(round(lo)), int(round(hi))
            value = {"id": value_id, "min": vmin, "max": vmax,
                     "defaultValue": int(round(min(max(port.default, lo), hi))),
                     "message": self.message(port, number, 0, vmax - vmin if not cc else 127)}
            if port.unit:
                value["formatter"] = "lv2Format"
                self.formats[self.key(number)] = {"k": "int", "u": port.unit}
            return value
        if cc and kind == K_LOG:
            # zynthian's CC curve for a logarithmic controller
            span = hi - lo
            x = min(max(port.default, lo), hi)
            t = math.log10(1 + 9 * (x - lo) / span) if span > 0 else 0
            default = round(t * top)
            fmt = {"k": "zlog", "lo": lo, "hi": hi}
        else:
            default = round(normalized(port, port.default) * top)
            fmt = {"k": "log" if kind == K_LOG else "lin", "lo": lo, "hi": hi}
        fmt["d"] = decimals(port)
        if port.unit:
            fmt["u"] = port.unit
        bipolar = lo < 0 < hi and abs(lo + hi) < 1e-9 * max(1, hi)
        if bipolar and not cc:
            vmin, vmax = -(top // 2), top - top // 2
        else:
            vmin, vmax = 0, top
        self.formats[self.key(number)] = fmt
        return {"id": value_id, "min": vmin, "max": vmax, "defaultValue": default + vmin,
                "message": self.message(port, number, 0, top), "formatter": "lv2Format"}, bipolar

    def key(self, number):
        if self.args.midi == "cc":
            channel, cc = number
            return (channel - self.args.channel) * 128 + cc
        return number

    # tiles -----------------------------------------------------------------
    def add_tile(self, tile, slot):
        self.reference += 1
        tile = dict(tile)
        tile["id"] = "t%d" % self.reference
        tile["reference"] = self.reference
        self.tiles.append(tile)
        self.slots.append({"id": slot, "tile": {"id": "s%d" % self.reference, "slotId": slot,
                                                "type": "ref", "tileId": tile["id"]}})

    def control_tile(self, port, number, name, color):
        kind = port.kind
        tile = {"type": "fader", "name": name, "color": color or KIND_COLORS[kind],
                "deviceId": 1, "visible": True, "primaryValue": "value", "span": 1}
        cc = self.args.midi == "cc"
        if kind == "list":
            n = len(port.points)
            items = []
            for i, (value, label) in enumerate(port.points):
                midi = i if not cc else (round(127 * i / (n - 1)) if n > 1 else 0)
                items.append({"value": midi, "label": shorten(label, ITEM_NAME) or str(value)})
            tile["type"] = "list"
            tile["values"] = [{"id": "value", "defaultValue": nearest_index(port, port.default),
                               "message": self.message(port, number, 0, n - 1 if not cc else 127),
                               "textValues": items}]
        elif kind in ("toggle", "trigger"):
            on = 1 if not cc else 127
            msg = self.message(port, number)
            msg.pop("min"), msg.pop("max")
            msg.update({"onValue": on, "offValue": 0})
            tile["type"] = "pad"
            tile["mode"] = "toggle" if kind == "toggle" else "momentary"
            tile["values"] = [{"id": "value", "message": msg,
                               "defaultValue": "on" if kind == "toggle" and port.default > port.minimum
                               else "off"}]
        else:
            value = self.value(port, number)
            bipolar = False
            if isinstance(value, tuple):
                value, bipolar = value
            elif value["min"] < 0 < value["max"]:
                bipolar = True
            tile["values"] = [value]
            tile["mode"] = "bipolar" if bipolar else "unipolar"
        if not color:
            tile["color"] = KIND_COLORS[kind]
        return tile

    def envelope_tile(self, cell, numbers, color, name):
        values, inputs = [], []
        order = ["attack", "decay", "sustain", "release"]
        staged = []
        pots = [6 * (r % 2) + c + 1 for r, c in cell.spots]
        for port, number, pot in zip(cell.ports, numbers, pots):
            stage = envelope_stage(port, True)
            staged.append((order.index(stage), stage, port, number, pot))
        for _, stage, port, number, pot in sorted(staged):
            value = self.value(port, number, stage)
            if isinstance(value, tuple):
                value = value[0]
            values.append(value)
            inputs.append({"potId": pot, "valueId": stage})
        return {"type": cell.envelope, "name": name, "color": color or KIND_COLORS["envelope"],
                "deviceId": 1, "visible": True, "primaryValue": values[0]["id"],
                "span": cell.span, "vspan": cell.vspan, "values": values,
                "inputs": sorted(inputs, key=lambda i: i["potId"])}

    def build(self, pages):
        layout_pages = {}
        section_ids = {}
        for page_index, page in enumerate(pages):
            layout_pages[str(page_index + 1)] = {"id": str(page_index + 1), "name": page.name}
            slot_base = page_index * 72
            colors = {}
            for cell in page.cells:
                block = cell.block
                sid = section_ids.setdefault(cell.section_name + "\0%d" % block.section,
                                             len(section_ids))
                color = colors[id(block)] = self.color(block, sid)
                strip = [block.group_name, split_prefix(block.group_name)[1], cell.section_name]
                numbers = []
                for port in cell.ports:
                    if self.args.midi == "cc":
                        numbers.append(self.next_cc(getattr(port, "cc_hint", None)))
                    else:
                        numbers.append(port.address)
                for port, number in zip(cell.ports, numbers):
                    kind = binding_kind(port)
                    if self.args.midi == "cc":
                        channel, cc = number
                        self.mapping.append({"channel": channel, "cc": cc, "symbol": port.symbol,
                                             "name": port.name, "kind": kind})
                    else:
                        self.bindings.append((number, kind, port.symbol))
                        self.mapping.append({"nrpn": number, "kind": kind, "symbol": port.symbol,
                                             "name": port.name, "port": getattr(port, "index", None)})
                slot = slot_base + (2 * cell.row + 1) * 6 + cell.col
                if cell.envelope:
                    tile = self.envelope_tile(cell, numbers, color,
                                              cell.name or shorten(cell.text, CONTROL_NAME))
                else:
                    tile = self.control_tile(cell.ports[0], numbers[0],
                                             cell.name or control_name(cell.ports[0], strip), color)
                self.add_tile(tile, slot)
            for label in page.labels:
                tile = {"type": "label", "name": label.text,
                        "color": colors.get(id(label.block)) or "FFFFFF", "span": label.span,
                        "vspan": 0}
                self.add_tile(tile, slot_base + (2 * label.row) * 6 + label.col)
        return layout_pages

    # Lua -------------------------------------------------------------------
    def lua(self):
        out = ["-- %s: generated by tools/lv2/electra_layout.py from zynthian's controllers" % self.title,
               "-- of <%s> (docs/lv2-to-electra.md). Do not edit by hand." % self.uri, ""]
        out.append("-- value display: NRPN/CC number -> {kind, lo, hi, decimals, unit}")
        out.append("local F = {")
        for number in sorted(self.formats):
            f = self.formats[number]
            parts = ['k="%s"' % f["k"]]
            for key in ("lo", "hi"):
                if key in f:
                    parts.append("%s=%s" % (key, lua_number(f[key])))
            if "d" in f:
                parts.append("d=%d" % f["d"])
            if f.get("u"):
                parts.append('u="%s"' % lua_string(f["u"]))
            out.append("  [%d]={%s}," % (number, ",".join(parts)))
        out.append("}")
        out.append(LUA_FORMAT % {"cc": "true" if self.args.midi == "cc" else "false",
                                 "base": self.args.channel})
        if self.args.midi != "cc":
            out.append("local URI = \"%s\"" % lua_string(self.uri))
            out.append("-- the binding: {NRPN number, kind, port symbol}")
            out.append("local B = {")
            for number, kind, symbol in self.bindings:
                out.append('  {%d,%d,"%s"},' % (number, kind, lua_string(symbol)))
            out.append("}")
            out.append(LUA_ANNOUNCE % {"head": ", ".join("0x%02X" % b for b in SYSEX_HEAD),
                                       "h1": SYSEX_HEAD[1], "h2": SYSEX_HEAD[2]})
        return "\n".join(out) + "\n"


LUA_FORMAT = r'''
local function number(x, d, u)
  if u == "Hz" and math.abs(x) >= 1000 then
    x, u = x / 1000, "kHz"
    if d < 1 then d = 1 end
  elseif u == "ms" and math.abs(x) >= 1000 then
    x, u, d = x / 1000, "s", 2
  end
  local text = string.format("%%." .. d .. "f", x)
  if text == string.format("%%." .. d .. "f", -0.0) then text = string.format("%%." .. d .. "f", 0) end
  if u and u ~= "" then
    if u == "%%" or u == "\194\176" then return text .. u end
    return text .. " " .. u
  end
  return text
end

local CC = %(cc)s
local function key(valueObject)
  local message = valueObject:getMessage()
  if CC then
    return (message:getDeviceId() - 1) * 128 + message:getParameterNumber()
  end
  return message:getParameterNumber()
end

-- the formatter of every fader and envelope stage: the port's value from
-- the knob's position (docs/lv2-to-electra.md, the value encoding)
function lv2Format(valueObject, value)
  local f = F[key(valueObject)]
  if f == nil then return tostring(value) end
  if f.k == "int" then return number(value, 0, f.u) end
  local min, max = valueObject:getMin(), valueObject:getMax()
  local t = 0
  if max > min then t = (value - min) / (max - min) end
  local x
  if f.k == "log" then
    x = f.lo * (f.hi / f.lo) ^ t
  elseif f.k == "zlog" then
    x = f.lo + (f.hi - f.lo) * (10 ^ t - 1) / 9
  else
    x = f.lo + (f.hi - f.lo) * t
  end
  return number(x, f.d or 2, f.u)
end
'''

LUA_ANNOUNCE = r'''
-- announce the plugin and the binding to zynthian (docs/lv2-to-electra.md):
-- F0 7D 5A 45 01 <URI> F7, then F0 7D 5A 45 02 (<NRPN MSB> <LSB> <kind>
-- <symbol> 00)... F7 in pieces, then F0 7D 5A 45 03 F7 (send me the values)
local HEAD = {%(head)s}

local function message(command, bytes)
  local data = {HEAD[1], HEAD[2], HEAD[3], command}
  for _, b in ipairs(bytes) do data[#data + 1] = b end
  midi.sendSysex(PORT_1, data)
end

local function ascii(text, bytes)
  for i = 1, #text do
    local b = string.byte(text, i)
    if b < 128 then bytes[#bytes + 1] = b end
  end
  return bytes
end

function announce()
  message(1, ascii(URI, {}))
  local bytes = {}
  for _, b in ipairs(B) do
    if #bytes + #b[3] + 4 > 200 then
      message(2, bytes)
      bytes = {}
    end
    bytes[#bytes + 1] = (b[1] >> 7) & 0x7F
    bytes[#bytes + 1] = b[1] & 0x7F
    bytes[#bytes + 1] = b[2]
    ascii(b[3], bytes)
    bytes[#bytes + 1] = 0
  end
  if #bytes > 0 then message(2, bytes) end
  message(3, {})
end

function preset.onReady()
  announce()
end

-- the driver asks with F0 7D 5A 45 10 F7 when it starts (zynthian started
-- after the preset was loaded)
function midi.onSysex(midiInput, sysexBlock)
  if sysexBlock:getLength() >= 5 and sysexBlock:peek(2) == 0x7D
      and sysexBlock:peek(3) == %(h1)d and sysexBlock:peek(4) == %(h2)d
      and sysexBlock:peek(5) == 0x10 then
    announce()
  end
end
'''


def lua_string(text):
    return text.replace("\\", "\\\\").replace('"', '\\"')


def lua_number(x):
    if isinstance(x, int) or float(x).is_integer():
        return str(int(x))
    return repr(float(x))


def safe_filename(name):
    return re.sub(r"[^A-Za-z0-9._ +-]", "_", name).strip() or "plugin"



def pages_of(screens, packing="blocks", columns=COLUMNS, rows=ROWS):
    """The Electra pages for zynthian's screens ([(page name, group key,
    group name, [Control])]): [Page], path controls left out. packing:
    "blocks" (a screen a 2 x 2 block of the mk2's grid) or "rows"
    (pack_rows on a grid of columns x rows, the mk2's 6 x 6 by default)."""
    if packing not in PACKINGS:
        raise ValueError("packing %r, not one of %s" % (packing, ", ".join(PACKINGS)))
    if packing == "rows":
        return [row_page(page) for page in pack_rows(screens, columns, rows)]
    screens = [(n, k, g, [c for c in cs if c.kind != "path"]) for n, k, g, cs in screens]
    screens = [s for s in screens if s[3]]
    return paginate(sections_of(screens))


def layout_json(screens, packing="blocks", columns=COLUMNS, rows=ROWS):
    """pages_of() in a stable, JSON-serialisable form (the fixtures
    tests/fixtures/layout-rows/ and layout-zynthian/ compare this):
    [{"name", "cells": [{"row", "col", "span", "rows", "kind", "symbol",
    "name"} or for an envelope {..., "kind": "adsr"/"adr", "name": its label,
    "stages": [{"stage", "symbol", "name", "col", "row"}]}], "labels": [{"row",
    "col", "span", "text"}]}]; rows and columns from 0, "rows" the height in
    cells."""
    out = []
    for page in pages_of(screens, packing, columns, rows):
        cells = []
        for cell in page.cells:
            block = cell.block
            strip = [block.group_name, split_prefix(block.group_name)[1], cell.section_name]
            entry = {"row": cell.row, "col": cell.col, "span": cell.span, "rows": cell.rows}
            if cell.envelope:
                stages = []
                for port, (r, c) in zip(cell.ports, cell.spots):
                    stages.append({"stage": envelope_stage(port, True), "symbol": port.symbol,
                                   "name": control_name(port, strip), "row": r, "col": c})
                entry.update(kind=cell.envelope, name=cell.name or shorten(cell.text, CONTROL_NAME),
                             stages=stages)
            else:
                port = cell.ports[0]
                entry.update(kind=port.kind, symbol=port.symbol,
                             name=cell.name or control_name(port, strip))
            cells.append(entry)
        labels = [{"row": l.row, "col": l.col, "span": l.span, "text": l.text} for l in page.labels]
        out.append({"name": page.name, "cells": cells, "labels": labels})
    return out


def build_projects(title, uri, screens, options, description=""):
    """[(title, project, lua, mapping)] for zynthian's screens of Controls,
    packed as options.packing says."""
    pages = pages_of(screens, getattr(options, "packing", "blocks"))
    parts = [pages[i:i + MAX_PAGES] for i in range(0, len(pages), MAX_PAGES)]
    result = []
    for n, part in enumerate(parts):
        name = title if len(parts) == 1 else "%s %d" % (title, n + 1)
        builder = Builder(name, uri, options)
        layout_pages = builder.build(part)
        if options.midi == "cc":
            channels = sorted({m["channel"] for m in builder.mapping}) or [options.channel]
            devices = [{"id": ch - options.channel + 1, "name": "zynthian %d" % ch, "port": 1,
                        "channel": ch, "instrumentId": "generic-midi"} for ch in channels]
        else:
            devices = [{"id": 1, "name": "zynthian", "port": 1, "channel": options.channel,
                        "instrumentId": "generic-midi"}]
        lua = builder.lua()
        project = {
            "schemaVersion": 3, "presetVersion": 3, "targetDevice": "mk2",
            "id": "zyn-" + re.sub(r"[^a-z0-9]", "", name.lower())[:16],
            "name": shorten(name, PAGE_NAME), "description": description,
            "lua": lua, "routerLua": "", "devices": devices, "tiles": builder.tiles,
            "categories": [], "firstPageId": 1,
            "layouts": [
                {"id": "mk2", "targetDevice": "mk2", "name": "mk2", "slots": builder.slots,
                 "pages": layout_pages},
                {"id": "mini", "targetDevice": "mini", "name": "mini", "slots": [], "pages": {}},
            ],
        }
        mapping = {"uri": uri, "preset": name, "midi": options.midi, "channel": options.channel,
                   "controls": builder.mapping}
        result.append((name, project, lua, mapping))
    return result
