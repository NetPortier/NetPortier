#include "store.h"

#include <ArduinoJson.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "hal.h"

Store store;

static const int64_t DAY = 86400;
static const size_t MAX_TICKETS = 80, MAX_ASKS = 40, MAX_IDENTS = 30, MAX_LOG = 250, MAX_SEEN = 250;
static const int64_t ASK_GAP_S = 60, ASK_PENDING_S = 2 * 3600, ASK_SHOW_S = 15 * 60;

// -- Fichiers -----------------------------------------------------------------

static bool readFile(const char* name, std::string& out) {
  FILE* f = fopen((hal::dataDir() + "/" + name).c_str(), "rb");
  if (!f) return false;
  char b[512];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}

// Écrit puis renomme : une coupure de courant laisse l'ancien ou le nouveau
// fichier, jamais une moitié.
static bool writeDoc(const char* name, const JsonDocument& doc) {
  std::string path = hal::dataDir() + "/" + name, tmp = path + ".tmp", text;
  bool ok = !doc.overflowed();
  if (ok) {
    serializeJson(doc, text);
    FILE* f = fopen(tmp.c_str(), "wb");
    ok = f && fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f) ok = fclose(f) == 0 && ok;
    ok = ok && rename(tmp.c_str(), path.c_str()) == 0;
  }
  if (!ok) logLine(std::string("[ECHEC] écriture de ") + name);
  return ok;
}

static bool readDoc(const char* name, JsonDocument& doc) {
  std::string text;
  if (!readFile(name, text)) return false;
  if (deserializeJson(doc, text) == DeserializationError::Ok) return true;
  logLine(std::string("[ECHEC] fichier illisible, ignoré : ") + name);
  return false;
}

static std::string str(JsonVariantConst v) { return v.is<const char*>() ? std::string(v.as<const char*>()) : ""; }

static Mac macOf(JsonVariantConst v) {
  Mac m = 0;
  parseMac(str(v), m);
  return m;
}

static void readMacs(JsonVariantConst arr, Group g, std::map<Mac, Group>& out) {
  for (JsonVariantConst v : arr.as<JsonArrayConst>())
    if (Mac m = macOf(v)) out[m] = g;
}

static void readMacNames(JsonVariantConst obj, std::map<Mac, std::string>& out) {
  for (JsonPairConst p : obj.as<JsonObjectConst>()) {
    Mac m;
    if (parseMac(p.key().c_str(), m)) out[m] = utf8Cut(squeeze(str(p.value())), 40);
  }
}

// Partie commune à la config de la carte et à celle de la version Python.
static void readShared(JsonDocument& d, Config& c) {
  // Confiance d'abord : une MAC dans les deux listes reste « enfant ».
  readMacs(d["trusted"], Group::Trusted, c.groups);
  readMacs(d["children"], Group::Child, c.groups);
  readMacNames(d["labels"], c.labels);
  readMacNames(d["names"], c.names);
  for (JsonVariantConst v : d["protected_ips"].as<JsonArrayConst>()) {
    uint32_t ip;
    if (parseIp(str(v), ip)) c.protectedIps.insert(ip);
  }
  if (d["free_profile"].is<const char*>()) c.freeProfile = str(d["free_profile"]);
  if (d["profile_read_alias"].is<JsonObject>()) {
    c.readAlias.clear();
    for (JsonPairConst p : d["profile_read_alias"].as<JsonObjectConst>()) c.readAlias[p.key().c_str()] = str(p.value());
  }
  if (d["web"]["local_links"].is<JsonArray>()) {
    c.links.clear();
    JsonArrayConst links = d["web"]["local_links"];
    for (JsonVariantConst l : links)
      if (!str(l["url"]).empty()) c.links.push_back({str(l["name"]), str(l["url"])});
  }
}

