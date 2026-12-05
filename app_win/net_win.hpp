#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include "tw/localapi.hpp"
#include "tw/p2p_snapshot.hpp"
#include "tw/rpc.hpp"

namespace app {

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
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock_ == INVALID_SOCKET) return;
    BOOL on = TRUE;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(tw::kLocalApiPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(sock_, 8) != 0) {
      closesocket(sock_);
      sock_ = INVALID_SOCKET;
      return;
    }
    running_ = true;
    thread_ = std::thread([this] { loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    closesocket(sock_);
    sock_ = INVALID_SOCKET;
    if (thread_.joinable()) thread_.join();
  }

private:
  void loop() {
    while (running_) {
      SOCKET s = accept(sock_, nullptr, nullptr);
      if (s == INVALID_SOCKET) break;
      DWORD timeout = 1500;
      setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
      std::string req;
      char buf[2048];
      std::size_t hdr_end = std::string::npos;
      while (req.size() < 8192) {
        int n = recv(s, buf, sizeof(buf), 0);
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
          int n = recv(s, buf, sizeof(buf), 0);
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
      send(s, out.data(), static_cast<int>(out.size()), 0);
      closesocket(s);
    }
  }

  std::atomic<bool> running_{false};
  std::atomic<int> active_{0};
  SOCKET sock_ = INVALID_SOCKET;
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
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state_ = 1;
    running_ = true;
    thread_ = std::thread([this] { accept_loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    SetEvent(stop_event_);
    if (thread_.joinable()) thread_.join();
    for (int i = 0; i < 40 && sessions_ > 0; ++i) Sleep(50);
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
    state_ = 0;
  }

private:
  static HANDLE make_pipe() {
    return CreateNamedPipeW(L"\\\\.\\pipe\\discord-ipc-0", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
  }

  static HANDLE open_upstream() {
    for (int attempt = 0; attempt < 4; ++attempt) {
      for (int i = 1; i < 10; ++i) {
        std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
        HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
      }
      Sleep(300);
    }
    return INVALID_HANDLE_VALUE;
  }

  static bool write_all(HANDLE h, const char* data, DWORD size, HANDLE ev) {
    while (size > 0) {
      OVERLAPPED o{};
      o.hEvent = ev;
      ResetEvent(ev);
      DWORD written = 0;
      if (!WriteFile(h, data, size, &written, &o)) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (!GetOverlappedResult(h, &o, &written, TRUE)) return false;
      }
      if (written == 0) return false;
      data += written;
      size -= written;
    }
    return true;
  }

  void accept_loop() {
    HANDLE current = INVALID_HANDLE_VALUE;
    HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (running_) {
      if (current == INVALID_HANDLE_VALUE) {
        current = make_pipe();
        if (current == INVALID_HANDLE_VALUE) {
          state_ = 2;
          if (WaitForSingleObject(stop_event_, 5000) == WAIT_OBJECT_0) break;
          continue;
        }
        if (state_ == 2) state_ = 1;
      }
      OVERLAPPED o{};
      o.hEvent = connect_ev;
      ResetEvent(connect_ev);
      bool connected = false;
      if (ConnectNamedPipe(current, &o)) connected = true;
      else {
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) connected = true;
        else if (err == ERROR_IO_PENDING) {
          HANDLE waits[2] = {connect_ev, stop_event_};
          DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
          if (r != WAIT_OBJECT_0) {
            CancelIoEx(current, &o);
            break;
          }
          DWORD ignored = 0;
          connected = GetOverlappedResult(current, &o, &ignored, FALSE) != 0;
        }
      }
      if (!connected) {
        CloseHandle(current);
        current = INVALID_HANDLE_VALUE;
        continue;
      }
      HANDLE client = current;
      current = make_pipe();
      ++sessions_;
      std::thread([this, client] {
        session(client);
        --sessions_;
      }).detach();
    }
    if (current != INVALID_HANDLE_VALUE) CloseHandle(current);
    CloseHandle(connect_ev);
  }

  void session(HANDLE client) {
    HANDLE server = open_upstream();
    if (server == INVALID_HANDLE_VALUE) {
      DisconnectNamedPipe(client);
      CloseHandle(client);
      return;
    }
    state_ = 3;
    HANDLE ev[3] = {CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HANDLE ends[2] = {client, server};
    OVERLAPPED ov[2]{};
    char buf[2][8192];
    ov[0].hEvent = ev[0];
    ov[1].hEvent = ev[1];
    tw::RpcFrameParser parser;
    std::string client_id;
    std::string last;
    auto begin_read = [&](int i) {
      ResetEvent(ev[i]);
      DWORD n = 0;
      if (ReadFile(ends[i], buf[i], sizeof(buf[i]), &n, &ov[i])) return true;
      return GetLastError() == ERROR_IO_PENDING;
    };
    bool ok = begin_read(0) && begin_read(1);
    while (ok && running_) {
      DWORD r = WaitForMultipleObjects(2, ev, FALSE, 500);
      if (r == WAIT_TIMEOUT) continue;
      if (r < WAIT_OBJECT_0 || r > WAIT_OBJECT_0 + 1) break;
      int i = static_cast<int>(r - WAIT_OBJECT_0);
      DWORD n = 0;
      if (!GetOverlappedResult(ends[i], &ov[i], &n, FALSE) || n == 0) break;
      if (!write_all(ends[1 - i], buf[i], n, ev[2])) break;
      if (i == 0) {
        for (const auto& f : parser.feed(buf[0], n)) {
          std::string id;
          if (tw::extract_client_id(f, id)) client_id = id;
          tw::Presence p;
          if (tw::extract_presence(f, p)) {
            p.client_id = client_id;
            std::string key = p.client_id + "|" + p.raw;
            if (key != last) {
              last = key;
              queue_.push(std::move(p));
            }
          }
        }
      }
      ok = begin_read(i);
    }
    CancelIoEx(client, nullptr);
    CancelIoEx(server, nullptr);
    CloseHandle(server);
    DisconnectNamedPipe(client);
    CloseHandle(client);
    for (HANDLE e : ev) CloseHandle(e);
  }

  tw::PresenceQueue& queue_;
  std::atomic<int> state_{0};
  std::atomic<int> sessions_{0};
  std::atomic<bool> running_{false};
  HANDLE stop_event_ = nullptr;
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
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock_ == INVALID_SOCKET) return;
    BOOL on = TRUE;
    setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(tw::kP2pPort));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(sock_, 8) != 0) {
      closesocket(sock_);
      sock_ = INVALID_SOCKET;
      return;
    }
    running_ = true;
    thread_ = std::thread([this] { loop(); });
  }

  void stop() {
    if (!running_) return;
    running_ = false;
    closesocket(sock_);
    sock_ = INVALID_SOCKET;
    if (thread_.joinable()) thread_.join();
  }

