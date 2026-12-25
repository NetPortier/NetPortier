#include "fritzbox.h"

#include <cstdlib>

#include "hal.h"
#include "http_client.h"

static const char* HOSTS_URL = "/upnp/control/hosts";
static const char* HOSTS_SVC = "urn:dslforum-org:service:Hosts:1";
static const char* FILTER_URL = "/upnp/control/x_hostfilter";
static const char* FILTER_SVC = "urn:dslforum-org:service:X_AVM-DE_HostFilter:1";
static const int PORT = 49000;
static const int TIMEOUT_S = 6;

static bool tag(const std::string& xml, const std::string& name, std::string& out) {
  std::string open = "<" + name + ">";
  size_t a = xml.find(open);
  if (a == std::string::npos) return false;
  a += open.size();
  size_t b = xml.find("</" + name + ">", a);
  if (b == std::string::npos) return false;
  out = unesc(xml.substr(a, b - a));
  return true;
}

static std::string tagOr(const std::string& xml, const std::string& name) {
  std::string v;
  tag(xml, name, v);
  return v;
}

static std::string md5Hex(const std::string& s) {
  uint8_t d[16];
  hal::md5(s, d);
  return hexStr(d, 16);
}

void FritzBox::configure(const std::string& host, const std::string& user, const std::string& password) {
  host_ = host;
  user_ = user;
  password_ = password;
  nonce_.clear();
}

bool FritzBox::parseChallenge(const std::vector<std::string>& headers) {
  auto get = [](const std::string& h, const std::string& key) -> std::string {
    std::string low = lower(h);
    for (size_t p = low.find(key + "="); p != std::string::npos; p = low.find(key + "=", p + 1)) {
      if (p && low[p - 1] != ' ' && low[p - 1] != ',') continue;  // « nonce » n'est pas « cnonce »
      p += key.size() + 1;
      if (p < h.size() && h[p] == '"') return h.substr(p + 1, h.find('"', p + 1) - p - 1);
      return trim(h.substr(p, h.find(',', p) - p));
    }
    return "";
  };
  for (auto& h : headers) {
    std::string alg = get(h, "algorithm");
    if (lower(h).compare(0, 6, "digest") != 0 || (!alg.empty() && lower(alg) != "md5")) continue;
    realm_ = get(h, "realm");
    nonce_ = get(h, "nonce");
    opaque_ = get(h, "opaque");
    algorithm_ = alg;
    nc_ = 0;
    return !nonce_.empty();
  }
  return false;
}

std::string FritzBox::authHeader(const std::string& uri) {
  char nc[9];
  snprintf(nc, sizeof nc, "%08x", ++nc_);
  std::string cnonce = randomHex(8);
  std::string ha1 = md5Hex(user_ + ":" + realm_ + ":" + password_), ha2 = md5Hex("POST:" + uri);
  std::string resp = md5Hex(ha1 + ":" + nonce_ + ":" + nc + ":" + cnonce + ":auth:" + ha2);
  std::string h = "Authorization: Digest username=\"" + user_ + "\", realm=\"" + realm_ + "\", nonce=\"" + nonce_ +
                  "\", uri=\"" + uri + "\", qop=auth, nc=" + nc + ", cnonce=\"" + cnonce + "\", response=\"" + resp + "\"";
  if (!opaque_.empty()) h += ", opaque=\"" + opaque_ + "\"";
  if (!algorithm_.empty()) h += ", algorithm=" + algorithm_;
  return h + "\r\n";
}