static void writeShared(JsonDocument& d, const Config& c) {
  JsonArray ch = d["children"].to<JsonArray>(), tr = d["trusted"].to<JsonArray>();
  for (auto& g : c.groups) (g.second == Group::Child ? ch : tr).add(macStr(g.first));
  JsonObject la = d["labels"].to<JsonObject>(), na = d["names"].to<JsonObject>();
  for (auto& l : c.labels) la[macStr(l.first)] = l.second;
  for (auto& n : c.names) na[macStr(n.first)] = n.second;
  JsonArray ips = d["protected_ips"].to<JsonArray>();
  for (uint32_t ip : c.protectedIps) ips.add(ipStr(ip));
  d["free_profile"] = c.freeProfile;
  JsonObject al = d["profile_read_alias"].to<JsonObject>();
  for (auto& a : c.readAlias) al[a.first] = a.second;
  JsonArray links = d["web"]["local_links"].to<JsonArray>();
  for (auto& l : c.links) {
    JsonObject o = links.add<JsonObject>();
    o["name"] = l.name;
    o["url"] = l.url;
  }
}

void Store::load() {
  Lock g(mu);
  {
    JsonDocument d;
    if (readDoc("config.json", d)) {
      readShared(d, cfg);
      JsonObject p = d["esp"];
      cfg.ssid = str(p["ssid"]);
      cfg.wifiPass = str(p["wifi_pass"]);
      cfg.wifiOk = p["wifi_ok"] | false;
      cfg.hostname = str(p["hostname"]);
      cfg.tz = str(p["tz"]);
      cfg.boxHost = str(p["box_host"]);
      cfg.boxUser = str(p["box_user"]);
      cfg.boxPass = str(p["box_pass"]);
      cfg.webUrl = str(p["web_url"]);
      cfg.pwSalt = str(p["pw_salt"]);
      cfg.pwHash = str(p["pw_hash"]);
      cfg.sessionKey = str(p["session_key"]);
      cfg.armed = p["armed"] | false;
    }
  }
  {
    JsonDocument d;
    if (readDoc("state.json", d)) {
      disabledUntil = d["disabled"] | (int64_t)0;
      for (JsonObject o : d["overrides"].as<JsonArray>())
        if (Mac m = macOf(o["mac"])) overrides[m] = {o["until"] | (int64_t)0, str(o["name"]), str(o["source"])};
      for (JsonObject o : d["tickets"].as<JsonArray>()) {
        Ticket t;
        t.id = str(o["id"]);
        t.pin = str(o["pin"]);
        t.token = str(o["token"]);
        t.usedName = str(o["name"]);
        t.minutes = o["min"] | 0;
        t.created = o["created"] | (int64_t)0;
        t.validUntil = o["until"] | (int64_t)0;
        t.usedAt = o["used"] | (int64_t)0;
        t.usedMac = macOf(o["mac"]);
        t.cancelled = o["cancelled"] | false;
        tickets.push_back(t);
      }
      for (JsonObject o : d["asks"].as<JsonArray>()) {
        Ask a;
        a.id = str(o["id"]);
        a.name = str(o["name"]);
        a.motif = str(o["motif"]);
        a.ticketId = str(o["ticket"]);
        a.mac = macOf(o["mac"]);
        a.minutes = o["min"] | 0;
        a.granted = o["granted"] | 0;
        a.created = o["created"] | (int64_t)0;
        a.resolved = o["resolved"] | (int64_t)0;
        a.status = (AskStatus)(o["status"] | 0);
        asks.push_back(a);
      }
      for (JsonObject o : d["idents"].as<JsonArray>())
        if (Mac m = macOf(o["mac"]))
          idents[m] = {str(o["name"]), str(o["prenom"]), o["ip"] | (uint32_t)0, o["at"] | (int64_t)0};
      for (JsonVariantConst v : d["releases"].as<JsonArrayConst>())
        if (Mac m = macOf(v)) releases.insert(m);
      for (JsonObject o : d["log"].as<JsonArray>())
        log.push_back({macOf(o["mac"]), str(o["name"]), o["a"] | (int64_t)0, o["b"] | (int64_t)0});
    }
  }
  JsonDocument d;
  if (readDoc("seen.json", d))
    for (JsonPair p : d.as<JsonObject>()) {
      Mac m;
      if (parseMac(p.key().c_str(), m)) seen[m] = {p.value()[0] | (int64_t)0, p.value()[1] | (int64_t)0};
    }
}

