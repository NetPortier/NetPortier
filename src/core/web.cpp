#include "web.h"

#include <algorithm>

#include "assets_gen.h"
#include "engine.h"
#include "hal.h"
#include "qr.h"
#include "store.h"

namespace {

using Form = std::map<std::string, std::string>;
const char* COOKIE = "netportier_parent";
const int TICKET_DURATIONS[] = {1, 5, 10, 15, 30, 60, 90, 120, 180};

std::string get(const Form& f, const char* k) {
  auto it = f.find(k);
  return it == f.end() ? "" : it->second;
}

// -- Anti-force brute : 5 échecs par appareil et par quart d'heure, et un
// plafond global pour qu'un changement d'IP ne multiplie pas les essais.
class Limiter {
 public:
  Limiter(int perKey, int overall) : perKey_(perKey), overall_(overall) {}
  bool blocked(uint32_t key) {
    std::lock_guard<std::mutex> g(mu_);
    uint32_t now = hal::uptimeS();
    fails_.erase(std::remove_if(fails_.begin(), fails_.end(), [&](auto& f) { return now - f.second >= 900; }), fails_.end());
    int mine = std::count_if(fails_.begin(), fails_.end(), [&](auto& f) { return f.first == key; });
    return mine >= perKey_ || (int)fails_.size() >= overall_;
  }
  void fail(uint32_t key) {
    std::lock_guard<std::mutex> g(mu_);
    fails_.push_back({key, hal::uptimeS()});
  }

