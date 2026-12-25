#include "util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>

#include "hal.h"

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool parseMac(const std::string& s, Mac& out) {
  if (s.size() != 17) return false;
  Mac m = 0;
  for (int i = 0; i < 17; i++) {
    if (i % 3 == 2) {
      if (s[i] != ':' && s[i] != '-') return false;
      continue;
    }
    int v = hexVal(s[i]);
    if (v < 0) return false;
    m = m << 4 | (unsigned)v;
  }
  out = m;
  return m != 0;
}

std::string macStr(Mac m) {
  char b[18];
  snprintf(b, sizeof b, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)(m >> 40 & 255), (unsigned)(m >> 32 & 255),
           (unsigned)(m >> 24 & 255), (unsigned)(m >> 16 & 255), (unsigned)(m >> 8 & 255), (unsigned)(m & 255));
  return b;
}

bool isRandomMac(Mac m) { return (m >> 40) & 0x02; }

bool parseIp(const std::string& s, uint32_t& out) {
  unsigned a, b, c, d;
  char end;
  if (sscanf(s.c_str(), "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &end) != 4) return false;
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  out = a << 24 | b << 16 | c << 8 | d;
  return out != 0;
}

std::string ipStr(uint32_t ip) {
  char b[16];
  snprintf(b, sizeof b, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255),
           (unsigned)(ip & 255));
  return b;
}

std::string esc(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&#x27;"; break;
      default: o += c;
    }
  }
  return o;
}

static void putUtf8(std::string& o, unsigned cp) {
  if (cp < 0x80) {
    o += (char)cp;
  } else if (cp < 0x800) {
    o += (char)(0xC0 | cp >> 6);
    o += (char)(0x80 | (cp & 63));
  } else if (cp < 0x10000) {
    o += (char)(0xE0 | cp >> 12);
    o += (char)(0x80 | (cp >> 6 & 63));
    o += (char)(0x80 | (cp & 63));
  } else if (cp < 0x110000) {
    o += (char)(0xF0 | cp >> 18);
    o += (char)(0x80 | (cp >> 12 & 63));
    o += (char)(0x80 | (cp >> 6 & 63));
    o += (char)(0x80 | (cp & 63));
  }
}

std::string unesc(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    size_t end = s[i] == '&' ? s.find(';', i) : std::string::npos;
    if (end == std::string::npos || end - i > 9) {
      o += s[i];
      continue;
    }
    std::string e = s.substr(i + 1, end - i - 1);
    if (e == "amp") o += '&';
    else if (e == "lt") o += '<';
    else if (e == "gt") o += '>';
    else if (e == "quot") o += '"';
    else if (e == "apos") o += '\'';
    else if (e.size() > 1 && e[0] == '#')
      putUtf8(o, strtoul(e.c_str() + (e[1] == 'x' ? 2 : 1), nullptr, e[1] == 'x' ? 16 : 10));
    else {
      o += s[i];
      continue;
    }
    i = end;
  }
  return o;
}

std::string urlEncode(const std::string& s) {
  std::string o;
  char b[4];
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      o += (char)c;
    } else {
      snprintf(b, sizeof b, "%%%02X", c);
      o += b;
    }
  }
  return o;
}

std::string urlDecode(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '+') {
      o += ' ';
    } else if (s[i] == '%' && i + 2 < s.size() && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
      o += (char)(hexVal(s[i + 1]) << 4 | hexVal(s[i + 2]));
      i += 2;
    } else {
      o += s[i];
    }
  }
  return o;
}

std::map<std::string, std::string> parseForm(const std::string& s) {
  std::map<std::string, std::string> out;
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('&', p);
    if (e == std::string::npos) e = s.size();
    size_t q = s.find('=', p);
    if (q != std::string::npos && q < e) out.emplace(urlDecode(s.substr(p, q - p)), urlDecode(s.substr(q + 1, e - q - 1)));
    p = e + 1;
  }
  return out;
}

