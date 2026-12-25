// NetPortier sur ESP32 : internet coupé par défaut, ouvert par ticket.
//
// Démarrage : sans réglages, la carte ouvre son propre Wi-Fi « NetPortier-XXXX »
// (mot de passe sur le port série) avec une page de premier réglage. Avec,
// elle rejoint la maison, sert les pages et réconcilie la box chaque minute.
#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>

#include "../core/engine.h"
#include "../core/hal.h"
#include "../core/store.h"
#include "net.h"

SET_LOOP_TASK_STACK_SIZE(12 * 1024);

static bool setupMode = false;
static std::string setupText;
static DNSServer dns;
static uint32_t nextPassS = 0, offlineSinceS = 0;

static void startSetup() {
  setupMode = true;
  WiFi.mode(WIFI_AP);  // radio allumée avant de tirer au sort le mot de passe
  Preferences p;
  p.begin("netportier", false);
  String pass = p.getString("ap", "");
  if (pass.length() != 10) {
    pass = "";
    for (int i = 0; i < 10; i++) pass += (char)('0' + randomBelow(10));
    p.putString("ap", pass);
  }
  p.end();
  char ssid[16];
  snprintf(ssid, sizeof ssid, "NetPortier-%04X", (unsigned)(hal::selfMac() & 0xFFFF));
  WiFi.softAP(ssid, pass);
  dns.start(53, "*", WiFi.softAPIP());
  startHttp(true);
  setupText = std::string("\r\n=== NetPortier : premier réglage ===\r\nWi-Fi        : ") + ssid + "\r\nMot de passe : " +
              pass.c_str() + "\r\nPage         : http://" + WiFi.softAPIP().toString().c_str() + "/\r\n";
}

static bool wantsSetup() {  // demandé par le bouton BOOT avant ce redémarrage
  Preferences p;
  p.begin("netportier", false);
  bool v = p.getBool("setup", false);
  if (v) p.remove("setup");
  p.end();
  return v;
}

static void watchButton() {
  static uint32_t since = 0;
  if (digitalRead(BOOT_PIN) == HIGH) {
    since = 0;
  } else if (!since) {
    since = millis() | 1;
  } else if (millis() - since > 5000) {
    Preferences p;
    p.begin("netportier", false);
    p.putBool("setup", true);
    p.end();
    say("Bouton BOOT : retour au réglage.\r\n");
    delay(200);
    ESP.restart();
  }
}

static void onConnected() {
  offlineSinceS = 0;
  Store::Lock g(store.mu);
  logLine("Wi-Fi rejoint : http://" + ipStr(hal::selfIp()) + "/ (" + store.cfg.hostname + ".local)");
  if (!store.cfg.wifiOk) {
    store.cfg.wifiOk = true;
    store.saveConfig();
  }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial0.begin(115200);
  Serial.setTxTimeoutMs(0);  // prise USB non branchée : ne pas attendre
#endif
  pinMode(BOOT_PIN, INPUT_PULLUP);
  delay(300);
  if (!LittleFS.begin(true, "/littlefs", 8, "netportier")) {
    say("[ECHEC] mémoire flash inutilisable : arrêt.\r\n");
    while (true) delay(1000);
  }
  store.load();
  WiFi.persistent(false);
  if (store.cfg.ssid.empty() || wantsSetup()) {
    startSetup();
    return;
  }
  static std::string tz = store.cfg.tz, ntp = store.cfg.boxHost;  // gardés : SNTP conserve les pointeurs
  setenv("TZ", tz.c_str(), 1);
  tzset();
  WiFi.setHostname(store.cfg.hostname.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(store.cfg.ssid.c_str(), store.cfg.wifiPass.c_str());
  // La box d'abord : elle répond même si un autre boîtier coupe cette carte.
  configTzTime(tz.c_str(), ntp.c_str(), "pool.ntp.org", "time.cloudflare.com");
  engine::begin();
}

void loop() {
  delay(50);
  watchButton();
  if (rebootRequested()) ESP.restart();
  uint32_t now = hal::uptimeS();
  if (setupMode) {
    dns.processNextRequest();
    static uint32_t shownAt = 0;  // répété : la console peut s'ouvrir à tout moment
    if (!shownAt || now - shownAt >= 10) {
      shownAt = now | 1;
      say(setupText.c_str());
    }
    bool configured;
    {
      Store::Lock g(store.mu);
      configured = !store.cfg.ssid.empty();
    }
    // Panne passagère du Wi-Fi de la maison : ne pas rester ici pour toujours.
    if (configured && now > 600 && WiFi.softAPgetStationNum() == 0) ESP.restart();
    return;
  }

  static bool online = false, httpStarted = false, httpsStarted = false;
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !online) onConnected();
  online = connected;
  if (!connected) {
    if (!offlineSinceS) offlineSinceS = now + 1;
    uint32_t down = now + 1 - offlineSinceS;
    if (!store.cfg.wifiOk && down > 60) {
      say("Wi-Fi injoignable avec ces réglages.\r\n");
      Preferences p;
      p.begin("netportier", false);
      p.putBool("setup", true);
      p.end();
      ESP.restart();
    }
    if (down > 600) ESP.restart();
    return;
  }
  if (!httpStarted) {
    httpStarted = startHttp(false);
    MDNS.begin(store.cfg.hostname.c_str());
    MDNS.addService("http", "tcp", 80);
    if (!httpStarted) logLine("[ECHEC] serveur HTTP");
  }
  // Le certificat a besoin d'une date ; sans heure au bout de deux minutes,
  // servir quand même : la page parent est là pour dire ce qui manque.
  if (!httpsStarted && (hal::now() || now > 120)) {
    httpsStarted = true;
    if (!startHttps()) logLine("[ECHEC] serveur HTTPS : espace parent indisponible");
  }
  if (now >= nextPassS) {
    engine::pass();
    nextPassS = hal::uptimeS() + engine::nextDelayS();
  }
  // Un accès ouvert pendant l'attente peut finir avant le passage prévu.
  nextPassS = std::min(nextPassS, hal::uptimeS() + (uint32_t)engine::nextDelayS());
}