 private:
  int perKey_, overall_;
  std::mutex mu_;
  std::vector<std::pair<uint32_t, uint32_t>> fails_;
};
Limiter pinLimit(5, 30), loginLimit(5, 20), identLimit(5, 30);

// -- Réponses -----------------------------------------------------------------

Response page(const Buf& body, const Request& q, const char* subtitle, const std::string& footer = "") {
  Response r;
  Form qs = parseForm(q.query);
  r.body << "<!doctype html>\n<html lang=\"fr\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<meta name=\"robots\" content=\"noindex\"><link rel=\"apple-touch-icon\" href=\"/static/icon-180.png\">"
            "<meta name=\"apple-mobile-web-app-title\" content=\"NetPortier\"><meta name=\"theme-color\" content=\"#1b2a4a\">"
            "<title>NetPortier</title><link rel=\"stylesheet\" href=\"/static/style.css\"></head><body><header>"
            "<img src=\"/static/logo.jpg\" alt=\"\"><h1>NetPortier</h1><p>"
         << subtitle << "</p></header><div class=\"wrap\">";
  if (qs.count("m"))
    r.body << "<div class=\"flash " << (qs["m"] == "ok" ? "ok" : "ko") << "\">" << esc(utf8Cut(get(qs, "t"), 300)) << "</div>";
  for (auto& p : body.parts) r.body << p;
  r.body << "</div><footer>" << (footer.empty() ? "NetPortier — pare-feu FRITZ!Box" : footer)
         << "</footer><script src=\"/static/portier.js\"></script></body></html>";
  return r;
}

Response message(const Request& q, int status, const std::string& text) {
  Buf b;
  b << "<div class=\"card\">" << esc(text) << "</div>";
  Response r = page(b, q, "Accès internet");
  r.status = status;
  return r;
}

Response redirect(const std::string& to, const char* kind = nullptr, const std::string& msg = "") {
  Response r;
  r.status = 303;
  std::string url = to;
  if (kind) {
    std::string anchor;
    size_t h = url.find('#');
    if (h != std::string::npos) {
      anchor = url.substr(h);
      url.erase(h);
    }
    url += (url.find('?') == std::string::npos ? "?m=" : "&m=") + std::string(kind) + "&t=" + urlEncode(utf8Cut(msg, 200)) + anchor;
  }
  r.headers.push_back({"Location", url});
  return r;
}

Response fixed(const char* type, const unsigned char* p, size_t n) {
  Response r;
  r.type = type;
  r.raw = p;
  r.rawLen = n;
  r.headers.push_back({"Cache-Control", "max-age=86400"});
  return r;
}

void logFrom(const Request& q, const std::string& s) { logLine(ipStr(q.ip) + " " + s); }

std::string remaining(int64_t until) { return "<span data-until=\"" + std::to_string(until * 1000) + "\"></span>"; }

const char* groupLabel(Group g) {
  switch (g) {
    case Group::Child: return "enfant";
    case Group::Trusted: return "confiance (libre)";
    case Group::Infra: return "infrastructure (jamais coupée)";
    default: return "inconnu (coupé)";
  }
}

// Formulaire d'un bouton agissant sur une MAC.
std::string macButton(const char* action, Mac mac, const char* cls, const std::string& label, const char* field = nullptr,
                      const std::string& value = "") {
  return std::string("<form method=\"post\" action=\"") + action + "\"><input type=\"hidden\" name=\"mac\" value=\"" +
         macStr(mac) + "\"><button class=\"mini " + cls + "\"" +
         (field ? std::string(" name=\"") + field + "\" value=\"" + value + "\"" : "") + ">" + label + "</button></form>";
}

std::string baseUrl() {
  Store::Lock g(store.mu);
  std::string u = store.cfg.webUrl.empty() ? "http://" + ipStr(hal::selfIp()) : store.cfg.webUrl;
  while (!u.empty() && u.back() == '/') u.pop_back();
  return u;
}

std::string pendingSuffix(Applied a) {
  if (a != Applied::Failed) return "";
  return " (la box n'a pas répondu : nouvel essai d'ici une minute)";
}

const char* NO_TIME = "NetPortier n'a pas encore l'heure : réessaie dans une minute.";

// -- Pages enfant -------------------------------------------------------------

Response childHome(const Request& q) {
  int64_t now = hal::now();
  Device d;
  bool known = engine::deviceByIp(q.ip, d);
  Buf b;
  Store::Lock g(store.mu);
  bool isManaged = known && managed(d.group), armed = store.cfg.armed;
  int64_t until = known ? store.overrideUntil(d.mac, now) : 0;
  b << "<div class=\"card\">";
  std::string name = "<strong>" + esc(d.name) + "</strong>";
  if (!known) {
    b << "<p class=\"state off\">Appareil non reconnu.</p><p class=\"hint\">NetPortier ne trouve pas cet appareil sur le "
         "réseau. Réessaie dans une minute.</p>";
  } else if (!isManaged) {
    b << "<p class=\"state on\">Internet libre</p><p>" << name << " n'est pas filtré par NetPortier.</p>";
  } else if (!armed) {
    b << "<p class=\"state on\">Filtrage pas encore activé</p><p>NetPortier observe seulement, " << name << " n'est pas coupé.</p>";
  } else if (until) {
    b << "<p class=\"state on\">Internet ouvert</p><p>Sur " << name << ", jusqu'à " << hm(until) << " — il reste "
      << remaining(until) << ".</p><p class=\"hint\">Un nouveau code s'ajoute au temps restant.</p>";
  } else if (now && now < store.disabledUntil) {
    b << "<p class=\"state on\">Internet ouvert</p><p>Le filtrage est suspendu pour l'instant sur " << name << ".</p>";
  } else {
    b << "<p class=\"state off\">Internet coupé</p><p>Sur " << name << ". Il faut un code donné par un parent.</p>";
  }
  b << "</div>";

  if (isManaged) {
    Ask a;
    bool has = store.latestAsk(d.mac, now, a), waiting = has && a.status == AskStatus::Pending;
    b << "<div class=\"card\"><h2>Demander du temps</h2>";
    if (waiting) {
      b << "<div class=\"flash ok\">Demande de " << durationLabel(a.minutes) << " envoyée à " << hm(a.created)
        << " : en attente de réponse.</div><script>setTimeout(function(){location.href='/'},15000)</script>";
    } else if (has && a.status == AskStatus::Accepted) {
      b << "<div class=\"flash ok\">Demande acceptée : " << durationLabel(a.granted)
        << (a.ticketId.empty() ? " accordées."
                               : " avec un code. Demande le code à ton parent et tape-le dans « J'ai un code ».")
        << "</div>";
    } else if (has && a.status == AskStatus::Refused) {
      b << "<div class=\"flash ko\">Demande refusée à " << hm(a.resolved) << ".</div>";
    }
    b << "<form method=\"post\" action=\"/demande\"><label for=\"motif\">Pour quoi faire ? (facultatif)</label>"
         "<input type=\"text\" id=\"motif\" name=\"motif\" maxlength=\"" << (int)MOTIF_MAX
      << "\" placeholder=\"devoirs, message à un ami…\"><label>Durée demandée" << (waiting ? " (remplace la précédente)" : "")
      << "</label><div class=\"grid\">";
    for (int m : ASK_DURATIONS) b << "<button type=\"submit\" name=\"minutes\" value=\"" << m << "\">" << durationLabel(m) << "</button>";
    b << "</div></form><p class=\"hint\">La demande s'affiche sur la page d'un parent, qui peut accepter, changer la durée "
         "ou refuser. Préviens-le : il ne reçoit pas de notification.</p></div>"
         "<div class=\"card\"><h2>J'ai un code</h2><form method=\"post\" action=\"/code\"><input class=\"pin\" type=\"text\" "
         "name=\"pin\" inputmode=\"numeric\" pattern=\"[0-9 ]*\" maxlength=\"7\" autocomplete=\"one-time-code\" "
         "placeholder=\"••••••\" required><button type=\"submit\">Ouvrir internet sur cet appareil</button></form>";
    if (!store.cfg.links.empty()) {
      b << "<p class=\"hint\">Toujours accessibles, sans code :</p><p class=\"links\">";
      for (auto& l : store.cfg.links) b << "<a href=\"" << esc(l.url) << "\">" << esc(l.name.empty() ? l.url : l.name) << "</a>";
      b << "</p>";
    }
    b << "</div>";
  }
  if (known && d.group != Group::Child && d.group != Group::Infra) {
    auto it = store.idents.find(d.mac);
    if (it != store.idents.end())
      b << "<div class=\"card\"><h2>Identifie-moi</h2><p class=\"hint\">Demande envoyée le " << fmtTime(it->second.at, "%d/%m à %H:%M")
        << " : un parent va ranger cet appareil.</p></div>";
    else
      b << "<div class=\"card\"><h2>C'est ton appareil ?</h2><form method=\"post\" action=\"/identifie\"><label for=\"prenom\">Ton "
           "prénom</label><input type=\"text\" id=\"prenom\" name=\"prenom\" maxlength=\"40\" autocomplete=\"given-name\">"
           "<button class=\"sec\" type=\"submit\">Identifie-moi</button></form><p class=\"hint\">Envoie l'adresse de cet "
           "appareil à un parent, pour qu'il le range.</p></div>";
  }
  return page(b, q, "Accès internet", "<a href=\"/parent\">Espace parent</a>");
}

Response ticketLink(const Request& q, const std::string& token) {
  Ticket t;
  int64_t now = hal::now();
  Buf b;
  b << "<div class=\"card\">";
  const char* bad = nullptr;
  if (!now) bad = NO_TIME;
  else if (!store.findByToken(token, t)) bad = "Ce lien n'est pas valable.";
  else if (t.usedAt) bad = "Ce ticket a déjà été utilisé.";
  else if (t.cancelled) bad = "Ce ticket a été annulé.";
  else if (!Store::usable(t, now)) bad = "Ce ticket a expiré.";
  if (bad)
    b << "<p class=\"state off\">" << bad << "</p>";
  else  // un aperçu de lien ne doit pas consommer le ticket : il faut un clic
    b << "<h2>Ticket de " << durationLabel(t.minutes) << "</h2><p>Internet sera ouvert sur <strong>cet appareil</strong> ; "
         "le temps démarre maintenant.</p><form method=\"post\" action=\"/t/" << esc(token)
      << "\"><button type=\"submit\">Activer sur cet appareil</button></form>";
  b << "</div>";
  return page(b, q, "Accès internet");
}

Response redeem(const Request& q, const std::string& pin, const std::string& token) {
  std::string back = token.empty() ? "/" : "/t/" + urlEncode(token);
  int64_t now = hal::now();
  if (!now) return redirect(back, "ko", NO_TIME);
  if (pinLimit.blocked(q.ip)) {
    logFrom(q, "ticket : saisie bloquée (trop d'essais)");
    return redirect(back, "ko", "Trop d'essais ratés : réessaie dans un quart d'heure.");
  }
  Ticket t;
  bool found = token.empty() ? store.findByPin(pin, now, t) : store.findByToken(token, t);
  if (!found || !Store::usable(t, now)) {
    pinLimit.fail(q.ip);
    logFrom(q, "ticket : code invalide");
    return redirect(back, "ko", "Code invalide, déjà utilisé ou expiré.");
  }
  Device d;
  if (!engine::deviceByIp(q.ip, d)) return redirect(back, "ko", "Appareil non reconnu sur le réseau. Ticket conservé.");
  if (!managed(d.group)) return redirect(back, "ko", "Cet appareil n'est pas filtré : il a déjà internet. Ticket conservé.");
  {
    Store::Lock g(store.mu);
    if (!store.cfg.armed) return redirect(back, "ko", "Le filtrage n'est pas encore activé. Ticket conservé.");
  }
  int64_t until = store.redeem(t.id, d.mac, d.name, now);
  if (!until) return redirect(back, "ko", "Ce ticket vient d'être utilisé.");
  logFrom(q, "ticket " + t.pin + " utilisé par " + d.name + " (" + macStr(d.mac) + ") : " + std::to_string(t.minutes) +
                 " min, jusqu'à " + hm(until));
  if (engine::applyNow(d.mac, q.ip) == Applied::Failed)
    return redirect("/", "ok", "Ticket accepté jusqu'à " + hm(until) + ". L'ouverture prendra effet d'ici une minute.");
  return redirect("/", "ok", "Internet ouvert jusqu'à " + hm(until) + ".");
}

Response askTime(const Request& q, const Form& f) {
  int64_t now = hal::now();
  if (!now) return redirect("/", "ko", NO_TIME);
  Device d;
  if (!engine::deviceByIp(q.ip, d) || !managed(d.group)) return redirect("/", "ko", "Cet appareil n'a pas besoin de demander.");
  Ask a;
  std::string why;
  if (!store.addAsk(d.mac, d.name, toInt(get(f, "minutes")), get(f, "motif"), now, a, why)) return redirect("/", "ko", why);
  logFrom(q, "demande d'accès : " + store.personOf(d.mac, d.name) + " (" + macStr(d.mac) + ") " + durationLabel(a.minutes) +
                 (a.motif.empty() ? "" : " — " + a.motif));
  return redirect("/", "ok", "Demande envoyée : préviens un parent.");
}

Response identifyMe(const Request& q, const Form& f) {
  if (identLimit.blocked(q.ip)) return redirect("/", "ko", "Trop de demandes : réessaie plus tard.");
  Device d;
  if (!engine::deviceByIp(q.ip, d)) return redirect("/", "ko", "Appareil non reconnu sur le réseau.");
  identLimit.fail(q.ip);
  std::string prenom = utf8Cut(squeeze(get(f, "prenom")), 40);
  {
    Store::Lock g(store.mu);
    store.idents[d.mac] = {d.name, prenom, q.ip, hal::now()};
    store.saveState();
  }
  logFrom(q, "identification demandée : " + (prenom.empty() ? "?" : prenom) + " — " + d.name + " (" + macStr(d.mac) + ")");
  return redirect("/", "ok", "Demande envoyée : un parent va ranger cet appareil.");
}

// -- Espace parent ------------------------------------------------------------

std::string cookieValue(const Request& q) {
  size_t p = 0;
  std::string key = std::string(COOKIE) + "=";
  while (p < q.cookie.size()) {
    size_t e = q.cookie.find(';', p);
    if (e == std::string::npos) e = q.cookie.size();
    std::string c = trim(q.cookie.substr(p, e - p));
    if (c.compare(0, key.size(), key) == 0) return c.substr(key.size());
    p = e + 1;
  }
  return "";
}

std::string setCookie(const std::string& v, int64_t age) {
  return std::string(COOKIE) + "=" + v + "; Max-Age=" + std::to_string(age) + "; Path=/; HttpOnly; SameSite=Lax; Secure";
}

Response toHttps(const Request& q) {
  if (!hal::httpsReady())
    return message(q, 503, "L'espace parent démarre dans une à deux minutes, le temps que la carte se mette à l'heure.");
  std::string host;
  {
    Store::Lock g(store.mu);
    host = store.cfg.webUrl;
  }
  size_t p = host.find("://");
  host = p == std::string::npos ? q.host : host.substr(p + 3);
  host = host.substr(0, host.find_first_of(":/"));
  if (host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
    host = ipStr(hal::selfIp());
  Response r;
  r.status = 303;
  r.headers.push_back({"Location", "https://" + host + (q.method == "POST" ? "/parent" : q.path)});
  return r;
}

std::string seenLabel(int64_t t, int64_t now) {
  if (now - t < 120) return "à l'instant";
  if (now - t < 3600) return "il y a " + std::to_string((now - t) / 60) + " min";
  std::string day = fmtTime(t, "%d/%m");
  if (day == fmtTime(now, "%d/%m")) return "aujourd'hui " + hm(t);
  if (day == fmtTime(now - 86400, "%d/%m")) return "hier " + hm(t);
  return day + " " + hm(t);
}

std::string usageLabel(int64_t s) { return s < 60 ? "&lt; 1 min" : durationLabel((int)((s + 30) / 60)); }

void asksCard(Buf& b, int64_t now) {
  bool any = false;
  for (auto it = store.asks.rbegin(); it != store.asks.rend(); ++it) {
    const Ask& a = *it;
    if (!Store::pending(a, now)) continue;
    if (!any) b << "<div class=\"card\" id=\"demandes\"><h2>Demandes d'accès</h2><table>";
    any = true;
    Device d;
    std::string dev = engine::deviceByMac(a.mac, d) ? d.name : a.name, who = store.personOf(a.mac, "");
    b << "<tr><td><strong>" << esc(who.empty() ? dev : who + " (" + dev + ")") << "</strong> demande <strong>"
      << durationLabel(a.minutes) << "</strong> <span class=\"hint\">· " << seenLabel(a.created, now) << "</span>";
    if (!a.motif.empty()) b << "<br><em>« " << esc(a.motif) << " »</em>";
    b << "<form method=\"post\" action=\"/parent/demande\" style=\"margin-top:8px\"><input type=\"hidden\" name=\"id\" value=\""
      << a.id << "\"><label>Durée accordée</label><select name=\"minutes\">";
    std::set<int> choices(std::begin(TICKET_DURATIONS), std::end(TICKET_DURATIONS));
    choices.insert(std::begin(ASK_DURATIONS), std::end(ASK_DURATIONS));
    for (int m : choices)
      b << "<option value=\"" << m << "\"" << (m == a.minutes ? " selected" : "") << ">" << durationLabel(m) << "</option>";
    b << "</select><div class=\"row\" style=\"margin-top:8px\"><button class=\"mini\" name=\"mode\" value=\"direct\">Ouvrir "
         "maintenant</button><button class=\"mini sec\" name=\"mode\" value=\"code\">Donner un code</button><button "
         "class=\"mini danger\" name=\"refuser\" value=\"1\">Refuser</button></div></form></td></tr>";
  }
  if (any)
    b << "</table><p class=\"hint\">« Ouvrir maintenant » : internet s'ouvre aussitôt sur l'appareil. « Donner un code » : le "
         "temps démarre quand l'enfant tape le code.</p></div>";
}

void identsCard(Buf& b) {
  if (store.idents.empty()) return;
  b << "<div class=\"card\"><h2>Demandes d'identification</h2><p class=\"hint\">Enfant = coupé sauf ticket. Confiance = jamais "
       "coupé.</p><table>";
  for (auto& e : store.idents) {
    const IdentReq& r = e.second;
    b << "<tr><td><strong>" << (r.prenom.empty() ? "<em>sans prénom</em>" : esc(r.prenom)) << "</strong> — " << esc(r.name)
      << (isRandomMac(e.first) ? " <span class=\"tag\">MAC aléatoire</span>" : "") << "<div class=\"hint\">" << macStr(e.first)
      << " · " << ipStr(r.ip) << " · " << fmtTime(r.at, "%d/%m %H:%M") << " · actuellement : "
      << groupLabel(store.groupOf(e.first, r.ip)) << "</div><div class=\"row\" style=\"margin-top:6px\">"
      << macButton("/parent/ranger", e.first, "", "Enfant", "groupe", "child")
      << macButton("/parent/ranger", e.first, "sec", "Confiance", "groupe", "trusted")
      << macButton("/parent/ignorer", e.first, "sec", "Ignorer") << "</div></td></tr>";
  }
  b << "</table></div>";
}

void ticketForm(Buf& b) {
  b << "<div class=\"card\"><h2>Nouveau ticket</h2><form method=\"post\" action=\"/parent/ticket\"><label for=\"val\">À utiliser "
       "dans les</label><select id=\"val\" name=\"validite\"><option value=\"4\">4 heures</option><option value=\"24\" "
       "selected>24 heures</option><option value=\"168\">7 jours</option></select><label>Durée d'accès une fois "
       "utilisé</label><div class=\"grid\">";
  for (int m : TICKET_DURATIONS) b << "<button type=\"submit\" name=\"minutes\" value=\"" << m << "\">" << durationLabel(m) << "</button>";
  b << "</div></form><form method=\"post\" action=\"/parent/ticket\" class=\"row\" style=\"margin-top:10px\"><input type=\"number\" "
       "name=\"minutes\" min=\"1\" max=\"" << MAX_MINUTES << "\" placeholder=\"autre durée (min)\" style=\"flex:1;width:auto\">"
       "<input type=\"hidden\" name=\"validite\" value=\"24\"><button class=\"sec\" type=\"submit\">Créer</button></form></div>";
}

void usageCard(Buf& b, int64_t now) {
  struct Person {
    int64_t seconds = 0, open = 0;
    int count = 0;
    std::string detail;
  };
  std::map<std::string, Person> people;
  for (auto& e : store.usageToday(now)) {
    Device d;
    std::string dev = engine::deviceByMac(e.first, d) ? d.name : e.second.name;
    Person& p = people[store.personOf(e.first, dev)];
    p.seconds += e.second.seconds;
    p.count += e.second.count;
    p.open = std::max(p.open, e.second.openUntil);
    p.detail += (p.detail.empty() ? "" : " · ") + esc(dev) + " " + usageLabel(e.second.seconds);
  }
  b << "<div class=\"card\"><h2>Temps d'internet aujourd'hui</h2>";
  if (people.empty()) b << "<p class=\"hint\">Aucun accès ouvert aujourd'hui.</p>";
  std::vector<std::pair<std::string, Person>> v(people.begin(), people.end());
  std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.second.seconds > y.second.seconds; });
  b << "<table>";
  for (auto& e : v)
    b << "<tr><td><strong>" << esc(e.first) << "</strong>"
      << (e.second.open ? " <span class=\"tag on\">ouvert jusqu'à " + hm(e.second.open) + "</span>" : "") << "<br><span class=\"hint\">"
      << e.second.count << " accès · " << e.second.detail << "</span></td><td style=\"text-align:right;white-space:nowrap\"><strong>"
      << usageLabel(e.second.seconds) << "</strong></td></tr>";
  b << "</table><p class=\"hint\">Temps d'accès ouvert, pas temps d'usage mesuré.</p></div>";
}

