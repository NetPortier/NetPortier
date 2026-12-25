"""Encodeur QR code minimal (stdlib uniquement) — pour les tickets Vesper.

Couvre juste ce dont Vesper a besoin : une URL courte, encodée en mode
« octets », niveau de correction M (~15 % de modules récupérables), versions
1 à 10 (jusqu'à 213 octets). Sortie en SVG (page parent) ou en texte
Unicode (terminal, `vesper ticket`).

L'algorithme suit la norme ISO/IEC 18004 dans la formulation de Project
Nayuki (qrcodegen, MIT) : placement des motifs fixes, Reed-Solomon sur
GF(256), entrelacement des blocs, choix du masque par pénalité.

Usage :
    m = encode("http://vesper/t/abc")   # liste de listes de booléens
    svg(m)                             # chaîne <svg>…</svg>
    text(m)                            # rendu terminal (demi-blocs)
"""

# Par version (1..10), niveau M : (codewords de correction par bloc, nb de blocs)
_ECC_M = {
    1: (10, 1), 2: (16, 1), 3: (26, 1), 4: (18, 2), 5: (24, 2),
    6: (16, 4), 7: (18, 4), 8: (22, 4), 9: (22, 5), 10: (26, 5),
}
_FORMAT_ECL_M = 0  # bits de format du niveau M (L=1, M=0, Q=3, H=2)


class QRError(ValueError):
    pass


# -- Reed-Solomon sur GF(256), polynôme 0x11D ---------------------------------


def _gf_mul(x, y):
    z = 0
    for i in reversed(range(8)):
        z = (z << 1) ^ ((z >> 7) * 0x11D)
        z ^= ((y >> i) & 1) * x
    return z


def _rs_divisor(degree):
    result = [0] * (degree - 1) + [1]
    root = 1
    for _ in range(degree):
        for j in range(degree):
            result[j] = _gf_mul(result[j], root)
            if j + 1 < degree:
                result[j] ^= result[j + 1]
        root = _gf_mul(root, 0x02)
    return result


def _rs_remainder(data, divisor):
    result = [0] * len(divisor)
    for b in data:
        factor = b ^ result.pop(0)
        result.append(0)
        for i, coef in enumerate(divisor):
            result[i] ^= _gf_mul(coef, factor)
    return result


# -- Capacités ----------------------------------------------------------------


def _raw_data_modules(ver):
    """Modules disponibles pour données + correction (hors motifs fixes)."""
    result = (16 * ver + 128) * ver + 64
    if ver >= 2:
        numalign = ver // 7 + 2
        result -= (25 * numalign - 10) * numalign - 55
        if ver >= 7:
            result -= 36
    return result


def _data_codewords(ver):
    ecc, blocks = _ECC_M[ver]
    return _raw_data_modules(ver) // 8 - ecc * blocks


def _alignment_positions(ver, size):
    if ver == 1:
        return []
    numalign = ver // 7 + 2
    step = (ver * 8 + numalign * 3 + 5) // (numalign * 4 - 4) * 2
    result = [size - 7 - i * step for i in range(numalign - 1)] + [6]
    return list(reversed(result))


# -- Encodage -----------------------------------------------------------------


def _bits_for(data, ver):
    """Segment « octets » + terminateur + bourrage, en codewords."""
    count_bits = 8 if ver <= 9 else 16
    bits = []

    def put(val, n):
        bits.extend((val >> i) & 1 for i in reversed(range(n)))

    put(0b0100, 4)
    put(len(data), count_bits)
    for b in data:
        put(b, 8)
    capacity = _data_codewords(ver) * 8
    put(0, min(4, capacity - len(bits)))
    put(0, (-len(bits)) % 8)
    pad = 0xEC
    while len(bits) < capacity:
        put(pad, 8)
        pad ^= 0xEC ^ 0x11
    return [
        int("".join(map(str, bits[i : i + 8])), 2) for i in range(0, len(bits), 8)
    ]


