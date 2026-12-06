#include "tw/p2p_snapshot.hpp"
#include "sqlite3.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace tw {
namespace {

std::mutex& p2p_peers_mtx() {
  static std::mutex m;
  return m;
}

fs::path fs_path(const std::string& utf8) {
#if defined(_WIN32)
  return fs::u8path(utf8);
#else
  return fs::path(utf8);
#endif
}

std::string trim(const std::string& s) {
  std::size_t a = s.find_first_not_of(" \r\n\t");
  if (a == std::string::npos) return {};
  std::size_t b = s.find_last_not_of(" \r\n\t");
  return s.substr(a, b - a + 1);
}

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool read_file_str(const std::string& path, std::string& out) {
  std::ifstream in(fs_path(path), std::ios::binary);
  if (!in) return false;
  out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return true;
}

bool write_file_str(const std::string& path, const std::string& data) {
  std::error_code ec;
  fs::path p = fs_path(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string tmp = path + ".tmp";
  {
    std::ofstream out(fs_path(tmp), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out.good()) return false;
  }
  fs::rename(fs_path(tmp), p, ec);
  if (ec) {
    ec.clear();
    fs::remove(p, ec);
    ec.clear();
    fs::rename(fs_path(tmp), p, ec);
  }
  return !ec;
}

bool path_exists(const std::string& path) {
  std::error_code ec;
  return fs::exists(fs_path(path), ec);
}

std::string read_trimmed(const std::string& path) {
  std::string s;
  if (!read_file_str(path, s)) return {};
  return trim(s);
}

std::string safe_seg(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('_');
    }
  }
  return out;
}

std::string b64_encode(const std::string& bytes, bool url_safe, bool pad) {
  static const char* kStd = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  static const char* kUrl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  const char* alpha = url_safe ? kUrl : kStd;
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    std::uint32_t v = static_cast<unsigned char>(bytes[i]) << 16;
    bool has1 = i + 1 < bytes.size();
    bool has2 = i + 2 < bytes.size();
    if (has1) v |= static_cast<unsigned char>(bytes[i + 1]) << 8;
    if (has2) v |= static_cast<unsigned char>(bytes[i + 2]);
    out.push_back(alpha[(v >> 18) & 0x3F]);
    out.push_back(alpha[(v >> 12) & 0x3F]);
    if (has1) out.push_back(alpha[(v >> 6) & 0x3F]);
    else if (pad) out.push_back('=');
    if (has2) out.push_back(alpha[v & 0x3F]);
    else if (pad) out.push_back('=');
  }
  return out;
}

