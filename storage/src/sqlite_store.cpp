#include "tw/sqlite_store.hpp"
#include "sqlite3.h"

namespace tw {
namespace {

bool exec(sqlite3* db, const char* sql, std::string* error) {
  char* msg = nullptr;
  int rc = sqlite3_exec(db, sql, nullptr, nullptr, &msg);
  if (rc != SQLITE_OK) {
    if (error) *error = msg ? msg : "sqlite error";
    sqlite3_free(msg);
    return false;
  }
  return true;
}

std::string column_text(sqlite3_stmt* st, int col) {
  const unsigned char* p = sqlite3_column_text(st, col);
  return p ? reinterpret_cast<const char*>(p) : std::string();
}

std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool is_bad_browser_title(const std::string& title, const std::string& domain) {
  if (title.empty()) return true;
  std::string lt = lower_ascii(title);
  std::string ld = lower_ascii(domain);
  std::string bare_d = ld.rfind("www.", 0) == 0 ? ld.substr(4) : ld;
  auto starts = [&](const std::string& p) { return lt.rfind(p, 0) == 0; };
  if (lt == ld || lt == "www." + ld || lt == bare_d ||
      starts("http://") || starts("https://") || starts("file://") ||
      starts("about:") || starts("chrome:") || starts("chrome-extension:") ||
      starts("edge:") || starts("opera:") || starts("brave:") ||
      starts("vivaldi:") || starts("moz-extension:") ||
      starts(ld + "/") || starts("www." + ld + "/") || starts(bare_d + "/") ||
      starts(ld + ":") || starts("www." + ld + ":")) {
    return true;
  }
  if (lt.find(' ') == std::string::npos) {
    std::size_t sl = lt.find('/');
    if (sl != std::string::npos && lt.find('.') < sl) return true;
  }
  return false;
}

std::string utf8_cut(const std::string& s, std::size_t max_bytes) {
  if (s.size() <= max_bytes) return s;
  std::size_t cut = max_bytes;
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
  return s.substr(0, cut);
}

std::string normalize_browser_page(const std::string& url) {
  if (url.empty()) return "/";
  std::string s = url;
  std::size_t hash = s.find('#');
  if (hash != std::string::npos) s.resize(hash);
  std::string ls = lower_ascii(s);
  std::size_t pos = 0;
  if (ls.rfind("https://", 0) == 0) pos = 8;
  else if (ls.rfind("http://", 0) == 0) pos = 7;
  if (pos > 0) {
    std::size_t sl = s.find('/', pos);
    std::size_t qm = s.find('?', pos);
    if (sl != std::string::npos && (qm == std::string::npos || sl < qm)) {
      s = s.substr(sl);
    } else if (qm != std::string::npos) {
      s = "/" + s.substr(qm);
    } else {
      s = "/";
    }
  } else if (s.empty() || s[0] != '/') {
    return "/";
  }
  while (s.size() > 1 && s[0] == '/' && s[1] == '/') s.erase(s.begin());
  if (s.empty()) return "/";
  return utf8_cut(s, 512);
}

}

SqliteStore::SqliteStore(sqlite3* db) : db_(db) {}

SqliteStore::~SqliteStore() {
  if (db_) sqlite3_close(db_);
}

std::unique_ptr<SqliteStore> SqliteStore::open(const std::string& utf8_path, std::string* error) {
  sqlite3* db = nullptr;
  int rc = sqlite3_open_v2(utf8_path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
  if (rc != SQLITE_OK) {
    if (error) *error = db ? sqlite3_errmsg(db) : "out of memory";
    if (db) sqlite3_close(db);
    return nullptr;
  }
  sqlite3_busy_timeout(db, 3000);

  const char* schema =
      "PRAGMA journal_mode=WAL;"
      "PRAGMA synchronous=NORMAL;"
      "PRAGMA temp_store=MEMORY;"
      "PRAGMA mmap_size=67108864;"
      "CREATE TABLE IF NOT EXISTS usage("
      "day TEXT NOT NULL,"
      "app TEXT NOT NULL,"
      "state INTEGER NOT NULL,"
      "ms INTEGER NOT NULL,"
      "PRIMARY KEY(day, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app, state)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sessions(app TEXT NOT NULL, start INTEGER NOT NULL, stop INTEGER NOT NULL, state INTEGER NOT NULL, PRIMARY KEY(app, start)) WITHOUT ROWID;"
      "CREATE INDEX IF NOT EXISTS sessions_start ON sessions(start);"
      "CREATE TABLE IF NOT EXISTS presence(ts INTEGER NOT NULL, client_id TEXT NOT NULL, name TEXT NOT NULL, details TEXT NOT NULL, state TEXT NOT NULL, started INTEGER NOT NULL, raw TEXT NOT NULL DEFAULT '');"
      "CREATE TABLE IF NOT EXISTS res(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS afk(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS app_stats(day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS slot_stats(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, slot, app, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sysmon(ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS sys_events(ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(ts, kind)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS apps(app TEXT PRIMARY KEY, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '') WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_usage(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(day, browser, domain)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_pages(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, url TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, browser, domain, page)) WITHOUT ROWID;"
      "CREATE TABLE IF NOT EXISTS browser_timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, slot, browser, domain)) WITHOUT ROWID;";
  if (!exec(db, schema, error)) {
    sqlite3_close(db);
    return nullptr;
  }
  sqlite3_exec(db, "ALTER TABLE presence ADD COLUMN raw TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE apps ADD COLUMN path TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_usage ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_usage ADD COLUMN url TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "ALTER TABLE browser_timeline ADD COLUMN title TEXT NOT NULL DEFAULT ''", nullptr, nullptr, nullptr);
  sqlite3_exec(
      db,
      "UPDATE browser_usage SET title = '' WHERE title != '' AND ("
      "lower(title) LIKE 'http://%' OR lower(title) LIKE 'https://%' OR lower(title) LIKE 'about:%' OR lower(title) LIKE 'file://%' OR "
      "lower(title) LIKE 'chrome:%' OR lower(title) LIKE 'edge:%' OR lower(title) LIKE 'opera:%' OR "
      "lower(title) = lower(domain) OR lower(title) = 'www.' || lower(domain) OR "
      "lower(title) LIKE lower(domain) || '/%' OR lower(title) LIKE 'www.' || lower(domain) || '/%' OR "
      "(instr(title, ' ') = 0 AND instr(title, '/') > 0 AND instr(title, '.') > 0 AND instr(title, '.') < instr(title, '/')))",
      nullptr, nullptr, nullptr);
  sqlite3_exec(
      db,
      "UPDATE browser_timeline SET title = '' WHERE title != '' AND ("
      "lower(title) LIKE 'http://%' OR lower(title) LIKE 'https://%' OR lower(title) LIKE 'about:%' OR lower(title) LIKE 'file://%' OR "
      "lower(title) LIKE 'chrome:%' OR lower(title) LIKE 'edge:%' OR lower(title) LIKE 'opera:%' OR "
      "lower(title) = lower(domain) OR lower(title) = 'www.' || lower(domain) OR "
      "lower(title) LIKE lower(domain) || '/%' OR lower(title) LIKE 'www.' || lower(domain) || '/%' OR "
      "(instr(title, ' ') = 0 AND instr(title, '/') > 0 AND instr(title, '.') > 0 AND instr(title, '.') < instr(title, '/')))",
      nullptr, nullptr, nullptr);
  return std::unique_ptr<SqliteStore>(new SqliteStore(db));
}

bool SqliteStore::add(const std::string& day, const std::vector<Interval>& intervals) {
  if (intervals.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);

  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;

  const char* sql =
      "INSERT INTO usage(day, app, state, ms) VALUES(?1, ?2, ?3, ?4) "
      "ON CONFLICT(day, app, state) DO UPDATE SET ms = ms + excluded.ms";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }

  bool ok = true;
  for (const auto& iv : intervals) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, iv.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, static_cast<int>(iv.state));
    sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(iv.ms.count()));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);

  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