std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string squeeze(const std::string& s) {
  std::string o;
  for (char c : trim(s)) {
    if ((unsigned char)c < 0x20) c = ' ';  // pas de saut de ligne dans un nom ni dans le journal
    if (c == ' ' && !o.empty() && o.back() == ' ') continue;
    o += c;
  }
  return o;
}

std::string utf8Cut(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  while (max && ((unsigned char)s[max] & 0xC0) == 0x80) max--;
  return s.substr(0, max);
}

std::string lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c += 32;
  return s;
}

std::string digits(const std::string& s) {
  std::string o;
  for (char c : s)
    if (c >= '0' && c <= '9') o += c;
  return o;
}

int toInt(const std::string& s) {
  char* end;
  long v = strtol(s.c_str(), &end, 10);
  return s.empty() || *end || v > 1000000 || v < -1000000 ? 0 : (int)v;
}

std::string hexStr(const uint8_t* p, size_t n) {
  static const char* H = "0123456789abcdef";
  std::string o;
  for (size_t i = 0; i < n; i++) {
    o += H[p[i] >> 4];
    o += H[p[i] & 15];
  }
  return o;
}

std::string randomHex(size_t bytes) {
  std::vector<uint8_t> b(bytes);
  hal::randomBytes(b.data(), bytes);
  return hexStr(b.data(), bytes);
}

std::string randomToken() {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  uint8_t b[18] = {0};
  hal::randomBytes(b, 16);
  std::string o;
  for (int i = 0; i < 18; i += 3) {
    uint32_t v = b[i] << 16 | b[i + 1] << 8 | b[i + 2];
    for (int k = 18; k >= 0; k -= 6) o += A[v >> k & 63];
  }
  return o.substr(0, 22);
}

uint32_t randomBelow(uint32_t n) {
  uint32_t v, limit = UINT32_MAX - UINT32_MAX % n;  // rejet : pas de biais de modulo
  do hal::randomBytes((uint8_t*)&v, 4);
  while (v >= limit);
  return v % n;
}

bool sameSecret(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char d = 0;
  for (size_t i = 0; i < a.size(); i++) d |= (unsigned char)(a[i] ^ b[i]);
  return d == 0;
}

std::string fmtTime(int64_t t, const char* fmt) {
  time_t tt = (time_t)t;
  struct tm tm;
  localtime_r(&tt, &tm);
  char b[64];
  return std::string(b, strftime(b, sizeof b, fmt, &tm));
}

std::string hm(int64_t t) { return fmtTime(t, "%H:%M"); }

std::string durationLabel(int minutes) {
  int h = minutes / 60, m = minutes % 60;
  char b[24];
  if (!h) snprintf(b, sizeof b, "%d min", m);
  else if (!m) snprintf(b, sizeof b, "%d h", h);
  else snprintf(b, sizeof b, "%d h %02d", h, m);
  return b;
}

Buf& Buf::operator<<(const char* s) {
  add(s, strlen(s));
  return *this;
}

void Buf::add(const char* p, size_t n) {
  while (n) {
    if (parts.empty() || parts.back().size() >= kChunk) {
      parts.emplace_back();
      parts.back().reserve(kChunk);
    }
    size_t k = std::min(n, kChunk - parts.back().size());
    parts.back().append(p, k);
    p += k;
    n -= k;
  }
}

size_t Buf::size() const {
  size_t n = 0;
  for (auto& s : parts) n += s.size();
  return n;
}

static std::mutex logMu;
static std::deque<std::string> logRing;

void logLine(const std::string& msg) {
  int64_t t = hal::now();
  std::string line = (t ? fmtTime(t, "%Y-%m-%d %H:%M:%S ") : "(heure inconnue) ") + utf8Cut(squeeze(msg), 220);
  std::lock_guard<std::mutex> g(logMu);
  hal::log(line);
  logRing.push_back(line);
  if (logRing.size() > 80) logRing.pop_front();
}

std::vector<std::string> logTail() {
  std::lock_guard<std::mutex> g(logMu);
  return {logRing.begin(), logRing.end()};
}