std::string b64_decode(const std::string& text) {
  std::uint32_t val = 0;
  int bits = -8;
  std::string out;
  out.reserve((text.size() * 3) / 4);
  for (unsigned char c : text) {
    int d = -1;
    if (c >= 'A' && c <= 'Z') d = c - 'A';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
    else if (c >= '0' && c <= '9') d = c - '0' + 52;
    else if (c == '+' || c == '-') d = 62;
    else if (c == '/' || c == '_') d = 63;
    else if (c == '=') break;
    else continue;
    val = (val << 6) + static_cast<std::uint32_t>(d);
    bits += 6;
    if (bits >= 0) {
      out.push_back(static_cast<char>((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return out;
}

std::string clean_site_title(const std::string& title, const std::string& domain) {
  std::string t = trim(title);
  if (t.empty()) return {};
  std::string lt = lower_ascii(t);
  std::string ld = lower_ascii(trim(domain));
  std::string bare = ld.rfind("www.", 0) == 0 ? ld.substr(4) : ld;
  auto starts = [&](const std::string& p) { return lt.rfind(p, 0) == 0; };
  if (lt == ld || lt == "www." + ld || lt == bare ||
      starts("http://") || starts("https://") || starts("file://") ||
      starts("about:") || starts("chrome:") || starts("chrome-extension:") ||
      starts("edge:") || starts("opera:") || starts("brave:") ||
      starts("vivaldi:") || starts("moz-extension:") ||
      (!ld.empty() && (starts(ld + "/") || starts("www." + ld + "/") || starts(ld + ":") || starts("www." + ld + ":"))) ||
      (!bare.empty() && starts(bare + "/"))) {
    return {};
  }
  if (lt.find(' ') == std::string::npos) {
    std::size_t sl = lt.find('/');
    std::size_t dot = lt.find('.');
    if (sl != std::string::npos && dot != std::string::npos && dot < sl) return {};
  }
  return t;
}

struct JVal {
  enum Kind { Null, Bool, Num, Str, Arr, Obj };
  Kind kind = Null;
  bool b = false;
  long long n = 0;
  std::string s;
  std::vector<JVal> arr;
  std::vector<std::pair<std::string, JVal>> obj;

  const JVal* get(const std::string& key) const {
    if (kind != Obj) return nullptr;
    for (const auto& kv : obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }

  std::string str(const std::string& key, const std::string& def = "") const {
    const JVal* v = get(key);
    return v && v->kind == Str ? v->s : def;
  }

  long long num(const std::string& key, long long def = 0) const {
    const JVal* v = get(key);
    if (!v) return def;
    if (v->kind == Num) return v->n;
    return def;
  }
};

class JParser {
public:
  explicit JParser(const std::string& src) : src_(src), pos_(0) {}

  bool parse(JVal& out) {
    skip_ws();
    if (!parse_val(out)) return false;
    skip_ws();
    return pos_ == src_.size();
  }

private:
  void skip_ws() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
      else break;
    }
  }

  void append_utf8(std::string& dst, std::uint32_t cp) {
    if (cp <= 0x7F) {
      dst.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
      dst.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
      dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
      dst.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
      dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      dst.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
      dst.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool parse_hex4(std::uint32_t& out) {
    if (pos_ + 4 > src_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      char c = src_[pos_++];
      out <<= 4;
      if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(c - 'A' + 10);
      else return false;
    }
    return true;
  }

  bool parse_string(std::string& out) {
    if (pos_ >= src_.size() || src_[pos_] != '"') return false;
    ++pos_;
    out.clear();
    while (pos_ < src_.size()) {
      char c = src_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= src_.size()) return false;
        char esc = src_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            std::uint32_t cp = 0;
            if (!parse_hex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
              std::size_t save = pos_;
              pos_ += 2;
              std::uint32_t low = 0;
              if (parse_hex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
              } else {
                pos_ = save;
              }
            }
            append_utf8(out, cp);
            break;
          }
          default: return false;
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }

  bool parse_number(long long& out) {
    std::size_t start = pos_;
    if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
    if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    std::string num_str = src_.substr(start, pos_ - start);
    if (num_str.find('.') != std::string::npos || num_str.find('e') != std::string::npos || num_str.find('E') != std::string::npos) {
      out = static_cast<long long>(std::strtod(num_str.c_str(), nullptr));
    } else {
      out = std::strtoll(num_str.c_str(), nullptr, 10);
    }
    return true;
  }

  bool parse_val(JVal& out) {
    skip_ws();
    if (pos_ >= src_.size()) return false;
    char c = src_[pos_];
    if (c == '"') {
      out = JVal();
      out.kind = JVal::Str;
      return parse_string(out.s);
    }
    if (c == '{') {
      ++pos_;
      out = JVal();
      out.kind = JVal::Obj;
      skip_ws();
      if (pos_ < src_.size() && src_[pos_] == '}') {
        ++pos_;
        return true;
      }
      while (pos_ < src_.size()) {
        skip_ws();
        std::string key;
        if (!parse_string(key)) return false;
        skip_ws();
        if (pos_ >= src_.size() || src_[pos_] != ':') return false;
        ++pos_;
        JVal v;
        if (!parse_val(v)) return false;
        out.obj.emplace_back(std::move(key), std::move(v));
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < src_.size() && src_[pos_] == '}') {
          ++pos_;
          return true;
        }
        return false;
      }
      return false;
    }
    if (c == '[') {
      ++pos_;
      out = JVal();
      out.kind = JVal::Arr;
      skip_ws();
      if (pos_ < src_.size() && src_[pos_] == ']') {
        ++pos_;
        return true;
      }
      while (pos_ < src_.size()) {
        JVal v;
        if (!parse_val(v)) return false;
        out.arr.push_back(std::move(v));
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < src_.size() && src_[pos_] == ']') {
          ++pos_;
          return true;
        }
        return false;
      }
      return false;
    }
    if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      out = JVal();
      out.kind = JVal::Bool;
      out.b = true;
      return true;
    }
    if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      out = JVal();
      out.kind = JVal::Bool;
      out.b = false;
      return true;
    }
    if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      out = JVal();
      out.kind = JVal::Null;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      out = JVal();
      out.kind = JVal::Num;
      return parse_number(out.n);
    }
    return false;
  }

  const std::string& src_;
  std::size_t pos_;
};

