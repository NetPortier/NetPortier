#include "qr.h"

#include <algorithm>
#include <cstdlib>

namespace {

const int ECC_LEN[11] = {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26};
const int BLOCKS[11] = {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5};
using Bytes = std::vector<uint8_t>;

uint8_t gfMul(uint8_t x, uint8_t y) {
  int z = 0;
  for (int i = 7; i >= 0; i--) {
    z = (z << 1) ^ ((z >> 7) * 0x11D);
    z ^= ((y >> i) & 1) * x;
  }
  return (uint8_t)z;
}

Bytes rsDivisor(int degree) {
  Bytes r(degree, 0);
  r[degree - 1] = 1;
  uint8_t root = 1;
  for (int i = 0; i < degree; i++) {
    for (int j = 0; j < degree; j++) {
      r[j] = gfMul(r[j], root);
      if (j + 1 < degree) r[j] ^= r[j + 1];
    }
    root = gfMul(root, 2);
  }
  return r;
}

Bytes rsRemainder(const uint8_t* data, size_t n, const Bytes& div) {
  Bytes r(div.size(), 0);
  for (size_t k = 0; k < n; k++) {
    uint8_t f = data[k] ^ r[0];
    r.erase(r.begin());
    r.push_back(0);
    for (size_t i = 0; i < div.size(); i++) r[i] ^= gfMul(div[i], f);
  }
  return r;
}

int rawModules(int ver) {
  int r = (16 * ver + 128) * ver + 64;
  if (ver >= 2) {
    int n = ver / 7 + 2;
    r -= (25 * n - 10) * n - 55;
    if (ver >= 7) r -= 36;
  }
  return r;
}

int dataCodewords(int ver) { return rawModules(ver) / 8 - ECC_LEN[ver] * BLOCKS[ver]; }

Bytes payload(const std::string& s, int ver) {
  std::vector<bool> bits;
  auto put = [&](unsigned v, int n) {
    for (int i = n - 1; i >= 0; i--) bits.push_back(v >> i & 1);
  };
  put(4, 4);
  put(s.size(), ver <= 9 ? 8 : 16);
  for (unsigned char c : s) put(c, 8);
  int cap = dataCodewords(ver) * 8;
  put(0, std::min(4, cap - (int)bits.size()));
  put(0, (8 - bits.size() % 8) % 8);
  for (unsigned pad = 0xEC; (int)bits.size() < cap; pad ^= 0xEC ^ 0x11) put(pad, 8);
  Bytes out(bits.size() / 8, 0);
  for (size_t i = 0; i < bits.size(); i++) out[i / 8] |= bits[i] << (7 - i % 8);
  return out;
}

Bytes interleave(const Bytes& data, int ver) {
  int eccLen = ECC_LEN[ver], nb = BLOCKS[ver], raw = rawModules(ver) / 8;
  int nShort = nb - raw % nb, shortLen = raw / nb;
  Bytes div = rsDivisor(eccLen);
  std::vector<Bytes> blocks;
  for (int i = 0, k = 0; i < nb; i++) {
    int n = shortLen - eccLen + (i < nShort ? 0 : 1);
    Bytes b(data.begin() + k, data.begin() + k + n);
    Bytes ecc = rsRemainder(b.data(), n, div);
    k += n;
    if (i < nShort) b.push_back(0);
    b.insert(b.end(), ecc.begin(), ecc.end());
    blocks.push_back(b);
  }
  Bytes out;
  for (size_t i = 0; i < blocks[0].size(); i++)
    for (int j = 0; j < nb; j++)
      if ((int)i != shortLen - eccLen || j >= nShort) out.push_back(blocks[j][i]);
  return out;
}

struct Grid {
  int ver, s;
  std::vector<bool> mod, fn;
  explicit Grid(int v) : ver(v), s(v * 4 + 17), mod(s * s), fn(s * s) {}

  void set(int x, int y, bool dark) {
    mod[y * s + x] = dark;
    fn[y * s + x] = true;
  }

