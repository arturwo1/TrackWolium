package __PACKAGE__

import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.Locale
import java.util.UUID

object P2pStore {
  const val PORT = 9096

  private fun deviceIdForContext(ctx: Context): String {
    val dir = Sync.dir(ctx)
    val f = File(dir, "device_id")
    return try {
      val text = if (f.exists()) f.readText().trim() else ""
      if (text.length == 36) text else {
        val id = UUID.randomUUID().toString()
        dir.mkdirs()
        f.writeText(id)
        id
      }
    } catch (_: Exception) {
      UUID.randomUUID().toString()
    }
  }

  private fun deviceNameForContext(ctx: Context): String {
    val dir = Sync.dir(ctx)
    try {
      val f = File(dir, "device_name")
      val text = if (f.exists()) f.readText().trim() else ""
      if (text.isNotEmpty()) return text
    } catch (_: Exception) {
    }
    return Sync.deviceName(ctx)
  }

  private fun adoptIntervalForContext(ctx: Context, peerId: String, si: JSONObject?) {
    if (si == null) return
    try {
      val min = si.optLong("min", 0L)
      val ts = si.optLong("ts", 0L)
      if (min < 15L || min > 1440L || ts <= 0L) return
      val f = File(Sync.dir(ctx), "peers.json")
      if (!f.exists()) return
      val arr = JSONArray(f.readText())
      var changed = false
      for (i in 0 until arr.length()) {
        val obj = arr.optJSONObject(i) ?: continue
        if (obj.optString("id", "") == peerId && ts > obj.optLong("intervalTs", 0L)) {
          obj.put("intervalMin", min)
          obj.put("intervalTs", ts)
          changed = true
        }
      }
      if (changed) f.writeText(arr.toString())
    } catch (_: Exception) {
    }
  }

  private fun touchPeerSyncForContext(ctx: Context, peerId: String, name: String, plat: String, host: String, port: Int, nowSec: Long) {
    try {
      val f = File(Sync.dir(ctx), "peers.json")
      if (!f.exists()) return
      val arr = JSONArray(f.readText())
      for (i in 0 until arr.length()) {
        val obj = arr.optJSONObject(i) ?: continue
        if (obj.optString("id", "") == peerId) {
          obj.put("name", name)
          obj.put("platform", plat)
          if (host.isNotEmpty()) obj.put("host", host)
          obj.put("port", port)
          obj.put("lastSync", nowSec)
        }
      }
      f.writeText(arr.toString())
    } catch (_: Exception) {
    }
  }

  private fun isBadTitle(title: String, domain: String): Boolean {
    val t = title.trim().lowercase(Locale.ROOT)
    if (t.isEmpty()) return true
    val ld = domain.lowercase(Locale.ROOT)
    val bare = if (ld.startsWith("www.")) ld.substring(4) else ld
    if (t == ld || t == "www.$ld" || t == bare) return true
    if (t.startsWith("http://") || t.startsWith("https://") || t.startsWith("about:") || t.startsWith("file://") ||
      t.startsWith("chrome:") || t.startsWith("edge:") || t.startsWith("opera:") || t.startsWith("moz-extension:")
    ) return true
    if (t.startsWith("$ld/") || t.startsWith("www.$ld/") || t.startsWith("$bare/") || t.startsWith("$ld:") || t.startsWith("www.$ld:")) return true
    if (!t.contains(' ') && Regex("^[a-z0-9-]+(\\.[a-z0-9-]+)+(:\\d+)?(/.*)?$").matches(t)) return true
    return false
  }