bool SqliteStore::add_timeline(const std::string& day, const std::vector<SlotEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "INSERT INTO timeline(day, slot, app, state, ms) VALUES(?1, ?2, ?3, ?4, ?5) "
      "ON CONFLICT(day, slot, app, state) DO UPDATE SET ms = ms + excluded.ms";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, e.slot);
    sqlite3_bind_text(st, 3, e.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 4, e.state);
    sqlite3_bind_int64(st, 5, static_cast<sqlite3_int64>(e.ms));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

bool SqliteStore::add_afk(const std::string& day, const std::vector<SlotEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql = "INSERT INTO afk(day, slot, app, ms) VALUES(?1, ?2, ?3, ?4) ON CONFLICT(day, slot, app) DO UPDATE SET ms = ms + excluded.ms";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, e.slot);
    sqlite3_bind_text(st, 3, e.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(e.ms));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, ok ? "COMMIT" : "ROLLBACK", &last_error_) && ok;
}

bool SqliteStore::add_app_stats(const std::string& day, const std::vector<AppStatEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql = "INSERT INTO app_stats(day, app, kind, n) VALUES(?1, ?2, ?3, ?4) ON CONFLICT(day, app, kind) DO UPDATE SET n = n + excluded.n";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, e.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, e.kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(e.n));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, ok ? "COMMIT" : "ROLLBACK", &last_error_) && ok;
}