bool Store::saveConfig() {
  Lock g(mu);
  JsonDocument d;
  writeShared(d, cfg);
  JsonObject p = d["esp"].to<JsonObject>();
  p["ssid"] = cfg.ssid;
  p["wifi_pass"] = cfg.wifiPass;
  p["wifi_ok"] = cfg.wifiOk;
  p["hostname"] = cfg.hostname;
  p["tz"] = cfg.tz;
  p["box_host"] = cfg.boxHost;
  p["box_user"] = cfg.boxUser;
  p["box_pass"] = cfg.boxPass;
  p["web_url"] = cfg.webUrl;
  p["pw_salt"] = cfg.pwSalt;
  p["pw_hash"] = cfg.pwHash;
  p["session_key"] = cfg.sessionKey;
  p["armed"] = cfg.armed;
  return writeDoc("config.json", d);
}

void Store::prune(int64_t now) {
  auto cap = [](auto& v, size_t max) {
    if (v.size() > max) v.erase(v.begin(), v.end() - max);
  };
  auto drop = [](auto& v, auto dead) { v.erase(std::remove_if(v.begin(), v.end(), dead), v.end()); };
  for (auto it = overrides.begin(); it != overrides.end();) it = it->second.until <= now ? overrides.erase(it) : std::next(it);
  drop(tickets, [&](const Ticket& t) { return std::max(t.validUntil, t.usedAt) < now - 30 * DAY; });
  // Trop de tickets : les plus anciens déjà clos partent, jamais un utilisable.
  for (auto it = tickets.begin(); it != tickets.end() && tickets.size() > MAX_TICKETS;)
    it = usable(*it, now) ? std::next(it) : tickets.erase(it);
  drop(asks, [&](const Ask& a) { return a.created < now - 7 * DAY; });
  cap(asks, MAX_ASKS);
  drop(log, [&](const Access& a) { return a.end < now - 35 * DAY; });
  cap(log, MAX_LOG);
  while (idents.size() > MAX_IDENTS)
    idents.erase(std::min_element(idents.begin(), idents.end(),
                                  [](auto& a, auto& b) { return a.second.at < b.second.at; }));
}

bool Store::saveState() {
  Lock g(mu);
  if (int64_t now = hal::now()) prune(now);
  JsonDocument d;
  d["disabled"] = disabledUntil;
  JsonArray a = d["overrides"].to<JsonArray>();
  for (auto& e : overrides) {
    JsonObject o = a.add<JsonObject>();
    o["mac"] = macStr(e.first);
    o["until"] = e.second.until;
    o["name"] = e.second.name;
    o["source"] = e.second.source;
  }
  a = d["tickets"].to<JsonArray>();
  for (auto& t : tickets) {
    JsonObject o = a.add<JsonObject>();
    o["id"] = t.id;
    o["pin"] = t.pin;
    o["token"] = t.token;
    o["min"] = t.minutes;
    o["created"] = t.created;
    o["until"] = t.validUntil;
    if (t.usedAt) {
      o["used"] = t.usedAt;
      o["mac"] = macStr(t.usedMac);
      o["name"] = t.usedName;
    }
    if (t.cancelled) o["cancelled"] = true;
  }
  a = d["asks"].to<JsonArray>();
  for (auto& r : asks) {
    JsonObject o = a.add<JsonObject>();
    o["id"] = r.id;
    o["mac"] = macStr(r.mac);
    o["name"] = r.name;
    o["min"] = r.minutes;
    o["created"] = r.created;
    o["status"] = (int)r.status;
    if (!r.motif.empty()) o["motif"] = r.motif;
    if (!r.ticketId.empty()) o["ticket"] = r.ticketId;
    if (r.granted) o["granted"] = r.granted;
    if (r.resolved) o["resolved"] = r.resolved;
  }
  a = d["idents"].to<JsonArray>();
  for (auto& e : idents) {
    JsonObject o = a.add<JsonObject>();
    o["mac"] = macStr(e.first);
    o["name"] = e.second.name;
    o["prenom"] = e.second.prenom;
    o["ip"] = e.second.ip;
    o["at"] = e.second.at;
  }
  a = d["releases"].to<JsonArray>();
  for (Mac m : releases) a.add(macStr(m));
  a = d["log"].to<JsonArray>();
  for (auto& e : log) {
    JsonObject o = a.add<JsonObject>();
    o["mac"] = macStr(e.mac);
    o["name"] = e.name;
    o["a"] = e.start;
    o["b"] = e.end;
  }
  return writeDoc("state.json", d);
}

