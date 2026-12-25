// Réalisation de core/hal.h pour l'ESP32.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <lwip/etharp.h>
#include <lwip/tcpip.h>
#include <mbedtls/md.h>
#include <mbedtls/md5.h>
#include <mbedtls/pk.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/x509_crt.h>

#include <atomic>

#include "../core/hal.h"
#include "net.h"

extern std::atomic<bool> httpsUp;
static std::atomic<uint32_t> rebootAt{0};

// Les cartes S3 et C3 ont souvent deux prises : l'USB du processeur (Serial)
// et un convertisseur (Serial0). On ne sait pas laquelle est branchée.
void say(const char* text) {
  Serial.print(text);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial0.print(text);
#endif
}

bool rebootRequested() { return rebootAt && millis() > rebootAt; }

static int rng(void*, unsigned char* p, size_t n) {
  esp_fill_random(p, n);
  return 0;
}

namespace hal {

int64_t now() {
  time_t t = time(nullptr);
  return t > 1760000000 ? (int64_t)t : 0;  // avant octobre 2025 : pas encore à l'heure
}

uint32_t uptimeS() { return (uint32_t)(esp_timer_get_time() / 1000000); }

void randomBytes(uint8_t* out, size_t n) { esp_fill_random(out, n); }

void md5(const std::string& in, uint8_t out[16]) { mbedtls_md5((const unsigned char*)in.data(), in.size(), out); }

void hmacSha256(const std::string& key, const std::string& msg, uint8_t out[32]) {
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const unsigned char*)key.data(), key.size(),
                  (const unsigned char*)msg.data(), msg.size(), out);
}

void pbkdf2Sha256(const std::string& pw, const std::string& salt, unsigned rounds, uint8_t out[32]) {
  mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char*)pw.data(), pw.size(),
                                (const unsigned char*)salt.data(), salt.size(), rounds, 32, out);
}

std::string dataDir() { return "/littlefs"; }

bool arpMac(uint32_t ip, uint64_t& mac) {
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  struct netif* nif = sta ? (struct netif*)esp_netif_get_netif_impl(sta) : nullptr;
  if (!nif) return false;
  ip4_addr_t addr;
  addr.addr = htonl(ip);
  struct eth_addr* eth = nullptr;
  const ip4_addr_t* found = nullptr;
  mac = 0;
  LOCK_TCPIP_CORE();
  if (etharp_find_addr(nif, &addr, &eth, &found) >= 0 && eth)
    for (int i = 0; i < 6; i++) mac = mac << 8 | eth->addr[i];
  UNLOCK_TCPIP_CORE();
  return mac != 0;
}

uint64_t selfMac() {
  static uint64_t cached = [] {
    uint8_t m[6];
    uint64_t v = 0;
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    for (uint8_t b : m) v = v << 8 | b;
    return v;
  }();
  return cached;
}

uint32_t selfIp() { return ntohl((uint32_t)WiFi.localIP()); }

bool httpsReady() { return httpsUp; }

bool certMatches(const std::string& cert, const std::string& key, std::string& why) {
  mbedtls_x509_crt crt;
  mbedtls_pk_context pk;
  mbedtls_x509_crt_init(&crt);
  mbedtls_pk_init(&pk);
  why.clear();
  if (mbedtls_x509_crt_parse(&crt, (const unsigned char*)cert.c_str(), cert.size() + 1) != 0) why = "chaîne PEM illisible";
  else if (mbedtls_pk_parse_key(&pk, (const unsigned char*)key.c_str(), key.size() + 1, nullptr, 0, rng, nullptr) != 0)
    why = "clé PEM illisible";
  else if (mbedtls_pk_check_pair(&crt.pk, &pk, rng, nullptr) != 0) why = "la clé ne correspond pas au certificat";
  mbedtls_x509_crt_free(&crt);
  mbedtls_pk_free(&pk);
  return why.empty();
}

void log(const std::string& line) { say((line + "\n").c_str()); }

void requestReboot() { rebootAt = millis() + 2500; }

std::string systemInfo() {
  return "allumée depuis " + std::to_string(uptimeS() / 3600) + " h, mémoire libre " + std::to_string(ESP.getFreeHeap() / 1024) +
         " Ko (minimum " + std::to_string(ESP.getMinFreeHeap() / 1024) + " Ko), Wi-Fi " + std::to_string(WiFi.RSSI()) + " dBm";
}

}  // namespace hal