  fun ensureSchema(db: SQLiteDatabase) {
    db.execSQL("CREATE TABLE IF NOT EXISTS usage(day TEXT NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, app, state)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app, state)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS sessions(app TEXT NOT NULL, start INTEGER NOT NULL, stop INTEGER NOT NULL, state INTEGER NOT NULL, PRIMARY KEY(app, start)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS apps(app TEXT PRIMARY KEY, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '') WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS browser_usage(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(day, browser, domain)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS browser_timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, slot, browser, domain)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS browser_pages(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, url TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, browser, domain, page)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS day_stats(day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS app_stats(day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, app, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS slot_stats(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, slot, app, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS res(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(day, slot, app)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS sysmon(ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(ts, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS afk(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS sys_events(ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(ts, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY, name TEXT NOT NULL, platform TEXT NOT NULL, host TEXT NOT NULL DEFAULT '', port INTEGER NOT NULL DEFAULT 9096, last_sync INTEGER NOT NULL DEFAULT 0, version TEXT NOT NULL DEFAULT '') WITHOUT ROWID")
    try { db.execSQL("ALTER TABLE devices ADD COLUMN version TEXT NOT NULL DEFAULT ''") } catch (_: Exception) {}
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_usage(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, app, state)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, state)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_apps(device TEXT NOT NULL, app TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, app)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_browser_usage(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, day, browser, domain)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_browser_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, browser, domain)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_browser_pages(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, url TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(device, day, browser, domain, page)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_day_stats(device TEXT NOT NULL, day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_app_stats(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, app, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_slot_stats(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_res(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_sysmon(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(device, ts, kind)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_afk(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID")
    db.execSQL("CREATE TABLE IF NOT EXISTS remote_sys_events(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, ts, kind)) WITHOUT ROWID")
  }

  private fun safeSeg(s: String): String = s.replace(Regex("[^a-zA-Z0-9._-]"), "_")

  private fun iconFileName(app: String): String {
    val enc = Base64.encodeToString(app.toByteArray(Charsets.UTF_8), Base64.URL_SAFE or Base64.NO_WRAP).replace("=", "")
    return "$enc.png"
  }

  fun importSnapshotForContext(ctx: Context, peerId: String, peer: JSONObject, body: JSONObject, remoteHost: String) {
    val devInfo = body.optJSONObject("device")
    val rawName = devInfo?.optString("name", "")?.trim() ?: ""
    val oldName = peer.optString("name", "").trim()
    val name = if (rawName.isNotEmpty()) rawName else if (oldName.isNotEmpty()) oldName else Sync.text(ctx, "deviceDefault")
    val plat = devInfo?.optString("platform", "")?.trim()?.ifEmpty { peer.optString("platform", "unknown") } ?: "unknown"
    val ver = devInfo?.optString("version", "")?.trim() ?: ""
    adoptIntervalForContext(ctx, peerId, body.optJSONObject("sync_interval"))
    val host = if (remoteHost.isNotEmpty()) remoteHost else peer.optString("host", "")
    val port = peer.optInt("port", PORT)
    val nowSec = System.currentTimeMillis() / 1000L

    val dir = Sync.dir(ctx)
    dir.mkdirs()
    val iconDir = File(dir, "remote_icons/${safeSeg(peerId)}")
    val db = SQLiteDatabase.openOrCreateDatabase(File(dir, "usage.db"), null)
    try {
      db.enableWriteAheadLogging()
      db.rawQuery("PRAGMA busy_timeout=3000", null).close()
      ensureSchema(db)
      db.beginTransaction()
      try {
        db.execSQL("INSERT OR REPLACE INTO devices(id, name, platform, host, port, last_sync, version) VALUES(?, ?, ?, ?, ?, ?, ?)", arrayOf<Any>(peerId, name, plat, host, port, nowSec, ver))
        body.optJSONArray("usage")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_usage(device, day, app, state, ms) VALUES(?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindString(3, item.optString("app", ""))
            st.bindLong(4, item.optLong("state", 0))
            st.bindLong(5, item.optLong("ms", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("timeline")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_timeline(device, day, slot, app, state, ms) VALUES(?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindLong(3, item.optLong("slot", 0))
            st.bindString(4, item.optString("app", ""))
            st.bindLong(5, item.optLong("state", 0))
            st.bindLong(6, item.optLong("ms", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("apps")?.let { list ->
          val st = db.compileStatement("INSERT INTO remote_apps(device, app, name, path) VALUES(?, ?, ?, ?) ON CONFLICT(device, app) DO UPDATE SET name = excluded.name, path = CASE WHEN excluded.path != '' THEN excluded.path ELSE remote_apps.path END")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            val appId = item.optString("app", "")
            if (appId.isEmpty()) continue
            var iconPath = ""
            val b64 = item.optString("icon", "")
            if (b64.isNotEmpty()) {
              try {
                val bytes = Base64.decode(b64, Base64.DEFAULT)
                if (bytes.isNotEmpty()) {
                  iconDir.mkdirs()
                  val f = File(iconDir, iconFileName(appId))
                  f.writeBytes(bytes)
                  iconPath = f.absolutePath
                }
              } catch (_: Exception) {
                iconPath = ""
              }
            }
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, appId)
            st.bindString(3, item.optString("name", ""))
            st.bindString(4, iconPath)
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("browser_usage")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_browser_usage(device, day, browser, domain, ms, title, url) VALUES(?, ?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            val dom = item.optString("domain", "")
            val rawT = item.optString("title", "")
            val cleanT = if (isBadTitle(rawT, dom)) "" else rawT
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindString(3, item.optString("browser", ""))
            st.bindString(4, dom)
            st.bindLong(5, item.optLong("ms", 0))
            st.bindString(6, cleanT)
            st.bindString(7, item.optString("url", ""))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("browser_timeline")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_browser_timeline(device, day, slot, browser, domain, title, ms) VALUES(?, ?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            val dom = item.optString("domain", "")
            val rawT = item.optString("title", "")
            val cleanT = if (isBadTitle(rawT, dom)) "" else rawT
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindLong(3, item.optLong("slot", 0))
            st.bindString(4, item.optString("browser", ""))
            st.bindString(5, dom)
            st.bindString(6, cleanT)
            st.bindLong(7, item.optLong("ms", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("browser_pages")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_browser_pages(device, day, browser, domain, page, url, title, ms) VALUES(?, ?, ?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            val dom = item.optString("domain", "")
            val rawT = item.optString("title", "")
            val cleanT = if (isBadTitle(rawT, dom)) "" else rawT
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindString(3, item.optString("browser", ""))
            st.bindString(4, dom)
            st.bindString(5, item.optString("page", "/").ifEmpty { "/" })
            st.bindString(6, item.optString("url", ""))
            st.bindString(7, cleanT)
            st.bindLong(8, item.optLong("ms", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("day_stats")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_day_stats(device, day, kind, n) VALUES(?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindString(3, item.optString("kind", ""))
            st.bindLong(4, item.optLong("n", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("app_stats")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_app_stats(device, day, app, kind, n) VALUES(?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindString(3, item.optString("app", ""))
            st.bindString(4, item.optString("kind", ""))
            st.bindLong(5, item.optLong("n", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("slot_stats")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_slot_stats(device, day, slot, app, kind, n) VALUES(?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindLong(3, item.optLong("slot", 0))
            st.bindString(4, item.optString("app", ""))
            st.bindString(5, item.optString("kind", ""))
            st.bindLong(6, item.optLong("n", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("res")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_res(device, day, slot, app, cpu, ram, n, peak, ior, iow) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindLong(3, item.optLong("slot", 0))
            st.bindString(4, item.optString("app", ""))
            st.bindLong(5, item.optLong("cpu", 0))
            st.bindLong(6, item.optLong("ram", 0))
            st.bindLong(7, item.optLong("n", 0))
            st.bindLong(8, item.optLong("peak", 0))
            st.bindLong(9, item.optLong("ior", 0))
            st.bindLong(10, item.optLong("iow", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("sysmon")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_sysmon(device, ts, kind, a, b) VALUES(?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindLong(2, item.optLong("ts", 0))
            st.bindString(3, item.optString("kind", ""))
            st.bindLong(4, item.optLong("a", 0))
            st.bindLong(5, item.optLong("b", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("afk")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_afk(device, day, slot, app, ms) VALUES(?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindString(2, item.optString("day", ""))
            st.bindLong(3, item.optLong("slot", 0))
            st.bindString(4, item.optString("app", ""))
            st.bindLong(5, item.optLong("ms", 0))
            st.execute()
          }
          st.close()
        }
        body.optJSONArray("sys_events")?.let { list ->
          val st = db.compileStatement("INSERT OR REPLACE INTO remote_sys_events(device, ts, kind, duration_ms, extra) VALUES(?, ?, ?, ?, ?)")
          for (i in 0 until list.length()) {
            val item = list.optJSONObject(i) ?: continue
            st.clearBindings()
            st.bindString(1, peerId)
            st.bindLong(2, item.optLong("ts", 0))
            st.bindString(3, item.optString("kind", ""))
            st.bindLong(4, item.optLong("duration_ms", 0))
            st.bindString(5, item.optString("extra", ""))
            st.execute()
          }
          st.close()
        }
        db.setTransactionSuccessful()
      } finally {
        db.endTransaction()
      }
      db.rawQuery("PRAGMA wal_checkpoint(TRUNCATE)", null).close()
    } finally {
      db.close()
    }
    touchPeerSyncForContext(ctx, peerId, name, plat, host, port, nowSec)
  }

  fun exportSnapshotForContext(ctx: Context): String {
    val usage = JSONArray()
    val timeline = JSONArray()
    val apps = JSONArray()
    val browser = JSONArray()
    val browserTimeline = JSONArray()
    val browserPages = JSONArray()
    val dayStats = JSONArray()
    val appStats = JSONArray()
    val slotStats = JSONArray()
    val res = JSONArray()
    val sysmon = JSONArray()
    val afk = JSONArray()
    val sysEvents = JSONArray()
    val dbFile = File(Sync.dir(ctx), "usage.db")
    if (dbFile.exists()) {
      val db = Sync.busy(SQLiteDatabase.openDatabase(dbFile.path, null, SQLiteDatabase.OPEN_READONLY))
      try {
        try {
          db.rawQuery("SELECT day, app, state, ms FROM usage", null).use { c ->
            while (c.moveToNext()) usage.put(JSONObject().put("day", c.getString(0)).put("app", c.getString(1)).put("state", c.getInt(2)).put("ms", c.getLong(3)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, slot, app, state, ms FROM timeline", null).use { c ->
            while (c.moveToNext()) timeline.put(JSONObject().put("day", c.getString(0)).put("slot", c.getInt(1)).put("app", c.getString(2)).put("state", c.getInt(3)).put("ms", c.getLong(4)))
          }
        } catch (_: Exception) {}
        try {
          var iconBudget = 0
          var iconCount = 0
          db.rawQuery("SELECT a.app, a.name, a.path, COALESCE(u.ms, 0) AS total_ms FROM apps a LEFT JOIN (SELECT app, SUM(ms) AS ms FROM usage GROUP BY app) u ON u.app = a.app ORDER BY total_ms DESC", null).use { c ->
            while (c.moveToNext()) {
              val obj = JSONObject().put("app", c.getString(0)).put("name", c.getString(1))
              val p = c.getString(2) ?: ""
              if (p.isNotEmpty() && iconCount < 180 && iconBudget < 2000000) {
                val f = File(p)
                if (f.exists() && f.length() in 1..65536) {
                  val bytes = f.readBytes()
                  if (iconBudget + bytes.size <= 2000000) {
                    obj.put("icon", Base64.encodeToString(bytes, Base64.NO_WRAP))
                    iconBudget += bytes.size
                    iconCount++
                  }
                }
              }
              apps.put(obj)
            }
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, browser, domain, ms, title, url FROM browser_usage", null).use { c ->
            while (c.moveToNext()) browser.put(JSONObject().put("day", c.getString(0)).put("browser", c.getString(1)).put("domain", c.getString(2)).put("ms", c.getLong(3)).put("title", c.getString(4) ?: "").put("url", c.getString(5) ?: ""))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, slot, browser, domain, title, ms FROM browser_timeline", null).use { c ->
            while (c.moveToNext()) browserTimeline.put(JSONObject().put("day", c.getString(0)).put("slot", c.getInt(1)).put("browser", c.getString(2)).put("domain", c.getString(3)).put("title", c.getString(4) ?: "").put("ms", c.getLong(5)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, browser, domain, page, url, title, ms FROM browser_pages", null).use { c ->
            while (c.moveToNext()) browserPages.put(JSONObject().put("day", c.getString(0)).put("browser", c.getString(1)).put("domain", c.getString(2)).put("page", c.getString(3)).put("url", c.getString(4) ?: "").put("title", c.getString(5) ?: "").put("ms", c.getLong(6)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, kind, n FROM day_stats", null).use { c ->
            while (c.moveToNext()) dayStats.put(JSONObject().put("day", c.getString(0)).put("kind", c.getString(1)).put("n", c.getLong(2)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, app, kind, n FROM app_stats", null).use { c ->
            while (c.moveToNext()) appStats.put(JSONObject().put("day", c.getString(0)).put("app", c.getString(1)).put("kind", c.getString(2)).put("n", c.getLong(3)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, slot, app, kind, n FROM slot_stats", null).use { c ->
            while (c.moveToNext()) slotStats.put(JSONObject().put("day", c.getString(0)).put("slot", c.getInt(1)).put("app", c.getString(2)).put("kind", c.getString(3)).put("n", c.getLong(4)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, slot, app, cpu, ram, n, peak, ior, iow FROM res", null).use { c ->
            while (c.moveToNext()) {
              res.put(JSONObject().put("day", c.getString(0)).put("slot", c.getInt(1)).put("app", c.getString(2)).put("cpu", c.getLong(3)).put("ram", c.getLong(4)).put("n", c.getLong(5)).put("peak", c.getLong(6)).put("ior", c.getLong(7)).put("iow", c.getLong(8)))
            }
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT ts, kind, a, b FROM sysmon", null).use { c ->
            while (c.moveToNext()) sysmon.put(JSONObject().put("ts", c.getLong(0)).put("kind", c.getString(1)).put("a", c.getLong(2)).put("b", c.getLong(3)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT day, slot, app, ms FROM afk", null).use { c ->
            while (c.moveToNext()) afk.put(JSONObject().put("day", c.getString(0)).put("slot", c.getInt(1)).put("app", c.getString(2)).put("ms", c.getLong(3)))
          }
        } catch (_: Exception) {}
        try {
          db.rawQuery("SELECT ts, kind, duration_ms, extra FROM sys_events", null).use { c ->
            while (c.moveToNext()) sysEvents.put(JSONObject().put("ts", c.getLong(0)).put("kind", c.getString(1)).put("duration_ms", c.getLong(2)).put("extra", c.getString(3) ?: ""))
          }
        } catch (_: Exception) {}
      } finally {
        db.close()
      }
    }
    val ver = try {
      ctx.packageManager.getPackageInfo(ctx.packageName, 0).versionName ?: ""
    } catch (_: Exception) {
      ""
    }
    return JSONObject()
      .put("device", JSONObject().put("id", deviceIdForContext(ctx)).put("name", deviceNameForContext(ctx)).put("platform", "android").put("version", ver))
      .put("usage", usage)
      .put("timeline", timeline)
      .put("apps", apps)
      .put("browser_usage", browser)
      .put("browser_timeline", browserTimeline)
      .put("browser_pages", browserPages)
      .put("day_stats", dayStats)
      .put("app_stats", appStats)
      .put("slot_stats", slotStats)
      .put("res", res)
      .put("sysmon", sysmon)
      .put("afk", afk)
      .put("sys_events", sysEvents)
      .toString()
  }
}
