"""ttl.py - a small Turtle (RDF 1.1) reader, enough for LV2 bundles.

    graph = ttl.Graph()
    graph.parse_file("amsynth.lv2/amsynth.ttl")
    graph.objects(subject, LV2 + "port")

rdflib is not a dependency (it is not installed everywhere this runs); this
covers what LV2 data uses: @prefix/@base (and SPARQL-style PREFIX/BASE),
IRIs (relative ones resolved against the file), prefixed names, `a`, blank
nodes ([ ... ] and _:name), collections ( ... ), predicate lists (;) and object
lists (,), string literals (short and long, double or single quoted) with escapes,
language tags and ^^datatypes, numbers (integer, decimal, double) and
booleans. Not covered: RDF-star, and the corner cases of local names
(escapes, a trailing dot).

Terms: an IRI is a str, a blank node a BNode (a str subclass, "_:..."), a
literal a Literal (a str subclass with .datatype and .lang; .value is the
Python value for numbers and booleans).
"""
import os
import re
from urllib.parse import urljoin
from pathlib import Path

RDF = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
XSD = "http://www.w3.org/2001/XMLSchema#"


class BNode(str):
    pass


class Literal(str):
    def __new__(cls, text, datatype=None, lang=None):
        obj = str.__new__(cls, text)
        obj.datatype = datatype
        obj.lang = lang
        return obj

    @property
    def value(self):
        if self.datatype in (XSD + "integer", XSD + "int", XSD + "long", XSD + "short"):
            return int(self)
        if self.datatype in (XSD + "decimal", XSD + "double", XSD + "float"):
            return float(self)
        if self.datatype == XSD + "boolean":
            return str(self) == "true"
        return str(self)


class ParseError(Exception):
    pass


TOKEN = re.compile(r"""
    (?P<ws>[ \t\r\n]+|\#[^\n]*)
  | (?P<iri><[^<>"{}|^`\\\x00-\x20]*>)
  | (?P<lstr>\"\"\"(?:[^"\\]|\\.|"(?!""))*\"\"\"|'''(?:[^'\\]|\\.|'(?!''))*''')
  | (?P<str>"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*')
  | (?P<lang>@[a-zA-Z]+(?:-[a-zA-Z0-9]+)*)
  | (?P<dtype>\^\^)
  | (?P<num>[+-]?(?:[0-9]+\.[0-9]*[eE][+-]?[0-9]+|\.[0-9]+[eE][+-]?[0-9]+|[0-9]+[eE][+-]?[0-9]+
                 |[0-9]*\.[0-9]+|[0-9]+))
  | (?P<bnode>_:[A-Za-z0-9_][A-Za-z0-9_.\-]*)
  | (?P<pname>(?:[A-Za-z][A-Za-z0-9_.\-]*)?:(?:[A-Za-z0-9_:%\-](?:[A-Za-z0-9_.:%\-]*[A-Za-z0-9_:%\-])?)?)
  | (?P<word>[A-Za-z][A-Za-z0-9_]*)
  | (?P<punct>[\[\]\(\),;.])
""", re.X)

ESCAPES = {"t": "\t", "b": "\b", "n": "\n", "r": "\r", "f": "\f", '"': '"', "'": "'", "\\": "\\"}


def unescape(text):
    def repl(m):
        s = m.group(0)
        if s[1] in "uU":
            return chr(int(s[2:], 16))
        return ESCAPES.get(s[1], s[1])
    return re.sub(r"\\(?:u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8}|.)", repl, text)


def tokenize(text):
    pos, tokens = 0, []
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            line = text.count("\n", 0, pos) + 1
            raise ParseError("line %d: cannot read %r" % (line, text[pos:pos + 30]))
        kind = m.lastgroup
        if kind != "ws":
            tokens.append((kind, m.group(0), pos))
        pos = m.end()
    return tokens


class Graph:
    def __init__(self):
        self.triples = []
        self._index = {}
        self._bnodes = 0
        self.prefixes = {}

    # -- queries -----------------------------------------------------------
    def add(self, s, p, o):
        self.triples.append((s, p, o))
        self._index.setdefault(s, {}).setdefault(p, []).append(o)

    def objects(self, s, p):
        return list(self._index.get(s, {}).get(p, []))

    def value(self, s, p, default=None):
        values = self._index.get(s, {}).get(p)
        return values[0] if values else default

    def subjects(self, p, o):
        return [s for s, ps in self._index.items() if o in ps.get(p, ())]

    def predicates(self, s):
        return dict(self._index.get(s, {}))

    # -- parsing -----------------------------------------------------------
    def parse_file(self, path):
        path = Path(path)
        base = "file://" + os.path.abspath(path)
        self.parse(path.read_text(encoding="utf-8", errors="replace"), base)

    def parse(self, text, base="file:///"):
        Parser(self, tokenize(text), base).document()

    def new_bnode(self):
        self._bnodes += 1
        return BNode("_:b%d" % self._bnodes)


