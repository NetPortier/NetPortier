// Ce que le cœur de NetPortier attend de la machine. Deux réalisations :
// src/esp/ (la carte) et test/host_main.cpp (essais sur un ordinateur).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace hal {

int64_t now();       // secondes Unix ; 0 tant que l'heure n'est pas connue
uint32_t uptimeS();  // secondes depuis le démarrage

void randomBytes(uint8_t* out, size_t n);
void md5(const std::string& in, uint8_t out[16]);
void hmacSha256(const std::string& key, const std::string& msg, uint8_t out[32]);
void pbkdf2Sha256(const std::string& pw, const std::string& salt, unsigned rounds, uint8_t out[32]);

std::string dataDir();  // dossier des fichiers d'état, sans « / » final

bool arpMac(uint32_t ip, uint64_t& mac);  // voisin réseau : IP -> MAC
uint64_t selfMac();
uint32_t selfIp();
bool httpsReady();

// Vérifie qu'un certificat et une clé PEM vont ensemble.
bool certMatches(const std::string& cert, const std::string& key, std::string& why);

void log(const std::string& line);  // sortie série ; ne pas appeler directement (logLine)
void requestReboot();               // redémarre une fois la réponse partie
std::string systemInfo();

}  // namespace hal
