// Client TR-064 minimal pour FRITZ!Box.
// Un seul appel à la fois : l'appelant (engine) tient le verrou.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "util.h"

struct Host {
  Mac mac = 0;
  uint32_t ip = 0;
  bool active = false;
  std::string name;
};

class FritzBox {
 public:
  void configure(const std::string& host, const std::string& user, const std::string& password);

  bool listHosts(std::vector<Host>& out);
  bool getProfile(uint32_t ip, std::string& id);
  bool setProfile(uint32_t ip, const std::string& id);
  bool getBlocked(uint32_t ip, bool& blocked);
  bool setBlocked(uint32_t ip, bool blocked);

  std::string error;  // dernière erreur, lisible

 private:
  using Args = std::vector<std::pair<std::string, std::string>>;
  bool call(const char* control, const char* service, const char* action, const Args& args, std::string& xml);
  std::string authHeader(const std::string& uri);
  bool parseChallenge(const std::vector<std::string>& headers);
  bool listFast(std::vector<Host>& out);
  bool listSlow(std::vector<Host>& out);

  std::string host_, user_, password_;
  std::string realm_, nonce_, opaque_, algorithm_;
  unsigned nc_ = 0;
};