bool SqliteStore::add_slot_stats(const std::string& day, const std::vector<SlotStatEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql = "INSERT INTO slot_stats(day, slot, app, kind, n) VALUES(?1, ?2, ?3, ?4, ?5) ON CONFLICT(day, slot, app, kind) DO UPDATE SET n = n + excluded.n";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, e.slot);
    sqlite3_bind_text(st, 3, e.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, e.kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, static_cast<sqlite3_int64>(e.n));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, ok ? "COMMIT" : "ROLLBACK", &last_error_) && ok;
}

bool SqliteStore::add_resources(const std::string& day, const std::vector<ResEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "INSERT INTO res(day, slot, app, cpu, ram, n, peak, ior, iow) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9) "
      "ON CONFLICT(day, slot, app) DO UPDATE SET cpu = cpu + excluded.cpu, ram = ram + excluded.ram, n = n + excluded.n, "
      "peak = MAX(peak, excluded.peak), ior = ior + excluded.ior, iow = iow + excluded.iow";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, e.slot);
    sqlite3_bind_text(st, 3, e.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(e.cpu_ms));
    sqlite3_bind_int64(st, 5, static_cast<sqlite3_int64>(e.ram_sum_kb));
    sqlite3_bind_int64(st, 6, static_cast<sqlite3_int64>(e.ram_n));
    sqlite3_bind_int64(st, 7, static_cast<sqlite3_int64>(e.peak_kb));
    sqlite3_bind_int64(st, 8, static_cast<sqlite3_int64>(e.io_read));
    sqlite3_bind_int64(st, 9, static_cast<sqlite3_int64>(e.io_write));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

bool SqliteStore::add_system(const std::vector<SysEntry>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql = "INSERT OR REPLACE INTO sysmon(ts, kind, a, b) VALUES(?1, ?2, ?3, ?4)";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>(e.ts));
    sqlite3_bind_text(st, 2, e.kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, static_cast<sqlite3_int64>(e.a));
    sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(e.b));
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