void devicesCard(Buf& b, const std::vector<Device>& all, int64_t now) {
  std::vector<std::pair<int64_t, const Device*>> list;
  int trusted = 0;
  for (auto& d : all) {
    if (managed(d.group)) {
      auto s = store.seen.find(d.mac);
      list.push_back({s == store.seen.end() ? 0 : s->second.last, &d});
    } else {
      trusted++;
    }
  }
  std::sort(list.begin(), list.end(), [](auto& x, auto& y) {
    return x.first != y.first ? x.first > y.first : lower(x.second->name) < lower(y.second->name);
  });
  b << "<div class=\"card\"><h2>Appareils</h2>";
  if (list.empty()) b << "<p class=\"hint\">Aucun appareil enfant ou inconnu.</p>";
  b << "<table>";
  bool paused = now && now < store.disabledUntil;
  for (auto& e : list) {
    const Device& d = *e.second;
    int64_t until = store.overrideUntil(d.mac, now);
    std::string who = store.personOf(d.mac, "");
    b << "<tr><td><a href=\"/parent/appareil?mac=" << macStr(d.mac) << "\"><strong>" << esc(d.name) << "</strong></a>"
      << (who.empty() ? "" : " — " + esc(who));
    if (isRandomMac(d.mac)) b << " <span class=\"tag\">MAC aléatoire</span>";
    if (d.group == Group::Unknown) b << " <span class=\"tag off\">inconnu</span>";
    auto s = store.seen.find(d.mac);
    if (s != store.seen.end() && s->second.first && now - s->second.first < 86400) b << " <span class=\"tag off\">nouveau</span>";
    b << "<div class=\"hint\">" << (d.online ? ipStr(d.ip) : "hors ligne")
      << (e.first && !d.online ? " · en ligne " + seenLabel(e.first, now) : "") << " · " << macStr(d.mac) << "</div><div>";
    if (!store.cfg.armed) b << "<span class=\"tag warn\">sera coupé à l'activation</span>";
    else if (until) b << "<span class=\"tag on\">ouvert</span> jusqu'à " << hm(until) << " (" << remaining(until) << ")";
    else if (paused) b << "<span class=\"tag on\">suspendu</span>";
    else b << "<span class=\"tag off\">coupé</span>";
    b << "</div><div class=\"row\" style=\"margin-top:6px\">";
    if (until) {
      b << macButton("/parent/prolonger", d.mac, "sec", "+15 min", "minutes", "15")
        << macButton("/parent/prolonger", d.mac, "sec", "+1 h", "minutes", "60")
        << macButton("/parent/couper", d.mac, "danger", "Couper");
    } else if (store.cfg.armed) {
      for (int m : {30, 60, 120}) b << macButton("/parent/ouvrir", d.mac, "", durationLabel(m), "minutes", std::to_string(m));
    }
    if (d.group == Group::Unknown)
      b << macButton("/parent/ranger", d.mac, "sec", "Enfant", "groupe", "child")
        << macButton("/parent/ranger", d.mac, "sec", "Confiance", "groupe", "trusted");
    b << "</div></td></tr>";
  }
  b << "</table>";
  if (trusted) {
    b << "<details><summary>" << trusted << " appareils libres en ligne (confiance, infrastructure)</summary><p class=\"hint\">";
    for (auto& d : all)
      if (!managed(d.group))
        b << "<a href=\"/parent/appareil?mac=" << macStr(d.mac) << "\">" << esc(d.name) << "</a> " << ipStr(d.ip) << "<br>";
    b << "</p></details>";
  }
  b << "</div>";
}