  void patterns() {
    for (int i = 0; i < s; i++) {
      set(6, i, i % 2 == 0);
      set(i, 6, i % 2 == 0);
    }
    const int cs[3][2] = {{3, 3}, {s - 4, 3}, {3, s - 4}};
    for (auto& c : cs)
      for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
          int x = c[0] + dx, y = c[1] + dy, d = std::max(abs(dx), abs(dy));
          if (x >= 0 && x < s && y >= 0 && y < s) set(x, y, d != 2 && d != 4);
        }
    if (ver > 1) {
      int n = ver / 7 + 2, step = (ver * 8 + n * 3 + 5) / (n * 4 - 4) * 2;
      std::vector<int> pos{6};
      for (int i = n - 2; i >= 0; i--) pos.push_back(s - 7 - i * step);
      for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
          if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
          for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++) set(pos[i] + dx, pos[j] + dy, std::max(abs(dx), abs(dy)) != 1);
        }
    }
    format(0);
    if (ver >= 7) {
      int rem = ver;
      for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
      long bits = (long)ver << 12 | rem;
      for (int i = 0; i < 18; i++) {
        int a = s - 11 + i % 3, b = i / 3;
        set(a, b, bits >> i & 1);
        set(b, a, bits >> i & 1);
      }
    }
  }

  void format(int mask) {
    int data = mask, rem = data;  // niveau M : bits 00
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
    auto bit = [&](int i) { return (bits >> i & 1) != 0; };
    for (int i = 0; i < 6; i++) set(8, i, bit(i));
    set(8, 7, bit(6));
    set(8, 8, bit(7));
    set(7, 8, bit(8));
    for (int i = 9; i < 15; i++) set(14 - i, 8, bit(i));
    for (int i = 0; i < 8; i++) set(s - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; i++) set(8, s - 15 + i, bit(i));
    set(8, s - 8, true);
  }

  void codewords(const Bytes& cw) {
    size_t i = 0, total = cw.size() * 8;
    for (int right = s - 1; right >= 1; right -= 2) {
      if (right == 6) right = 5;
      for (int v = 0; v < s; v++)
        for (int j = 0; j < 2; j++) {
          int x = right - j, y = ((right + 1) & 2) == 0 ? s - 1 - v : v;
          if (!fn[y * s + x] && i < total) {
            mod[y * s + x] = cw[i >> 3] >> (7 - (i & 7)) & 1;
            i++;
          }
        }
    }
  }

  void mask(int m) {
    for (int y = 0; y < s; y++)
      for (int x = 0; x < s; x++) {
        if (fn[y * s + x]) continue;
        bool inv = false;
        switch (m) {
          case 0: inv = (x + y) % 2 == 0; break;
          case 1: inv = y % 2 == 0; break;
          case 2: inv = x % 3 == 0; break;
          case 3: inv = (x + y) % 3 == 0; break;
          case 4: inv = (x / 3 + y / 2) % 2 == 0; break;
          case 5: inv = x * y % 2 + x * y % 3 == 0; break;
          case 6: inv = (x * y % 2 + x * y % 3) % 2 == 0; break;
          default: inv = ((x + y) % 2 + x * y % 3) % 2 == 0;
        }
        if (inv) mod[y * s + x] = !mod[y * s + x];
      }
  }

  int penalty() const {
    int score = 0, dark = 0;
    for (int dir = 0; dir < 2; dir++)
      for (int a = 0; a < s; a++) {
        auto at = [&](int i) -> bool { return dir ? mod[i * s + a] : mod[a * s + i]; };
        int run = 1;
        unsigned win = at(0);
        for (int i = 1; i < s; i++) {
          if (at(i) == at(i - 1)) {
            run++;
            if (run == 5) score += 3;
            else if (run > 5) score++;
          } else {
            run = 1;
          }
          win = (win << 1 | (unsigned)at(i)) & 0x7FF;
          if (i >= 10 && (win == 0x5D0 || win == 0x05D)) score += 40;
        }
      }
    for (int y = 0; y < s; y++)
      for (int x = 0; x < s; x++) {
        bool c = mod[y * s + x];
        dark += c;
        if (x < s - 1 && y < s - 1 && c == mod[y * s + x + 1] && c == mod[(y + 1) * s + x] &&
            c == mod[(y + 1) * s + x + 1])
          score += 3;
      }
    int total = s * s, k = (abs(dark * 20 - total * 10) + total - 1) / total - 1;
    return score + std::max(0, k) * 10;
  }
};

}  // namespace

Qr qrEncode(const std::string& text) {
  int ver = 1;
  while (ver <= 10 && 4 + (ver <= 9 ? 8 : 16) + (int)text.size() * 8 > dataCodewords(ver) * 8) ver++;
  Qr q;
  if (ver > 10) return q;
  Bytes cw = interleave(payload(text, ver), ver);
  int best = -1;
  for (int m = 0; m < 8; m++) {
    Grid g(ver);
    g.patterns();
    g.codewords(cw);
    g.mask(m);
    g.format(m);
    int p = g.penalty();
    if (best < 0 || p < best) {
      best = p;
      q.size = g.s;
      q.mod = std::move(g.mod);
    }
  }
  return q;
}

void qrSvg(const Qr& q, Buf& out) {
  int dim = q.size + 8;
  out << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " << dim << " " << dim
      << "\" shape-rendering=\"crispEdges\"><rect width=\"100%\" height=\"100%\" fill=\"#fff\"/><path fill=\"#000\" d=\"";
  for (int y = 0; y < q.size; y++)
    for (int x = 0; x < q.size; x++) {
      int n = 0;  // une suite de modules sombres = un seul rectangle
      while (x + n < q.size && q.at(x + n, y)) n++;
      if (n) out << "M" << x + 4 << "," << y + 4 << "h" << n << "v1h-" << n << "z";
      x += n;
    }
  out << "\"/></svg>";
}
