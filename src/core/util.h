#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using Mac = uint64_t;  // 48 bits ; 0 = absente

bool parseMac(const std::string& s, Mac& out);
std::string macStr(Mac m);
bool isRandomMac(Mac m);  // bit « locally administered » : adresse Wi-Fi privée
bool parseIp(const std::string& s, uint32_t& out);  // ordre hôte
std::string ipStr(uint32_t ip);

std::string esc(const std::string& s);    // HTML et XML
std::string unesc(const std::string& s);  // entités XML
std::string urlEncode(const std::string& s);
std::string urlDecode(const std::string& s);
std::map<std::string, std::string> parseForm(const std::string& s);
std::string trim(const std::string& s);
std::string squeeze(const std::string& s);               // espaces multiples réduits
std::string utf8Cut(const std::string& s, size_t max);   // coupe sans casser un caractère
std::string lower(std::string s);
std::string digits(const std::string& s);
int toInt(const std::string& s);  // 0 si ce n'est pas un nombre

std::string hexStr(const uint8_t* p, size_t n);
std::string randomHex(size_t bytes);
std::string randomToken();  // 128 bits, base64url
uint32_t randomBelow(uint32_t n);
bool sameSecret(const std::string& a, const std::string& b);  // temps constant

std::string fmtTime(int64_t t, const char* fmt);
std::string hm(int64_t t);            // 18:40
std::string durationLabel(int minutes);  // 1 h 30

// Texte par morceaux de 2 Ko : une page de 40 Ko d'un seul tenant ne
// trouverait pas toujours sa place dans la mémoire fragmentée d'un ESP32.
class Buf {
 public:
  std::vector<std::string> parts;
  Buf& operator<<(const std::string& s) { add(s.data(), s.size()); return *this; }
  Buf& operator<<(const char* s);
  Buf& operator<<(int v) { return *this << std::to_string(v); }
  void add(const char* p, size_t n);
  size_t size() const;

 private:
  static constexpr size_t kChunk = 2048;
};

// Journal : port série + dernières lignes en mémoire (page « Journal »).
void logLine(const std::string& msg);
std::vector<std::string> logTail();