void ticketsCards(Buf& b, int64_t now) {
  bool any = false;
  for (auto it = store.tickets.rbegin(); it != store.tickets.rend(); ++it) {
    if (!Store::usable(*it, now)) continue;
    if (!any) b << "<div class=\"card\"><h2>Tickets en attente</h2><table>";
    any = true;
    b << "<tr><td><a href=\"/parent/ticket/" << it->id << "\"><strong>" << it->pin << "</strong></a></td><td>"
      << durationLabel(it->minutes) << "</td><td class=\"hint\">avant " << fmtTime(it->validUntil, "%d/%m %H:%M")
      << "</td><td><form method=\"post\" action=\"/parent/ticket/" << it->id
      << "/annuler\" style=\"margin:0\"><button class=\"mini sec\">Annuler</button></form></td></tr>";
  }
  if (any) b << "</table></div>";
  std::vector<const Ticket*> used;
  for (auto& t : store.tickets)
    if (t.usedAt) used.push_back(&t);
  if (used.empty()) return;
  std::sort(used.begin(), used.end(), [](auto* x, auto* y) { return x->usedAt > y->usedAt; });
  if (used.size() > 15) used.resize(15);
  b << "<div class=\"card\"><h2>Derniers tickets utilisés</h2><table>";
  for (auto* t : used)
    b << "<tr><td>" << fmtTime(t->usedAt, "%d/%m %H:%M") << "</td><td>" << durationLabel(t->minutes) << "</td><td>"
      << esc(t->usedName) << "</td></tr>";
  b << "</table></div>";
}

const char* FOOTER = "<form method=\"post\" action=\"/parent/logout\"><button>Se déconnecter</button></form> · "
                     "<a href=\"/parent\">Accueil</a> · <a href=\"/parent/reglages\">Réglages</a> · "
                     "<a href=\"/parent/journal\">Journal</a> · <a href=\"/\">Page enfant</a>";

