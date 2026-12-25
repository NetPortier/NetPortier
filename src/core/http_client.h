// Petit client HTTP/1.1 sur sockets BSD : les mêmes sur la carte (lwIP) et
// sur un ordinateur. Une connexion par requête.
#pragma once
#include <functional>
#include <string>
#include <vector>

struct HttpReply {
  int status = 0;  // 0 : pas de réponse, voir err
  std::string err;
  std::vector<std::string> challenges;  // en-têtes WWW-Authenticate
  std::string body;                     // vide si `sink` est fourni
};

using Sink = std::function<void(const char*, size_t)>;

// `sink` reçoit le corps au fil de l'eau (seulement pour une réponse 200).
HttpReply httpRequest(const std::string& host, int port, const std::string& method, const std::string& path,
                      const std::string& headers, const std::string& body, int timeoutS, const Sink& sink = nullptr);
