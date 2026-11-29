#pragma once
#include <functional>
#include <string>

namespace tw {

constexpr int kP2pPort = 9096;
constexpr long long kP2pMaxBodyAnon = 8192;
constexpr long long kP2pMaxBody = 64LL * 1024 * 1024;
constexpr int kP2pMaxClients = 16;

struct P2pConfig {
  std::string data_dir;
  std::string db_path;
  std::string platform;
  std::string version;
  std::string default_name;
  bool store_build = false;
  std::function<std::string()> update_trigger;
};

struct P2pReply {
  int status = 200;
  std::string body;
};

bool p2p_authorized(const P2pConfig& cfg, const std::string& auth_header);
bool p2p_ui_alive(const std::string& data_dir, long long now_sec = 0);
bool p2p_should_run(const std::string& data_dir, long long now_sec = 0, bool check_ui_beat = true);
std::string p2p_http_response(int status, const std::string& json_body);
P2pReply handle_p2p_request(const P2pConfig& cfg,
                            const std::string& method,
                            const std::string& path,
                            const std::string& auth_header,
                            const std::string& remote_host,
                            const std::string& req_body,
                            long long now_sec = 0);

}