Response parentHome(const Request& q) {
  int64_t now = hal::now();
  std::vector<Device> all = engine::devices();
  engine::Status st = engine::status();
  Buf b;
  Store::Lock g(store.mu);
  if (!now) b << "<div class=\"flash ko\">Heure inconnue (serveur de temps injoignable) : aucun ticket ni accès possible.</div>";
  if (!st.error.empty()) b << "<div class=\"flash ko\">" << esc(st.error) << "</div>";
  else if (st.failed) b << "<div class=\"flash ko\">" << st.failed << " appareil(s) en échec au dernier passage : voir le journal.</div>";
  if (!store.cfg.armed) {
    int unknown = std::count_if(all.begin(), all.end(), [](auto& d) { return d.group == Group::Unknown; });
    int children = std::count_if(all.begin(), all.end(), [](auto& d) { return d.group == Group::Child; });
    b << "<div class=\"card\"><h2>Mode observation</h2><p>Rien n'est coupé pour l'instant. À l'activation : <strong>" << children
      << " enfant(s)</strong> et <strong>" << unknown << " inconnu(s)</strong> seront coupés.</p><p class=\"hint\">1. Ranger les "
         "appareils des enfants ci-dessous (ou importer un config.json dans les réglages). 2. Déclarer le reste de confiance. "
         "3. Activer. Ne pas activer tant qu'un autre NetPortier, ou un Vesper, pilote la même box : chacun déferait ce que fait l'autre.</p>"
         "<div class=\"row\"><form method=\"post\" action=\"/parent/tout-confiance\"><button class=\"mini sec\">Confiance aux "
      << unknown << " inconnus en ligne</button></form><form method=\"post\" action=\"/parent/activer\"><button class=\"mini "
         "danger\">Activer le filtrage</button></form></div></div>";
  }
  asksCard(b, now);
  identsCard(b);
  if (now) {
    ticketForm(b);
    usageCard(b, now);
  }
  devicesCard(b, all, now);
  ticketsCards(b, now);
  if (store.cfg.armed && now) {
    b << "<div class=\"card\"><h2>Suspendre le filtrage</h2>";
    if (now < store.disabledUntil)
      b << "<p>Tout est ouvert jusqu'au " << fmtTime(store.disabledUntil, "%d/%m %H:%M")
        << ".</p><form method=\"post\" action=\"/parent/suspendre\"><button name=\"minutes\" value=\"0\">Reprendre maintenant</button></form>";
    else
      b << "<p class=\"hint\">Ouvre tous les appareils, puis reprend tout seul.</p><form method=\"post\" "
           "action=\"/parent/suspendre\" class=\"row\"><button class=\"mini sec\" name=\"minutes\" value=\"60\">1 h</button><button "
           "class=\"mini sec\" name=\"minutes\" value=\"180\">3 h</button><button class=\"mini sec\" name=\"minutes\" "
           "value=\"1440\">24 h</button></form>";
    b << "</div>";
  }
  return page(b, q, "Espace parent", FOOTER);
}

Response loginPage(const Request& q) {
  Buf b;
  b << "<div class=\"card\"><h2>Espace parent</h2><form method=\"post\" action=\"/parent/login\"><label for=\"pw\">Mot de "
       "passe</label><input type=\"password\" id=\"pw\" name=\"password\" autocomplete=\"current-password\" required><button "
       "type=\"submit\">Entrer</button></form></div>";
  return page(b, q, "Espace parent");
}

Response ticketPage(const Request& q, const std::string& id) {
  Ticket t;
  if (!store.findById(id, t)) return redirect("/parent", "ko", "Ticket introuvable.");
  std::string base = baseUrl(), url = base + "/t/" + t.token, label = durationLabel(t.minutes);
  Buf b;
  b << "<div class=\"card\"><h2>Ticket de " << label << "</h2>";
  if (t.usedAt) b << "<div class=\"flash ok\">Utilisé le " << fmtTime(t.usedAt, "%d/%m à %H:%M") << " par " << esc(t.usedName) << ".</div>";
  else if (t.cancelled) b << "<div class=\"flash ko\">Ticket annulé.</div>";
  b << "<p class=\"hint\" style=\"text-align:center\">Code à taper sur <strong>" << esc(base) << "</strong></p><div class=\"big\">"
    << t.pin << "</div><div class=\"qr\">";
  qrSvg(qrEncode(url), b);
  b << "</div><p class=\"hint\" style=\"text-align:center\">ou scanner ce QR code avec l'appareil à ouvrir.<br>À utiliser avant le "
    << fmtTime(t.validUntil, "%d/%m à %H:%M") << " ; usage unique.</p><div class=\"row\" style=\"justify-content:center;margin-top:10px\">"
    << "<a class=\"btn sec\" href=\"sms:?&amp;body=" << urlEncode("Ticket NetPortier " + label + " : code " + t.pin + " sur " + base + "/ ou " + url)
    << "\">Envoyer par SMS</a><a class=\"btn\" href=\"/parent\">Retour</a></div></div>";
  return page(b, q, "Espace parent");
}

Response devicePage(const Request& q) {
  Mac mac;
  Device d;
  if (!parseMac(get(parseForm(q.query), "mac"), mac) || !engine::deviceByMac(mac, d)) return redirect("/parent", "ko", "Appareil inconnu.");
  Buf b;
  Store::Lock g(store.mu);
  b << "<div class=\"card\"><h2>" << esc(d.name) << "</h2><p class=\"hint\">" << macStr(mac) << " · "
    << (d.online ? ipStr(d.ip) : "hors ligne") << " · groupe : " << groupLabel(d.group)
    << "</p><form method=\"post\" action=\"/parent/nommer\"><input type=\"hidden\" name=\"mac\" value=\"" << macStr(mac)
    << "\"><label>Nom de l'appareil</label><input type=\"text\" name=\"nom\" maxlength=\"40\" value=\"" << esc(d.name)
    << "\"><label>Prénom (regroupe le temps par personne)</label><input type=\"text\" name=\"prenom\" maxlength=\"40\" value=\""
    << esc(store.personOf(mac, "")) << "\"><button class=\"sec\">Enregistrer</button></form>";
  if (d.group != Group::Infra)
    b << "<label>Ranger dans</label><div class=\"row\">" << macButton("/parent/ranger", mac, "", "Enfant", "groupe", "child")
      << macButton("/parent/ranger", mac, "sec", "Confiance", "groupe", "trusted") << "</div>";
  b << "</div>";
  return page(b, q, "Espace parent", FOOTER);
}

// -- Réglages -----------------------------------------------------------------

void field(Buf& b, const char* name, const char* label, const std::string& value, const char* type = "text", const char* hint = "") {
  b << "<label for=\"" << name << "\">" << label << "</label><input type=\"" << type << "\" id=\"" << name << "\" name=\"" << name
    << "\" value=\"" << esc(value) << "\" maxlength=\"120\" autocapitalize=\"none\" autocomplete=\"off\" placeholder=\"" << hint << "\">";
}

void settingsFields(Buf& b, bool first) {
  Store::Lock g(store.mu);
  const Config& c = store.cfg;
  const char* keep = first && c.pwHash.empty() ? "" : "inchangé si vide";
  field(b, "ssid", "Wi-Fi de la maison (2,4 GHz)", c.ssid);
  field(b, "wifi_pass", "Mot de passe Wi-Fi", "", "password", keep);
  field(b, "box_host", "Adresse IP de la FRITZ!Box", c.boxHost);
  field(b, "box_user", "Utilisateur FRITZ!Box dédié", c.boxUser);
  field(b, "box_pass", "Mot de passe de cet utilisateur", "", "password", keep);
  field(b, "parent_pass", "Mot de passe de l'espace parent (8 caractères au moins)", "", "password", keep);
  field(b, "hostname", "Nom de la carte sur le réseau", c.hostname);
}