private:
  static bool send_all(SOCKET s, const char* data, std::size_t size) {
    while (size > 0) {
      int chunk = size > 1048576 ? 1048576 : static_cast<int>(size);
      int n = send(s, data, chunk, 0);
      if (n <= 0) return false;
      data += n;
      size -= static_cast<std::size_t>(n);
    }
    return true;
  }

  void reject(SOCKET s, int status, const char* body) {
    std::string out = tw::p2p_http_response(status, body);
    send_all(s, out.data(), out.size());
    closesocket(s);
  }

  void handle_client(SOCKET s, std::string remote_host) {
    DWORD timeout = 90000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    std::string req;
    char buf[8192];
    std::size_t hdr_end = std::string::npos;
    while (req.size() < 16384) {
      int n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<std::size_t>(n));
      hdr_end = req.find("\r\n\r\n");
      if (hdr_end != std::string::npos) break;
    }
    if (hdr_end == std::string::npos) {
      std::string out = tw::p2p_http_response(400, "{\"error\":\"bad_request\"}");
      send_all(s, out.data(), out.size());
      closesocket(s);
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
      int n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<std::size_t>(n));
    }
    std::string body = req.size() >= hdr_end + 4 ? req.substr(hdr_end + 4, content_len) : std::string();

    tw::P2pReply reply = tw::handle_p2p_request(cfg, method, path, auth, remote_host, body);
    std::string out = tw::p2p_http_response(reply.status, reply.body);
    send_all(s, out.data(), out.size());
    closesocket(s);
  }

  void loop() {
    while (running_) {
      sockaddr_in peer{};
      int plen = sizeof(peer);
      SOCKET s = accept(sock_, reinterpret_cast<sockaddr*>(&peer), &plen);
      if (s == INVALID_SOCKET) break;
      char ip[64] = {};
      inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
      std::string remote_host(ip);
      if (active_.load() >= tw::kP2pMaxClients) {
        closesocket(s);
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
  SOCKET sock_ = INVALID_SOCKET;
  std::thread thread_;
  std::mutex mtx_;
  tw::P2pConfig cfg_;
};

}
