#include "http_client.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

#include "hal.h"
#include "util.h"

namespace {

const size_t MAX_BODY = 32 * 1024;

struct Conn {
  int fd = -1;
  uint32_t deadline = 0;
  char buf[1024];
  size_t pos = 0, len = 0;
  ~Conn() {
    if (fd >= 0) close(fd);
  }

  bool open(const std::string& host, int port, int timeoutS, std::string& err) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
      err = "nom introuvable : " + host;
      return false;
    }
    fd = socket(res->ai_family, res->ai_socktype, 0);
    if (fd < 0) {
      freeaddrinfo(res);
      err = "plus de socket libre";
      return false;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    int e = errno;
    freeaddrinfo(res);
    if (rc != 0) {
      if (e != EINPROGRESS) {
        err = "connexion refusée";
        return false;
      }
      fd_set w;
      FD_ZERO(&w);
      FD_SET(fd, &w);
      timeval tv{timeoutS, 0};
      int so = 0;
      socklen_t sl = sizeof so;
      if (select(fd + 1, nullptr, &w, nullptr, &tv) <= 0) {
        err = "pas de réponse";
        return false;
      }
      if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl) != 0 || so != 0) {
        err = "connexion refusée";
        return false;
      }
    }
    fcntl(fd, F_SETFL, flags);
    timeval tv{timeoutS, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    deadline = hal::uptimeS() + timeoutS * 4;  // un serveur qui goutte ne bloque pas sans fin
    return true;
  }

  bool sendAll(const std::string& s) {
    for (size_t o = 0; o < s.size();) {
      ssize_t n = send(fd, s.data() + o, s.size() - o, 0);
      if (n <= 0) return false;
      o += n;
    }
    return true;
  }

  bool fill() {  // false : fin ou erreur
    if (hal::uptimeS() > deadline) return false;
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0) return false;
    pos = 0;
    len = n;
    return true;
  }

  bool line(std::string& out) {
    out.clear();
    while (true) {
      if (pos == len && !fill()) return false;
      char c = buf[pos++];
      if (c == '\n') {
        if (!out.empty() && out.back() == '\r') out.pop_back();
        return true;
      }
      if (out.size() < 2048) out += c;
    }
  }

  // `n` octets, ou jusqu'à la fermeture si n < 0.
  bool copy(long n, const Sink& to) {
    while (n != 0) {
      if (pos == len && !fill()) return n < 0;
      size_t k = len - pos;
      if (n > 0 && (long)k > n) k = n;
      to(buf + pos, k);
      pos += k;
      if (n > 0) n -= k;
    }
    return true;
  }
};

}  // namespace

HttpReply httpRequest(const std::string& host, int port, const std::string& method, const std::string& path,
                      const std::string& headers, const std::string& body, int timeoutS, const Sink& sink) {
  HttpReply r;
  Conn c;
  if (!c.open(host, port, timeoutS, r.err)) return r;
  std::string req = method + " " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                    "\r\nConnection: close\r\n" + headers;
  if (!body.empty()) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  req += "\r\n" + body;
  std::string l;
  if (!c.sendAll(req) || !c.line(l) || l.compare(0, 5, "HTTP/") != 0) {
    r.err = "réponse absente ou illisible";
    return r;
  }
  size_t sp = l.find(' ');
  int status = sp == std::string::npos ? 0 : atoi(l.c_str() + sp + 1);

  long length = -1;
  bool chunked = false;
  while (true) {
    if (!c.line(l)) {
      r.err = "réponse interrompue";
      return r;
    }
    if (l.empty()) break;
    size_t colon = l.find(':');
    if (colon == std::string::npos) continue;
    std::string k = lower(l.substr(0, colon)), v = trim(l.substr(colon + 1));
    if (k == "content-length") length = atol(v.c_str());
    else if (k == "transfer-encoding") chunked = lower(v).find("chunked") != std::string::npos;
    else if (k == "www-authenticate") r.challenges.push_back(v);
  }

  bool stream = sink && status == 200;
  Sink to = [&](const char* p, size_t n) {
    if (stream) sink(p, n);
    else if (r.body.size() + n <= MAX_BODY) r.body.append(p, n);
  };
  bool ok = true;
  if (chunked) {
    while ((ok = c.line(l))) {
      long n = strtol(l.c_str(), nullptr, 16);
      if (n <= 0) break;
      if (!(ok = c.copy(n, to) && c.line(l))) break;
    }
  } else {
    ok = c.copy(length, to);
  }
  if (!ok) {  // une liste tronquée ne doit pas passer pour complète
    r.err = "réponse interrompue";
    return r;
  }
  r.status = status;
  return r;
}
