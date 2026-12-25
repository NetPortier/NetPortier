// Serveurs HTTP et HTTPS : transporte les requêtes vers core/web.cpp.
#include "net.h"

#include <Arduino.h>
#include <esp_http_server.h>
#include <esp_https_server.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <mbedtls/ecp.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

#include <atomic>
#include <memory>

#include "../core/hal.h"
#include "../core/store.h"
#include "../core/web.h"

std::atomic<bool> httpsUp{false};

enum Mode : intptr_t { HTTP = 0, HTTPS = 1, SETUP = 2 };

static uint32_t peerIp(httpd_req_t* r) {
  sockaddr_storage a{};
  socklen_t n = sizeof a;
  if (getpeername(httpd_req_to_sockfd(r), (sockaddr*)&a, &n) != 0) return 0;
  if (a.ss_family == AF_INET) return ntohl(((sockaddr_in*)&a)->sin_addr.s_addr);
  const uint8_t* b = (const uint8_t*)&((sockaddr_in6*)&a)->sin6_addr;  // ::ffff:a.b.c.d
  return b[10] == 0xFF && b[11] == 0xFF ? (uint32_t)b[12] << 24 | b[13] << 16 | b[14] << 8 | b[15] : 0;
}

static std::string header(httpd_req_t* r, const char* name) {
  size_t n = httpd_req_get_hdr_value_len(r, name);
  if (!n) return "";
  std::string v(n + 1, '\0');
  if (httpd_req_get_hdr_value_str(r, name, &v[0], n + 1) != ESP_OK) return "";
  v.resize(n);
  return v;
}

static const char* statusText(int s) {
  switch (s) {
    case 200: return "200 OK";
    case 303: return "303 See Other";
    case 404: return "404 Not Found";
    case 503: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
  }
}

static esp_err_t serve(httpd_req_t* r) {
  intptr_t mode = (intptr_t)r->user_ctx;
  Request q;
  q.method = r->method == HTTP_POST ? "POST" : "GET";
  std::string uri = r->uri;
  size_t mark = uri.find('?');
  q.path = uri.substr(0, mark);
  if (mark != std::string::npos) q.query = uri.substr(mark + 1);
  q.host = header(r, "Host");
  q.cookie = header(r, "Cookie");
  q.ip = peerIp(r);
  q.tls = mode == HTTPS;
  if (r->content_len > WEB_MAX_BODY) {
    httpd_resp_send_err(r, HTTPD_413_CONTENT_TOO_LARGE, "trop long");
    return ESP_FAIL;  // ferme la connexion : le corps n'a pas été lu
  }
  if (r->content_len) {
    q.body.resize(r->content_len);
    for (size_t got = 0; got < q.body.size();) {
      int n = httpd_req_recv(r, &q.body[got], q.body.size() - got);
      if (n <= 0) return ESP_FAIL;
      got += n;
    }
  }
  Response a = mode == SETUP ? handleSetup(q) : handleWeb(q);
  httpd_resp_set_status(r, statusText(a.status));
  httpd_resp_set_type(r, a.type.c_str());
  for (auto& h : a.headers) httpd_resp_set_hdr(r, h.first.c_str(), h.second.c_str());
  if (a.raw) return httpd_resp_send(r, (const char*)a.raw, a.rawLen);
  if (a.body.parts.empty()) return httpd_resp_send(r, nullptr, 0);
  for (auto& p : a.body.parts)
    if (httpd_resp_send_chunk(r, p.data(), p.size()) != ESP_OK) return ESP_FAIL;
  return httpd_resp_send_chunk(r, nullptr, 0);
}

static void tune(httpd_config_t& c) {
  c.uri_match_fn = httpd_uri_match_wildcard;
  c.max_uri_len = 1024;      // messages accentués, encodés dans l'adresse
  c.max_req_hdr_len = 3072;  // 1 Ko par défaut : court pour un navigateur
  c.lru_purge_enable = true;
  c.recv_wait_timeout = 5;
  c.send_wait_timeout = 5;
}

static void addRoutes(httpd_handle_t s, intptr_t mode) {
  for (httpd_method_t m : {HTTP_GET, HTTP_POST}) {
    httpd_uri_t u = {};
    u.uri = "/*";
    u.method = m;
    u.handler = serve;
    u.user_ctx = (void*)mode;
    httpd_register_uri_handler(s, &u);
  }
}

bool startHttp(bool setup) {
  httpd_handle_t s = nullptr;
  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  tune(c);
  c.stack_size = 10240;
  c.max_open_sockets = 4;
  if (httpd_start(&s, &c) != ESP_OK) return false;
  addRoutes(s, setup ? SETUP : HTTP);
  return true;
}

// -- Certificat ---------------------------------------------------------------

static int rng(void*, unsigned char* p, size_t n) {
  esp_fill_random(p, n);
  return 0;
}

static bool slurp(const char* path, std::string& out) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  char b[256];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return !out.empty();
}

static std::string stamp(int64_t t) {
  time_t tt = t;
  struct tm tm;
  gmtime_r(&tt, &tm);
  char b[16];
  strftime(b, sizeof b, "%Y%m%d%H%M%S", &tm);
  return b;
}