def _add_ecc_and_interleave(data, ver):
    ecc_len, numblocks = _ECC_M[ver]
    rawcodewords = _raw_data_modules(ver) // 8
    numshort = numblocks - rawcodewords % numblocks
    shortlen = rawcodewords // numblocks
    div = _rs_divisor(ecc_len)
    blocks = []
    k = 0
    for i in range(numblocks):
        n = shortlen - ecc_len + (0 if i < numshort else 1)
        dat = data[k : k + n]
        k += n
        ecc = _rs_remainder(dat, div)
        if i < numshort:
            dat = dat + [0]  # place réservée, sautée à l'entrelacement
        blocks.append(dat + ecc)
    out = []
    for i in range(len(blocks[0])):
        for j, blk in enumerate(blocks):
            if i != shortlen - ecc_len or j >= numshort:
                out.append(blk[i])
    return out


class _Grid:
    def __init__(self, ver):
        self.ver = ver
        self.size = ver * 4 + 17
        self.mod = [[False] * self.size for _ in range(self.size)]
        self.fn = [[False] * self.size for _ in range(self.size)]

    def setf(self, x, y, dark):
        self.mod[y][x] = dark
        self.fn[y][x] = True

    def draw_function_patterns(self):
        s = self.size
        for i in range(s):  # motifs de synchronisation
            self.setf(6, i, i % 2 == 0)
            self.setf(i, 6, i % 2 == 0)
        for cx, cy in ((3, 3), (s - 4, 3), (3, s - 4)):  # repères
            for dy in range(-4, 5):
                for dx in range(-4, 5):
                    x, y = cx + dx, cy + dy
                    if 0 <= x < s and 0 <= y < s:
                        self.setf(x, y, max(abs(dx), abs(dy)) not in (2, 4))
        pos = _alignment_positions(self.ver, s)
        n = len(pos)
        for i in range(n):  # motifs d'alignement
            for j in range(n):
                if (i, j) in ((0, 0), (0, n - 1), (n - 1, 0)):
                    continue
                for dy in range(-2, 3):
                    for dx in range(-2, 3):
                        self.setf(pos[i] + dx, pos[j] + dy, max(abs(dx), abs(dy)) != 1)
        self.draw_format(0)
        if self.ver >= 7:
            rem = self.ver
            for _ in range(12):
                rem = (rem << 1) ^ ((rem >> 11) * 0x1F25)
            bits = self.ver << 12 | rem
            for i in range(18):
                bit = (bits >> i) & 1 == 1
                a, b = s - 11 + i % 3, i // 3
                self.setf(a, b, bit)
                self.setf(b, a, bit)

    def draw_format(self, mask):
        data = _FORMAT_ECL_M << 3 | mask
        rem = data
        for _ in range(10):
            rem = (rem << 1) ^ ((rem >> 9) * 0x537)
        bits = (data << 10 | rem) ^ 0x5412
        s = self.size

        def bit(i):
            return (bits >> i) & 1 == 1

        for i in range(6):
            self.setf(8, i, bit(i))
        self.setf(8, 7, bit(6))
        self.setf(8, 8, bit(7))
        self.setf(7, 8, bit(8))
        for i in range(9, 15):
            self.setf(14 - i, 8, bit(i))
        for i in range(8):
            self.setf(s - 1 - i, 8, bit(i))
        for i in range(8, 15):
            self.setf(8, s - 15 + i, bit(i))
        self.setf(8, s - 8, True)  # module sombre fixe

    def draw_codewords(self, codewords):
        s = self.size
        i = 0
        total = len(codewords) * 8
        right = s - 1
        while right >= 1:
            if right == 6:
                right = 5
            for vert in range(s):
                for j in range(2):
                    x = right - j
                    upward = ((right + 1) & 2) == 0
                    y = s - 1 - vert if upward else vert
                    if not self.fn[y][x] and i < total:
                        self.mod[y][x] = (codewords[i >> 3] >> (7 - (i & 7))) & 1 == 1
                        i += 1
            right -= 2

    def apply_mask(self, mask):
        for y in range(self.size):
            for x in range(self.size):
                if self.fn[y][x]:
                    continue
                if mask == 0:
                    inv = (x + y) % 2 == 0
                elif mask == 1:
                    inv = y % 2 == 0
                elif mask == 2:
                    inv = x % 3 == 0
                elif mask == 3:
                    inv = (x + y) % 3 == 0
                elif mask == 4:
                    inv = (x // 3 + y // 2) % 2 == 0
                elif mask == 5:
                    inv = x * y % 2 + x * y % 3 == 0
                elif mask == 6:
                    inv = (x * y % 2 + x * y % 3) % 2 == 0
                else:
                    inv = ((x + y) % 2 + x * y % 3) % 2 == 0
                if inv:
                    self.mod[y][x] = not self.mod[y][x]

    def penalty(self):
        """Pénalité de la norme : le masque le plus bas se lit le mieux."""
        s = self.size
        score = 0
        lines = [row for row in self.mod] + [
            [self.mod[y][x] for y in range(s)] for x in range(s)
        ]
        finder_a = [True, False, True, True, True, False, True, False, False, False, False]
        finder_b = finder_a[::-1]
        for line in lines:
            run = 1
            for i in range(1, s):  # N1 : suites de même couleur
                if line[i] == line[i - 1]:
                    run += 1
                    if run == 5:
                        score += 3
                    elif run > 5:
                        score += 1
                else:
                    run = 1
            for i in range(s - 10):  # N3 : faux motifs de repère
                seg = line[i : i + 11]
                if seg == finder_a or seg == finder_b:
                    score += 40
        for y in range(s - 1):  # N2 : carrés 2×2
            for x in range(s - 1):
                c = self.mod[y][x]
                if c == self.mod[y][x + 1] == self.mod[y + 1][x] == self.mod[y + 1][x + 1]:
                    score += 3
        dark = sum(sum(row) for row in self.mod)  # N4 : équilibre clair/sombre
        total = s * s
        k = (abs(dark * 20 - total * 10) + total - 1) // total - 1
        score += max(0, k) * 10
        return score


def encode(text):
    """Matrice QR (liste de lignes de booléens, True = sombre) pour `text`."""
    data = text.encode("utf-8")
    for ver in range(1, 11):
        header = 4 + (8 if ver <= 9 else 16)
        if header + len(data) * 8 <= _data_codewords(ver) * 8:
            break
    else:
        raise QRError(f"texte trop long pour un QR version ≤ 10 ({len(data)} octets)")
    codewords = _add_ecc_and_interleave(_bits_for(data, ver), ver)

    best = None
    for mask in range(8):
        g = _Grid(ver)
        g.draw_function_patterns()
        g.draw_codewords(codewords)
        g.apply_mask(mask)
        g.draw_format(mask)
        p = g.penalty()
        if best is None or p < best[0]:
            best = (p, g)
    return best[1].mod


# -- Rendus -------------------------------------------------------------------


def svg(matrix, border=4, scale=8):
    """SVG autonome, un seul <path> : net à toute taille d'écran."""
    n = len(matrix)
    dim = (n + 2 * border) * scale
    parts = []
    for y, row in enumerate(matrix):
        for x, dark in enumerate(row):
            if dark:
                parts.append(f"M{(x + border) * scale},{(y + border) * scale}h{scale}v{scale}h-{scale}z")
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {dim} {dim}" '
        f'width="{dim}" height="{dim}" shape-rendering="crispEdges">'
        f'<rect width="100%" height="100%" fill="#fff"/>'
        f'<path fill="#000" d="{"".join(parts)}"/></svg>'
    )


def text(matrix, border=2):
    """Rendu terminal : deux lignes de modules par ligne de texte.

    Les couleurs sont inversées (module sombre = espace) pour qu'un terminal
    sur fond noir donne un QR lisible, sombre sur clair.
    """
    n = len(matrix)

    def dark(x, y):
        return 0 <= x < n and 0 <= y < n and matrix[y][x]

    out = []
    for y in range(-border, n + border, 2):
        line = ""
        for x in range(-border, n + border):
            top, bot = dark(x, y), dark(x, y + 1)
            line += {(False, False): "█", (True, False): "▄", (False, True): "▀", (True, True): " "}[(top, bot)]
        out.append(line)
    return "\n".join(out)


if __name__ == "__main__":  # test manuel : python3 qr.py "texte"
    import sys

    print(text(encode(sys.argv[1] if len(sys.argv) > 1 else "http://vesper/")))
