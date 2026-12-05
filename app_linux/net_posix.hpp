#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "tw/localapi.hpp"
#include "tw/p2p_snapshot.hpp"
#include "tw/rpc.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace app {

inline void no_sigpipe(int fd) {
#ifdef SO_NOSIGPIPE
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
  (void)fd;
#endif
}

class LocalApi {
public:
  ~LocalApi() { stop(); }

  void set_body(std::string body) {
    std::lock_guard<std::mutex> lock(mtx_);
    body_ = std::move(body);
  }

  void set_data(tw::ApiData* data) {
    std::lock_guard<std::mutex> lock(mtx_);
    data_ = data;
  }

  bool running() const { return running_; }

  void start() {
    if (running_) return;
    sock_ = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_ < 0) return;
    int on = 1;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(tw::kLocalApiPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(sock_, 8) != 0) {
      close(sock_);
      sock_ = -1;
      return;
    }
    running_ = true;
    thread_ = std::thread([this] { loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    if (thread_.joinable()) thread_.join();
    close(sock_);
    sock_ = -1;
  }

private:
  void loop() {
    while (running_) {
      pollfd p{sock_, POLLIN, 0};
      if (poll(&p, 1, 500) <= 0) continue;
      int s = accept(sock_, nullptr, nullptr);
      if (s < 0) continue;
      no_sigpipe(s);
      std::string req;
      char buf[2048];
      std::size_t hdr_end = std::string::npos;
      while (req.size() < 8192) {
        pollfd r{s, POLLIN, 0};
        if (poll(&r, 1, 1500) <= 0) break;
        ssize_t n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        hdr_end = req.find("\r\n\r\n");
        if (hdr_end != std::string::npos) break;
      }
      if (hdr_end != std::string::npos) {
        std::size_t content_len = 0;
        std::string hdr = req.substr(0, hdr_end);
        for (auto& ch : hdr) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::size_t cl = hdr.find("content-length:");
        if (cl != std::string::npos) {
          std::size_t p = hdr.find_first_not_of(" \t", cl + 15);
          std::size_t e = hdr.find("\r\n", p);
          if (p != std::string::npos) {
            long long v = std::strtoll(hdr.substr(p, e - p).c_str(), nullptr, 10);
            if (v > 0) content_len = static_cast<std::size_t>(v > 16384 ? 16384 : v);
          }
        }
        while (req.size() < hdr_end + 4 + content_len) {
          pollfd r{s, POLLIN, 0};
          if (poll(&r, 1, 1500) <= 0) break;
          ssize_t n = recv(s, buf, sizeof(buf), 0);
          if (n <= 0) break;
          req.append(buf, static_cast<std::size_t>(n));
        }
      }
      tw::ApiRequest parsed = tw::parse_api_request_ex(req, tw::kLocalApiPort);
      std::string out;
      if (!parsed.ok) out = tw::http_response(400, "{\"error\":\"bad request\"}");
      else {
        std::lock_guard<std::mutex> lock(mtx_);
        tw::ApiReply reply = tw::route_api(parsed.method, parsed.path, parsed.body, body_, data_, static_cast<long long>(std::time(nullptr)));
        out = tw::http_response(reply.status, reply.body, reply.type, parsed.origin);
      }
      send(s, out.data(), out.size(), MSG_NOSIGNAL);
      close(s);
    }
  }

  std::atomic<bool> running_{false};
  std::atomic<int> active_{0};
  int sock_ = -1;
  std::thread thread_;
  std::mutex mtx_;
  std::string body_;
  tw::ApiData* data_ = nullptr;
};

class DiscordProxy {
public:
  explicit DiscordProxy(tw::PresenceQueue& queue) : queue_(queue) {}
  ~DiscordProxy() { stop(); }

  bool running() const { return running_; }
  int state() const { return state_; }

  void start() {
    if (running_) return;
    state_ = 1;
    running_ = true;
    thread_ = std::thread([this] { accept_loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    if (thread_.joinable()) thread_.join();
    for (int i = 0; i < 40 && sessions_ > 0; ++i) usleep(50000);
    state_ = 0;
  }

private:
  static std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
  }

  static std::string trim_slash(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
  }

  static std::vector<std::string> dirs() {
    std::vector<std::string> out;
    std::string xdg = trim_slash(env("XDG_RUNTIME_DIR"));
    std::string tmp = trim_slash(env("TMPDIR"));
    if (!xdg.empty()) {
      out.push_back(xdg);
      out.push_back(xdg + "/app/com.discordapp.Discord");
      out.push_back(xdg + "/app/com.discordapp.DiscordCanary");
      out.push_back(xdg + "/snap.discord");
    }
    if (!tmp.empty()) out.push_back(tmp);
    out.push_back("/tmp");
    return out;
  }

  static std::string primary_dir() { return dirs().front(); }

  static int connect_path(const std::string& path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) {
      close(fd);
      return -1;
    }
    std::copy(path.begin(), path.end(), a.sun_path);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
      close(fd);
      return -1;
    }
    no_sigpipe(fd);
    return fd;
  }