// Clé P-256 et certificat auto-signé de 800 jours : au-delà de 825, les
// appareils Apple refusent sans proposer de passer outre.
static bool selfSigned(std::string& pem) {
  std::string host;
  {
    Store::Lock g(store.mu);
    host = store.cfg.hostname;
  }
  int64_t now = hal::now() ? hal::now() : 1798761600;  // sans heure : 1er janvier 2027
  uint32_t ip = htonl(hal::selfIp());
  std::string subject = "CN=" + host, local = host + ".local", box = host + ".fritz.box";
  mbedtls_x509_san_list san[4] = {};
  const std::string* names[] = {&host, &local, &box};
  for (int i = 0; i < 3; i++) {
    san[i].node.type = MBEDTLS_X509_SAN_DNS_NAME;
    san[i].node.san.unstructured_name.p = (unsigned char*)names[i]->data();
    san[i].node.san.unstructured_name.len = names[i]->size();
    san[i].next = &san[i + 1];
  }
  san[3].node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
  san[3].node.san.unstructured_name.p = (unsigned char*)&ip;
  san[3].node.san.unstructured_name.len = 4;

  mbedtls_pk_context key;
  mbedtls_x509write_cert crt;
  mbedtls_pk_init(&key);
  mbedtls_x509write_crt_init(&crt);
  unsigned char serial[16];
  esp_fill_random(serial, sizeof serial);
  serial[0] = (serial[0] & 0x7F) | 1;
  std::string from = stamp(now - 86400), to = stamp(now + 800LL * 86400);
  std::unique_ptr<unsigned char[]> buf(new unsigned char[2048]);
  bool ok = mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0 &&
            mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), rng, nullptr) == 0;
  if (ok) {
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    static const char serverAuth[] = MBEDTLS_OID_SERVER_AUTH;
    mbedtls_asn1_sequence eku = {};
    eku.buf.tag = MBEDTLS_ASN1_OID;
    eku.buf.p = (unsigned char*)serverAuth;
    eku.buf.len = sizeof serverAuth - 1;
    ok = mbedtls_x509write_crt_set_subject_name(&crt, subject.c_str()) == 0 &&
         mbedtls_x509write_crt_set_issuer_name(&crt, subject.c_str()) == 0 &&
         mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof serial) == 0 &&
         mbedtls_x509write_crt_set_validity(&crt, from.c_str(), to.c_str()) == 0 &&
         mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) == 0 &&
         mbedtls_x509write_crt_set_ext_key_usage(&crt, &eku) == 0 &&
         mbedtls_x509write_crt_set_subject_alternative_name(&crt, san) == 0 &&
         mbedtls_pk_write_key_pem(&key, buf.get(), 2048) == 0;
  }
  if (ok) {
    pem = (const char*)buf.get();
    ok = mbedtls_x509write_crt_pem(&crt, buf.get(), 2048, rng, nullptr) == 0;
    if (ok) pem += (const char*)buf.get();
  }
  mbedtls_x509write_crt_free(&crt);
  mbedtls_pk_free(&key);
  return ok;
}

// Le certificat expire-t-il dans moins de 30 jours ?
static bool expiring(const std::string& pem) {
  int64_t now = hal::now();
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  bool soon = true;
  if (mbedtls_x509_crt_parse(&crt, (const unsigned char*)pem.c_str(), pem.size() + 1) == 0) {
    char b[16];
    const mbedtls_x509_time& t = crt.valid_to;
    snprintf(b, sizeof b, "%04d%02d%02d%02d%02d%02d", t.year, t.mon, t.day, t.hour, t.min, t.sec);
    soon = now && stamp(now + 30 * 86400) > b;
  }
  mbedtls_x509_crt_free(&crt);
  return soon;
}

static bool serveTls(const std::string& pem) {
  httpd_handle_t s = nullptr;
  httpd_ssl_config_t c = HTTPD_SSL_CONFIG_DEFAULT();
  tune(c.httpd);
  c.httpd.stack_size = 12288;
  c.httpd.max_open_sockets = 2;  // environ 40 Ko de mémoire par session TLS
  c.servercert = c.prvtkey_pem = (const uint8_t*)pem.c_str();
  c.servercert_len = c.prvtkey_len = pem.size() + 1;
  if (httpd_ssl_start(&s, &c) != ESP_OK) return false;
  addRoutes(s, HTTPS);
  return true;
}

bool startHttps() {
  std::string pem;
  std::string dir = hal::dataDir(), own = dir + "/tls.pem", self = dir + "/selfsigned.pem";
  if (slurp(own.c_str(), pem)) {
    if (expiring(pem)) logLine("[attention] certificat HTTPS installé : expire dans moins de 30 jours, ou déjà expiré");
    if (serveTls(pem)) return httpsUp = true;
    logLine("[ECHEC] certificat installé inutilisable, retour à l'auto-signé");
  }
  if (!slurp(self.c_str(), pem) || expiring(pem)) {
    if (!selfSigned(pem)) {
      logLine("[ECHEC] création du certificat auto-signé");
      return false;
    }
    FILE* f = fopen(self.c_str(), "wb");
    bool ok = f && fwrite(pem.data(), 1, pem.size(), f) == pem.size();
    if (f) ok = fclose(f) == 0 && ok;
    logLine(ok ? "certificat auto-signé créé" : "[ECHEC] certificat auto-signé non enregistré");
  }
  return httpsUp = serveTls(pem);
}
