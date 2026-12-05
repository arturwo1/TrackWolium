#include <algorithm>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#endif
#include <spawn.h>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <vector>
#include <ctime>
#include "net_posix.hpp"
#include "tw/engine.hpp"
#include "tw/platform.hpp"
#include "tw/localapi.hpp"
#include "tw/rpc.hpp"
#include "tw/serialize.hpp"
#include "tw/sink.hpp"
#include "tw/sqlite_store.hpp"

extern char** environ;

namespace {

std::string applescript_escape(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '\\' || c == '"') out += '\\';
    if (c == '\n' || c == '\r') c = ' ';
    out += c;
  }
  return out;
}

void desktop_notify(const std::string& title, const std::string& body) {
  std::thread([title, body] {
    std::vector<std::string> args;
#ifdef __APPLE__
    args = {"osascript", "-e", "display notification \"" + applescript_escape(body) + "\" with title \"" + applescript_escape(title) + "\""};
#else
    args = {"notify-send", "-a", "Wolium", title, body};
#endif
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) == 0) {
      int status = 0;
      waitpid(pid, &status, 0);
    }
  }).detach();
}

bool limit_already_fired(const std::string& file, const std::string& day, const std::string& key) {
  std::ifstream in(file);
  std::string line;
  if (!std::getline(in, line) || line != day) return false;
  while (std::getline(in, line)) {
    if (line == key) return true;
  }
  return false;
}

void limit_mark_fired(const std::string& file, const std::string& day, const std::string& key) {
  std::string existing;
  {
    std::ifstream in(file);
    std::string line;
    if (std::getline(in, line) && line == day) {
      while (std::getline(in, line)) existing += line + "\n";
    }
  }
  std::ofstream out(file, std::ios::trunc);
  out << day << "\n" << existing << key << "\n";
}

}

namespace fs = std::filesystem;

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_flush{false};

void on_stop(int) { g_stop = true; }
void on_flush(int) { g_flush = true; }

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

std::string home_tag() {
  std::string home = env("HOME");
  size_t slash = home.find_last_of('/');
  std::string tag = slash == std::string::npos ? home : home.substr(slash + 1);
  return tag.empty() ? "user" : tag;
}

std::string data_dir() {
#ifdef __APPLE__
  std::string mac_home = env("HOME");
  if (mac_home.empty()) return {};
  return mac_home + "/Library/Application Support/DTSys/Wolium";
#endif
  std::string base = env("XDG_DATA_HOME");
  if (base.empty()) {
    std::string home = env("HOME");
    if (home.empty()) return {};
    base = home + "/.local/share";
  }
  return base + "/DTSys/Wolium";
}

std::string runtime_dir() {
#ifdef __APPLE__
  return "/tmp/wolium-" + home_tag();
#endif
  std::string base = env("XDG_RUNTIME_DIR");
  if (!base.empty()) return base + "/wolium";
  std::string user = env("USER");
  if (user.empty()) user = env("LOGNAME");
  if (user.empty()) user = "user";
  return "/tmp/wolium-" + user;
}

bool exists(const std::string& path) {
  std::error_code ec;
  return fs::exists(path, ec);
}

void write_atomic(const std::string& path, const std::string& text) {
  std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
    out << text;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
}

std::string exe_dir() {
#ifdef __APPLE__
  char buf[4096];
  uint32_t size = sizeof(buf);
  if (_NSGetExecutablePath(buf, &size) != 0) return {};
  return fs::path(buf).parent_path().string();
#else
  std::error_code ec;
  fs::path p = fs::read_symlink("/proc/self/exe", ec);
  return ec ? std::string() : p.parent_path().string();
#endif
}

void run_update_check(const std::string& dir) {
  std::string script = dir + "/update-check.sh";
  if (dir.empty() || !exists(script)) return;
  char* args[] = {const_cast<char*>("sh"), const_cast<char*>(script.c_str()), nullptr};
  pid_t pid = 0;
  if (posix_spawn(&pid, "/bin/sh", nullptr, nullptr, args, environ) == 0) {
    std::thread([pid] {
      int status = 0;
      waitpid(pid, &status, 0);
    }).detach();
  }
}

class LiveSink : public tw::ISink {
public:
  LiveSink(std::string path, std::string alive, app::LocalApi& api) : path_(std::move(path)), alive_(std::move(alive)), api_(api) {}

  void render(const tw::Report& report) override {
    if (api_.running()) api_.set_body(tw::current_json(report));
#ifdef __APPLE__
    struct stat st{};
    if (stat(alive_.c_str(), &st) != 0 || std::time(nullptr) - st.st_mtime > 8) return;
#endif
    write_atomic(path_, tw::serialize(report));
  }

private:
  std::string path_;
  std::string alive_;
  app::LocalApi& api_;
};