bool SqliteStore::add_sys_events(const std::vector<SysEvent>& entries) {
  if (entries.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "INSERT INTO sys_events(ts, kind, duration_ms, extra) VALUES(?1, ?2, ?3, ?4) "
      "ON CONFLICT(ts, kind) DO UPDATE SET "
      "duration_ms = CASE WHEN excluded.duration_ms > sys_events.duration_ms THEN excluded.duration_ms ELSE sys_events.duration_ms END, "
      "extra = CASE WHEN excluded.extra != '' THEN excluded.extra ELSE sys_events.extra END";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  bool ok = true;
  for (const auto& e : entries) {
    sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>(e.ts));
    sqlite3_bind_text(st, 2, e.kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, static_cast<sqlite3_int64>(e.duration_ms));
    sqlite3_bind_text(st, 4, e.extra.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
      break;
    }
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

std::vector<SysEvent> SqliteStore::load_sys_events(long long from_ts, long long to_ts) {
  std::vector<SysEvent> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT ts, kind, duration_ms, extra FROM sys_events WHERE ts >= ?1 AND ts <= ?2 ORDER BY ts", -1, &st, nullptr) != SQLITE_OK) {
    return out;
  }
  sqlite3_bind_int64(st, 1, from_ts);
  sqlite3_bind_int64(st, 2, to_ts);
  while (sqlite3_step(st) == SQLITE_ROW) {
    out.push_back({sqlite3_column_int64(st, 0), column_text(st, 1), sqlite3_column_int64(st, 2), column_text(st, 3)});
  }
  sqlite3_finalize(st);
  return out;
}

bool SqliteStore::set_names(const std::vector<AppMeta>& names) {
  if (names.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "INSERT INTO apps(app, name, path) VALUES(?1, ?2, ?3) "
      "ON CONFLICT(app) DO UPDATE SET name = excluded.name, path = excluded.path";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  for (const auto& m : names) {
    sqlite3_bind_text(st, 1, m.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, m.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, m.path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, "COMMIT", &last_error_);
}

bool SqliteStore::add_sessions(const std::vector<SessionRec>& sessions) {
  if (sessions.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "INSERT INTO sessions(app, start, stop, state) VALUES(?1, ?2, ?3, ?4) "
      "ON CONFLICT(app, start) DO UPDATE SET stop = excluded.stop, state = excluded.state";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  for (const auto& r : sessions) {
    sqlite3_bind_text(st, 1, r.app.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, r.start);
    sqlite3_bind_int64(st, 3, r.stop);
    sqlite3_bind_int(st, 4, r.state);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, "COMMIT", &last_error_);
}

std::vector<SessionRec> SqliteStore::load_sessions(long long from, long long to) {
  std::vector<SessionRec> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT app, state, start, stop FROM sessions WHERE stop >= ?1 AND start <= ?2 ORDER BY start", -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int64(st, 1, from);
  sqlite3_bind_int64(st, 2, to);
  while (sqlite3_step(st) == SQLITE_ROW) {
    const unsigned char* t = sqlite3_column_text(st, 0);
    out.push_back({t ? reinterpret_cast<const char*>(t) : "", sqlite3_column_int(st, 1), sqlite3_column_int64(st, 2), sqlite3_column_int64(st, 3)});
  }
  sqlite3_finalize(st);
  return out;
}

bool SqliteStore::add_presence(std::int64_t ts, const std::vector<Presence>& items) {
  if (items.empty()) return true;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  sqlite3_stmt* st = nullptr;
  const char* sql = "INSERT INTO presence(ts, client_id, name, details, state, started, raw) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  for (const auto& p : items) {
    sqlite3_bind_int64(st, 1, ts);
    sqlite3_bind_text(st, 2, p.client_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, p.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, p.details.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, p.state.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, p.started);
    sqlite3_bind_text(st, 7, p.raw.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  return exec(db_, "COMMIT", &last_error_);
}

std::vector<Presence> SqliteStore::load_presence(std::int64_t from_ts, std::int64_t to_ts) {
  std::vector<Presence> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  const char* sql = "SELECT client_id, name, details, state, started, raw FROM presence WHERE ts >= ?1 AND ts <= ?2 ORDER BY ts";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int64(st, 1, from_ts);
  sqlite3_bind_int64(st, 2, to_ts);
  auto text = [&](int c) {
    const unsigned char* t = sqlite3_column_text(st, c);
    return std::string(t ? reinterpret_cast<const char*>(t) : "");
  };
  while (sqlite3_step(st) == SQLITE_ROW) out.push_back({text(0), text(1), text(2), text(3), sqlite3_column_int64(st, 4), text(5)});
  sqlite3_finalize(st);
  return out;
}

std::vector<Interval> SqliteStore::load_day(const std::string& day) {
  std::vector<Interval> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT app, state, ms FROM usage WHERE day = ?1", -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return out;
  }
  sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
  while (sqlite3_step(st) == SQLITE_ROW) {
    int state = sqlite3_column_int(st, 1);
    if (state < 0 || state >= kStateCount) continue;
    out.push_back({column_text(st, 0), static_cast<State>(state), Duration(sqlite3_column_int64(st, 2))});
  }
  sqlite3_finalize(st);
  return out;
}

std::vector<std::string> SqliteStore::days(int limit) {
  std::vector<std::string> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT DISTINCT day FROM usage ORDER BY day DESC LIMIT ?1", -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    return out;
  }
  sqlite3_bind_int(st, 1, limit);
  while (sqlite3_step(st) == SQLITE_ROW) out.push_back(column_text(st, 0));
  sqlite3_finalize(st);
  return out;
}

std::string SqliteStore::last_error() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return last_error_;
}

}

namespace tw {

std::vector<UsageRow> SqliteStore::usage(const std::string& from_day, const std::string& to_day) {
  std::vector<UsageRow> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  const char* sql = "SELECT u.day, u.app, COALESCE(a.name, ''), u.state, u.ms FROM usage u LEFT JOIN apps a ON a.app = u.app WHERE u.day >= ?1 AND u.day <= ?2";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_text(st, 1, from_day.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, to_day.c_str(), -1, SQLITE_TRANSIENT);
  while (sqlite3_step(st) == SQLITE_ROW) out.push_back({column_text(st, 0), column_text(st, 1), column_text(st, 2), sqlite3_column_int(st, 3), sqlite3_column_int64(st, 4)});
  sqlite3_finalize(st);
  return out;
}

std::vector<SessionRow> SqliteStore::sessions(long long from, long long to, int limit) {
  std::vector<SessionRow> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "SELECT s.app, COALESCE(a.name, ''), s.state, s.start, s.stop FROM sessions s LEFT JOIN apps a ON a.app = s.app "
      "WHERE s.start >= ?1 AND s.start <= ?2 ORDER BY s.start DESC LIMIT ?3";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_int64(st, 1, from);
  sqlite3_bind_int64(st, 2, to);
  sqlite3_bind_int(st, 3, limit);
  while (sqlite3_step(st) == SQLITE_ROW) out.push_back({column_text(st, 0), column_text(st, 1), sqlite3_column_int(st, 2), sqlite3_column_int64(st, 3), sqlite3_column_int64(st, 4)});
  sqlite3_finalize(st);
  return out;
}

bool SqliteStore::add_browser_usage(const std::string& day, const std::string& browser, const std::string& domain, long long ms) {
  return add_browser_usage(day, -1, browser, domain, "", "", ms);
}

bool SqliteStore::add_browser_usage(const std::string& day, int slot, const std::string& browser, const std::string& domain, const std::string& title, const std::string& url, long long ms) {
  if (ms <= 0 || browser.empty() || domain.empty()) return false;
  std::string clean_t = is_bad_browser_title(title, domain) ? std::string() : title;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!exec(db_, "BEGIN IMMEDIATE", &last_error_)) return false;
  const char* sql =
      "INSERT INTO browser_usage(day, browser, domain, ms, title, url) VALUES(?1, ?2, ?3, ?4, ?5, ?6) "
      "ON CONFLICT(day, browser, domain) DO UPDATE SET ms = ms + excluded.ms, "
      "title = CASE WHEN excluded.title != '' THEN excluded.title ELSE browser_usage.title END, "
      "url = CASE WHEN excluded.url != '' THEN excluded.url ELSE browser_usage.url END";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
    last_error_ = sqlite3_errmsg(db_);
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, browser.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 3, domain.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(ms));
  sqlite3_bind_text(st, 5, clean_t.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 6, url.c_str(), -1, SQLITE_TRANSIENT);
  bool ok = sqlite3_step(st) == SQLITE_DONE;
  if (!ok) last_error_ = sqlite3_errmsg(db_);
  sqlite3_finalize(st);
  if (ok) {
    std::string page = normalize_browser_page(url);
    const char* psql =
        "INSERT INTO browser_pages(day, browser, domain, page, url, title, ms) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7) "
        "ON CONFLICT(day, browser, domain, page) DO UPDATE SET ms = ms + excluded.ms, "
        "url = CASE WHEN excluded.url != '' THEN excluded.url ELSE browser_pages.url END, "
        "title = CASE WHEN excluded.title != '' THEN excluded.title ELSE browser_pages.title END";
    sqlite3_stmt* pst = nullptr;
    if (sqlite3_prepare_v2(db_, psql, -1, &pst, nullptr) != SQLITE_OK) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
    } else {
      sqlite3_bind_text(pst, 1, day.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(pst, 2, browser.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(pst, 3, domain.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(pst, 4, page.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(pst, 5, url.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(pst, 6, clean_t.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(pst, 7, static_cast<sqlite3_int64>(ms));
      if (sqlite3_step(pst) != SQLITE_DONE) {
        last_error_ = sqlite3_errmsg(db_);
        ok = false;
      }
      sqlite3_finalize(pst);
    }
  }
  if (ok && slot >= 0 && slot < 288) {
    const char* tsql =
        "INSERT INTO browser_timeline(day, slot, browser, domain, title, ms) VALUES(?1, ?2, ?3, ?4, ?5, ?6) "
        "ON CONFLICT(day, slot, browser, domain) DO UPDATE SET ms = ms + excluded.ms, "
        "title = CASE WHEN excluded.title != '' THEN excluded.title ELSE browser_timeline.title END";
    sqlite3_stmt* tst = nullptr;
    if (sqlite3_prepare_v2(db_, tsql, -1, &tst, nullptr) != SQLITE_OK) {
      last_error_ = sqlite3_errmsg(db_);
      ok = false;
    } else {
      sqlite3_bind_text(tst, 1, day.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(tst, 2, slot);
      sqlite3_bind_text(tst, 3, browser.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(tst, 4, domain.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(tst, 5, clean_t.c_str(), -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(tst, 6, static_cast<sqlite3_int64>(ms));
      if (sqlite3_step(tst) != SQLITE_DONE) {
        last_error_ = sqlite3_errmsg(db_);
        ok = false;
      }
      sqlite3_finalize(tst);
    }
  }
  if (!ok) {
    exec(db_, "ROLLBACK", nullptr);
    return false;
  }
  return exec(db_, "COMMIT", &last_error_);
}

std::vector<BrowserRow> SqliteStore::browser_usage(const std::string& from_day, const std::string& to_day) {
  std::vector<BrowserRow> out;
  std::lock_guard<std::mutex> lock(mtx_);
  sqlite3_stmt* st = nullptr;
  const char* sql =
      "SELECT b.browser, b.domain, SUM(b.ms), "
      "COALESCE((SELECT b2.title FROM browser_usage b2 WHERE b2.browser = b.browser AND b2.domain = b.domain AND b2.day >= ?1 AND b2.day <= ?2 AND b2.title != '' ORDER BY b2.day DESC LIMIT 1), ''), "
      "COALESCE((SELECT b2.url FROM browser_usage b2 WHERE b2.browser = b.browser AND b2.domain = b.domain AND b2.day >= ?1 AND b2.day <= ?2 AND b2.url != '' ORDER BY b2.day DESC LIMIT 1), '') "
      "FROM browser_usage b WHERE b.day >= ?1 AND b.day <= ?2 GROUP BY b.browser, b.domain";
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return out;
  sqlite3_bind_text(st, 1, from_day.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 2, to_day.c_str(), -1, SQLITE_TRANSIENT);
  while (sqlite3_step(st) == SQLITE_ROW) {
    out.push_back({column_text(st, 0), column_text(st, 1), sqlite3_column_int64(st, 2), column_text(st, 3), column_text(st, 4)});
  }
  sqlite3_finalize(st);
  return out;
}

}
