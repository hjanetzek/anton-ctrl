"""electra_png.py - RGB PNG reading, writing, comparing and contact sheets,
with the Python standard library only (zlib), for the walker and the
regression scripts.

Reads 8-bit RGB and RGBA PNGs, non-interlaced, with any of the five row
filters (build/electra writes filter 0; other tools may not).
"""
import struct
import zlib


class Image:
    def __init__(self, width, height, pixels=None):
        self.width = width
        self.height = height
        self.pixels = pixels if pixels is not None else bytearray(width * height * 3)

    def get(self, x, y):
        i = (y * self.width + x) * 3
        return tuple(self.pixels[i:i + 3])


def _chunks(data):
    pos = 8
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        yield kind, data[pos + 8:pos + 8 + length]
        pos += 12 + length


def read(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("%s: not a PNG" % path)
    idat = b""
    width = height = channels = 0
    for kind, body in _chunks(data):
        if kind == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or colour not in (2, 6) or interlace:
                raise ValueError("%s: only 8-bit RGB/RGBA, not interlaced" % path)
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat += body
    raw = zlib.decompress(idat)
    stride = width * channels
    out = bytearray(width * height * 3)
    previous = bytearray(stride)
    pos = 0
    for y in range(height):
        kind = raw[pos]
        row = bytearray(raw[pos + 1:pos + 1 + stride])
        pos += 1 + stride
        if kind == 1:
            for i in range(channels, stride):
                row[i] = (row[i] + row[i - channels]) & 0xFF
        elif kind == 2:
            for i in range(stride):
                row[i] = (row[i] + previous[i]) & 0xFF
        elif kind == 3:
            for i in range(stride):
                left = row[i - channels] if i >= channels else 0
                row[i] = (row[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif kind == 4:
            for i in range(stride):
                a = row[i - channels] if i >= channels else 0
                b = previous[i]
                c = previous[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                row[i] = (row[i] + pred) & 0xFF
        if channels == 3:
            out[y * width * 3:(y + 1) * width * 3] = row
        else:
            rgb = bytearray(width * 3)
            rgb[0::3] = row[0::4]
            rgb[1::3] = row[1::4]
            rgb[2::3] = row[2::4]
            out[y * width * 3:(y + 1) * width * 3] = rgb
        previous = row
    return Image(width, height, out)


def write(path, image):
    rows = b"".join(b"\x00" + bytes(image.pixels[y * image.width * 3:(y + 1) * image.width * 3])
                    for y in range(image.height))

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", image.width, image.height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(rows, 9)))
        f.write(chunk(b"IEND", b""))


def compare(a, b, tolerance=0, ignore=()):
    """the number of pixels where a channel differs by more than tolerance,
    and the bounding box of them (None when equal); sizes must match.
    ignore: rectangles (x0, y0, x1, y1), exclusive ends, left out"""
    if (a.width, a.height) != (b.width, b.height):
        return a.width * a.height, (0, 0, a.width, a.height)
    count = 0
    box = None
    pa, pb = a.pixels, b.pixels
    if tolerance == 0 and pa == pb:
        return 0, None
    for y in range(a.height):
        start = y * a.width * 3
        if pa[start:start + a.width * 3] == pb[start:start + a.width * 3]:
            continue
        for x in range(a.width):
            if any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in ignore):
                continue
            i = start + x * 3
            if (abs(pa[i] - pb[i]) > tolerance or abs(pa[i + 1] - pb[i + 1]) > tolerance
                    or abs(pa[i + 2] - pb[i + 2]) > tolerance):
                count += 1
                if box is None:
                    box = [x, y, x, y]
                else:
                    box = [min(box[0], x), min(box[1], y), max(box[2], x), max(box[3], y)]
    return count, (tuple(box) if box else None)


def scaled(image, factor):
    """smaller by an integer factor: the average of each factor x factor block"""
    w, h = image.width // factor, image.height // factor
    out = Image(w, h)
    src = image.pixels
    n = factor * factor
    for y in range(h):
        for x in range(w):
            r = g = b = 0
            for dy in range(factor):
                i = ((y * factor + dy) * image.width + x * factor) * 3
                for dx in range(factor):
                    r += src[i]
                    g += src[i + 1]
                    b += src[i + 2]
                    i += 3
            o = (y * w + x) * 3
            out.pixels[o] = r // n
            out.pixels[o + 1] = g // n
            out.pixels[o + 2] = b // n
    return out


def contact_sheet(images, columns=4, factor=4, gap=8, background=(40, 40, 44)):
    """thumbnails in a grid, in order, left to right and top to bottom"""
    thumbs = [scaled(i, factor) for i in images]
    if not thumbs:
        return Image(1, 1)
    tw, th = thumbs[0].width, thumbs[0].height
    rows = (len(thumbs) + columns - 1) // columns
    sheet = Image(gap + columns * (tw + gap), gap + rows * (th + gap))
    sheet.pixels[:] = bytes(background) * (sheet.width * sheet.height)
    for n, t in enumerate(thumbs):
        ox = gap + (n % columns) * (tw + gap)
        oy = gap + (n // columns) * (th + gap)
        for y in range(t.height):
            d = ((oy + y) * sheet.width + ox) * 3
            sheet.pixels[d:d + t.width * 3] = t.pixels[y * t.width * 3:(y + 1) * t.width * 3]
    return sheet