struct Options {
  bool no_db = false;
  int interval_ms = 2000;
  std::string db;
  std::string data;
  std::string runtime;
};

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    std::string k = argv[i];
    if (k == "--no-db") o.no_db = true;
    else if (k == "--db" && i + 1 < argc) o.db = argv[++i];
    else if (k == "--data-dir" && i + 1 < argc) o.data = argv[++i];
    else if (k == "--runtime-dir" && i + 1 < argc) o.runtime = argv[++i];
    else if (k == "--interval" && i + 1 < argc) {
      int v = std::atoi(argv[++i]);
      if (v >= 100) o.interval_ms = v;
    }
  }
  return o;
}

}

int main(int argc, char** argv) {
  Options opt = parse(argc, argv);
  std::string data = opt.data.empty() ? data_dir() : opt.data;
  std::string runtime = opt.runtime.empty() ? runtime_dir() : opt.runtime;
  if (data.empty()) return 1;
  std::error_code ec;
  fs::create_directories(data, ec);
  fs::create_directories(runtime, ec);
  chmod(runtime.c_str(), 0700);

  int lock = open((runtime + "/core.lock").c_str(), O_CREAT | O_RDWR, 0600);
  if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) return 0;
  if (!exists(data + "/consent")) return 0;

  std::signal(SIGTERM, on_stop);
  std::signal(SIGINT, on_stop);
  std::signal(SIGUSR1, on_flush);

  tw::ProbeOptions po;
  std::shared_ptr<tw::IProbe> probe = tw::make_native_probe(po);
  tw::Engine engine(probe, tw::Duration(std::max(5000, opt.interval_ms * 3)));
  engine.set_limit_notifier([&data](const tw::Limit& lim, long long) {
    std::string day = tw::local_day_now();
    std::string key = std::to_string(lim.seconds) + "|" + lim.label;
    std::string file = data + "/limitfired";
    if (limit_already_fired(file, day, key)) return;
    limit_mark_fired(file, day, key);
    desktop_notify(lim.title, lim.body);
  });
  if (!opt.no_db) {
    std::string path = opt.db.empty() ? data + "/usage.db" : opt.db;
    std::string err;
    auto store = tw::SqliteStore::open(path, &err);
    if (store) {
      engine.set_store(std::shared_ptr<tw::IStore>(std::move(store)), tw::Duration(180000));
      std::string boot_id;
      long long boot_ts = static_cast<long long>(std::time(nullptr));
#ifdef __APPLE__
      struct timeval bt{};
      size_t sz = sizeof(bt);
      if (sysctlbyname("kern.boottime", &bt, &sz, nullptr, 0) == 0 && bt.tv_sec > 0) {
        boot_id = std::to_string(static_cast<long long>(bt.tv_sec));
        boot_ts = static_cast<long long>(bt.tv_sec);
      }
#else
      std::ifstream bi("/proc/sys/kernel/random/boot_id");
      std::getline(bi, boot_id);
#endif
      {
        std::ifstream mf0(data + "/metrics", std::ios::binary);
        std::string mt0((std::istreambuf_iterator<char>(mf0)), std::istreambuf_iterator<char>());
        engine.set_metrics(tw::parse_metrics(mt0));
      }
      if (!boot_id.empty()) {
        std::string prev_boot;
        std::ifstream pbi(data + "/boot_id");
        std::getline(pbi, prev_boot);
        if (!prev_boot.empty() && prev_boot != boot_id) {
          engine.record_sys_event({boot_ts, "reboot", 0, ""});
        }
        write_atomic(data + "/boot_id", boot_id);
      }
    }
  }
  app::LocalApi api;
  app::P2pBackgroundServer p2p_bg;
  tw::PresenceQueue presence;
  app::DiscordProxy proxy(presence);
  std::unique_ptr<tw::SqliteStore> presence_db;
  if (!opt.no_db) {
    std::string perr;
    presence_db = tw::SqliteStore::open(opt.db.empty() ? data + "/usage.db" : opt.db, &perr);
    api.set_data(presence_db.get());
  }
  std::string last_rpc = "off";
  engine.add_sink(std::make_shared<LiveSink>(runtime + "/live", runtime + "/ui.alive", api));

  const std::string flush_file = runtime + "/flush";
  const std::string bin_dir = exe_dir();
  {
    tw::P2pConfig pcfg;
    pcfg.data_dir = data;
    pcfg.db_path = opt.db.empty() ? data + "/usage.db" : opt.db;
#ifdef __APPLE__
    pcfg.platform = "macos";
#else
    pcfg.platform = "linux";
#endif
    {
      std::ifstream vf(bin_dir + "/version.txt");
      std::getline(vf, pcfg.version);
      while (!pcfg.version.empty() && (pcfg.version.back() == '\r' || pcfg.version.back() == '\n' || pcfg.version.back() == ' ')) {
        pcfg.version.pop_back();
      }
    }
    char hbuf[256] = {};
    if (gethostname(hbuf, sizeof(hbuf) - 1) == 0) pcfg.default_name = hbuf;
#ifdef TW_STORE_BUILD
    pcfg.store_build = true;
#endif
    pcfg.update_trigger = [bin_dir]() -> std::string {
#ifdef TW_STORE_BUILD
      return "{\"status\":\"store\"}";
#else
      if (bin_dir.empty() || !exists(bin_dir + "/update-check.sh")) return "{\"status\":\"disabled\"}";
      run_update_check(bin_dir);
      return "{\"status\":\"started\"}";
#endif
    };
    p2p_bg.set_config(std::move(pcfg));
  }
  auto next_check = std::chrono::steady_clock::now() + std::chrono::seconds(90);
  auto last_wall = std::chrono::system_clock::now();
  auto last_steady = std::chrono::steady_clock::now();
  int ticks = 0;
  bool allowed = true;
  bool paused = false;
  while (!g_stop) {
    if (ticks % 2 == 0) {
      allowed = exists(data + "/consent");
      paused = exists(data + "/paused");
      {
        std::ifstream mf(data + "/metrics", std::ios::binary);
        std::string mt((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
        engine.set_metrics(tw::parse_metrics(mt));
      }
      {
        std::string pn = data + "/phonenotice";
        if (exists(pn)) {
          std::ifstream pf(pn, std::ios::binary);
          std::string pt((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
          pf.close();
          std::remove(pn.c_str());
          std::size_t nl = pt.find('\n');
          if (!pt.empty() && pt.size() < 2048) desktop_notify(pt.substr(0, nl), nl == std::string::npos ? std::string() : pt.substr(nl + 1));
        }
      }
      {
        std::ifstream af(data + "/afk", std::ios::binary);
        std::string at((std::istreambuf_iterator<char>(af)), std::istreambuf_iterator<char>());
        engine.set_afk_threshold(tw::parse_afk_threshold(at));
      }
      {
        std::ifstream lf(data + "/limits", std::ios::binary);
        std::string lt((std::istreambuf_iterator<char>(lf)), std::istreambuf_iterator<char>());
        engine.set_limits(tw::parse_limits(lt));
      }
      tw::browser_ingest_blocked().store(exists(data + "/nobrowser"));
      if (exists(data + "/localapi")) api.start();
      else api.stop();
      if (!opt.no_db && tw::p2p_should_run(data)) p2p_bg.start();
      else p2p_bg.stop();
      if (exists(data + "/discordrpc")) proxy.start();
      else if (proxy.running()) proxy.stop();
      const char* rs = proxy.state() == 3 ? "active" : (proxy.state() == 2 ? "busy" : (proxy.state() == 1 ? "listening" : "off"));
      if (last_rpc != rs) {
        last_rpc = rs;
        write_atomic(data + "/discordrpc.status", rs);
      }
    }
    if (presence_db) {
      auto items = presence.drain();
      if (!items.empty()) presence_db->add_presence(static_cast<std::int64_t>(std::time(nullptr)), items);
    }
    ++ticks;
    if (!allowed) break;
    auto steady_now = std::chrono::steady_clock::now();
    auto wall_now = std::chrono::system_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>((wall_now - last_wall) - (steady_now - last_steady)).count() > 60) {
      next_check = std::min(next_check, steady_now + std::chrono::seconds(30));
    }
    last_wall = wall_now;
    last_steady = steady_now;
    if (steady_now >= next_check) {
      next_check = steady_now + std::chrono::hours(6);
      if (!exists(data + "/noupdates")) run_update_check(bin_dir);
    }
    if (!paused) engine.step(tw::Clock::now());
    for (int waited = 0; waited < opt.interval_ms && !g_stop; waited += 100) {
      if (g_flush || exists(flush_file)) {
        g_flush = false;
        fs::remove(flush_file, ec);
        engine.flush();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

#ifndef __APPLE__
  if (exists("/run/systemd/shutdown/scheduled") || exists("/run/nologin")) {
    engine.record_sys_event({static_cast<long long>(std::time(nullptr)), "shutdown", 0, ""});
  }
#endif
  api.stop();
  p2p_bg.stop();
  proxy.stop();
  engine.finish();
  fs::remove(runtime + "/live", ec);
  return 0;
}