bool Store::saveSeen() {
  Lock g(mu);
  while (seen.size() > MAX_SEEN)
    seen.erase(std::min_element(seen.begin(), seen.end(), [](auto& a, auto& b) { return a.second.last < b.second.last; }));
  JsonDocument d;
  d.to<JsonObject>();
  for (auto& e : seen) {
    JsonArray v = d[macStr(e.first)].to<JsonArray>();
    v.add(e.second.first);
    v.add(e.second.last);
  }
  return writeDoc("seen.json", d);
}

// -- Groupes ------------------------------------------------------------------

Group Store::groupOf(Mac mac, uint32_t ip) {
  Lock g(mu);
  if (mac == hal::selfMac()) return Group::Infra;  // se couper soi-même : plus d'heure
  auto it = cfg.groups.find(mac);
  if (it != cfg.groups.end() && it->second == Group::Child) return Group::Child;
  uint32_t box = 0;
  parseIp(cfg.boxHost, box);
  if (ip && (ip == box || cfg.protectedIps.count(ip))) return Group::Infra;
  return it != cfg.groups.end() ? it->second : Group::Unknown;
}

void Store::classify(Mac mac, Group grp) {
  Lock g(mu);
  cfg.groups[mac] = grp;
  auto it = idents.find(mac);
  if (it != idents.end()) {
    if (!it->second.prenom.empty()) cfg.labels[mac] = it->second.prenom;
    idents.erase(it);
  }
  // Un appareil coupé puis rangé « confiance » sort de la gestion : sa
  // coupure doit être levée explicitement, sinon il resterait coupé.
  if (grp == Group::Trusted) releases.insert(mac);
  else releases.erase(mac);
  saveConfig();
  saveState();
}

std::string Store::personOf(Mac mac, const std::string& fallback) {
  Lock g(mu);
  auto it = cfg.labels.find(mac);
  return it != cfg.labels.end() && !it->second.empty() ? it->second : fallback;
}

// -- Accès --------------------------------------------------------------------

int64_t Store::overrideUntil(Mac mac, int64_t now) {
  Lock g(mu);
  auto it = overrides.find(mac);
  return now && it != overrides.end() && now < it->second.until ? it->second.until : 0;
}

int64_t Store::grantLocked(Mac mac, const std::string& name, int minutes, const std::string& source, int64_t now) {
  int64_t open = overrideUntil(mac, now);
  int64_t until = (open ? open : now) + minutes * 60;  // un second ticket s'ajoute au premier
  overrides[mac] = {until, name, source};
  for (auto it = log.rbegin(); it != log.rend(); ++it)
    if (it->mac == mac && it->start <= now && now < it->end) {
      it->end = until;
      it->name = name;
      return until;
    }
  log.push_back({mac, name, now, until});
  return until;
}

int64_t Store::grant(Mac mac, const std::string& name, int minutes, const std::string& source, int64_t now) {
  Lock g(mu);
  int64_t until = grantLocked(mac, name, minutes, source, now);
  saveState();
  return until;
}

bool Store::revoke(Mac mac, int64_t now) {
  Lock g(mu);
  if (!overrides.erase(mac)) return false;
  for (auto& e : log)
    if (e.mac == mac && e.start <= now && now < e.end) e.end = now;
  saveState();
  return true;
}