class Parser:
    def __init__(self, graph, tokens, base):
        self.g = graph
        self.t = tokens
        self.i = 0
        self.base = base
        self.prefixes = {}
        self.labels = {}

    def peek(self, offset=0):
        j = self.i + offset
        return self.t[j] if j < len(self.t) else (None, None, None)

    def next(self):
        tok = self.peek()
        self.i += 1
        return tok

    def expect(self, value):
        kind, text, pos = self.next()
        if text != value:
            raise ParseError("expected %r, got %r at %s" % (value, text, pos))

    def document(self):
        while self.peek()[0] is not None:
            kind, text, _ = self.peek()
            if text in ("@prefix", "@base") or kind == "lang" and text in ("@prefix", "@base"):
                self.next()
                self.directive(text[1:], True)
            elif kind == "word" and text.upper() in ("PREFIX", "BASE"):
                self.next()
                self.directive(text.lower(), False)
            else:
                self.triples()
                self.expect(".")
        self.g.prefixes.update(self.prefixes)

    def directive(self, which, dotted):
        if which == "prefix":
            kind, name, _ = self.next()
            if kind != "pname" or not name.endswith(":"):
                raise ParseError("bad prefix name %r" % name)
            iri = self.iri_token(self.next())
            self.prefixes[name[:-1]] = iri
        else:
            self.base = self.iri_token(self.next())
        if dotted:
            self.expect(".")

    def iri_token(self, tok):
        kind, text, pos = tok
        if kind != "iri":
            raise ParseError("expected an IRI at %s, got %r" % (pos, text))
        return urljoin(self.base, unescape(text[1:-1]))

    def triples(self):
        kind, text, _ = self.peek()
        if text == "[":
            subject = self.blank_node_property_list()
            if self.peek()[1] != ".":
                self.predicate_object_list(subject)
        else:
            subject = self.term()
            self.predicate_object_list(subject)

    def predicate_object_list(self, subject):
        while True:
            kind, text, _ = self.peek()
            if text in (".", "]", None):
                return
            predicate = RDF + "type" if (kind == "word" and text == "a") else None
            if predicate:
                self.next()
            else:
                predicate = self.term()
            while True:
                self.g.add(subject, predicate, self.object())
                if self.peek()[1] == ",":
                    self.next()
                    continue
                break
            if self.peek()[1] != ";":
                return
            while self.peek()[1] == ";":
                self.next()

    def object(self):
        text = self.peek()[1]
        if text == "[":
            return self.blank_node_property_list()
        if text == "(":
            return self.collection()
        return self.term(literal_ok=True)

    def blank_node_property_list(self):
        self.expect("[")
        node = self.g.new_bnode()
        self.predicate_object_list(node)
        self.expect("]")
        return node

    def collection(self):
        self.expect("(")
        items = []
        while self.peek()[1] != ")":
            items.append(self.object())
        self.next()
        if not items:
            return RDF + "nil"
        head = node = self.g.new_bnode()
        for n, item in enumerate(items):
            self.g.add(node, RDF + "first", item)
            rest = self.g.new_bnode() if n + 1 < len(items) else RDF + "nil"
            self.g.add(node, RDF + "rest", rest)
            node = rest
        return head

    def term(self, literal_ok=False):
        kind, text, pos = self.next()
        if kind == "iri":
            return self.iri_token((kind, text, pos))
        if kind == "pname":
            prefix, _, local = text.partition(":")
            if prefix not in self.prefixes:
                raise ParseError("unknown prefix %r at %s" % (prefix, pos))
            return self.prefixes[prefix] + local
        if kind == "bnode":
            if text not in self.labels:
                self.labels[text] = self.g.new_bnode()
            return self.labels[text]
        if text == "[":
            self.i -= 1
            return self.blank_node_property_list()
        if not literal_ok:
            raise ParseError("unexpected %r at %s" % (text, pos))
        if kind in ("str", "lstr"):
            q = 3 if kind == "lstr" else 1
            value = unescape(text[q:-q])
            nkind, ntext, _ = self.peek()
            if nkind == "lang":
                self.next()
                return Literal(value, lang=ntext[1:])
            if nkind == "dtype":
                self.next()
                return Literal(value, datatype=self.term())
            return Literal(value, datatype=XSD + "string")
        if kind == "num":
            if re.search(r"[eE]", text):
                return Literal(text, XSD + "double")
            if "." in text:
                return Literal(text, XSD + "decimal")
            return Literal(text, XSD + "integer")
        if kind == "word" and text in ("true", "false"):
            return Literal(text, XSD + "boolean")
        raise ParseError("unexpected %r at %s" % (text, pos))


def number(term, default=None):
    """A literal as int or float (typed or not); default when it is none."""
    if term is None:
        return default
    try:
        value = float(str(term))
    except ValueError:
        return default
    return int(value) if value.is_integer() and "." not in str(term) and "e" not in str(term).lower() else value