// Vérifie tout avant de modifier quoi que ce soit. Retourne l'erreur, ou "".
std::string applySettings(const Form& f, bool& reboot) {
  std::string ssid = get(f, "ssid"), wifi = get(f, "wifi_pass"), host = trim(get(f, "box_host")), user = trim(get(f, "box_user")),
              boxPass = get(f, "box_pass"), pw = get(f, "parent_pass"), name = lower(trim(get(f, "hostname")));
  uint32_t ip;
  Config old;
  {
    Store::Lock g(store.mu);
    old = store.cfg;
  }
  if (ssid.empty() || ssid.size() > 32) return "Nom du Wi-Fi manquant ou trop long.";
  if (!wifi.empty() && (wifi.size() < 8 || wifi.size() > 63)) return "Un mot de passe Wi-Fi fait de 8 à 63 caractères.";
  if (!parseIp(host, ip)) return "Adresse IP de la box invalide.";
  if (user.empty() || (boxPass.empty() && old.boxPass.empty())) return "Identifiants de la box manquants.";
  if (user.find('"') != std::string::npos) return "Guillemet interdit dans le nom d'utilisateur.";
  if (pw.empty() ? old.pwHash.empty() : pw.size() < 8) return "Mot de passe parent : 8 caractères au moins.";
  if (name.empty() || name.size() > 32 || name.front() == '-' || name.back() == '-' ||
      name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos)
    return "Nom sur le réseau : lettres, chiffres et tirets.";
  if (!pw.empty()) store.setPassword(pw);
  Store::Lock g(store.mu);
  Config& c = store.cfg;
  c.ssid = ssid;
  if (!wifi.empty()) c.wifiPass = wifi;
  c.boxHost = host;
  c.boxUser = user;
  if (!boxPass.empty()) c.boxPass = boxPass;
  c.hostname = name;
  bool net = c.ssid != old.ssid || c.wifiPass != old.wifiPass || c.hostname != old.hostname;
  if (net) c.wifiOk = false;  // mauvais réglage : la carte rouvre son Wi-Fi de réglage
  reboot = net;
  return store.saveConfig() ? "" : "Écriture impossible en mémoire flash.";
}

Response settingsPage(const Request& q) {
  Buf b;
  b << "<div class=\"card\"><h2>Connexion</h2><form method=\"post\" action=\"/parent/reglages\">";
  settingsFields(b, false);
  b << "<button>Enregistrer</button></form><p class=\"hint\">Changer le Wi-Fi ou le nom redémarre la carte.</p></div>";
  Store::Lock g(store.mu);
  std::string links, ips;
  for (auto& l : store.cfg.links) links += l.name + " | " + l.url + "\n";
  for (uint32_t ip : store.cfg.protectedIps) ips += ipStr(ip) + "\n";
  b << "<div class=\"card\"><h2>Maison</h2><form method=\"post\" action=\"/parent/maison\">"
       "<label>IP jamais coupées (une par ligne)</label><textarea name=\"ips\" rows=\"4\">" << esc(ips)
    << "</textarea><p class=\"hint\">Serveurs de la maison, serveur DNS. La box et cette carte le sont d'office.</p>"
       "<label>Sites locaux rappelés aux enfants (Nom | adresse)</label><textarea name=\"links\" rows=\"3\">" << esc(links)
    << "</textarea>";
  field(b, "web_url", "Adresse des QR codes", store.cfg.webUrl, "text", "vide : l'adresse IP de la carte");
  b << "<button>Enregistrer</button></form></div>"
       "<div class=\"card\"><h2>Reprendre un Vesper existant</h2><form method=\"post\" action=\"/parent/importer\"><textarea "
       "name=\"json\" rows=\"5\" placeholder=\"Coller ici le config.json du conteneur\"></textarea><button class=\"sec\">Importer</button>"
       "</form><p class=\"hint\">Ajoute groupes, prénoms, IP protégées et sites locaux. <a href=\"/parent/config.json\">Exporter "
       "ceux de cette carte</a> (sans mot de passe).</p></div>"
       "<div class=\"card\"><h2>Certificat HTTPS</h2><form method=\"post\" action=\"/parent/certificat\"><label>Chaîne "
       "complète (PEM)</label><textarea name=\"cert\" rows=\"4\"></textarea><label>Clé privée (PEM)</label><textarea name=\"key\" "
       "rows=\"3\"></textarea><button class=\"sec\">Installer</button></form><p class=\"hint\">Facultatif : remplace le certificat "
       "auto-signé, et avec lui l'alerte du navigateur. Redémarre la carte.</p></div>";
  return page(b, q, "Réglages", FOOTER);
}

Response journalPage(const Request& q) {
  Buf b;
  engine::Status st = engine::status();
  b << "<div class=\"card\"><h2>Journal</h2><p class=\"hint\">" << esc(hal::systemInfo()) << " · dernier passage "
    << (st.at ? fmtTime(st.at, "%H:%M:%S") : "aucun") << " · en mémoire seulement, effacé au redémarrage.</p><pre>";
  auto lines = logTail();
  for (auto it = lines.rbegin(); it != lines.rend(); ++it) b << esc(*it) << "\n";
  b << "</pre></div>";
  return page(b, q, "Espace parent", FOOTER);
}

// -- Actions du parent --------------------------------------------------------

Response login(const Request& q, const Form& f) {
  int64_t now = hal::now();
  if (loginLimit.blocked(q.ip)) {
    logFrom(q, "parent : connexion bloquée (trop d'essais)");
    return redirect("/parent", "ko", "Trop d'essais : réessaie dans un quart d'heure.");
  }
  if (!store.checkPassword(get(f, "password"))) {
    loginLimit.fail(q.ip);
    logFrom(q, "parent : mot de passe refusé");
    return redirect("/parent", "ko", "Mot de passe incorrect.");
  }
  if (!now) return redirect("/parent", "ko", NO_TIME);  // une session a une échéance
  logFrom(q, "parent : connexion");
  Response r = redirect("/parent");
  r.headers.push_back({"Set-Cookie", setCookie(store.makeSession(now), SESSION_S)});
  return r;
}

Response answerAsk(const Request& q, const Form& f, int64_t now) {
  bool refuse = !get(f, "refuser").empty();
  int minutes = toInt(get(f, "minutes"));
  if (!refuse && (minutes < 1 || minutes > MAX_MINUTES)) return redirect("/parent", "ko", "Durée invalide.");
  {
    Store::Lock g(store.mu);
    if (!refuse && !store.cfg.armed) return redirect("/parent", "ko", "Activer d'abord le filtrage.");
  }
  Ticket t;
  bool byCode = !refuse && get(f, "mode") == "code";
  if (byCode && !store.createTicket(minutes, 24, now, t)) return redirect("/parent", "ko", "Ticket impossible à créer.");
  Ask a;
  if (!store.resolveAsk(get(f, "id"), !refuse, minutes, t.id, now, a)) {
    if (byCode) store.cancelTicket(t.id);
    return redirect("/parent", "ko", "Demande déjà traitée ou expirée.");
  }
  std::string who = a.name + " (" + macStr(a.mac) + ")";
  if (refuse) {
    logFrom(q, "parent : demande de " + who + " refusée");
    return redirect("/parent", "ok", "Demande de " + a.name + " refusée.");
  }
  if (byCode) {
    logFrom(q, "parent : demande de " + who + " acceptée par ticket, " + std::to_string(minutes) + " min");
    return redirect("/parent/ticket/" + t.id, "ok", "Code pour " + a.name + " : le temps démarre quand il est tapé.");
  }
  int64_t until = store.grant(a.mac, a.name, minutes, "demande", now);
  logFrom(q, "parent : demande de " + who + " acceptée, " + std::to_string(minutes) + " min, jusqu'à " + hm(until));
  engine::refreshHosts();
  return redirect("/parent", "ok", a.name + " ouvert jusqu'à " + hm(until) + "." + pendingSuffix(engine::applyNow(a.mac)));
}

