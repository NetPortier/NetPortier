#include "engine.h"

#include <algorithm>

#include "hal.h"

namespace {

// Ordre des verrous : boxMu puis store.mu, jamais l'inverse.
std::mutex boxMu;  // un échange avec la box à la fois
FritzBox box;
std::vector<Host> hosts;  // dernière liste reçue ; protégée par store.mu
engine::Status last;      // idem
int64_t seenSavedAt = 0;
std::string lastLogged;
bool profileRefused = false;  // cette box ne laisse pas choisir le profil ; protégé par boxMu

enum class Want { None, Free, Blocked };

struct Goal {
  Want want = Want::None;
  std::string name, source, profile, observed;
};

const Host* findHost(Mac mac) {
  const Host* best = nullptr;
  for (auto& h : hosts)
    if (h.mac == mac && (!best || h.active)) best = &h;
  return best;
}

std::string nameOf(Mac mac) {
  auto it = store.cfg.names.find(mac);
  if (it != store.cfg.names.end() && !it->second.empty()) return it->second;
  const Host* h = findHost(mac);
  return h ? h->name : macStr(mac);
}

// Décidé au moment d'écrire, sous boxMu : un ticket utilisé pendant un
// passage n'est pas recoupé par une décision prise avant lui.
Goal goalOf(Mac mac, uint32_t ip) {
  Store::Lock g(store.mu);
  Goal r;
  r.name = nameOf(mac);
  if (!store.cfg.armed || !managed(store.groupOf(mac, ip))) return r;
  int64_t now = hal::now();
  bool open = store.overrideUntil(mac, now) != 0;
  r.want = open || (now && now < store.disabledUntil) ? Want::Free : Want::Blocked;
  if (open) r.source = store.overrides[mac].source;
  r.profile = store.cfg.freeProfile;
  auto a = store.cfg.readAlias.find(r.profile);
  r.observed = a != store.cfg.readAlias.end() ? a->second : r.profile;
  return r;
}

Applied sync(Mac mac, uint32_t ip, bool force) {
  std::lock_guard<std::mutex> b(boxMu);
  Goal g = goalOf(mac, ip);
  if (g.want == Want::None) return Applied::Nothing;
  // Une lecture en échec force l'écriture : sans risque.
  bool blocked = false, known = !force && box.getBlocked(ip, blocked);
  bool wantBlocked = g.want == Want::Blocked, setProfile = false;
  std::string profile;
  if (!wantBlocked && !profileRefused) setProfile = force || !box.getProfile(ip, profile) || profile != g.observed;
  if (known && blocked == wantBlocked && !setProfile) return Applied::Nothing;

  std::string label = g.name + " (" + ipStr(ip) + ") : " +
                      (!known ? "?" : blocked ? "coupé" : "ouvert") + " -> " + (wantBlocked ? "coupé" : "ouvert") +
                      (g.source.empty() ? "" : " [" + g.source + "]");
  // Profil d'abord : pas d'instant ouvert sous un autre profil. S'il est
  // refusé, ouvrir quand même : c'est la coupure qui compte.
  bool profileOk = !setProfile || box.setProfile(ip, g.profile);
  std::string why = profileOk ? "" : box.error;
  bool ok = (known && blocked == wantBlocked) || box.setBlocked(ip, wantBlocked);
  if (ok && !profileOk) {
    profileRefused = true;
    logLine("[attention] la box refuse le profil " + g.profile + " (" + why + ") : profils laissés tels quels");
  } else if (ok && setProfile && box.getProfile(ip, profile) && !profile.empty() && profile != g.observed) {
    // La box relit parfois un autre numéro que celui écrit : le retenir,
    // sinon chaque passage réécrirait le profil.
    Store::Lock l(store.mu);
    store.cfg.readAlias[g.profile] = profile;
    store.saveConfig();
  }
  logLine(ok ? "[ok] " + label : "[ECHEC] " + label + " — " + box.error);
  return ok ? Applied::Changed : Applied::Failed;
}

// Coupures à lever des appareils passés en confiance, dès qu'ils sont là. Un
// appareil déjà libre n'est pas touché (son profil non plus).
int flushReleases(const std::vector<Host>& list) {
  std::vector<Host> todo;
  std::string profile;
  {
    Store::Lock g(store.mu);
    profile = store.cfg.freeProfile;
    for (auto& h : list)
      if (h.active && h.ip && store.releases.count(h.mac)) todo.push_back(h);
  }
  int failed = 0;
  std::vector<Mac> done;
  for (auto& h : todo) {
    std::lock_guard<std::mutex> b(boxMu);
    {
      Store::Lock g(store.mu);
      if (!store.releases.count(h.mac)) continue;  // rangé ailleurs entre-temps
    }
    bool blocked = true, ok = box.getBlocked(h.ip, blocked);
    if (ok && blocked) {
      ok = box.setProfile(h.ip, profile) && box.setBlocked(h.ip, false);
      logLine((ok ? "[ok] " : "[ECHEC] ") + h.name + " : coupure levée (confiance)" + (ok ? "" : " — " + box.error));
    }
    if (ok) done.push_back(h.mac);
    else failed++;
  }
  if (!done.empty()) {
    Store::Lock g(store.mu);
    for (Mac m : done) store.releases.erase(m);
    store.saveState();
  }
  return failed;
}

void noteSeen() {
  Store::Lock g(store.mu);
  int64_t now = hal::now();
  if (!now) return;
  bool first = store.seen.empty(), fresh = false;
  for (auto& h : hosts) {
    if (!h.active) continue;
    auto it = store.seen.find(h.mac);
    if (it == store.seen.end()) {
      store.seen[h.mac] = {first ? 0 : now, now};
      fresh = true;
      if (!first && store.groupOf(h.mac, h.ip) == Group::Unknown)
        logLine("nouvel appareil : " + h.name + " (" + macStr(h.mac) + ", " + ipStr(h.ip) + ")");
    } else {
      it->second.last = now;
    }
  }
  // La flash s'use : l'activité seule n'est écrite que toutes les 6 h.
  if (fresh || now - seenSavedAt > 6 * 3600) {
    store.saveSeen();
    seenSavedAt = now;
  }
}

}  // namespace