std::map<Mac, Usage> Store::usageToday(int64_t now) {
  Lock g(mu);
  time_t t = (time_t)now;
  struct tm tm;
  localtime_r(&t, &tm);
  tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
  tm.tm_isdst = -1;
  int64_t lo = mktime(&tm);
  std::vector<Access> sorted = log;
  std::sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.start < b.start; });
  std::map<Mac, Usage> out;
  std::map<Mac, int64_t> upTo;  // fin de la dernière période comptée : pas de chevauchement
  for (auto& e : sorted) {
    int64_t a = std::max(e.start, lo), b = std::min(e.end, now);
    if (b <= a && !(e.start <= now && now < e.end)) continue;
    Usage& u = out[e.mac];
    u.count++;
    u.name = e.name;
    if (now < e.end) u.openUntil = std::max(u.openUntil, e.end);
    int64_t& done = upTo[e.mac];
    a = std::max(a, done);
    if (b > a) {
      u.seconds += b - a;
      done = b;
    }
  }
  return out;
}

// -- Tickets ------------------------------------------------------------------

bool Store::usable(const Ticket& t, int64_t now) { return now && !t.usedAt && !t.cancelled && now < t.validUntil; }

bool Store::createTicket(int minutes, int validHours, int64_t now, Ticket& out) {
  if (!now || minutes < 1 || minutes > MAX_MINUTES) return false;
  Lock g(mu);
  size_t open = std::count_if(tickets.begin(), tickets.end(), [&](const Ticket& t) { return usable(t, now); });
  if (open >= MAX_TICKETS / 2) return false;
  Ticket t;
  bool taken;
  do {  // un PIN ne doit désigner qu'un seul ticket utilisable
    char pin[8];
    snprintf(pin, sizeof pin, "%06u", (unsigned)randomBelow(1000000));
    t.pin = pin;
    taken = false;
    for (auto& o : tickets) taken |= usable(o, now) && o.pin == t.pin;
  } while (taken);
  t.id = randomHex(4);
  t.token = randomToken();
  t.minutes = minutes;
  t.created = now;
  t.validUntil = now + (int64_t)std::max(1, std::min(validHours, 24 * 31)) * 3600;
  tickets.push_back(t);
  out = t;
  if (saveState()) return true;
  tickets.pop_back();
  return false;
}

bool Store::findByPin(const std::string& pin, int64_t now, Ticket& out) {
  Lock g(mu);
  for (auto& t : tickets)
    if (sameSecret(t.pin, pin) && usable(t, now)) {
      out = t;
      return true;
    }
  return false;
}

bool Store::findByToken(const std::string& token, Ticket& out) {
  Lock g(mu);
  for (auto& t : tickets)
    if (sameSecret(t.token, token)) {
      out = t;
      return true;
    }
  return false;
}

bool Store::findById(const std::string& id, Ticket& out) {
  Lock g(mu);
  for (auto& t : tickets)
    if (t.id == id) {
      out = t;
      return true;
    }
  return false;
}

int64_t Store::redeem(const std::string& id, Mac mac, const std::string& name, int64_t now) {
  Lock g(mu);
  for (auto& t : tickets)
    if (t.id == id && usable(t, now)) {
      t.usedAt = now;
      t.usedMac = mac;
      t.usedName = name;
      int64_t until = grantLocked(mac, name, t.minutes, "ticket " + t.pin, now);
      saveState();
      return until;
    }
  return 0;
}

bool Store::cancelTicket(const std::string& id) {
  Lock g(mu);
  for (auto& t : tickets)
    if (t.id == id && !t.usedAt) {
      t.cancelled = true;
      saveState();
      return true;
    }
  return false;
}

// -- Demandes -----------------------------------------------------------------

bool Store::pending(const Ask& a, int64_t now) {
  return a.status == AskStatus::Pending && now - a.created < ASK_PENDING_S;
}

bool Store::addAsk(Mac mac, const std::string& name, int minutes, const std::string& motif, int64_t now, Ask& out,
                   std::string& why) {
  if (std::find(std::begin(ASK_DURATIONS), std::end(ASK_DURATIONS), minutes) == std::end(ASK_DURATIONS)) {
    why = "Durée invalide.";
    return false;
  }
  Lock g(mu);
  for (auto& a : asks)
    if (a.mac == mac && now - a.created < ASK_GAP_S) {
      why = "Demande déjà envoyée il y a moins d'une minute.";
      return false;
    }
  for (auto& a : asks)
    if (a.mac == mac && a.status == AskStatus::Pending) a.status = AskStatus::Replaced;
  out = Ask();
  out.id = randomHex(4);
  out.mac = mac;
  out.name = name;
  out.minutes = minutes;
  out.motif = utf8Cut(squeeze(motif), MOTIF_MAX);
  out.created = now;
  asks.push_back(out);
  saveState();
  return true;
}

