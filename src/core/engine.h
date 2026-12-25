// Réconciliation : amène chaque appareil géré à son état voulu sur la box.
#pragma once
#include <string>
#include <vector>

#include "fritzbox.h"
#include "store.h"

struct Device {
  Mac mac = 0;
  uint32_t ip = 0;
  bool online = false;
  Group group = Group::Unknown;
  std::string name;
};

enum class Applied { Nothing, Changed, Failed };

namespace engine {

void begin();       // relit les accès à la box depuis la config
void pass();        // un passage complet (chaque minute et à chaque échéance)
int nextDelayS();   // secondes avant le prochain passage utile

bool refreshHosts();           // relit la liste de la box
std::vector<Device> devices();  // en ligne + enfants hors ligne, d'après la dernière liste
bool deviceByMac(Mac mac, Device& out);
bool deviceByIp(uint32_t ip, Device& out);  // appareil qui nous parle

// Applique tout de suite l'état voulu, sans se fier à ce que la box affirme
// (elle a déjà donné pour inactif un appareil qui venait de se connecter).
Applied applyNow(Mac mac, uint32_t ip = 0);

struct Status {
  int64_t at = 0;  // dernier passage terminé
  std::string error;
  int failed = 0;
};
Status status();

}  // namespace engine
