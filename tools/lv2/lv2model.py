"""lv2model.py - an LV2 plugin's control ports as zynthian sees them.

Reads the plugin from its bundle's Turtle files (ttl.py) and describes each
input control port the way zynthian-ui does (zyngine/zynthian_lv2.py,
_get_plugin_ports, and zynthian_engine_jalv.get_lv2_controllers_dict), then
groups them into zynthian's controller pages (zynthian_engine.
generate_ctrl_screens):

- controllers sorted by display priority, highest first (lv2:displayPriority
  of the port plus 1000000 times that of its group; stable, so port order
  otherwise);
- grouped by the symbol of their port group (pg:group -> lv2:symbol), in the
  order the groups first appear; the group's name is its lv2:name (or
  rdfs:label), else its symbol; controllers without a group symbol (no group,
  or a group without lv2:symbol) all go to "Params";
- each group split into pages of 4, skipping notOnGUI controllers: a group of
  up to 4 controllers (counted before the skip) is one page with the group's
  name, a larger one pages "<name> 1", "<name> 2", ...

A controller is a list when the port has two scale points or more (whatever
its port properties: zynthian then offers only those values), else a toggle
(lv2:toggled), a trigger (epp:trigger), an integer (lv2:integer) or a
continuous value (logarithmic with epp:logarithmic).
"""
from pathlib import Path

import ttl

LV2 = "http://lv2plug.in/ns/lv2core#"
PG = "http://lv2plug.in/ns/ext/port-groups#"
EPP = "http://lv2plug.in/ns/ext/port-props#"
UNITS = "http://lv2plug.in/ns/extensions/units#"
PARAM = "http://lv2plug.in/ns/ext/parameters#"
PATCH = "http://lv2plug.in/ns/ext/patch#"
ATOM = "http://lv2plug.in/ns/ext/atom#"
RDFS = "http://www.w3.org/2000/01/rdf-schema#"
DOAP = "http://usefulinc.com/ns/doap#"
MIDI = "http://lv2plug.in/ns/ext/midi#"
RDF = ttl.RDF
TYPE = RDF + "type"

ENVELOPE = ["delay", "attack", "hold", "decay", "sustain", "fade", "release"]

# units:unit -> the suffix shown after the value (units.ttl's units:symbol)
UNIT_SYMBOLS = {
    "bar": "bars", "beat": "beats", "bpm": "BPM", "cent": "ct", "cm": "cm", "coef": "",
    "db": "dB", "degree": "°", "frame": "fr", "hz": "Hz", "inch": "in", "khz": "kHz",
    "km": "km", "m": "m", "mhz": "MHz", "midiNote": "", "mile": "mi", "min": "min",
    "mm": "mm", "ms": "ms", "oct": "oct", "pc": "%", "s": "s", "semitone12TET": "st",
}


class Port:
    """An input control port (or a patch:writable parameter) of a plugin."""

    def __init__(self, **kw):
        self.__dict__.update(kw)

    def __repr__(self):
        return "Port(%s %s %s)" % (self.index, self.symbol, self.kind)


class Plugin:
    def __init__(self, uri, name, classes, ports, params, outputs, bundle):
        self.uri = uri
        self.name = name
        self.classes = classes
        self.ports = ports          # input control ports, port order
        self.params = params        # patch:writable parameters (no port index)
        self.outputs = outputs      # output control ports (monitors)
        self.bundle = bundle

    @property
    def is_instrument(self):
        return LV2 + "InstrumentPlugin" in self.classes

    def controllers(self):
        """The ports zynthian makes controllers of, in its order (display
        priority, then port order); patch:writable parameters after the ports,
        as zynthian appends them."""
        ctrls = list(self.ports) + list(self.params)
        return sorted(ctrls, key=lambda p: -p.display_priority)

    def groups(self):
        """[(group key, group name, [ports])] in zynthian's order, notOnGUI
        ports included (marked); see zynthian_engine.generate_ctrl_screens."""
        order, groups = [], {}
        for port in self.controllers():
            key = port.group_symbol
            if key not in groups:
                groups[key] = [port.group_name or key, []]
                order.append(key)
            groups[key][1].append(port)
        if None in groups:
            groups[None][0] = "Params"
        return [(key, groups[key][0], groups[key][1]) for key in order]

    def zynthian_pages(self):
        """[(page name, group key, group name, [ports])]: zynthian's
        controller pages, 4 controllers each, notOnGUI ports left out."""
        pages = []
        for key, name, ports in self.groups():
            count = 0 if len(ports) <= 4 else 1
            chunk = []
            for port in ports:
                if port.not_on_gui:
                    continue
                chunk.append(port)
                if len(chunk) >= 4:
                    pages.append((screen_name(name, count), key, name, chunk))
                    chunk = []
                    count += 1
            if chunk:
                pages.append((screen_name(name, count), key, name, chunk))
        return pages