  int open_upstream() {
    const std::string own = primary_dir() + "/discord-ipc-0";
    for (int attempt = 0; attempt < 4 && running_; ++attempt) {
      for (const auto& d : dirs()) {
        for (int i = 0; i < 10; ++i) {
          std::string path = d + "/discord-ipc-" + std::to_string(i);
          if (path == own) continue;
          int fd = connect_path(path);
          if (fd >= 0) return fd;
        }
      }
      usleep(300000);
    }
    return -1;
  }

  static bool write_all(int fd, const char* data, std::size_t size) {
    while (size > 0) {
      ssize_t n = send(fd, data, size, MSG_NOSIGNAL);
      if (n <= 0) return false;
      data += n;
      size -= static_cast<std::size_t>(n);
    }
    return true;
  }

  int listen_own(const std::string& path) {
    struct stat st{};
    if (lstat(path.c_str(), &st) == 0) {
      int probe = connect_path(path);
      if (probe >= 0) {
        close(probe);
        return -2;
      }
      unlink(path.c_str());
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) {
      close(fd);
      return -1;
    }
    std::copy(path.begin(), path.end(), a.sun_path);
    if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(fd, 8) != 0) {
      close(fd);
      return -1;
    }
    no_sigpipe(fd);
    return fd;
  }

  void accept_loop() {
    const std::string path = primary_dir() + "/discord-ipc-0";
    int srv = -1;
    while (running_) {
      if (srv < 0) {
        srv = listen_own(path);
        if (srv < 0) {
          state_ = 2;
          for (int i = 0; i < 10 && running_; ++i) usleep(100000);
          continue;
        }
        state_ = 1;
      }
      pollfd p{srv, POLLIN, 0};
      if (poll(&p, 1, 500) <= 0) continue;
      int client = accept(srv, nullptr, nullptr);
      if (client < 0) continue;
      no_sigpipe(client);
      ++sessions_;
      std::thread([this, client] {
        session(client);
        --sessions_;
      }).detach();
    }
    if (srv >= 0) {
      close(srv);
      unlink(path.c_str());
    }
  }

  void session(int client) {
    int server = open_upstream();
    if (server < 0) {
      close(client);
      return;
    }
    state_ = 3;
    tw::RpcFrameParser parser;
    std::string client_id;
    std::string last;
    char buf[8192];
    int fds[2] = {client, server};
    while (running_) {
      pollfd p[2] = {{fds[0], POLLIN, 0}, {fds[1], POLLIN, 0}};
      int r = poll(p, 2, 500);
      if (r < 0) break;
      if (r == 0) continue;
      bool done = false;
      for (int i = 0; i < 2 && !done; ++i) {
        if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
        ssize_t n = recv(fds[i], buf, sizeof(buf), 0);
        if (n <= 0) {
          done = true;
          break;
        }
        if (!write_all(fds[1 - i], buf, static_cast<std::size_t>(n))) {
          done = true;
          break;
        }
        if (i == 0) {
          for (const auto& f : parser.feed(buf, static_cast<std::size_t>(n))) {
            std::string id;
            if (tw::extract_client_id(f, id)) client_id = id;
            tw::Presence pr;
            if (tw::extract_presence(f, pr)) {
              pr.client_id = client_id;
              std::string key = pr.client_id + "|" + pr.raw;
              if (key != last) {
                last = key;
                queue_.push(std::move(pr));
              }
            }
          }
        }
      }
      if (done) break;
    }
    close(server);
    close(client);
  }

  tw::PresenceQueue& queue_;
  std::atomic<int> state_{0};
  std::atomic<int> sessions_{0};
  std::atomic<bool> running_{false};
  std::thread thread_;
};

class P2pBackgroundServer {
public:
  ~P2pBackgroundServer() { stop(); }

  void set_config(tw::P2pConfig cfg) {
    std::lock_guard<std::mutex> lock(mtx_);
    cfg_ = std::move(cfg);
  }

  bool running() const { return running_; }