Response saveHouse(const Request& q, const Form& f) {
  std::set<uint32_t> ips;
  std::vector<Link> links;
  auto lines = [](const std::string& s, auto fn) {
    for (size_t p = 0; p <= s.size();) {
      size_t e = std::min(s.find('\n', p), s.size());
      std::string l = trim(s.substr(p, e - p));
      if (!l.empty() && !fn(l)) return false;
      p = e + 1;
    }
    return true;
  };
  bool ok = lines(get(f, "ips"), [&](const std::string& l) {
    uint32_t ip;
    if (!parseIp(l, ip)) return false;
    ips.insert(ip);
    return true;
  });
  if (!ok) return redirect("/parent/reglages", "ko", "IP protégée invalide.");
  auto isHttp = [](const std::string& u) { return u.compare(0, 7, "http://") == 0 || u.compare(0, 8, "https://") == 0; };
  ok = lines(get(f, "links"), [&](const std::string& l) {
    size_t bar = l.find('|');
    Link k{bar == std::string::npos ? "" : trim(l.substr(0, bar)), trim(bar == std::string::npos ? l : l.substr(bar + 1))};
    links.push_back(k);
    return isHttp(k.url) && links.size() <= 12;
  });
  std::string url = trim(get(f, "web_url"));
  if (!ok || (!url.empty() && !isHttp(url))) return redirect("/parent/reglages", "ko", "Une adresse commence par http:// ou https://.");
  Store::Lock g(store.mu);
  store.cfg.protectedIps = ips;
  store.cfg.links = links;
  store.cfg.webUrl = url;
  bool saved = store.saveConfig();
  logFrom(q, "parent : réglages de la maison modifiés");
  return redirect("/parent/reglages", saved ? "ok" : "ko", saved ? "Enregistré." : "Écriture impossible.");
}

Response installCert(const Request& q, const Form& f) {
  std::string cert = trim(get(f, "cert")) + "\n", key = trim(get(f, "key")) + "\n", why;
  if (!hal::certMatches(cert, key, why)) return redirect("/parent/reglages", "ko", "Certificat refusé : " + why);
  // Un seul fichier, renommé d'un coup : clé et certificat restent assortis.
  std::string path = hal::dataDir() + "/tls.pem", tmp = path + ".tmp";
  FILE* fp = fopen(tmp.c_str(), "wb");
  std::string all = key + cert;
  bool ok = fp && fwrite(all.data(), 1, all.size(), fp) == all.size();
  if (fp) ok = fclose(fp) == 0 && ok;
  if (!ok || rename(tmp.c_str(), path.c_str()) != 0) return redirect("/parent/reglages", "ko", "Écriture impossible.");
  logFrom(q, "parent : certificat HTTPS remplacé");
  hal::requestReboot();
  return redirect("/parent/reglages", "ok", "Certificat installé : la carte redémarre.");
}

Response parentPost(const Request& q, const Form& f) {
  const std::string& p = q.path;
  int64_t now = hal::now();
  int minutes = toInt(get(f, "minutes"));

  if (p == "/parent/reglages") {
    bool reboot = false;
    std::string err = applySettings(f, reboot);
    if (!err.empty()) return redirect("/parent/reglages", "ko", err);
    logFrom(q, "parent : réglages de connexion modifiés");
    engine::begin();
    if (reboot) hal::requestReboot();
    return redirect("/parent/reglages", "ok", reboot ? "Enregistré : la carte redémarre." : "Enregistré.");
  }
  if (p == "/parent/maison") return saveHouse(q, f);
  if (p == "/parent/certificat") return installCert(q, f);
  if (p == "/parent/importer") {
    std::string report;
    bool ok = store.importJson(get(f, "json"), report);
    logFrom(q, "parent : import — " + report);
    return redirect(ok ? "/parent" : "/parent/reglages", ok ? "ok" : "ko", report);
  }
  if (p == "/parent/tout-confiance") {
    int n = 0;
    std::vector<Device> all = engine::devices();
    Store::Lock g(store.mu);
    for (auto& d : all)
      if (d.group == Group::Unknown && !store.idents.count(d.mac)) {  // une demande en attente se range à la main
        store.cfg.groups[d.mac] = Group::Trusted;
        store.releases.insert(d.mac);
        n++;
      }
    store.saveConfig();
    store.saveState();
    logFrom(q, "parent : " + std::to_string(n) + " appareil(s) rangé(s) en confiance");
    return redirect("/parent", "ok", std::to_string(n) + " appareil(s) rangé(s) en confiance.");
  }
  if (!now) return redirect("/parent", "ko", NO_TIME);

  if (p == "/parent/activer") {
    {
      Store::Lock g(store.mu);
      store.cfg.armed = true;
      if (!store.saveConfig()) {
        store.cfg.armed = false;
        return redirect("/parent", "ko", "Écriture impossible en mémoire flash.");
      }
    }
    logFrom(q, "parent : filtrage activé");
    return redirect("/parent", "ok", "Filtrage activé : appliqué d'ici une minute.");
  }
  if (p == "/parent/suspendre") {
    if (minutes < 0 || minutes > 1440) return redirect("/parent", "ko", "Durée invalide.");
    Store::Lock g(store.mu);
    store.disabledUntil = minutes ? now + minutes * 60 : 0;
    store.saveState();
    logFrom(q, minutes ? "parent : filtrage suspendu jusqu'à " + fmtTime(store.disabledUntil, "%d/%m %H:%M") : "parent : filtrage repris");
    return redirect("/parent", "ok", minutes ? "Filtrage suspendu : tout s'ouvre d'ici une minute." : "Filtrage repris : appliqué d'ici une minute.");
  }
  if (p == "/parent/demande") return answerAsk(q, f, now);
  if (p == "/parent/ticket") {
    Ticket t;
    if (!store.createTicket(minutes, toInt(get(f, "validite")) ? toInt(get(f, "validite")) : 24, now, t))
      return redirect("/parent", "ko", "Ticket refusé : durée de 1 à " + std::to_string(MAX_MINUTES) + " min, 40 tickets en attente au plus.");
    logFrom(q, "parent : ticket créé (" + std::to_string(t.minutes) + " min, valable jusqu'au " + fmtTime(t.validUntil, "%d/%m %H:%M") + ")");
    return redirect("/parent/ticket/" + t.id);
  }
  const std::string pre = "/parent/ticket/", suf = "/annuler";
  if (p.size() > pre.size() + suf.size() && p.compare(0, pre.size(), pre) == 0 && p.compare(p.size() - suf.size(), suf.size(), suf) == 0) {
    bool ok = store.cancelTicket(p.substr(pre.size(), p.size() - pre.size() - suf.size()));
    if (ok) logFrom(q, "parent : ticket annulé");
    return redirect("/parent", ok ? "ok" : "ko", ok ? "Ticket annulé." : "Ticket déjà utilisé ou inconnu.");
  }

  Mac mac;
  if (!parseMac(get(f, "mac"), mac)) return message(q, 404, "Action inconnue.");
  if (p == "/parent/ignorer") {
    Store::Lock g(store.mu);
    store.idents.erase(mac);
    store.saveState();
    return redirect("/parent", "ok", "Demande ignorée.");
  }
  if (p == "/parent/nommer") {
    Store::Lock g(store.mu);
    for (auto e : {std::make_pair(&store.cfg.names, "nom"), std::make_pair(&store.cfg.labels, "prenom")}) {
      std::string v = utf8Cut(squeeze(get(f, e.second)), 40);
      if (v.empty()) e.first->erase(mac);
      else (*e.first)[mac] = v;
    }
    store.saveConfig();
    return redirect("/parent", "ok", "Nom enregistré.");
  }
  if (p == "/parent/ranger") {
    std::string grp = get(f, "groupe");
    if (grp != "child" && grp != "trusted") return redirect("/parent", "ko", "Demande invalide.");
    bool child = grp == "child";
    store.classify(mac, child ? Group::Child : Group::Trusted);
    logFrom(q, "parent : " + macStr(mac) + " rangé dans le groupe " + grp);
    std::string msg = macStr(mac) + (child ? " rangé chez les enfants (coupé sauf ticket)." : " rangé en confiance (jamais coupé).");
    if (child) msg += pendingSuffix(engine::applyNow(mac));
    else msg += " S'il était coupé, il s'ouvre d'ici une minute.";
    return redirect("/parent", "ok", msg);
  }
  if (p == "/parent/ouvrir" || p == "/parent/prolonger" || p == "/parent/couper") {
    engine::refreshHosts();  // l'IP du moment ; en cas d'échec, la dernière connue
    Device d;
    if (!engine::deviceByMac(mac, d) || !managed(d.group)) return redirect("/parent", "ko", "Appareil inconnu ou non géré.");
    std::string msg;
    if (p == "/parent/couper") {
      store.revoke(mac, now);
      logFrom(q, "parent : accès coupé pour " + d.name + " (" + macStr(mac) + ")");
      msg = "Accès coupé pour " + d.name + ".";
    } else {
      if (minutes < 1 || minutes > MAX_MINUTES) return redirect("/parent", "ko", "Durée invalide.");
      int64_t until = store.grant(mac, d.name, minutes, "parent", now);
      logFrom(q, "parent : " + d.name + " (" + macStr(mac) + ") ouvert +" + std::to_string(minutes) + " min, jusqu'à " + hm(until));
      msg = d.name + " ouvert jusqu'à " + hm(until) + ".";
    }
    return redirect("/parent", "ok", msg + pendingSuffix(engine::applyNow(mac)));
  }
  return message(q, 404, "Action inconnue.");
}

