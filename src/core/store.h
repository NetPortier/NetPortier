// Config et état de NetPortier : groupes, accès ouverts, tickets, demandes,
// temps cumulé. Aucune entrée-sortie réseau ici.
//
// Les heures sont en secondes Unix : un changement d'heure ne décale pas une
// échéance.
#pragma once
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "util.h"

enum class Group : uint8_t { Unknown, Child, Trusted, Infra };
inline bool managed(Group g) { return g == Group::Child || g == Group::Unknown; }

struct Link {
  std::string name, url;
};

struct Config {
  std::string ssid, wifiPass, hostname = "netportier";
  bool wifiOk = false;  // déjà connecté une fois avec ces réglages
  std::string tz = "CET-1CEST,M3.5.0,M10.5.0/3";
  std::string boxHost = "192.168.178.1", boxUser, boxPass;
  std::string freeProfile = "filtprof1";
  std::map<std::string, std::string> readAlias{{"filtprof1", "filtprof2"}};
  std::string webUrl;  // adresse des QR codes ; vide : l'IP de la carte
  std::vector<Link> links;
  std::string pwSalt, pwHash, sessionKey;
  bool armed = false;  // faux : observation, rien n'est écrit sur la box
  std::map<Mac, Group> groups;          // Child ou Trusted seulement
  std::map<Mac, std::string> labels;    // prénom
  std::map<Mac, std::string> names;     // nom d'appareil donné par un parent
  std::set<uint32_t> protectedIps;
};

struct Override {
  int64_t until = 0;
  std::string name, source;
};

struct Ticket {
  std::string id, pin, token, usedName;
  int minutes = 0;
  int64_t created = 0, validUntil = 0, usedAt = 0;
  Mac usedMac = 0;
  bool cancelled = false;
};

enum class AskStatus : uint8_t { Pending, Accepted, Refused, Replaced };
struct Ask {
  std::string id, name, motif, ticketId;
  Mac mac = 0;
  int minutes = 0, granted = 0;
  int64_t created = 0, resolved = 0;
  AskStatus status = AskStatus::Pending;
};

struct IdentReq {
  std::string name, prenom;
  uint32_t ip = 0;
  int64_t at = 0;
};

struct Access {  // une période d'accès ouvert
  Mac mac = 0;
  std::string name;
  int64_t start = 0, end = 0;
};

struct Seen {
  int64_t first = 0, last = 0;  // first = 0 : déjà là au premier démarrage
};

struct Usage {
  int64_t seconds = 0, openUntil = 0;
  int count = 0;
  std::string name;
};

constexpr int MAX_MINUTES = 12 * 60;
constexpr int ASK_DURATIONS[] = {3, 5, 10};
constexpr size_t MOTIF_MAX = 80;

class Store {
 public:
  // Tient aussi les lectures directes de cfg et des listes ci-dessous. Ne
  // jamais le garder pendant un échange avec la box.
  std::recursive_mutex mu;
  using Lock = std::lock_guard<std::recursive_mutex>;

  Config cfg;
  int64_t disabledUntil = 0;
  std::map<Mac, Override> overrides;
  std::vector<Ticket> tickets;
  std::vector<Ask> asks;
  std::map<Mac, IdentReq> idents;
  std::set<Mac> releases;  // coupures à lever (appareils passés en confiance)
  std::vector<Access> log;
  std::map<Mac, Seen> seen;

  void load();
  bool saveConfig();
  bool saveState();
  bool saveSeen();

  // Groupes
  Group groupOf(Mac mac, uint32_t ip);
  void classify(Mac mac, Group g);
  std::string personOf(Mac mac, const std::string& fallback);

  // Accès
  int64_t overrideUntil(Mac mac, int64_t now);
  int64_t grant(Mac mac, const std::string& name, int minutes, const std::string& source, int64_t now);
  bool revoke(Mac mac, int64_t now);
  std::map<Mac, Usage> usageToday(int64_t now);

  // Tickets
  static bool usable(const Ticket& t, int64_t now);
  bool createTicket(int minutes, int validHours, int64_t now, Ticket& out);
  bool findByPin(const std::string& pin, int64_t now, Ticket& out);
  bool findByToken(const std::string& token, Ticket& out);
  bool findById(const std::string& id, Ticket& out);
  // Consomme le ticket ET ouvre l'accès, en une seule écriture. 0 si trop tard.
  int64_t redeem(const std::string& id, Mac mac, const std::string& name, int64_t now);
  bool cancelTicket(const std::string& id);

  // Demandes
  static bool pending(const Ask& a, int64_t now);
  bool addAsk(Mac mac, const std::string& name, int minutes, const std::string& motif, int64_t now, Ask& out,
              std::string& why);
  bool latestAsk(Mac mac, int64_t now, Ask& out);
  bool resolveAsk(const std::string& id, bool accepted, int minutes, const std::string& ticketId, int64_t now, Ask& out);

  // Mot de passe et sessions du parent
  void setPassword(const std::string& pw);
  bool checkPassword(const std::string& pw);
  std::string makeSession(int64_t now);
  bool validSession(const std::string& value, int64_t now);

  // Reprise et sauvegarde des groupes, au format du config.json de la version Python
  bool importJson(const std::string& text, std::string& report);
  std::string exportJson();

 private:
  int64_t grantLocked(Mac mac, const std::string& name, int minutes, const std::string& source, int64_t now);
  void prune(int64_t now);
};

extern Store store;
constexpr int64_t SESSION_S = 30 * 86400;