  void start() {
    if (running_) return;
    sock_ = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_ < 0) return;
    int on = 1;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(tw::kP2pPort));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(sock_, 8) != 0) {
      close(sock_);
      sock_ = -1;
      return;
    }
    running_ = true;
    thread_ = std::thread([this] { loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    if (thread_.joinable()) thread_.join();
    if (sock_ >= 0) {
      close(sock_);
      sock_ = -1;
    }
  }

private:
  static bool send_all(int fd, const char* data, std::size_t size) {
    while (size > 0) {
      ssize_t n = send(fd, data, size, MSG_NOSIGNAL);
      if (n <= 0) return false;
      data += n;
      size -= static_cast<std::size_t>(n);
    }
    return true;
  }

  void reject(int s, int status, const char* body) {
    std::string out = tw::p2p_http_response(status, body);
    send_all(s, out.data(), out.size());
    close(s);
  }

  void handle_client(int s, std::string remote_host) {
    no_sigpipe(s);
    std::string req;
    char buf[8192];
    std::size_t hdr_end = std::string::npos;
    while (req.size() < 16384) {
      pollfd r{s, POLLIN, 0};
      if (poll(&r, 1, 90000) <= 0) break;
      ssize_t n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<std::size_t>(n));
      hdr_end = req.find("\r\n\r\n");
      if (hdr_end != std::string::npos) break;
    }
    if (hdr_end == std::string::npos) {
      std::string out = tw::p2p_http_response(400, "{\"error\":\"bad_request\"}");
      send_all(s, out.data(), out.size());
      close(s);
      return;
    }

    std::string hdr = req.substr(0, hdr_end);
    std::size_t line_end = hdr.find("\r\n");
    std::string req_line = line_end == std::string::npos ? hdr : hdr.substr(0, line_end);
    std::size_t sp1 = req_line.find(' ');
    std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : req_line.find(' ', sp1 + 1);
    std::string method = sp1 == std::string::npos ? "" : req_line.substr(0, sp1);
    std::string target = (sp1 != std::string::npos && sp2 != std::string::npos) ? req_line.substr(sp1 + 1, sp2 - sp1 - 1) : "";
    std::size_t qm = target.find('?');
    std::string path = qm == std::string::npos ? target : target.substr(0, qm);

    std::string hdr_low = hdr;
    for (auto& ch : hdr_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    std::string auth;
    std::size_t ah = hdr_low.find("\r\nauthorization:");
    if (ah != std::string::npos) {
      std::size_t p = ah + 16;
      while (p < hdr.size() && (hdr[p] == ' ' || hdr[p] == '\t')) ++p;
      std::size_t e = hdr.find("\r\n", p);
      auth = hdr.substr(p, e == std::string::npos ? std::string::npos : e - p);
    }

    tw::P2pConfig cfg;
    {
      std::lock_guard<std::mutex> lock(mtx_);
      cfg = cfg_;
    }

    std::size_t content_len = 0;
    std::size_t cl = hdr_low.find("\r\ncontent-length:");
    if (cl != std::string::npos) {
      std::size_t p = hdr_low.find_first_not_of(" \t", cl + 17);
      std::size_t e = hdr_low.find("\r\n", p);
      if (p != std::string::npos) {
        long long v = std::strtoll(hdr_low.substr(p, e - p).c_str(), nullptr, 10);
        if (v > tw::kP2pMaxBody) {
          reject(s, 413, "{\"error\":\"too_large\"}");
          return;
        }
        if (v > tw::kP2pMaxBodyAnon && !tw::p2p_authorized(cfg, auth)) {
          reject(s, 401, "{\"error\":\"unauthorized\"}");
          return;
        }
        if (v > 0) content_len = static_cast<std::size_t>(v);
      }
    }
    while (req.size() < hdr_end + 4 + content_len) {
      pollfd r{s, POLLIN, 0};
      if (poll(&r, 1, 90000) <= 0) break;
      ssize_t n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<std::size_t>(n));
    }
    std::string body = req.size() >= hdr_end + 4 ? req.substr(hdr_end + 4, content_len) : std::string();

    tw::P2pReply reply = tw::handle_p2p_request(cfg, method, path, auth, remote_host, body);
    std::string out = tw::p2p_http_response(reply.status, reply.body);
    send_all(s, out.data(), out.size());
    close(s);
  }

  void loop() {
    while (running_) {
      pollfd p{sock_, POLLIN, 0};
      if (poll(&p, 1, 500) <= 0) continue;
      sockaddr_in peer{};
      socklen_t plen = sizeof(peer);
      int s = accept(sock_, reinterpret_cast<sockaddr*>(&peer), &plen);
      if (s < 0) continue;
      char ip[64] = {};
      inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
      std::string remote_host(ip);
      if (active_.load() >= tw::kP2pMaxClients) {
        close(s);
        continue;
      }
      active_.fetch_add(1);
      std::thread([this, s, remote_host]() {
        handle_client(s, remote_host);
        active_.fetch_sub(1);
      }).detach();
    }
  }

  std::atomic<bool> running_{false};
  std::atomic<int> active_{0};
  int sock_ = -1;
  std::thread thread_;
  std::mutex mtx_;
  tw::P2pConfig cfg_;
};

}