def screen_name(name, i):
    return "%s %d" % (name, i) if i > 0 else name


def lilv_symbol(uri):
    """The symbol lilv derives from a URI without lv2:symbol
    (lilv_world_get_symbol): the fragment, else the query, else the last
    path segment, with characters outside [A-Za-z] (and digits after the
    first) replaced by '_'."""
    from urllib.parse import urlsplit
    parts = urlsplit(uri)
    if "#" in uri:
        text = uri.split("#", 1)[1]
    elif parts.query:
        text = parts.query
    else:
        path = parts.path
        text = path.rsplit("/", 1)[-1] if "/" in path else path
    return "".join(c if (c.isascii() and c.isalpha()) or (i > 0 and c.isdigit()) else "_"
                   for i, c in enumerate(text)) or "_"


def first(graph, s, *preds):
    for p in preds:
        v = graph.value(s, p)
        if v is not None:
            return v
    return None


def unit_symbol(graph, port):
    unit = graph.value(port, UNITS + "unit")
    if unit is None:
        return ""
    if isinstance(unit, ttl.BNode):
        sym = graph.value(unit, UNITS + "symbol")
        if sym is not None:
            return str(sym)
        render = graph.value(unit, UNITS + "render")
        if render is not None:
            return str(render).replace("%f", "").replace("%d", "").replace("%.1f", "").strip()
        return ""
    if unit.startswith(UNITS):
        return UNIT_SYMBOLS.get(unit[len(UNITS):], "")
    return ""


def group_info(graph, group):
    if group is None:
        return None, None, 0
    name = first(graph, group, LV2 + "name", RDFS + "label")
    symbol = graph.value(group, LV2 + "symbol")
    prio = ttl.number(graph.value(group, LV2 + "displayPriority"), 0)
    return (str(name) if name is not None else None,
            str(symbol) if symbol is not None else None, int(prio))