Response parentGet(const Request& q) {
  const std::string& p = q.path;
  if (p == "/parent") return parentHome(q);
  if (p == "/parent/reglages") return settingsPage(q);
  if (p == "/parent/journal") return journalPage(q);
  if (p == "/parent/appareil") return devicePage(q);
  if (p == "/parent/config.json") {
    Response r;
    r.type = "application/json";
    r.headers.push_back({"Content-Disposition", "attachment; filename=\"netportier-config.json\""});
    r.body << store.exportJson();
    return r;
  }
  if (p.compare(0, 15, "/parent/ticket/") == 0) return ticketPage(q, p.substr(15));
  return message(q, 404, "Page inconnue.");
}

bool assets(const Request& q, Response& r) {
  if (q.path == "/static/style.css") r = fixed("text/css; charset=utf-8", STYLE_CSS, STYLE_CSS_LEN);
  else if (q.path == "/static/portier.js") r = fixed("text/javascript; charset=utf-8", PORTIER_JS, PORTIER_JS_LEN);
  else if (q.path == "/static/logo.jpg") r = fixed("image/jpeg", LOGO_JPG, LOGO_JPG_LEN);
  else if (q.path == "/static/icon-180.png") r = fixed("image/png", ICON_PNG, ICON_PNG_LEN);
  else return false;
  return true;
}

Response route(const Request& q) {
  Response r;
  if (q.method == "GET" && assets(q, r)) return r;
  if (q.path == "/parent" || q.path.compare(0, 8, "/parent/") == 0) {
    if (!q.tls) return toHttps(q);  // en clair : ni lu, ni servi
    Form f = q.method == "POST" ? parseForm(q.body) : Form();
    if (q.method == "POST" && q.path == "/parent/login") return login(q, f);
    if (!store.validSession(cookieValue(q), hal::now()))
      return q.method == "POST" ? redirect("/parent", "ko", "Session expirée : reconnecte-toi.")
             : q.path == "/parent" ? loginPage(q) : redirect("/parent");
    if (q.method != "POST") return parentGet(q);
    if (q.path == "/parent/logout") {
      r = redirect("/parent", "ok", "Déconnecté.");
      r.headers.push_back({"Set-Cookie", setCookie("", 0)});
      return r;
    }
    return parentPost(q, f);
  }
  if (q.method == "POST") {
    Form f = parseForm(q.body);
    if (q.path == "/code") return redeem(q, digits(get(f, "pin")), "");
    if (q.path.compare(0, 3, "/t/") == 0 && q.path.size() > 3) return redeem(q, "", q.path.substr(3));
    if (q.path == "/demande") return askTime(q, f);
    if (q.path == "/identifie") return identifyMe(q, f);
    return message(q, 404, "Action inconnue.");
  }
  if (q.path == "/" || q.path == "/index.html") return childHome(q);
  if (q.path.compare(0, 3, "/t/") == 0) return ticketLink(q, q.path.substr(3));
  return message(q, 404, "Page inconnue.");
}

void harden(Response& r) {
  bool cached = false;
  for (auto& h : r.headers) cached |= h.first == "Cache-Control";
  if (!cached) r.headers.push_back({"Cache-Control", "no-store"});
  r.headers.push_back({"X-Frame-Options", "DENY"});
}

}  // namespace

Response handleWeb(const Request& q) {
  Response r = route(q);
  harden(r);
  return r;
}

Response handleSetup(const Request& q) {
  Response r;
  if (q.method == "GET" && assets(q, r)) return r;
  Buf b;
  b << "<div class=\"card\"><h2>Premier réglage</h2>";
  bool done = false;
  if (q.method == "POST" && q.path == "/reglage") {
    bool reboot;
    std::string err = applySettings(parseForm(q.body), reboot);
    done = err.empty();
    if (done) {
      Store::Lock g(store.mu);
      b << "<div class=\"flash ok\">Enregistré.</div><p>La carte redémarre et rejoint le Wi-Fi <strong>" << esc(store.cfg.ssid)
        << "</strong>. Dans une minute, ouvrir <strong>http://" << store.cfg.hostname << ".local/parent</strong> depuis ce Wi-Fi.</p>"
           "<p class=\"hint\">Si elle n'y arrive pas en deux minutes, elle rouvre ce Wi-Fi de réglage.</p>";
      hal::requestReboot();
    } else {
      b << "<div class=\"flash ko\">" << esc(err) << "</div>";
    }
  }
  if (!done) {
    b << "<form method=\"post\" action=\"/reglage\">";
    settingsFields(b, true);
    b << "<button>Enregistrer et redémarrer</button></form>";
  }
  b << "</div>";
  r = page(b, q, "Installation");
  harden(r);
  return r;
}