namespace engine {

void begin() {
  std::lock_guard<std::mutex> b(boxMu);
  Store::Lock g(store.mu);
  box.configure(store.cfg.boxHost, store.cfg.boxUser, store.cfg.boxPass);
}

bool refreshHosts() {
  std::vector<Host> list;
  std::string err;
  {
    std::lock_guard<std::mutex> b(boxMu);
    if (!box.listHosts(list)) err = box.error;
  }
  Store::Lock g(store.mu);
  last.error = err;
  if (err != lastLogged) {  // une panne qui dure : une ligne, pas une par minute
    logLine(err.empty() ? "box de nouveau joignable" : "[ECHEC] " + err);
    lastLogged = err;
  }
  if (!err.empty()) return false;
  hosts = std::move(list);
  noteSeen();
  return true;
}

void pass() {
  if (!refreshHosts()) return;
  std::vector<Host> list;
  bool armed;
  {
    Store::Lock g(store.mu);
    list = hosts;
    armed = store.cfg.armed;
  }
  int failed = 0;
  // Juste après l'allumage, l'heure peut manquer : attendre un peu avant de
  // couper des accès encore valables. Au-delà, le doute coupe.
  if (armed && (hal::now() || hal::uptimeS() > 180)) {
    failed = flushReleases(list);
    for (auto& h : list)
      if (h.active && h.ip && sync(h.mac, h.ip, false) == Applied::Failed) failed++;
  }
  Store::Lock g(store.mu);
  last.at = hal::now();
  last.failed = failed;
}

int nextDelayS() {
  Store::Lock g(store.mu);
  int64_t now = hal::now(), d = now ? 60 : 5;
  if (now) {
    for (auto& o : store.overrides)
      if (o.second.until >= now) d = std::min(d, o.second.until - now + 1);
    if (store.disabledUntil >= now) d = std::min(d, store.disabledUntil - now + 1);
  }
  return (int)d;
}

static Device describe(Mac mac, uint32_t ip, bool online) {
  Device d;
  d.mac = mac;
  d.ip = ip;
  d.online = online;
  d.group = store.groupOf(mac, ip);
  d.name = nameOf(mac);
  return d;
}

std::vector<Device> devices() {
  Store::Lock g(store.mu);
  std::vector<Device> out;
  std::set<Mac> done;
  for (auto& h : hosts)
    if (h.active && done.insert(h.mac).second) out.push_back(describe(h.mac, h.ip, h.ip != 0));
  for (auto& e : store.cfg.groups)
    if (e.second == Group::Child && done.insert(e.first).second) out.push_back(describe(e.first, 0, false));
  return out;
}

bool deviceByMac(Mac mac, Device& out) {
  Store::Lock g(store.mu);
  const Host* h = findHost(mac);
  if (!h && !store.cfg.groups.count(mac)) return false;
  bool online = h && h->active && h->ip;
  out = describe(mac, online ? h->ip : 0, online);
  return true;
}

bool deviceByIp(uint32_t ip, Device& out) {
  Mac mac = 0;
  // L'appareil vient de nous parler : l'ARP a sa MAC, plus sûre que la liste
  // de la box, qui peut avoir une minute de retard.
  bool arp = hal::arpMac(ip, mac);
  Store::Lock g(store.mu);
  if (!arp)
    for (auto& h : hosts)
      if (h.active && h.ip == ip) mac = h.mac;
  if (!mac) return false;
  out = describe(mac, ip, true);
  return true;
}

Applied applyNow(Mac mac, uint32_t ip) {
  if (!ip) {
    Store::Lock g(store.mu);
    const Host* h = findHost(mac);
    if (h && h->active) {
      ip = h->ip;
    } else if (h) {  // la box tarde parfois à revoir un appareil : dernière IP, si elle est libre
      ip = h->ip;
      for (auto& o : hosts)
        if (o.active && o.ip == ip) ip = 0;
    }
  }
  if (!ip) return Applied::Nothing;  // hors ligne : fait à son retour
  return sync(mac, ip, true);
}

Status status() {
  Store::Lock g(store.mu);
  return last;
}

}  // namespace engine