def describe(graph, node, index, is_param=False):
    props = set(graph.objects(node, LV2 + "portProperty"))
    if is_param:
        rng = graph.value(node, RDFS + "range")
        props |= {LV2 + "toggled"} if rng == ATOM + "Bool" else set()
        props |= {LV2 + "integer"} if rng == ATOM + "Int" else set()
        if graph.value(node, LV2 + "enumeration") is not None:
            props.add(LV2 + "enumeration")
        if graph.value(node, EPP + "logarithmic") is not None:
            props.add(EPP + "logarithmic")
        is_path = rng == ATOM + "Path"
        name = graph.value(node, RDFS + "label")
        symbol = graph.value(node, LV2 + "symbol") or lilv_symbol(node)
    else:
        is_path = False
        name = graph.value(node, LV2 + "name")
        symbol = graph.value(node, LV2 + "symbol")
    designation = graph.value(node, LV2 + "designation")
    envelope = filt = None
    if designation and designation.startswith(PARAM):
        local = designation[len(PARAM):]
        if local in ENVELOPE:
            envelope = local
        elif local in ("cutoffFrequency", "resonance"):
            filt = local
    points = []
    for sp in graph.objects(node, LV2 + "scalePoint"):
        value = ttl.number(graph.value(sp, RDF + "value"))
        label = graph.value(sp, RDFS + "label")
        if value is not None:
            points.append((value, str(label) if label is not None else str(value)))
    points.sort(key=lambda p: p[0])
    vmin = ttl.number(graph.value(node, LV2 + "minimum"))
    vmax = ttl.number(graph.value(node, LV2 + "maximum"))
    vdef = ttl.number(graph.value(node, LV2 + "default"))
    if vmin is None:
        vmin = points[0][0] if points else 0.0
    if vmax is None:
        vmax = points[-1][0] if points else 1.0
    if vdef is None:
        vdef = vmin
    gname, gsymbol, gprio = group_info(graph, graph.value(node, PG + "group"))
    prio = int(ttl.number(graph.value(node, LV2 + "displayPriority"), 0))
    if gprio > 0:
        prio += 1000000 * gprio
    toggled = LV2 + "toggled" in props
    trigger = EPP + "trigger" in props
    integer = LV2 + "integer" in props
    if len(points) > 1:
        kind = "list"
    elif is_path:
        kind = "path"
    elif toggled:
        kind = "toggle"
    elif trigger and not integer:
        kind = "trigger"
    elif integer:
        kind = "integer"
    else:
        kind = "float"
    cc_hint = None
    binding = graph.value(node, MIDI + "binding")
    if binding is not None:
        cc_hint = ttl.number(graph.value(binding, MIDI + "controllerNumber"))
    return Port(
        cc_hint=cc_hint, index=index, symbol=str(symbol), name=str(name if name is not None else symbol),
        minimum=vmin, maximum=vmax, default=vdef, points=points, kind=kind,
        integer=integer, toggled=toggled, trigger=trigger,
        enumeration=LV2 + "enumeration" in props,
        logarithmic=EPP + "logarithmic" in props,
        not_on_gui=EPP + "notOnGUI" in props,
        envelope=envelope, filter=filt,
        bypass=designation == LV2 + "enabled",
        unit=unit_symbol(graph, node),
        group_name=gname, group_symbol=gsymbol, display_priority=prio,
        is_param=is_param)


def load_bundle(path):
    """The plugins described by an LV2 bundle (a directory of .ttl files, or
    one .ttl file): [Plugin]."""
    path = Path(path)
    files = sorted(path.glob("*.ttl")) if path.is_dir() else [path]
    graph = ttl.Graph()
    for f in files:
        graph.parse_file(f)
    bundle = path if path.is_dir() else path.parent
    plugins = []
    # a plugin: typed lv2:Plugin or one of its subclasses (lv2:InstrumentPlugin
    # ...: zynthian's curated JUCE bundles leave lv2:Plugin to the manifest
    # they do not ship), with ports or parameters
    candidates = []
    for s, p, o in graph.triples:
        if p == TYPE and o.startswith(LV2) and o.endswith("Plugin") and s not in candidates:
            if graph.value(s, LV2 + "port") is not None or graph.value(s, PATCH + "writable") is not None \
                    or o == LV2 + "Plugin":
                candidates.append(s)
    for uri in candidates:
        name = first(graph, uri, DOAP + "name", RDFS + "label")
        classes = set(graph.objects(uri, TYPE))
        ports, outputs = [], []
        for node in graph.objects(uri, LV2 + "port"):
            types = set(graph.objects(node, TYPE))
            index = ttl.number(graph.value(node, LV2 + "index"))
            if LV2 + "ControlPort" not in types or index is None:
                continue
            port = describe(graph, node, int(index))
            if LV2 + "InputPort" in types:
                ports.append(port)
            elif LV2 + "OutputPort" in types:
                outputs.append(port)
        ports.sort(key=lambda p: p.index)
        outputs.sort(key=lambda p: p.index)
        params = [describe(graph, node, None, is_param=True)
                  for node in graph.objects(uri, PATCH + "writable")]
        plugins.append(Plugin(str(uri), str(name) if name else str(uri).rsplit("/", 1)[-1],
                              classes, ports, params, outputs, bundle))
    return plugins
