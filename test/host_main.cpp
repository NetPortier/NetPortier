// Fait tourner le cœur de NetPortier sur un ordinateur, pour les essais.
//
//   netportier_host DOSSIER PORT       serveur ; l'en-tête X-Test-IP dit qui parle,
//                                  X-Test-TLS simule HTTPS
//   netportier_host --qr TEXTE         matrice du QR code (0 et 1)
//
// Dans DOSSIER : arp.txt (« ip mac » par ligne), clock (décalage de l'horloge
// en secondes, ou « off » : heure inconnue).
#if defined(__APPLE__) && !defined(USE_OPENSSL)
#include <CommonCrypto/CommonCrypto.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <thread>

#include "../src/core/engine.h"
#include "../src/core/hal.h"
#include "../src/core/qr.h"
#include "../src/core/store.h"
#include "../src/core/web.h"

static std::string dir;

namespace hal {
int64_t now() {
  std::ifstream f(dir + "/clock");
  std::string s;
  f >> s;
  return s == "off" ? 0 : time(nullptr) + atoll(s.c_str());
}
uint32_t uptimeS() {
  static auto t0 = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
}
#if defined(__APPLE__) && !defined(USE_OPENSSL)
void randomBytes(uint8_t* p, size_t n) { arc4random_buf(p, n); }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
void md5(const std::string& in, uint8_t out[16]) { CC_MD5(in.data(), (CC_LONG)in.size(), out); }
#pragma clang diagnostic pop
void hmacSha256(const std::string& k, const std::string& m, uint8_t out[32]) {
  CCHmac(kCCHmacAlgSHA256, k.data(), k.size(), m.data(), m.size(), out);
}
void pbkdf2Sha256(const std::string& pw, const std::string& salt, unsigned rounds, uint8_t out[32]) {
  CCKeyDerivationPBKDF(kCCPBKDF2, pw.data(), pw.size(), (const uint8_t*)salt.data(), salt.size(), kCCPRFHmacAlgSHA256,
                       rounds, out, 32);
}
#else
void randomBytes(uint8_t* p, size_t n) {
  if (RAND_bytes(p, (int)n) != 1) abort();
}
void md5(const std::string& in, uint8_t out[16]) { EVP_Digest(in.data(), in.size(), out, nullptr, EVP_md5(), nullptr); }
void hmacSha256(const std::string& k, const std::string& m, uint8_t out[32]) {
  HMAC(EVP_sha256(), k.data(), (int)k.size(), (const uint8_t*)m.data(), m.size(), out, nullptr);
}
void pbkdf2Sha256(const std::string& pw, const std::string& salt, unsigned rounds, uint8_t out[32]) {
  PKCS5_PBKDF2_HMAC(pw.data(), (int)pw.size(), (const uint8_t*)salt.data(), (int)salt.size(), (int)rounds, EVP_sha256(), 32, out);
}
#endif
std::string dataDir() { return dir; }
bool arpMac(uint32_t ip, uint64_t& mac) {
  std::ifstream f(dir + "/arp.txt");
  std::string i, m;
  while (f >> i >> m)
    if (i == ipStr(ip)) return parseMac(m, mac);
  return false;
}
uint64_t selfMac() { return 0x24A160000001; }
uint32_t selfIp() { return 192u << 24 | 168 << 16 | 178 << 8 | 60; }
bool httpsReady() { return true; }
bool certMatches(const std::string&, const std::string&, std::string& why) {
  why = "non vérifiable ici";
  return false;
}
void log(const std::string& l) { std::cout << l << std::endl; }
void requestReboot() { std::cout << "REBOOT" << std::endl; }
std::string systemInfo() { return "essai"; }
}  // namespace hal

static void client(int fd) {
  std::string in;
  char b[4096];
  size_t head;
  while ((head = in.find("\r\n\r\n")) == std::string::npos) {
    ssize_t n = recv(fd, b, sizeof b, 0);
    if (n <= 0) return (void)close(fd);
    in.append(b, n);
  }
  auto header = [&](const std::string& k) -> std::string {
    std::string low = lower(in.substr(0, head + 2));
    size_t p = low.find("\r\n" + lower(k) + ":");
    if (p == std::string::npos) return "";
    p += k.size() + 3;
    return trim(in.substr(p, in.find("\r\n", p) - p));
  };
  size_t len = atoi(header("Content-Length").c_str());
  while (in.size() < head + 4 + len) {
    ssize_t n = recv(fd, b, sizeof b, 0);
    if (n <= 0) return (void)close(fd);
    in.append(b, n);
  }
  Request q;
  size_t s1 = in.find(' '), s2 = in.find(' ', s1 + 1);
  q.method = in.substr(0, s1);
  std::string uri = in.substr(s1 + 1, s2 - s1 - 1);
  size_t mark = uri.find('?');
  q.path = uri.substr(0, mark);
  if (mark != std::string::npos) q.query = uri.substr(mark + 1);
  q.body = in.substr(head + 4, len);
  q.host = header("Host");
  q.cookie = header("Cookie");
  q.tls = !header("X-Test-TLS").empty();
  parseIp(header("X-Test-IP"), q.ip);
  Response r = getenv("NETPORTIER_SETUP") ? handleSetup(q) : handleWeb(q);
  std::string out = "HTTP/1.1 " + std::to_string(r.status) + " X\r\nConnection: close\r\nContent-Type: " + r.type + "\r\n";
  for (auto& h : r.headers) out += h.first + ": " + h.second + "\r\n";
  out += "Content-Length: " + std::to_string(r.raw ? r.rawLen : r.body.size()) + "\r\n\r\n";
  if (r.raw) out.append((const char*)r.raw, r.rawLen);
  for (auto& p : r.body.parts) out += p;
  for (size_t o = 0; o < out.size();) {
    ssize_t n = send(fd, out.data() + o, out.size() - o, 0);
    if (n <= 0) break;
    o += n;
  }
  close(fd);
}

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  if (argc == 3 && !strcmp(argv[1], "--qr")) {
    Qr q = qrEncode(argv[2]);
    for (int y = 0; y < q.size; y++, std::cout << "\n")
      for (int x = 0; x < q.size; x++) std::cout << (q.at(x, y) ? '1' : '0');
    return 0;
  }
  dir = argv[1];
  store.load();
  setenv("TZ", store.cfg.tz.c_str(), 1);
  tzset();
  engine::begin();
  int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(atoi(argv[2]));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, (sockaddr*)&a, sizeof a) != 0 || listen(s, 64) != 0) return perror("bind"), 1;
  // Un passage à la demande (POST /__pass) : les essais ne dorment pas.
  while (true) {
    int fd = accept(s, nullptr, nullptr);
    if (fd < 0) continue;
    std::thread([fd] {
      char b[16] = {0};
      recv(fd, b, 12, MSG_PEEK);
      if (!strncmp(b, "POST /__pass", 12)) {
        engine::pass();
        std::string body = std::to_string(engine::nextDelayS());
        std::string r = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        char d[4096];
        recv(fd, d, sizeof d, 0);
        send(fd, r.data(), r.size(), 0);
        close(fd);
      } else {
        client(fd);
      }
    }).detach();
  }
}
