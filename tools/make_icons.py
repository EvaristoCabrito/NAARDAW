"""Gera os ícones do NAAR (etapa 10, D-110) sem biblioteca externa.

    python tools/make_icons.py

Escreve src/app/naar.ico (o programa) e src/app/naar_doc.ico (o projeto
.naar), cada um com 16, 20, 24, 32, 40, 48, 64 e 256 pixels: até 64 em
bitmap de 32 bits com alfa (o Windows carrega direto, sem decodificar PNG ao
criar a janela) e o de 256 em PNG (Windows Vista em diante). O desenho é vetorial e cada tamanho é
rasterizado com 4x4 amostras por pixel, para ficar nítido também em 16 px:
- programa: quadrado arredondado azul-escuro com cinco barras de forma de
  onda, do verde-água ao azul;
- projeto: folha clara com o canto dobrado e o ícone do programa no meio.
"""

import os
import struct
import sys
import zlib

SIZES = (16, 20, 24, 32, 40, 48, 64, 256)
SUB = 4  # amostras por eixo

BG_TOP = (0x1F, 0x29, 0x3D)
BG_BOTTOM = (0x0E, 0x13, 0x1F)
BAR_TOP = (0x4F, 0xE0, 0xC8)
BAR_BOTTOM = (0x2F, 0x8F, 0xF0)
PAGE = (0xF3, 0xF5, 0xF8)
PAGE_EDGE = (0xB8, 0xC0, 0xCC)
FOLD = (0xD9, 0xDE, 0xE6)

# Barras da forma de onda: centro x e meia altura, em frações do quadrado.
BARS = ((0.22, 0.13), (0.36, 0.25), (0.50, 0.34), (0.64, 0.22), (0.78, 0.11))
BAR_HALF_WIDTH = 0.055


def in_round_rect(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def app_color(u, v):
    """Cor (r, g, b, a) do ícone do programa no ponto (u, v) de 0..1."""
    if not in_round_rect(u, v, 0.02, 0.02, 0.98, 0.98, 0.22):
        return None
    for cx, half in BARS:
        if in_round_rect(u, v, cx - BAR_HALF_WIDTH, 0.5 - half, cx + BAR_HALF_WIDTH, 0.5 + half,
                         BAR_HALF_WIDTH):
            return mix(BAR_TOP, BAR_BOTTOM, (v - 0.16) / 0.68)
    return mix(BG_TOP, BG_BOTTOM, v)


def doc_color(u, v):
    """Cor do ícone do projeto: folha com o canto dobrado e o programa dentro."""
    x0, y0, x1, y1, fold = 0.16, 0.04, 0.84, 0.96, 0.2
    inside = x0 <= u <= x1 and y0 <= v <= y1 and not (u > x1 - fold and v < y0 + fold and
                                                       (u - (x1 - fold)) > (v - y0))
    if not inside:
        return None
    # Canto dobrado: triângulo abaixo da diagonal.
    if u > x1 - fold and v < y0 + fold:
        return FOLD
    edge = 0.025
    if u < x0 + edge or u > x1 - edge or v > y1 - edge or v < y0 + edge:
        return PAGE_EDGE
    # O programa, menor, no meio da folha.
    s0, s1 = 0.26, 0.74
    su, sv = (u - s0) / (s1 - s0), (v - 0.36) / (s1 - s0)
    if 0.0 <= su <= 1.0 and 0.0 <= sv <= 1.0:
        c = app_color(su, sv)
        if c is not None:
            return c
    return PAGE


def render(size, shape):
    rows = []
    for py in range(size):
        row = bytearray()
        for px in range(size):
            acc = [0.0, 0.0, 0.0]
            hits = 0
            for sy in range(SUB):
                for sx in range(SUB):
                    u = (px + (sx + 0.5) / SUB) / size
                    v = (py + (sy + 0.5) / SUB) / size
                    c = shape(u, v)
                    if c is not None:
                        hits += 1
                        for i in range(3):
                            acc[i] += c[i]
            if hits == 0:
                row += b"\x00\x00\x00\x00"
            else:
                row += bytes(round(acc[i] / hits) for i in range(3))
                row.append(round(255 * hits / (SUB * SUB)))
        rows.append(bytes(row))
    return rows


def png(size, rows):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    raw = b"".join(b"\x00" + r for r in rows)
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw, 9)) +
            chunk(b"IEND", b""))


def dib(size, rows):
    # BITMAPINFOHEADER com a altura dobrada (imagem + máscara), pixels BGRA de
    # baixo para cima e a máscara AND de 1 bit (1 onde é transparente).
    header = struct.pack("<IiiHHIIiiII", 40, size, 2 * size, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for r in reversed(rows):
        for x in range(size):
            red, green, blue, alpha = r[4 * x:4 * x + 4]
            pixels += bytes((blue, green, red, alpha))
    stride = ((size + 31) // 32) * 4
    mask = bytearray()
    for r in reversed(rows):
        line = bytearray(stride)
        for x in range(size):
            if r[4 * x + 3] == 0:
                line[x // 8] |= 0x80 >> (x % 8)
        mask += line
    return header + bytes(pixels) + bytes(mask)


def ico(shape):
    images = [png(s, render(s, shape)) if s > 64 else dib(s, render(s, shape)) for s in SIZES]
    out = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    for size, data in zip(SIZES, images):
        dim = 0 if size == 256 else size
        out += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    return out + b"".join(images)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    app = os.path.join(root, "src", "app")
    for name, shape in (("naar.ico", app_color), ("naar_doc.ico", doc_color)):
        path = os.path.join(app, name)
        with open(path, "wb") as f:
            f.write(ico(shape))
        print(path, os.path.getsize(path), "bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
