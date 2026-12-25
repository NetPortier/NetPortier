// Pages web de NetPortier, indépendantes du serveur qui les transporte.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "util.h"

struct Request {
  std::string method, path, query, body, host, cookie;
  uint32_t ip = 0;
  bool tls = false;
};

struct Response {
  int status = 200;
  std::string type = "text/html; charset=utf-8";
  std::vector<std::pair<std::string, std::string>> headers;
  Buf body;
  const unsigned char* raw = nullptr;  // contenu fixe en flash, à la place de body
  size_t rawLen = 0;
};

constexpr size_t WEB_MAX_BODY = 16 * 1024;

Response handleWeb(const Request& q);
Response handleSetup(const Request& q);  // premier réglage, sur le Wi-Fi de la carte