bool Store::latestAsk(Mac mac, int64_t now, Ask& out) {
  Lock g(mu);
  for (auto it = asks.rbegin(); it != asks.rend(); ++it)
    if (it->mac == mac) {
      out = *it;
      return pending(*it, now) || (it->resolved && now - it->resolved < ASK_SHOW_S);
    }
  return false;
}

bool Store::resolveAsk(const std::string& id, bool accepted, int minutes, const std::string& ticketId, int64_t now,
                       Ask& out) {
  Lock g(mu);
  for (auto& a : asks)
    if (a.id == id && pending(a, now)) {
      a.status = accepted ? AskStatus::Accepted : AskStatus::Refused;
      a.granted = accepted ? minutes : 0;
      a.ticketId = ticketId;
      a.resolved = now;
      out = a;
      saveState();
      return true;
    }
  return false;
}

// -- Mot de passe parent ------------------------------------------------------

static std::string hashPassword(const std::string& pw, const std::string& salt) {
  uint8_t h[32];
  hal::pbkdf2Sha256(pw, salt, 10000, h);
  return hexStr(h, 32);
}

void Store::setPassword(const std::string& pw) {
  std::string salt = randomHex(16), hash = hashPassword(pw, salt);
  Lock g(mu);
  cfg.pwSalt = salt;
  cfg.pwHash = hash;
  cfg.sessionKey = randomHex(32);  // ferme les sessions ouvertes
}

bool Store::checkPassword(const std::string& pw) {
  std::string salt, hash;
  {
    Lock g(mu);
    salt = cfg.pwSalt;
    hash = cfg.pwHash;
  }
  return !hash.empty() && sameSecret(hashPassword(pw, salt), hash);
}

static std::string sign(const std::string& key, const std::string& exp) {
  uint8_t h[32];
  hal::hmacSha256(key, "netportier-session:" + exp, h);
  return hexStr(h, 32);
}

std::string Store::makeSession(int64_t now) {
  Lock g(mu);
  std::string exp = std::to_string(now + SESSION_S);
  return exp + "." + sign(cfg.sessionKey, exp);
}

bool Store::validSession(const std::string& v, int64_t now) {
  Lock g(mu);
  size_t dot = v.find('.');
  if (dot == std::string::npos || cfg.sessionKey.empty() || !now) return false;
  std::string exp = v.substr(0, dot);
  return sameSecret(v.substr(dot + 1), sign(cfg.sessionKey, exp)) && now < strtoll(exp.c_str(), nullptr, 10);
}

// -- Reprise d'un config.json de la version Python ------------------------------------

bool Store::importJson(const std::string& text, std::string& report) {
  JsonDocument d;
  if (deserializeJson(d, text) != DeserializationError::Ok || !d.is<JsonObject>()) {
    report = "Ce n'est pas du JSON valide.";
    return false;
  }
  if (!d["rules"].isNull()) {
    report = "Ancien format (règles horaires) : lancer d'abord « vesper migrate » sur le conteneur.";
    return false;
  }
  if (!d["children"].is<JsonArray>() && !d["trusted"].is<JsonArray>()) {
    report = "Ni « children » ni « trusted » dans ce fichier.";
    return false;
  }
  Lock g(mu);
  readShared(d, cfg);
  int nc = 0, nt = 0;
  for (auto& e : cfg.groups) (e.second == Group::Child ? nc : nt)++;
  report = "Importé : " + std::to_string(nc) + " enfants, " + std::to_string(nt) + " de confiance, " +
           std::to_string(cfg.protectedIps.size()) + " IP protégées.";
  return saveConfig();
}

std::string Store::exportJson() {
  Lock g(mu);
  JsonDocument d;
  writeShared(d, cfg);
  std::string s;
  serializeJsonPretty(d, s);
  return s;
}