bool FritzBox::call(const char* control, const char* service, const char* action, const Args& args, std::string& xml) {
  std::string body = std::string(
                         "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                         "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:") +
                     action + " xmlns:u=\"" + service + "\">";
  for (auto& a : args) body += "<" + a.first + ">" + esc(a.second) + "</" + a.first + ">";
  body += std::string("</u:") + action + "></s:Body></s:Envelope>";
  std::string base = std::string("Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: ") + service + "#" + action + "\r\n";

  for (int attempt = 0; attempt < 2; attempt++) {
    HttpReply r = httpRequest(host_, PORT, "POST", control, base + (nonce_.empty() ? "" : authHeader(control)), body, TIMEOUT_S);
    if (r.status == 200) {
      xml = std::move(r.body);
      error.clear();
      return true;
    }
    if (r.status == 401 && attempt == 0 && parseChallenge(r.challenges)) continue;
    if (!r.status) error = "box " + host_ + " : " + r.err;
    else if (r.status == 401) error = "la box refuse l'identifiant ou le mot de passe";
    else {
      error = std::string(action) + " : HTTP " + std::to_string(r.status);
      std::string code = tagOr(r.body, "errorCode"), why = tagOr(r.body, "errorDescription");
      if (!code.empty()) error += " (" + code + " " + why + ")";
    }
    if (r.status == 401) nonce_.clear();
    return false;
  }
  return false;
}

static Host parseItem(const std::string& xml, const std::string& prefix) {
  Host h;
  parseMac(trim(tagOr(xml, prefix + "MACAddress")), h.mac);
  parseIp(trim(tagOr(xml, prefix + "IPAddress")), h.ip);
  h.active = trim(tagOr(xml, prefix + "Active")) == "1";
  h.name = utf8Cut(squeeze(tagOr(xml, prefix + "HostName")), 48);
  if (h.name.empty()) h.name = macStr(h.mac);
  return h;
}

bool FritzBox::listFast(std::vector<Host>& out) {
  std::string xml;
  if (!call(HOSTS_URL, HOSTS_SVC, "X_AVM-DE_GetHostListPath", {}, xml)) return false;
  std::string path = tagOr(xml, "NewX_AVM-DE_HostListPath");
  if (path.compare(0, 7, "http://") == 0) {
    size_t p = path.find('/', 7);
    path = p == std::string::npos ? "" : path.substr(p);
  }
  if (path.empty()) return false;
  // Environ 100 appareils et 70 Ko de XML : lus élément par élément.
  std::string acc;
  bool complete = false;
  HttpReply r = httpRequest(host_, PORT, "GET", path, "", "", TIMEOUT_S, [&](const char* p, size_t n) {
    acc.append(p, n);
    size_t end;
    while ((end = acc.find("</Item>")) != std::string::npos) {
      size_t start = acc.rfind("<Item>", end);
      if (start != std::string::npos) {
        Host h = parseItem(acc.substr(start, end - start), "");
        if (h.mac && out.size() < 400) out.push_back(std::move(h));
      }
      acc.erase(0, end + 7);
    }
    if (acc.find("</List>") != std::string::npos) complete = true;
    if (acc.size() > 8192) acc.erase(0, acc.size() - 4096);
  });
  if (r.status != 200) {
    error = "liste des appareils : " + (r.status ? "HTTP " + std::to_string(r.status) : r.err);
    return false;
  }
  return complete;
}

bool FritzBox::listSlow(std::vector<Host>& out) {
  std::string xml;
  if (!call(HOSTS_URL, HOSTS_SVC, "GetHostNumberOfEntries", {}, xml)) return false;
  int n = toInt(trim(tagOr(xml, "NewHostNumberOfEntries")));
  int bad = 0;
  for (int i = 0; i < n && i < 400; i++) {
    if (!call(HOSTS_URL, HOSTS_SVC, "GetGenericHostEntry", {{"NewIndex", std::to_string(i)}}, xml)) {
      if (++bad > 3) return false;
      continue;
    }
    Host h = parseItem(xml, "New");
    if (h.mac) out.push_back(std::move(h));
  }
  return true;
}

bool FritzBox::listHosts(std::vector<Host>& out) {
  out.clear();
  if (listFast(out) && !out.empty()) return true;
  if (error.compare(0, 4, "box ") == 0 || error.compare(0, 6, "la box") == 0) return false;  // injoignable ou refusé
  out.clear();
  if (listSlow(out) && !out.empty()) return true;
  if (error.empty()) error = "la box ne liste aucun appareil";
  return false;
}

bool FritzBox::getProfile(uint32_t ip, std::string& id) {
  std::string xml;
  if (!call(FILTER_URL, FILTER_SVC, "GetHostEntryByIP", {{"NewIPv4Address", ipStr(ip)}}, xml)) return false;
  id = tagOr(xml, "NewFilterProfileID");
  return true;
}

bool FritzBox::setProfile(uint32_t ip, const std::string& id) {
  std::string xml;
  return call(FILTER_URL, FILTER_SVC, "AddHostEntryToFilterProfile",
              {{"NewIPv4Address", ipStr(ip)}, {"NewFilterProfileID", id}}, xml);
}

// NewDisallow, le drapeau que pose DisallowWANAccessByIP, et non NewWANAccess
// qui vaut aussi « denied » quand c'est un profil qui bloque.
bool FritzBox::getBlocked(uint32_t ip, bool& blocked) {
  std::string xml, v;
  if (!call(FILTER_URL, FILTER_SVC, "GetWANAccessByIP", {{"NewIPv4Address", ipStr(ip)}}, xml)) return false;
  if (!tag(xml, "NewDisallow", v)) {
    error = "GetWANAccessByIP : réponse sans NewDisallow";
    return false;
  }
  blocked = trim(v) == "1";
  return true;
}

bool FritzBox::setBlocked(uint32_t ip, bool blocked) {
  std::string xml;
  return call(FILTER_URL, FILTER_SVC, "DisallowWANAccessByIP",
              {{"NewIPv4Address", ipStr(ip)}, {"NewDisallow", blocked ? "1" : "0"}}, xml);
}