void append_json_str(std::string& out, const std::string& s) {
  out.push_back('"');
  static const char* kHex = "0123456789abcdef";
  for (unsigned char c : s) {
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\b') out += "\\b";
    else if (c == '\f') out += "\\f";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 0x20) {
      out += "\\u00";
      out.push_back(kHex[(c >> 4) & 0xF]);
      out.push_back(kHex[c & 0xF]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  out.push_back('"');
}

struct Peer {
  std::string id;
  std::string name;
  std::string platform;
  std::string host;
  int port = kP2pPort;
  std::string token;
  long long last_sync = 0;
  std::string version;
  int interval_min = 60;
  long long interval_ts = 0;
};

std::vector<Peer> load_peers(const std::string& data_dir) {
  std::string text;
  if (!read_file_str(data_dir + "/peers.json", text) || text.empty()) return {};
  JVal root;
  if (!JParser(text).parse(root) || root.kind != JVal::Arr) return {};
  std::vector<Peer> out;
  for (const auto& item : root.arr) {
    if (item.kind != JVal::Obj) continue;
    Peer p;
    p.id = item.str("id");
    p.name = item.str("name", "Device");
    p.platform = item.str("platform", "unknown");
    p.host = item.str("host");
    p.port = static_cast<int>(item.num("port", kP2pPort));
    p.token = item.str("token");
    p.last_sync = item.num("lastSync", 0);
    p.version = item.str("version");
    p.interval_min = static_cast<int>(item.num("intervalMin", 60));
    if (p.interval_min < 15) p.interval_min = 15;
    p.interval_ts = item.num("intervalTs", 0);
    if (!p.id.empty() && !p.token.empty()) out.push_back(std::move(p));
  }
  return out;
}

void save_peers(const std::string& data_dir, const std::vector<Peer>& list) {
  std::string out = "[";
  for (std::size_t i = 0; i < list.size(); ++i) {
    if (i > 0) out.push_back(',');
    const auto& p = list[i];
    out += "{\"id\":";
    append_json_str(out, p.id);
    out += ",\"name\":";
    append_json_str(out, p.name);
    out += ",\"platform\":";
    append_json_str(out, p.platform);
    out += ",\"host\":";
    append_json_str(out, p.host);
    out += ",\"port\":" + std::to_string(p.port);
    out += ",\"token\":";
    append_json_str(out, p.token);
    out += ",\"lastSync\":" + std::to_string(p.last_sync);
    out += ",\"version\":";
    append_json_str(out, p.version);
    out += ",\"intervalMin\":" + std::to_string(p.interval_min);
    out += ",\"intervalTs\":" + std::to_string(p.interval_ts);
    out.push_back('}');
  }
  out.push_back(']');
  write_file_str(data_dir + "/peers.json", out);
}

std::string device_id(const std::string& data_dir) {
  return read_trimmed(data_dir + "/device_id");
}

std::string device_name(const P2pConfig& cfg) {
  std::string n = read_trimmed(cfg.data_dir + "/device_name");
  if (!n.empty()) return n;
  if (!cfg.default_name.empty()) return cfg.default_name;
  return cfg.platform.empty() ? "Device" : cfg.platform;
}

std::string col_text(sqlite3_stmt* st, int idx) {
  const unsigned char* p = sqlite3_column_text(st, idx);
  return p ? reinterpret_cast<const char*>(p) : std::string();
}

void ensure_remote_schema(sqlite3* db) {
  const char* sql =
      "PRAGMA journal_mode=WAL;"
      "CREATE TABLE IF NOT EXISTS usage(day TEXT NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sessions(app TEXT NOT NULL, start INTEGER NOT NULL, stop INTEGER NOT NULL, state INTEGER NOT NULL, PRIMARY KEY(app, start)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS res(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS afk(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS app_stats(day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS slot_stats(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, slot, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sysmon(ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sys_events(ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS apps(app TEXT PRIMARY KEY, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '') WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_usage(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(day, browser, domain)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_pages(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, url TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, browser, domain, page)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, slot, browser, domain)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY, name TEXT NOT NULL, platform TEXT NOT NULL, host TEXT NOT NULL DEFAULT '', port INTEGER NOT NULL DEFAULT 9096, last_sync INTEGER NOT NULL DEFAULT 0, version TEXT NOT NULL DEFAULT '') WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_usage(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_apps(device TEXT NOT NULL, app TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_browser_usage(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, day, browser, domain)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_browser_pages(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, url TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(device, day, browser, domain, page)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_browser_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, browser, domain)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_day_stats(device TEXT NOT NULL, day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS day_stats(day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_app_stats(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_slot_stats(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_res(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_sysmon(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(device, ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_afk(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_sys_events(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS remote_presence(device TEXT NOT NULL, ts INTEGER NOT NULL, client_id TEXT NOT NULL, name TEXT NOT NULL DEFAULT '', details TEXT NOT NULL DEFAULT '', state TEXT NOT NULL DEFAULT '', raw TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, ts, client_id)) WITHOUT ROWID;";
  sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE devices ADD COLUMN version TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE apps ADD COLUMN path TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_usage ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_usage ADD COLUMN url TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_timeline ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE remote_browser_usage ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE remote_browser_usage ADD COLUMN url TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE remote_browser_timeline ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
}

void import_snapshot(const P2pConfig& cfg,
                     const Peer& matched,
                     const JVal& root,
                     const std::string& remote_host,
                     long long now_sec) {
  const JVal* dev = root.get("device");
  std::string raw_name = dev ? trim(dev->str("name")) : "";
  std::string name = !raw_name.empty() ? raw_name : (!trim(matched.name).empty() ? trim(matched.name) : "Device");
  std::string plat = dev ? trim(dev->str("platform", "unknown")) : "unknown";
  if (plat.empty()) plat = "unknown";
  std::string ver = dev ? trim(dev->str("version")) : "";

  std::string sep = "/";
  std::string icon_dir = cfg.data_dir + sep + "remote_icons" + sep + safe_seg(matched.id);

  sqlite3* db = nullptr;
  if (sqlite3_open_v2(cfg.db_path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) == SQLITE_OK && db) {
    sqlite3_busy_timeout(db, 3000);
    ensure_remote_schema(db);
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK) {
      sqlite3_stmt* st = nullptr;
      if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO devices(id, name, platform, host, port, last_sync, version) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, plat.c_str(), -1, SQLITE_TRANSIENT);
        std::string h = remote_host.empty() ? matched.host : remote_host;
        sqlite3_bind_text(st, 4, h.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 5, matched.port);
        sqlite3_bind_int64(st, 6, now_sec);
        sqlite3_bind_text(st, 7, ver.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
      }

      if (const JVal* arr = root.get("usage"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_usage(device, day, app, state, ms) VALUES(?1, ?2, ?3, ?4, ?5)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 4, static_cast<int>(item.num("state")));
            sqlite3_bind_int64(st, 5, item.num("ms"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("timeline"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_timeline(device, day, slot, app, state, ms) VALUES(?1, ?2, ?3, ?4, ?5, ?6)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, static_cast<int>(item.num("slot")));
            sqlite3_bind_text(st, 4, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 5, static_cast<int>(item.num("state")));
            sqlite3_bind_int64(st, 6, item.num("ms"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("apps"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        const char* sql =
            "INSERT INTO remote_apps(device, app, name, path) VALUES(?1, ?2, ?3, ?4) "
            "ON CONFLICT(device, app) DO UPDATE SET name = excluded.name, "
            "path = CASE WHEN excluded.path != '' THEN excluded.path ELSE remote_apps.path END";
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string app_id = item.str("app");
            if (app_id.empty()) continue;
            std::string nm = item.str("name");
            std::string b64 = item.str("icon");
            std::string icon_path;
            if (!b64.empty()) {
              std::string png = b64_decode(b64);
              if (!png.empty()) {
                std::string ip = icon_dir + "/" + b64_encode(app_id, true, false) + ".png";
                if (write_file_str(ip, png)) icon_path = ip;
              }
            }
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, app_id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, nm.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, icon_path.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("browser_usage"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_browser_usage(device, day, browser, domain, ms, title, url) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), br = item.str("browser"), dom = item.str("domain");
            std::string title = clean_site_title(item.str("title"), dom);
            std::string url = item.str("url");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, br.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, dom.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 5, item.num("ms"));
            sqlite3_bind_text(st, 6, title.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 7, url.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("browser_pages"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_browser_pages(device, day, browser, domain, page, url, title, ms) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), br = item.str("browser"), dom = item.str("domain"), pg = item.str("page");
            if (pg.empty()) pg = "/";
            std::string url = item.str("url");
            std::string title = clean_site_title(item.str("title"), dom);
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, br.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, dom.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, pg.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 6, url.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 7, title.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 8, item.num("ms"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("browser_timeline"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_browser_timeline(device, day, slot, browser, domain, title, ms) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), br = item.str("browser"), dom = item.str("domain");
            std::string title = clean_site_title(item.str("title"), dom);
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, static_cast<int>(item.num("slot")));
            sqlite3_bind_text(st, 4, br.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, dom.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 6, title.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 7, item.num("ms"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("day_stats"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_day_stats(device, day, kind, n) VALUES(?1, ?2, ?3, ?4)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), kind = item.str("kind");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 4, item.num("n"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("app_stats"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_app_stats(device, day, app, kind, n) VALUES(?1, ?2, ?3, ?4, ?5)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app"), kind = item.str("kind");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 5, item.num("n"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("slot_stats"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_slot_stats(device, day, slot, app, kind, n) VALUES(?1, ?2, ?3, ?4, ?5, ?6)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app"), kind = item.str("kind");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, static_cast<int>(item.num("slot")));
            sqlite3_bind_text(st, 4, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 6, item.num("n"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("res"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_res(device, day, slot, app, cpu, ram, n, peak, ior, iow) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, static_cast<int>(item.num("slot")));
            sqlite3_bind_text(st, 4, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 5, item.num("cpu"));
            sqlite3_bind_int64(st, 6, item.num("ram"));
            sqlite3_bind_int64(st, 7, item.num("n"));
            sqlite3_bind_int64(st, 8, item.num("peak"));
            sqlite3_bind_int64(st, 9, item.num("ior"));
            sqlite3_bind_int64(st, 10, item.num("iow"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("sysmon"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_sysmon(device, ts, kind, a, b) VALUES(?1, ?2, ?3, ?4, ?5)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string kind = item.str("kind");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, item.num("ts"));
            sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 4, item.num("a"));
            sqlite3_bind_int64(st, 5, item.num("b"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("afk"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_afk(device, day, slot, app, ms) VALUES(?1, ?2, ?3, ?4, ?5)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string day = item.str("day"), app = item.str("app");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, day.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, static_cast<int>(item.num("slot")));
            sqlite3_bind_text(st, 4, app.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 5, item.num("ms"));
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("sys_events"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_sys_events(device, ts, kind, duration_ms, extra) VALUES(?1, ?2, ?3, ?4, ?5)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string kind = item.str("kind"), extra = item.str("extra");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, item.num("ts"));
            sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 4, item.num("duration_ms"));
            sqlite3_bind_text(st, 5, extra.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      if (const JVal* arr = root.get("presence"); arr && arr->kind == JVal::Arr && !arr->arr.empty()) {
        if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO remote_presence(device, ts, client_id, name, details, state, raw) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)", -1, &st, nullptr) == SQLITE_OK) {
          for (const auto& item : arr->arr) {
            if (item.kind != JVal::Obj) continue;
            std::string cid = item.str("client_id"), nm = item.str("name"), dt = item.str("details"), sv = item.str("state"), rw = item.str("raw");
            sqlite3_bind_text(st, 1, matched.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, item.num("ts"));
            sqlite3_bind_text(st, 3, cid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, nm.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, dt.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 6, sv.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 7, rw.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_reset(st);
          }
          sqlite3_finalize(st);
        }
      }

      sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
      sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
    }
    sqlite3_close(db);
  }

  std::lock_guard<std::mutex> lock(p2p_peers_mtx());
  auto list = load_peers(cfg.data_dir);
  for (auto& p : list) {
    if (p.id == matched.id) {
      p.name = name;
      p.platform = plat;
      if (!remote_host.empty()) p.host = remote_host;
      p.last_sync = now_sec;
      if (!ver.empty()) p.version = ver;
      if (const JVal* si = root.get("sync_interval"); si && si->kind == JVal::Obj) {
        long long its = si->num("ts", 0);
        int imin = static_cast<int>(si->num("min", 60));
        if (its > p.interval_ts && imin >= 15 && imin <= 1440) {
          p.interval_ts = its;
          p.interval_min = imin;
        }
      }
      break;
    }
  }
  save_peers(cfg.data_dir, list);
}

std::string export_snapshot(const P2pConfig& cfg) {
  std::string out = "{\"device\":{\"id\":";
  append_json_str(out, device_id(cfg.data_dir));
  out += ",\"name\":";
  append_json_str(out, device_name(cfg));
  out += ",\"platform\":";
  append_json_str(out, cfg.platform);
  out += ",\"version\":";
  append_json_str(out, cfg.version);
  out.push_back('}');

  std::string u_arr = "[", t_arr = "[", a_arr = "[", b_arr = "[", bp_arr = "[", bt_arr = "[",
              ds_arr = "[", as_arr = "[", ss_arr = "[", r_arr = "[", sm_arr = "[",
              afk_arr = "[", se_arr = "[", pr_arr = "[";

  sqlite3* db = nullptr;
  if (path_exists(cfg.db_path) &&
      sqlite3_open_v2(cfg.db_path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr) == SQLITE_OK &&
      db) {
    sqlite3_busy_timeout(db, 3000);
    sqlite3_stmt* st = nullptr;

    if (sqlite3_prepare_v2(db, "SELECT day, app, state, ms FROM usage", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) u_arr.push_back(',');
        first = false;
        u_arr += "{\"day\":";
        append_json_str(u_arr, col_text(st, 0));
        u_arr += ",\"app\":";
        append_json_str(u_arr, col_text(st, 1));
        u_arr += ",\"state\":" + std::to_string(sqlite3_column_int64(st, 2));
        u_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 3)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, slot, app, state, ms FROM timeline", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) t_arr.push_back(',');
        first = false;
        t_arr += "{\"day\":";
        append_json_str(t_arr, col_text(st, 0));
        t_arr += ",\"slot\":" + std::to_string(sqlite3_column_int64(st, 1));
        t_arr += ",\"app\":";
        append_json_str(t_arr, col_text(st, 2));
        t_arr += ",\"state\":" + std::to_string(sqlite3_column_int64(st, 3));
        t_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 4)) + "}";
      }
      sqlite3_finalize(st);
    }

    const char* apps_sql =
        "SELECT a.app, a.name, a.path, COALESCE(u.ms, 0) AS total_ms "
        "FROM apps a LEFT JOIN (SELECT app, SUM(ms) AS ms FROM usage GROUP BY app) u ON u.app = a.app "
        "ORDER BY total_ms DESC";
    if (sqlite3_prepare_v2(db, apps_sql, -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      std::size_t icon_budget = 0;
      int icon_count = 0;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) a_arr.push_back(',');
        first = false;
        std::string app = col_text(st, 0);
        std::string nm = col_text(st, 1);
        std::string p = col_text(st, 2);
        a_arr += "{\"app\":";
        append_json_str(a_arr, app);
        a_arr += ",\"name\":";
        append_json_str(a_arr, nm);
        if (!p.empty() && icon_count < 180 && icon_budget < 2000000) {
          std::string lp = lower_ascii(p);
          std::string png;
          if (lp.size() >= 4 && lp.compare(lp.size() - 4, 4, ".png") == 0) {
            read_file_str(p, png);
          } else {
            read_file_str(cfg.data_dir + "/icon_cache/" + b64_encode(app, true, false) + ".png", png);
          }
          if (!png.empty() && png.size() <= 65536 && icon_budget + png.size() <= 2000000) {
            a_arr += ",\"icon\":";
            append_json_str(a_arr, b64_encode(png, false, true));
            icon_budget += png.size();
            ++icon_count;
          }
        }
        a_arr.push_back('}');
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, browser, domain, ms, title, url FROM browser_usage", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) b_arr.push_back(',');
        first = false;
        b_arr += "{\"day\":";
        append_json_str(b_arr, col_text(st, 0));
        b_arr += ",\"browser\":";
        append_json_str(b_arr, col_text(st, 1));
        b_arr += ",\"domain\":";
        append_json_str(b_arr, col_text(st, 2));
        b_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 3));
        b_arr += ",\"title\":";
        append_json_str(b_arr, col_text(st, 4));
        b_arr += ",\"url\":";
        append_json_str(b_arr, col_text(st, 5));
        b_arr.push_back('}');
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, browser, domain, page, url, title, ms FROM browser_pages", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) bp_arr.push_back(',');
        first = false;
        bp_arr += "{\"day\":";
        append_json_str(bp_arr, col_text(st, 0));
        bp_arr += ",\"browser\":";
        append_json_str(bp_arr, col_text(st, 1));
        bp_arr += ",\"domain\":";
        append_json_str(bp_arr, col_text(st, 2));
        bp_arr += ",\"page\":";
        append_json_str(bp_arr, col_text(st, 3));
        bp_arr += ",\"url\":";
        append_json_str(bp_arr, col_text(st, 4));
        bp_arr += ",\"title\":";
        append_json_str(bp_arr, col_text(st, 5));
        bp_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 6)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, slot, browser, domain, title, ms FROM browser_timeline", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) bt_arr.push_back(',');
        first = false;
        bt_arr += "{\"day\":";
        append_json_str(bt_arr, col_text(st, 0));
        bt_arr += ",\"slot\":" + std::to_string(sqlite3_column_int64(st, 1));
        bt_arr += ",\"browser\":";
        append_json_str(bt_arr, col_text(st, 2));
        bt_arr += ",\"domain\":";
        append_json_str(bt_arr, col_text(st, 3));
        bt_arr += ",\"title\":";
        append_json_str(bt_arr, col_text(st, 4));
        bt_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 5)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, kind, n FROM day_stats", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) ds_arr.push_back(',');
        first = false;
        ds_arr += "{\"day\":";
        append_json_str(ds_arr, col_text(st, 0));
        ds_arr += ",\"kind\":";
        append_json_str(ds_arr, col_text(st, 1));
        ds_arr += ",\"n\":" + std::to_string(sqlite3_column_int64(st, 2)) + "}";
      }
      sqlite3_finalize(st);
    }

    bool has_opens = false;
    bool as_first = true;
    if (sqlite3_prepare_v2(db, "SELECT day, app, kind, n FROM app_stats", -1, &st, nullptr) == SQLITE_OK) {
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!as_first) as_arr.push_back(',');
        as_first = false;
        std::string kind = col_text(st, 2);
        if (kind == "opens") has_opens = true;
        as_arr += "{\"day\":";
        append_json_str(as_arr, col_text(st, 0));
        as_arr += ",\"app\":";
        append_json_str(as_arr, col_text(st, 1));
        as_arr += ",\"kind\":";
        append_json_str(as_arr, kind);
        as_arr += ",\"n\":" + std::to_string(sqlite3_column_int64(st, 3)) + "}";
      }
      sqlite3_finalize(st);
    }

    bool has_slot_opens = false;
    bool ss_first = true;
    if (sqlite3_prepare_v2(db, "SELECT day, slot, app, kind, n FROM slot_stats", -1, &st, nullptr) == SQLITE_OK) {
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!ss_first) ss_arr.push_back(',');
        ss_first = false;
        std::string kind = col_text(st, 3);
        if (kind == "opens") has_slot_opens = true;
        ss_arr += "{\"day\":";
        append_json_str(ss_arr, col_text(st, 0));
        ss_arr += ",\"slot\":" + std::to_string(sqlite3_column_int64(st, 1));
        ss_arr += ",\"app\":";
        append_json_str(ss_arr, col_text(st, 2));
        ss_arr += ",\"kind\":";
        append_json_str(ss_arr, kind);
        ss_arr += ",\"n\":" + std::to_string(sqlite3_column_int64(st, 4)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (!has_opens || !has_slot_opens) {
      if (sqlite3_prepare_v2(db, "SELECT app, start FROM sessions WHERE state = 0", -1, &st, nullptr) == SQLITE_OK) {
        std::map<std::pair<std::string, std::string>, long long> sess_opens;
        std::map<std::pair<std::string, std::pair<int, std::string>>, long long> sess_slot_opens;
        while (sqlite3_step(st) == SQLITE_ROW) {
          std::string app = col_text(st, 0);
          std::time_t start_ts = static_cast<std::time_t>(sqlite3_column_int64(st, 1));
          std::tm tm_v{};
#if defined(_WIN32)
          localtime_s(&tm_v, &start_ts);
#else
          localtime_r(&start_ts, &tm_v);
#endif
          char dbuf[48];
          std::snprintf(dbuf, sizeof(dbuf), "%04d-%02d-%02d", tm_v.tm_year + 1900, tm_v.tm_mon + 1, tm_v.tm_mday);
          std::string dk = dbuf;
          int sec_of_day = tm_v.tm_hour * 3600 + tm_v.tm_min * 60 + tm_v.tm_sec;
          int sl = std::max(0, std::min(287, sec_of_day / 300));
          if (!has_opens) sess_opens[{dk, app}] += 1;
          if (!has_slot_opens) sess_slot_opens[{dk, {sl, app}}] += 1;
        }
        sqlite3_finalize(st);
        if (!has_opens) {
          for (const auto& kv : sess_opens) {
            if (!as_first) as_arr.push_back(',');
            as_first = false;
            as_arr += "{\"day\":";
            append_json_str(as_arr, kv.first.first);
            as_arr += ",\"app\":";
            append_json_str(as_arr, kv.first.second);
            as_arr += ",\"kind\":\"opens\",\"n\":" + std::to_string(kv.second) + "}";
          }
        }
        if (!has_slot_opens) {
          for (const auto& kv : sess_slot_opens) {
            if (!ss_first) ss_arr.push_back(',');
            ss_first = false;
            ss_arr += "{\"day\":";
            append_json_str(ss_arr, kv.first.first);
            ss_arr += ",\"slot\":" + std::to_string(kv.first.second.first);
            ss_arr += ",\"app\":";
            append_json_str(ss_arr, kv.first.second.second);
            ss_arr += ",\"kind\":\"opens\",\"n\":" + std::to_string(kv.second) + "}";
          }
        }
      }
    }

    if (sqlite3_prepare_v2(db, "SELECT day, slot, app, cpu, ram, n, peak, ior, iow FROM res", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) r_arr.push_back(',');
        first = false;
        r_arr += "{\"day\":";
        append_json_str(r_arr, col_text(st, 0));
        r_arr += ",\"slot\":" + std::to_string(sqlite3_column_int64(st, 1));
        r_arr += ",\"app\":";
        append_json_str(r_arr, col_text(st, 2));
        r_arr += ",\"cpu\":" + std::to_string(sqlite3_column_int64(st, 3));
        r_arr += ",\"ram\":" + std::to_string(sqlite3_column_int64(st, 4));
        r_arr += ",\"n\":" + std::to_string(sqlite3_column_int64(st, 5));
        r_arr += ",\"peak\":" + std::to_string(sqlite3_column_int64(st, 6));
        r_arr += ",\"ior\":" + std::to_string(sqlite3_column_int64(st, 7));
        r_arr += ",\"iow\":" + std::to_string(sqlite3_column_int64(st, 8)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT ts, kind, a, b FROM sysmon", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) sm_arr.push_back(',');
        first = false;
        sm_arr += "{\"ts\":" + std::to_string(sqlite3_column_int64(st, 0));
        sm_arr += ",\"kind\":";
        append_json_str(sm_arr, col_text(st, 1));
        sm_arr += ",\"a\":" + std::to_string(sqlite3_column_int64(st, 2));
        sm_arr += ",\"b\":" + std::to_string(sqlite3_column_int64(st, 3)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT day, slot, app, ms FROM afk", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) afk_arr.push_back(',');
        first = false;
        afk_arr += "{\"day\":";
        append_json_str(afk_arr, col_text(st, 0));
        afk_arr += ",\"slot\":" + std::to_string(sqlite3_column_int64(st, 1));
        afk_arr += ",\"app\":";
        append_json_str(afk_arr, col_text(st, 2));
        afk_arr += ",\"ms\":" + std::to_string(sqlite3_column_int64(st, 3)) + "}";
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT ts, kind, duration_ms, extra FROM sys_events", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) se_arr.push_back(',');
        first = false;
        se_arr += "{\"ts\":" + std::to_string(sqlite3_column_int64(st, 0));
        se_arr += ",\"kind\":";
        append_json_str(se_arr, col_text(st, 1));
        se_arr += ",\"duration_ms\":" + std::to_string(sqlite3_column_int64(st, 2));
        se_arr += ",\"extra\":";
        append_json_str(se_arr, col_text(st, 3));
        se_arr.push_back('}');
      }
      sqlite3_finalize(st);
    }

    if (sqlite3_prepare_v2(db, "SELECT ts, client_id, name, details, state, raw FROM presence", -1, &st, nullptr) == SQLITE_OK) {
      bool first = true;
      while (sqlite3_step(st) == SQLITE_ROW) {
        if (!first) pr_arr.push_back(',');
        first = false;
        pr_arr += "{\"ts\":" + std::to_string(sqlite3_column_int64(st, 0));
        pr_arr += ",\"client_id\":";
        append_json_str(pr_arr, col_text(st, 1));
        pr_arr += ",\"name\":";
        append_json_str(pr_arr, col_text(st, 2));
        pr_arr += ",\"details\":";
        append_json_str(pr_arr, col_text(st, 3));
        pr_arr += ",\"state\":";
        append_json_str(pr_arr, col_text(st, 4));
        pr_arr += ",\"raw\":";
        append_json_str(pr_arr, col_text(st, 5));
        pr_arr.push_back('}');
      }
      sqlite3_finalize(st);
    }

    sqlite3_close(db);
  }

  out += ",\"usage\":" + u_arr + "]";
  out += ",\"timeline\":" + t_arr + "]";
  out += ",\"apps\":" + a_arr + "]";
  out += ",\"browser_usage\":" + b_arr + "]";
  out += ",\"browser_pages\":" + bp_arr + "]";
  out += ",\"browser_timeline\":" + bt_arr + "]";
  out += ",\"day_stats\":" + ds_arr + "]";
  out += ",\"app_stats\":" + as_arr + "]";
  out += ",\"slot_stats\":" + ss_arr + "]";
  out += ",\"res\":" + r_arr + "]";
  out += ",\"sysmon\":" + sm_arr + "]";
  out += ",\"afk\":" + afk_arr + "]";
  out += ",\"sys_events\":" + se_arr + "]";
  out += ",\"presence\":" + pr_arr + "]";
  out.push_back('}');
  return out;
}

}

bool p2p_ui_alive(const std::string& data_dir, long long now_sec) {
  long long now = now_sec > 0 ? now_sec : static_cast<long long>(std::time(nullptr));
  std::string t = read_trimmed(data_dir + "/p2p_ui");
  if (t.empty()) return false;
  long long v = std::strtoll(t.c_str(), nullptr, 10);
  return v > 0 && now >= v && (now - v) <= 12;
}

bool p2p_should_run(const std::string& data_dir, long long now_sec, bool check_ui_beat) {
  if (!path_exists(data_dir + "/consent")) return false;
  bool want = path_exists(data_dir + "/p2p");
  if (!want) want = !load_peers(data_dir).empty();
  if (!want) return false;
  return !check_ui_beat || !p2p_ui_alive(data_dir, now_sec);
}

std::string p2p_http_response(int status, const std::string& json_body) {
  const char* reason = "OK";
  if (status == 400) reason = "Bad Request";
  else if (status == 401) reason = "Unauthorized";
  else if (status == 403) reason = "Forbidden";
  else if (status == 404) reason = "Not Found";
  std::ostringstream o;
  o << "HTTP/1.1 " << status << ' ' << reason
    << "\r\nContent-Type: application/json; charset=utf-8"
    << "\r\nContent-Length: " << json_body.size()
    << "\r\nConnection: close\r\n\r\n"
    << json_body;
  return o.str();
}

static bool match_peer(const P2pConfig& cfg, const std::string& auth_header, Peer* out) {
  std::string token;
  if (auth_header.size() > 7) {
    std::string prefix = lower_ascii(auth_header.substr(0, 7));
    if (prefix == "bearer ") token = trim(auth_header.substr(7));
  }
  if (token.empty()) return false;
  std::lock_guard<std::mutex> lock(p2p_peers_mtx());
  for (const auto& p : load_peers(cfg.data_dir)) {
    if (p.token == token) {
      if (out) *out = p;
      return true;
    }
  }
  return false;
}

bool p2p_authorized(const P2pConfig& cfg, const std::string& auth_header) {
  return match_peer(cfg, auth_header, nullptr);
}

P2pReply handle_p2p_request(const P2pConfig& cfg,
                            const std::string& method,
                            const std::string& path,
                            const std::string& auth_header,
                            const std::string& remote_host,
                            const std::string& req_body,
                            long long now_sec) {
  long long now = now_sec > 0 ? now_sec : static_cast<long long>(std::time(nullptr));
  if (method == "GET" && path == "/p2p/hello") {
    std::string body = "{\"id\":";
    append_json_str(body, device_id(cfg.data_dir));
    body += ",\"name\":";
    append_json_str(body, device_name(cfg));
    body += ",\"platform\":";
    append_json_str(body, cfg.platform);
    body += ",\"version\":";
    append_json_str(body, cfg.version);
    body.push_back('}');
    return {200, std::move(body)};
  }

  if (method == "POST" && path == "/p2p/pair") {
    return {403, "{\"error\":\"open_wolium_to_pair\"}"};
  }

  if (method == "POST" && (path == "/p2p/sync" || path == "/p2p/update")) {
    Peer matched;
    if (!match_peer(cfg, auth_header, &matched)) return {401, "{\"error\":\"unauthorized\"}"};

    if (path == "/p2p/sync") {
      JVal body;
      if (!req_body.empty()) {
        if (!JParser(req_body).parse(body) || body.kind != JVal::Obj) {
          return {400, "{\"error\":\"bad_request\"}"};
        }
        import_snapshot(cfg, matched, body, remote_host, now);
      }
      std::string snap = export_snapshot(cfg);
      {
        std::lock_guard<std::mutex> lock(p2p_peers_mtx());
        for (const auto& p : load_peers(cfg.data_dir)) {
          if (p.id == matched.id && !snap.empty() && snap.back() == '}') {
            snap.pop_back();
            snap += ",\"sync_interval\":{\"min\":" + std::to_string(p.interval_min) + ",\"ts\":" + std::to_string(p.interval_ts) + "}}";
            break;
          }
        }
      }
      return {200, snap};
    }

    if (cfg.store_build) return {200, "{\"status\":\"store\"}"};
    if (path_exists(cfg.data_dir + "/noupdates")) return {200, "{\"status\":\"disabled\"}"};
    if (cfg.update_trigger) return {200, cfg.update_trigger()};
    return {200, "{\"status\":\"disabled\"}"};
  }

  if (method == "POST" && path == "/p2p/event") {
    Peer matched;
    if (!match_peer(cfg, auth_header, &matched)) return {401, "{\"error\":\"unauthorized\"}"};
    JVal body;
    if (req_body.empty() || req_body.size() > 4096 || !JParser(req_body).parse(body) || body.kind != JVal::Obj) {
      return {400, "{\"error\":\"bad_request\"}"};
    }
    const JVal* type = body.get("type");
    if (type && type->kind == JVal::Str && type->s == "battery_low") {
      auto clean = [](std::string v) {
        std::string out;
        for (char c : v) out += (c == '\r' || c == '\n') ? ' ' : c;
        return trim(out.size() > 160 ? out.substr(0, 160) : out);
      };
      const JVal* pct = body.get("pct");
      long long level = pct && pct->kind == JVal::Num ? pct->n : -1;
      const JVal* t = body.get("title");
      const JVal* x = body.get("text");
      std::string name = trim(matched.name).empty() ? std::string("Device") : trim(matched.name);
      std::string title = t && t->kind == JVal::Str && !clean(t->s).empty() ? clean(t->s) : name;
      std::string text = x && x->kind == JVal::Str && !clean(x->s).empty() ? clean(x->s) : (level >= 0 && level <= 100 ? std::to_string(level) + "%" : std::string("Low battery"));
      write_file_str(cfg.data_dir + "/phonenotice", title + "\n" + text);
    }
    return {200, "{\"ok\":true}"};
  }

  return {404, "{\"error\":\"not_found\"}"};
}

}
