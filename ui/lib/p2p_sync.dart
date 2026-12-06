import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';
import 'dart:typed_data';
import 'package:flutter/foundation.dart';
import 'package:sqlite3/sqlite3.dart';
import 'data.dart';
import 'device.dart' as dev;
import 'icons.dart';
import 'l10n.dart';
import 'updater.dart';

const int kP2pPort = 9096;

class LocalAddress {
  const LocalAddress(this.address, this.iface, this.virtual);

  final String address;
  final String iface;
  final bool virtual;
}

class RemoteUpdate {
  const RemoteUpdate(this.info, this.progress, this.done, this.ok);

  final UpdateInfo info;
  final double progress;
  final bool done;
  final bool ok;
}

class PeerDevice {
  PeerDevice({
    required this.id,
    required this.name,
    required this.platform,
    required this.host,
    required this.port,
    required this.token,
    this.lastSync = 0,
    this.version = '',
    this.intervalMin = 60,
    this.intervalTs = 0,
  });

  final String id;
  final String name;
  final String platform;
  final String host;
  final int port;
  final String token;
  final int lastSync;
  final String version;
  final int intervalMin;
  final int intervalTs;

  PeerDevice withInterval(int minutes, int ts) => PeerDevice(
        id: id,
        name: name,
        platform: platform,
        host: host,
        port: port,
        token: token,
        lastSync: lastSync,
        version: version,
        intervalMin: minutes,
        intervalTs: ts,
      );

  Map<String, dynamic> toJson() => {
        'id': id,
        'name': name,
        'platform': platform,
        'host': host,
        'port': port,
        'token': token,
        'lastSync': lastSync,
        'version': version,
        'intervalMin': intervalMin,
        'intervalTs': intervalTs,
      };

  static PeerDevice fromJson(Map<String, dynamic> m) => PeerDevice(
        id: m['id'] as String? ?? '',
        name: m['name'] as String? ?? tr('deviceDefault'),
        platform: m['platform'] as String? ?? 'unknown',
        host: m['host'] as String? ?? '',
        port: (m['port'] as num?)?.toInt() ?? kP2pPort,
        token: m['token'] as String? ?? '',
        lastSync: (m['lastSync'] as num?)?.toInt() ?? 0,
        version: m['version'] as String? ?? '',
        intervalMin: ((m['intervalMin'] as num?)?.toInt() ?? 60).clamp(15, 1440).toInt(),
        intervalTs: (m['intervalTs'] as num?)?.toInt() ?? 0,
      );
}

class P2pSync {
  P2pSync._();
  static final P2pSync instance = P2pSync._();

  final ValueNotifier<RemoteUpdate?> remoteUpdate = ValueNotifier<RemoteUpdate?>(null);
  final ValueNotifier<List<PeerDevice>> peers = ValueNotifier<List<PeerDevice>>([]);
  final ValueNotifier<String?> activePin = ValueNotifier<String?>(null);
  final ValueNotifier<int> version = ValueNotifier<int>(0);
  final ValueNotifier<bool> running = ValueNotifier<bool>(false);

  HttpServer? _server;
  Timer? _autoTimer;
  Timer? _pinTimer;
  DateTime? _pinExpires;

  static String get _peersFile => '${dataDir()}${Platform.pathSeparator}peers.json';
  static String get _flagFile => '${dataDir()}${Platform.pathSeparator}p2p';

  bool get enabled => File(_flagFile).existsSync();

  String get deviceId => dev.deviceId();

  String get deviceName => dev.deviceName();

  String get platformName => Platform.operatingSystem;

  static void ensureSchema(Database db) {
    db.execute('''
      CREATE TABLE IF NOT EXISTS browser_usage(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(day, browser, domain)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS browser_timeline(day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(day, slot, browser, domain)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY, name TEXT NOT NULL, platform TEXT NOT NULL, host TEXT NOT NULL DEFAULT '', port INTEGER NOT NULL DEFAULT 9096, last_sync INTEGER NOT NULL DEFAULT 0, version TEXT NOT NULL DEFAULT '') WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_usage(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, app, state)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, state INTEGER NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, state)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_apps(device TEXT NOT NULL, app TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, app)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS browser_pages(day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(day, browser, domain, page)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_browser_usage(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, day, browser, domain)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_browser_timeline(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, title TEXT NOT NULL DEFAULT '', ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, browser, domain)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_browser_pages(device TEXT NOT NULL, day TEXT NOT NULL, browser TEXT NOT NULL, domain TEXT NOT NULL, page TEXT NOT NULL, ms INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', url TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, day, browser, domain, page)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS day_stats(day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS app_stats(day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, app, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS slot_stats(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(day, slot, app, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_day_stats(device TEXT NOT NULL, day TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_app_stats(device TEXT NOT NULL, day TEXT NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, app, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_slot_stats(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, kind TEXT NOT NULL, n INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS res(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_res(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, cpu INTEGER NOT NULL DEFAULT 0, ram INTEGER NOT NULL DEFAULT 0, n INTEGER NOT NULL DEFAULT 0, peak INTEGER NOT NULL DEFAULT 0, ior INTEGER NOT NULL DEFAULT 0, iow INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS sysmon(ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(ts, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_sysmon(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, a INTEGER NOT NULL, b INTEGER NOT NULL, PRIMARY KEY(device, ts, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS afk(day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(day, slot, app)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_afk(device TEXT NOT NULL, day TEXT NOT NULL, slot INTEGER NOT NULL, app TEXT NOT NULL, ms INTEGER NOT NULL, PRIMARY KEY(device, day, slot, app)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS sys_events(ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(ts, kind)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_presence(device TEXT NOT NULL, ts INTEGER NOT NULL, client_id TEXT NOT NULL, name TEXT NOT NULL DEFAULT '', details TEXT NOT NULL DEFAULT '', state TEXT NOT NULL DEFAULT '', raw TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, ts, client_id)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS remote_sys_events(device TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, duration_ms INTEGER NOT NULL DEFAULT 0, extra TEXT NOT NULL DEFAULT '', PRIMARY KEY(device, ts, kind)) WITHOUT ROWID;
    ''');
    for (final sql in [
      "ALTER TABLE browser_usage ADD COLUMN title TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE browser_usage ADD COLUMN url TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE browser_timeline ADD COLUMN title TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE remote_browser_usage ADD COLUMN title TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE remote_browser_usage ADD COLUMN url TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE remote_browser_timeline ADD COLUMN title TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE devices ADD COLUMN version TEXT NOT NULL DEFAULT ''",
    ]) {
      try {
        db.execute(sql);
      } catch (_) {}
    }
    for (final tbl in const ['browser_usage', 'browser_timeline', 'browser_pages', 'remote_browser_usage', 'remote_browser_timeline', 'remote_browser_pages']) {
      try {
        db.execute('''
          UPDATE $tbl SET title = ''
          WHERE title != '' AND (
            lower(title) LIKE 'http://%' OR
            lower(title) LIKE 'https://%' OR
            lower(title) LIKE 'file://%' OR
            lower(title) LIKE 'about:%' OR
            lower(title) LIKE 'chrome:%' OR
            lower(title) LIKE 'edge:%' OR
            lower(title) LIKE 'opera:%' OR
            lower(title) = lower(domain) OR
            lower(title) LIKE lower(domain) || '/%' OR
            lower(title) LIKE 'www.' || lower(domain) || '/%'
          )
        ''');
      } catch (_) {}
    }
  }

  void loadPeers() {
    try {
      final f = File(_peersFile);
      if (!f.existsSync()) {
        peers.value = [];
        return;
      }
      final list = jsonDecode(f.readAsStringSync()) as List<dynamic>;
      peers.value = list
          .whereType<Map<String, dynamic>>()
          .map(PeerDevice.fromJson)
          .where((p) => p.id.isNotEmpty && p.token.isNotEmpty)
          .toList();
    } catch (_) {
      peers.value = [];
    }
  }

  void _savePeers(List<PeerDevice> next, {Set<String> removeIds = const {}}) {
    final merged = <String, PeerDevice>{};
    try {
      final f = File(_peersFile);
      if (f.existsSync()) {
        final raw = jsonDecode(f.readAsStringSync()) as List<dynamic>;
        for (final p in raw.whereType<Map<String, dynamic>>().map(PeerDevice.fromJson)) {
          if (p.id.isNotEmpty && p.token.isNotEmpty && !removeIds.contains(p.id)) {
            merged[p.id] = p;
          }
        }
      }
    } catch (_) {}
    for (final p in next) {
      if (p.id.isEmpty || p.token.isEmpty || removeIds.contains(p.id)) continue;
      final prev = merged[p.id];
      merged[p.id] = prev == null
          ? p
          : PeerDevice(
              id: p.id,
              name: p.name.isNotEmpty ? p.name : prev.name,
              platform: p.platform.isNotEmpty ? p.platform : prev.platform,
              host: p.host.isNotEmpty ? p.host : prev.host,
              port: p.port > 0 ? p.port : prev.port,
              token: p.token.isNotEmpty ? p.token : prev.token,
              lastSync: max(p.lastSync, prev.lastSync),
              version: p.version.isNotEmpty ? p.version : prev.version,
              intervalMin: p.intervalTs >= prev.intervalTs ? p.intervalMin : prev.intervalMin,
              intervalTs: max(p.intervalTs, prev.intervalTs),
            );
    }
    final list = merged.values.toList();
    peers.value = list;
    try {
      Directory(dataDir()).createSync(recursive: true);
      File(_peersFile).writeAsStringSync(jsonEncode(list.map((e) => e.toJson()).toList()));
    } catch (_) {}
  }

  static bool _isVirtualIface(String name, String ip) {
    final n = name.toLowerCase();
    const markers = ['vethernet', 'wsl', 'hyper-v', 'docker', 'vmware', 'vmnet', 'virtual', 'vbox', 'tailscale', 'zerotier', 'wireguard', 'wg', 'tun', 'tap', 'br-'];
    if (markers.any(n.contains)) return true;
    if (ip.startsWith('169.254.')) return true;
    if (ip.startsWith('172.')) {
      final parts = ip.split('.');
      final second = parts.length > 1 ? int.tryParse(parts[1]) : null;
      if (second != null && second >= 16 && second <= 31) return true;
    }
    return false;
  }

  Future<List<LocalAddress>> localIpDetails() async {
    final out = <LocalAddress>[];
    final seen = <String>{};
    try {
      final ifaces = await NetworkInterface.list(type: InternetAddressType.IPv4, includeLinkLocal: false);
      for (final iface in ifaces) {
        for (final addr in iface.addresses) {
          if (!addr.isLoopback && seen.add(addr.address)) {
            out.add(LocalAddress(addr.address, iface.name, _isVirtualIface(iface.name, addr.address)));
          }
        }
      }
    } catch (_) {}
    int rank(LocalAddress a) {
      final v = a.virtual ? 10 : 0;
      if (a.address.startsWith('192.168.')) return v;
      if (a.address.startsWith('10.')) return v + 1;
      if (a.address.startsWith('172.')) return v + 2;
      return v + 3;
    }
    out.sort((a, b) => rank(a).compareTo(rank(b)));
    return out;
  }

  Future<List<String>> localIpAddresses() async {
    final list = await localIpDetails();
    return [for (final a in list) a.address];
  }

  static ({String host, int port})? parseEndpoint(String raw, {int defaultPort = kP2pPort}) {
    var s = raw.trim();
    if (s.isEmpty) return null;
    if (s.startsWith('http://')) {
      s = s.substring(7);
    } else if (s.startsWith('https://')) {
      s = s.substring(8);
    }
    final slash = s.indexOf('/');
    if (slash >= 0) s = s.substring(0, slash);
    s = s.trim();
    if (s.isEmpty) return null;

    var host = s;
    var port = defaultPort;
    if (s.startsWith('[')) {
      final end = s.indexOf(']');
      if (end <= 1) return null;
      host = s.substring(1, end).trim();
      final rest = s.substring(end + 1).trim();
      if (rest.startsWith(':')) {
        final p = int.tryParse(rest.substring(1).trim());
        if (p == null || p < 1 || p > 65535) return null;
        port = p;
      }
    } else {
      final colon = s.lastIndexOf(':');
      if (colon > 0 && s.indexOf(':') == colon) {
        final h = s.substring(0, colon).trim();
        final pStr = s.substring(colon + 1).trim();
        if (h.isEmpty) return null;
        final p = int.tryParse(pStr);
        if (p == null || p < 1 || p > 65535) return null;
        host = h;
        port = p;
      }
    }
    if (host.isEmpty) return null;
    return (host: host, port: port);
  }

  Future<void> setEnabled(bool on) async {
    try {
      final f = File(_flagFile);
      if (on) {
        Directory(dataDir()).createSync(recursive: true);
        f.writeAsStringSync('1');
        await start();
      } else {
        if (f.existsSync()) f.deleteSync();
        await stop();
      }
    } catch (_) {}
  }

  Future<void> startIfEnabled() async {
    loadPeers();
    if (enabled || peers.value.isNotEmpty) {
      await start();
      if (peers.value.isNotEmpty) unawaited(syncIfStale(maxAge: const Duration(seconds: 20)));
    }
  }

  Timer? _uiBeatTimer;

  File get _uiBeatFile => File('${dataDir()}${Platform.pathSeparator}p2p_ui');

  bool get _needsUiBeat => Platform.isLinux || Platform.isMacOS;

  void _writeUiBeat() {
    if (!_needsUiBeat) return;
    try {
      Directory(dataDir()).createSync(recursive: true);
      _uiBeatFile.writeAsStringSync('${DateTime.now().millisecondsSinceEpoch ~/ 1000}\n');
    } catch (_) {}
  }

  void _clearUiBeat() {
    if (!_needsUiBeat) return;
    try {
      if (_uiBeatFile.existsSync()) _uiBeatFile.deleteSync();
    } catch (_) {}
  }

  Future<void> start() async {
    loadPeers();
    if (_server != null) return;
    if (_needsUiBeat) {
      _writeUiBeat();
      _uiBeatTimer?.cancel();
      _uiBeatTimer = Timer.periodic(const Duration(seconds: 5), (_) => _writeUiBeat());
    }
    for (var attempt = 0; attempt < 6; attempt++) {
      try {
        _server = await HttpServer.bind(InternetAddress.anyIPv4, kP2pPort, shared: true);
        running.value = true;
        _server!.listen(_handleRequest, onError: (_) {});
        _autoTimer?.cancel();
        _autoTimer = Timer.periodic(const Duration(minutes: 2), (_) {
          if (peers.value.isNotEmpty && !UiBusy.scrolling) syncAll();
        });
        return;
      } catch (_) {
        if (attempt < 5) {
          await Future<void>.delayed(const Duration(milliseconds: 150));
        }
      }
    }
    running.value = false;
  }

  Future<void> stop() async {
    _autoTimer?.cancel();
    _autoTimer = null;
    _uiBeatTimer?.cancel();
    _uiBeatTimer = null;
    _clearUiBeat();
    _pinTimer?.cancel();
    _pinTimer = null;
    activePin.value = null;
    await _server?.close(force: true);
    _server = null;
    running.value = false;
  }

  Future<void> suspendForBackground() async {
    if (!Platform.isAndroid) return;
    await _server?.close(force: true);
    _server = null;
    running.value = false;
  }

  Future<void> resumeFromBackground() async {
    if (!Platform.isAndroid) return;
    loadPeers();
    if (enabled || peers.value.isNotEmpty) {
      await start();
      if (peers.value.isNotEmpty) unawaited(syncIfStale(maxAge: const Duration(seconds: 20)));
    }
  }

  String startPinSession() {
    final rng = Random.secure();
    final pin = List.generate(6, (_) => rng.nextInt(10)).join();
    activePin.value = pin;
    _pinExpires = DateTime.now().add(const Duration(minutes: 3));
    _pinTimer?.cancel();
    _pinTimer = Timer(const Duration(minutes: 3), () {
      activePin.value = null;
    });
    return pin;
  }

  void cancelPinSession() {
    _pinTimer?.cancel();
    activePin.value = null;
  }

  Future<String?> _readBounded(HttpRequest req, int limit) async {
    if (req.contentLength > limit) return null;
    final bytes = BytesBuilder(copy: false);
    await for (final chunk in req) {
      bytes.add(chunk);
      if (bytes.length > limit) return null;
    }
    return utf8.decode(bytes.takeBytes());
  }

  Future<void> _handleRequest(HttpRequest req) async {
    try {
      final path = req.uri.path;
      if (req.method == 'GET' && path == '/p2p/hello') {
        _replyJson(req, 200, {
          'id': deviceId,
          'name': deviceName,
          'platform': platformName,
          'version': installedVersion(),
        });
        return;
      }
      final authHeader = req.headers.value(HttpHeaders.authorizationHeader) ?? '';
      final bearer = authHeader.startsWith('Bearer ') ? authHeader.substring(7).trim() : '';
      final authed = bearer.isNotEmpty && peers.value.any((p) => p.token == bearer);
      final bodyText = await _readBounded(req, authed ? 64 * 1024 * 1024 : 8 * 1024);
      if (bodyText == null) {
        _replyJson(req, 413, {'error': 'too_large'});
        return;
      }
      final body = bodyText.isEmpty ? <String, dynamic>{} : (jsonDecode(bodyText) as Map<String, dynamic>);

      if (req.method == 'POST' && path == '/p2p/pair') {
        final pin = (body['pin'] as String? ?? '').trim();
        final valid = activePin.value != null &&
            _pinExpires != null &&
            DateTime.now().isBefore(_pinExpires!) &&
            pin == activePin.value;
        if (!valid) {
          _replyJson(req, 403, {'error': 'invalid_pin'});
          return;
        }
        final peerId = (body['id'] as String? ?? '').trim();
        final peerName = (body['name'] as String? ?? tr('deviceDefault')).trim();
        final peerPlatform = (body['platform'] as String? ?? 'unknown').trim();
        final peerPort = (body['port'] as num?)?.toInt() ?? kP2pPort;
        final peerHost = req.connectionInfo?.remoteAddress.address ?? '';
        if (peerId.isEmpty || peerHost.isEmpty) {
          _replyJson(req, 400, {'error': 'bad_peer'});
          return;
        }
        final rng = Random.secure();
        final token = List.generate(16, (_) => rng.nextInt(256).toRadixString(16).padLeft(2, '0')).join();
        final peer = PeerDevice(
          id: peerId,
          name: peerName,
          platform: peerPlatform,
          host: peerHost,
          port: peerPort,
          token: token,
          lastSync: 0,
        );
        final next = peers.value.where((p) => p.id != peerId).toList()..add(peer);
        _savePeers(next);
        _upsertDeviceRow(peer);
        cancelPinSession();
        _replyJson(req, 200, {
          'ok': true,
          'id': deviceId,
          'name': deviceName,
          'platform': platformName,
          'token': token,
        });
        return;
      }

      if (req.method == 'POST' && path == '/p2p/sync') {
        final auth = req.headers.value(HttpHeaders.authorizationHeader) ?? '';
        final token = auth.startsWith('Bearer ') ? auth.substring(7).trim() : '';
        PeerDevice? matched;
        for (final p in peers.value) {
          if (p.token == token && token.isNotEmpty) {
            matched = p;
            break;
          }
        }
        if (matched == null) {
          _replyJson(req, 401, {'error': 'unauthorized'});
          return;
        }
        _importSnapshot(matched.id, body, req.connectionInfo?.remoteAddress.address ?? matched.host, matched.port);
        final mine = _exportSnapshot();
        for (final p in peers.value) {
          if (p.id == matched.id) {
            mine['sync_interval'] = {'min': p.intervalMin, 'ts': p.intervalTs};
            break;
          }
        }
        _replyJson(req, 200, mine);
        return;
      }

      if (req.method == 'POST' && path == '/p2p/event') {
        PeerDevice? matched;
        for (final p in peers.value) {
          if (p.token == bearer && bearer.isNotEmpty) {
            matched = p;
            break;
          }
        }
        if (matched == null) {
          _replyJson(req, 401, {'error': 'unauthorized'});
          return;
        }
        if (body['type'] == 'battery_low') {
          final pct = (body['pct'] as num?)?.toInt() ?? -1;
          final name = matched.name.isNotEmpty ? matched.name : tr('phoneFallbackName');
          final title = tr('phoneLowTitle').replaceAll('{name}', name);
          final text = pct >= 0 ? tr('phoneLowBody').replaceAll('{pct}', '$pct') : tr('phoneLowBodyNoPct');
          try {
            File('${dataDir()}${Platform.pathSeparator}phonenotice').writeAsStringSync('${title.replaceAll('\n', ' ')}\n$text');
          } catch (_) {}
        }
        _replyJson(req, 200, {'ok': true});
        return;
      }

      if (req.method == 'POST' && path == '/p2p/update') {
        final auth = req.headers.value(HttpHeaders.authorizationHeader) ?? '';
        final token = auth.startsWith('Bearer ') ? auth.substring(7).trim() : '';
        PeerDevice? matched;
        for (final p in peers.value) {
          if (p.token == token && token.isNotEmpty) {
            matched = p;
            break;
          }
        }
        if (matched == null) {
          _replyJson(req, 401, {'error': 'unauthorized'});
          return;
        }
        if (storeBuild) {
          _replyJson(req, 200, {'status': 'store'});
          return;
        }
        if (!updaterSupported || File('${dataDir()}${Platform.pathSeparator}noupdates').existsSync()) {
          _replyJson(req, 200, {'status': 'disabled'});
          return;
        }
        if (updateRunning) {
          _replyJson(req, 200, {'status': 'started'});
          return;
        }
        final info = await checkUpdate();
        if (info == null) {
          _replyJson(req, 200, {'status': 'up_to_date', 'version': installedVersion()});
          return;
        }
        remoteUpdate.value = RemoteUpdate(info, 0, false, true);
        unawaited(downloadAndInstall(info, (v) {
          remoteUpdate.value = RemoteUpdate(info, v, false, true);
        }).then((ok) {
          remoteUpdate.value = RemoteUpdate(info, 1, true, ok);
        }));
        _replyJson(req, 200, {'status': 'started', 'version': info.latest});
        return;
      }

      _replyJson(req, 404, {'error': 'not_found'});
    } catch (_) {
      try {
        _replyJson(req, 400, {'error': 'bad_request'});
      } catch (_) {}
    }
  }

  void _replyJson(HttpRequest req, int code, Map<String, dynamic> data) {
    req.response.statusCode = code;
    req.response.headers.contentType = ContentType.json;
    req.response.write(jsonEncode(data));
    req.response.close();
  }

  Future<String?> pairWithPeer(String host, String pin, {int port = kP2pPort}) async {
    await start();
    final ep = parseEndpoint(host, defaultPort: port);
    final cleanPin = pin.trim();
    if (ep == null || cleanPin.length != 6) return tr('errInvalidPin');
    final client = HttpClient()
      ..connectionTimeout = const Duration(seconds: 12)
      ..idleTimeout = const Duration(seconds: 45);
    try {
      final req = await client.post(ep.host, ep.port, '/p2p/pair');
      req.headers.contentType = ContentType.json;
      final pairBody = utf8.encode(jsonEncode({
        'pin': cleanPin,
        'id': deviceId,
        'name': deviceName,
        'platform': platformName,
        'port': kP2pPort,
      }));
      req.contentLength = pairBody.length;
      req.add(pairBody);
      final res = await req.close().timeout(const Duration(seconds: 60));
      final text = await utf8.decoder.bind(res).join().timeout(const Duration(seconds: 60));
      final data = jsonDecode(text) as Map<String, dynamic>;
      if (res.statusCode != 200 || data['ok'] != true) {
        final code = data['error'] as String? ?? '';
        switch (code) {
          case 'invalid_pin':
            return tr('errInvalidPin');
          case 'bad_peer':
            return tr('errBadPeer');
          case 'unauthorized':
            return tr('errUnauthorized');
          default:
            return tr('errPairFailed');
        }
      }
      final peer = PeerDevice(
        id: data['id'] as String,
        name: data['name'] as String? ?? ep.host,
        platform: data['platform'] as String? ?? 'unknown',
        host: ep.host,
        port: ep.port,
        token: data['token'] as String,
      );
      final next = peers.value.where((p) => p.id != peer.id).toList()..add(peer);
      _savePeers(next);
      _upsertDeviceRow(peer);
      await syncPeer(peer);
      return null;
    } catch (_) {
      return tr('p2pSyncErr');
    } finally {
      client.close(force: true);
    }
  }

  Future<bool> syncPeer(PeerDevice peer) async {
    final ep = parseEndpoint(peer.host, defaultPort: peer.port);
    if (ep == null) return false;
    final client = HttpClient()
      ..connectionTimeout = const Duration(seconds: 15)
      ..idleTimeout = const Duration(seconds: 90);
    try {
      final req = await client.post(ep.host, ep.port, '/p2p/sync');
      req.headers.contentType = ContentType.json;
      req.headers.set(HttpHeaders.authorizationHeader, 'Bearer ${peer.token}');
      final mineOut = _exportSnapshot();
      mineOut['sync_interval'] = {'min': peer.intervalMin, 'ts': peer.intervalTs};
      final syncBody = utf8.encode(jsonEncode(mineOut));
      req.contentLength = syncBody.length;
      req.add(syncBody);
      final res = await req.close().timeout(const Duration(seconds: 90));
      if (res.statusCode != 200) return false;
      final text = await utf8.decoder.bind(res).join().timeout(const Duration(seconds: 90));
      final data = jsonDecode(text) as Map<String, dynamic>;
      _importSnapshot(peer.id, data, ep.host, ep.port);
      return true;
    } catch (_) {
      return false;
    } finally {
      client.close(force: true);
    }
  }

  Future<String> triggerPeerUpdate(PeerDevice peer) async {
    final ep = parseEndpoint(peer.host, defaultPort: peer.port);
    if (ep == null) return 'failed';
    final client = HttpClient()
      ..connectionTimeout = const Duration(seconds: 15)
      ..idleTimeout = const Duration(seconds: 45);
    try {
      final req = await client.post(ep.host, ep.port, '/p2p/update');
      req.headers.contentType = ContentType.json;
      req.headers.set(HttpHeaders.authorizationHeader, 'Bearer ${peer.token}');
      req.contentLength = 2;
      req.add(const [0x7b, 0x7d]);
      final res = await req.close().timeout(const Duration(seconds: 45));
      if (res.statusCode != 200) return 'failed';
      final text = await utf8.decoder.bind(res).join().timeout(const Duration(seconds: 25));
      final data = jsonDecode(text) as Map<String, dynamic>;
      return data['status'] as String? ?? 'failed';
    } catch (_) {
      return 'failed';
    } finally {
      client.close(force: true);
    }
  }

  void setPeerInterval(String id, int minutes) {
    final ts = DateTime.now().millisecondsSinceEpoch ~/ 1000;
    _savePeers([
      for (final p in peers.value)
        if (p.id == id) p.withInterval(minutes.clamp(15, 1440).toInt(), ts) else p,
    ]);
    unawaited(Future.microtask(() {
      final p = peers.value.where((e) => e.id == id);
      if (p.isNotEmpty) unawaited(syncPeer(p.first));
    }));
  }

  Future<int> syncAll() async {
    var ok = 0;
    for (final p in List<PeerDevice>.of(peers.value)) {
      if (await syncPeer(p)) ok++;
    }
    return ok;
  }

  bool _staleSyncing = false;

  Future<int> syncIfStale({Duration maxAge = const Duration(minutes: 60)}) async {
    if (_staleSyncing || peers.value.isEmpty) return 0;
    _staleSyncing = true;
    try {
      final nowSec = DateTime.now().millisecondsSinceEpoch ~/ 1000;
      final threshold = maxAge.inSeconds;
      var ok = 0;
      for (final p in List<PeerDevice>.of(peers.value)) {
        if (p.lastSync <= 0 || nowSec - p.lastSync >= threshold) {
          if (await syncPeer(p)) ok++;
        }
      }
      return ok;
    } finally {
      _staleSyncing = false;
    }
  }

  void unpair(String id) {
    _savePeers(peers.value.where((p) => p.id != id).toList(), removeIds: {id});
    try {
      final dir = Directory('${dataDir()}${Platform.pathSeparator}remote_icons${Platform.pathSeparator}${_safeSeg(id)}');
      if (dir.existsSync()) dir.deleteSync(recursive: true);
    } catch (_) {}
    try {
      if (!File(dbPath()).existsSync()) return;
      final db = sqlite3.open(dbPath());
      db.execute('PRAGMA busy_timeout=3000;');
      try {
        ensureSchema(db);
        db.execute('DELETE FROM devices WHERE id = ?', [id]);
        db.execute('DELETE FROM remote_usage WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_timeline WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_apps WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_browser_usage WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_browser_timeline WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_browser_pages WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_day_stats WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_app_stats WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_slot_stats WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_res WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_sysmon WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_afk WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_sys_events WHERE device = ?', [id]);
        db.execute('DELETE FROM remote_presence WHERE device = ?', [id]);
      } finally {
        db.dispose();
      }
      version.value++;
    } catch (_) {}
  }

  static String _safeSeg(String s) => s.replaceAll(RegExp(r'[^a-zA-Z0-9._-]'), '_');

  static String _iconFileName(String app) => '${base64Url.encode(utf8.encode(app)).replaceAll('=', '')}.png';

  void _upsertDeviceRow(PeerDevice peer) {
    try {
      Directory(dataDir()).createSync(recursive: true);
      final db = sqlite3.open(dbPath());
      db.execute('PRAGMA busy_timeout=3000;');
      try {
        ensureSchema(db);
        db.execute(
          'INSERT OR REPLACE INTO devices(id, name, platform, host, port, last_sync, version) VALUES(?, ?, ?, ?, ?, ?, ?)',
          [peer.id, peer.name, peer.platform, peer.host, peer.port, peer.lastSync, peer.version],
        );
      } finally {
        db.dispose();
      }
      version.value++;
    } catch (_) {}
  }

  Map<String, dynamic> _exportSnapshot() {
    final usage = <Map<String, dynamic>>[];
    final timeline = <Map<String, dynamic>>[];
    final apps = <Map<String, dynamic>>[];
    final browser = <Map<String, dynamic>>[];
    final browserTimeline = <Map<String, dynamic>>[];
    final browserPages = <Map<String, dynamic>>[];
    final dayStats = <Map<String, dynamic>>[];
    final appStats = <Map<String, dynamic>>[];
    final slotStats = <Map<String, dynamic>>[];
    final res = <Map<String, dynamic>>[];
    final sysmon = <Map<String, dynamic>>[];
    final afk = <Map<String, dynamic>>[];
    final sysEvents = <Map<String, dynamic>>[];
    final presenceOut = <Map<String, dynamic>>[];
    if (File(dbPath()).existsSync()) {
      final db = sqlite3.open(dbPath(), mode: OpenMode.readOnly);
      db.execute('PRAGMA busy_timeout=3000;');
      try {
        for (final r in db.select('SELECT day, app, state, ms FROM usage')) {
          usage.add({'day': r['day'], 'app': r['app'], 'state': r['state'], 'ms': r['ms']});
        }
        try {
          for (final r in db.select('SELECT day, slot, app, state, ms FROM timeline')) {
            timeline.add({'day': r['day'], 'slot': r['slot'], 'app': r['app'], 'state': r['state'], 'ms': r['ms']});
          }
        } catch (_) {}
        try {
          var iconBudget = 0;
          var iconCount = 0;
          const maxIcons = 180;
          const maxIconBytes = 65536;
          const maxTotalIconBytes = 2000000;
          final rows = db.select('''
            SELECT a.app, a.name, a.path, COALESCE(u.ms, 0) AS total_ms
            FROM apps a
            LEFT JOIN (SELECT app, SUM(ms) AS ms FROM usage GROUP BY app) u ON u.app = a.app
            ORDER BY total_ms DESC
          ''');
          for (final r in rows) {
            final item = <String, dynamic>{'app': r['app'], 'name': r['name']};
            final p = r['path'] as String? ?? '';
            if (p.isNotEmpty && iconCount < maxIcons && iconBudget < maxTotalIconBytes) {
              final png = iconPng(p);
              if (png != null && png.isNotEmpty && png.length <= maxIconBytes && iconBudget + png.length <= maxTotalIconBytes) {
                item['icon'] = base64Encode(png);
                iconBudget += png.length;
                iconCount++;
              }
            }
            apps.add(item);
          }
        } catch (_) {
          try {
            for (final r in db.select('SELECT app, name FROM apps')) {
              apps.add({'app': r['app'], 'name': r['name']});
            }
          } catch (_) {}
        }
        try {
          for (final r in db.select('SELECT day, browser, domain, ms, title, url FROM browser_usage')) {
            browser.add({'day': r['day'], 'browser': r['browser'], 'domain': r['domain'], 'ms': r['ms'], 'title': r['title'], 'url': r['url']});
          }
        } catch (_) {
          try {
            for (final r in db.select('SELECT day, browser, domain, ms FROM browser_usage')) {
              browser.add({'day': r['day'], 'browser': r['browser'], 'domain': r['domain'], 'ms': r['ms']});
            }
          } catch (_) {}
        }
        try {
          for (final r in db.select('SELECT day, slot, browser, domain, title, ms FROM browser_timeline')) {
            browserTimeline.add({'day': r['day'], 'slot': r['slot'], 'browser': r['browser'], 'domain': r['domain'], 'title': r['title'], 'ms': r['ms']});
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT day, browser, domain, page, ms, title, url FROM browser_pages')) {
            browserPages.add({'day': r['day'], 'browser': r['browser'], 'domain': r['domain'], 'page': r['page'], 'ms': r['ms'], 'title': r['title'], 'url': r['url']});
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT day, kind, n FROM day_stats')) {
            dayStats.add({'day': r['day'], 'kind': r['kind'], 'n': r['n']});
          }
        } catch (_) {}
        var hasOpens = false;
        try {
          for (final r in db.select('SELECT day, app, kind, n FROM app_stats')) {
            if (r['kind'] == 'opens') hasOpens = true;
            appStats.add({'day': r['day'], 'app': r['app'], 'kind': r['kind'], 'n': r['n']});
          }
        } catch (_) {}
        var hasSlotOpens = false;
        try {
          for (final r in db.select('SELECT day, slot, app, kind, n FROM slot_stats')) {
            if (r['kind'] == 'opens') hasSlotOpens = true;
            slotStats.add({'day': r['day'], 'slot': r['slot'], 'app': r['app'], 'kind': r['kind'], 'n': r['n']});
          }
        } catch (_) {}
        if (!hasOpens || !hasSlotOpens) {
          try {
            final sessOpens = <String, int>{};
            final sessSlotOpens = <String, int>{};
            for (final r in db.select('SELECT app, start FROM sessions WHERE state = 0')) {
              final st = r['start'] as int;
              final dt = DateTime.fromMillisecondsSinceEpoch(st * 1000);
              final dk = '${dt.year.toString().padLeft(4, '0')}-${dt.month.toString().padLeft(2, '0')}-${dt.day.toString().padLeft(2, '0')}';
              final k = '$dk\u0000${r['app']}';
              sessOpens[k] = (sessOpens[k] ?? 0) + 1;
              final mid = DateTime(dt.year, dt.month, dt.day).millisecondsSinceEpoch ~/ 1000;
              final sl = ((st - mid) ~/ 300).clamp(0, 287);
              final sk = '$dk\u0000$sl\u0000${r['app']}';
              sessSlotOpens[sk] = (sessSlotOpens[sk] ?? 0) + 1;
            }
            if (!hasOpens) {
              sessOpens.forEach((k, n) {
                final i = k.indexOf('\u0000');
                appStats.add({'day': k.substring(0, i), 'app': k.substring(i + 1), 'kind': 'opens', 'n': n});
              });
            }
            if (!hasSlotOpens) {
              sessSlotOpens.forEach((sk, n) {
                final i1 = sk.indexOf('\u0000');
                final i2 = sk.indexOf('\u0000', i1 + 1);
                slotStats.add({
                  'day': sk.substring(0, i1),
                  'slot': int.parse(sk.substring(i1 + 1, i2)),
                  'app': sk.substring(i2 + 1),
                  'kind': 'opens',
                  'n': n,
                });
              });
            }
          } catch (_) {}
        }
        try {
          for (final r in db.select('SELECT day, slot, app, cpu, ram, n, peak, ior, iow FROM res')) {
            res.add({
              'day': r['day'],
              'slot': r['slot'],
              'app': r['app'],
              'cpu': r['cpu'],
              'ram': r['ram'],
              'n': r['n'],
              'peak': r['peak'],
              'ior': r['ior'],
              'iow': r['iow'],
            });
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT ts, kind, a, b FROM sysmon')) {
            sysmon.add({'ts': r['ts'], 'kind': r['kind'], 'a': r['a'], 'b': r['b']});
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT day, slot, app, ms FROM afk')) {
            afk.add({'day': r['day'], 'slot': r['slot'], 'app': r['app'], 'ms': r['ms']});
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT ts, kind, duration_ms, extra FROM sys_events')) {
            sysEvents.add({'ts': r['ts'], 'kind': r['kind'], 'duration_ms': r['duration_ms'], 'extra': r['extra']});
          }
        } catch (_) {}
        try {
          for (final r in db.select('SELECT ts, client_id, name, details, state, raw FROM presence')) {
            presenceOut.add({'ts': r['ts'], 'client_id': r['client_id'], 'name': r['name'], 'details': r['details'], 'state': r['state'], 'raw': r['raw']});
          }
        } catch (_) {}
      } finally {
        db.dispose();
      }
    }
    return {
      'device': {'id': deviceId, 'name': deviceName, 'platform': platformName, 'version': installedVersion()},
      'usage': usage,
      'timeline': timeline,
      'apps': apps,
      'browser_usage': browser,
      'browser_timeline': browserTimeline,
      'browser_pages': browserPages,
      'day_stats': dayStats,
      'app_stats': appStats,
      'slot_stats': slotStats,
      'res': res,
      'sysmon': sysmon,
      'afk': afk,
      'sys_events': sysEvents,
      'presence': presenceOut,
    };
  }

  void _importSnapshot(String peerId, Map<String, dynamic> data, String host, int port) {
    final devInfo = data['device'] as Map<String, dynamic>? ?? const {};
    final rawName = (devInfo['name'] as String? ?? '').trim();
    var existingName = '';
    for (final p in peers.value) {
      if (p.id == peerId && p.name.trim().isNotEmpty) {
        existingName = p.name.trim();
        break;
      }
    }
    final name = rawName.isNotEmpty ? rawName : (existingName.isNotEmpty ? existingName : tr('deviceDefault'));
    final plat = (devInfo['platform'] as String? ?? 'unknown').trim();
    final ver = (devInfo['version'] as String? ?? '').trim();
    final nowSec = DateTime.now().millisecondsSinceEpoch ~/ 1000;

    Directory(dataDir()).createSync(recursive: true);
    final iconDir = Directory('${dataDir()}${Platform.pathSeparator}remote_icons${Platform.pathSeparator}${_safeSeg(peerId)}');
    final db = sqlite3.open(dbPath());
    db.execute('PRAGMA busy_timeout=3000;');
    try {
      ensureSchema(db);
      db.execute('BEGIN');
      try {
        db.execute(
          'INSERT OR REPLACE INTO devices(id, name, platform, host, port, last_sync, version) VALUES(?, ?, ?, ?, ?, ?, ?)',
          [peerId, name, plat, host, port, nowSec, ver],
        );

        final uList = data['usage'] as List<dynamic>? ?? const [];
        if (uList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_usage(device, day, app, state, ms) VALUES(?, ?, ?, ?, ?)');
          for (final item in uList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['app'], item['state'], item['ms']]);
          }
          st.dispose();
        }

        final tList = data['timeline'] as List<dynamic>? ?? const [];
        if (tList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_timeline(device, day, slot, app, state, ms) VALUES(?, ?, ?, ?, ?, ?)');
          for (final item in tList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['slot'], item['app'], item['state'], item['ms']]);
          }
          st.dispose();
        }

        final aList = data['apps'] as List<dynamic>? ?? const [];
        if (aList.isNotEmpty) {
          final st = db.prepare('''
            INSERT INTO remote_apps(device, app, name, path) VALUES(?, ?, ?, ?)
            ON CONFLICT(device, app) DO UPDATE SET
              name = excluded.name,
              path = CASE WHEN excluded.path != '' THEN excluded.path ELSE remote_apps.path END
          ''');
          for (final item in aList.whereType<Map<String, dynamic>>()) {
            final appId = item['app'] as String? ?? '';
            if (appId.isEmpty) continue;
            var iconPath = '';
            final b64 = item['icon'] as String?;
            if (b64 != null && b64.isNotEmpty) {
              try {
                final bytes = base64Decode(b64);
                if (bytes.isNotEmpty) {
                  if (!iconDir.existsSync()) iconDir.createSync(recursive: true);
                  iconPath = '${iconDir.path}${Platform.pathSeparator}${_iconFileName(appId)}';
                  File(iconPath).writeAsBytesSync(bytes);
                }
              } catch (_) {
                iconPath = '';
              }
            }
            st.execute([peerId, appId, item['name'] ?? '', iconPath]);
          }
          st.dispose();
        }

        final bList = data['browser_usage'] as List<dynamic>? ?? const [];
        if (bList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_browser_usage(device, day, browser, domain, ms, title, url) VALUES(?, ?, ?, ?, ?, ?, ?)');
          for (final item in bList.whereType<Map<String, dynamic>>()) {
            final dom = item['domain'] as String? ?? '';
            final title = cleanSiteTitle(item['title'] as String? ?? '', dom);
            st.execute([peerId, item['day'], item['browser'], dom, item['ms'], title, item['url'] ?? '']);
          }
          st.dispose();
        }

        final btList = data['browser_timeline'] as List<dynamic>? ?? const [];
        if (btList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_browser_timeline(device, day, slot, browser, domain, title, ms) VALUES(?, ?, ?, ?, ?, ?, ?)');
          for (final item in btList.whereType<Map<String, dynamic>>()) {
            final dom = item['domain'] as String? ?? '';
            final title = cleanSiteTitle(item['title'] as String? ?? '', dom);
            st.execute([peerId, item['day'], item['slot'], item['browser'], dom, title, item['ms']]);
          }
          st.dispose();
        }

        final bpList = data['browser_pages'] as List<dynamic>? ?? const [];
        if (bpList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_browser_pages(device, day, browser, domain, page, ms, title, url) VALUES(?, ?, ?, ?, ?, ?, ?, ?)');
          for (final item in bpList.whereType<Map<String, dynamic>>()) {
            final dom = item['domain'] as String? ?? '';
            final title = cleanSiteTitle(item['title'] as String? ?? '', dom);
            st.execute([peerId, item['day'], item['browser'], dom, item['page'] ?? '', item['ms'] ?? 0, title, item['url'] ?? '']);
          }
          st.dispose();
        }

        final dsList = data['day_stats'] as List<dynamic>? ?? const [];
        if (dsList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_day_stats(device, day, kind, n) VALUES(?, ?, ?, ?)');
          for (final item in dsList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['kind'], item['n']]);
          }
          st.dispose();
        }

        final asList = data['app_stats'] as List<dynamic>? ?? const [];
        if (asList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_app_stats(device, day, app, kind, n) VALUES(?, ?, ?, ?, ?)');
          for (final item in asList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['app'], item['kind'], item['n']]);
          }
          st.dispose();
        }

        final ssList = data['slot_stats'] as List<dynamic>? ?? const [];
        if (ssList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_slot_stats(device, day, slot, app, kind, n) VALUES(?, ?, ?, ?, ?, ?)');
          for (final item in ssList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['slot'], item['app'], item['kind'], item['n']]);
          }
          st.dispose();
        }

        final rList = data['res'] as List<dynamic>? ?? const [];
        if (rList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_res(device, day, slot, app, cpu, ram, n, peak, ior, iow) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)');
          for (final item in rList.whereType<Map<String, dynamic>>()) {
            st.execute([
              peerId,
              item['day'],
              item['slot'],
              item['app'],
              item['cpu'] ?? 0,
              item['ram'] ?? 0,
              item['n'] ?? 0,
              item['peak'] ?? 0,
              item['ior'] ?? 0,
              item['iow'] ?? 0,
            ]);
          }
          st.dispose();
        }

        final smList = data['sysmon'] as List<dynamic>? ?? const [];
        if (smList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_sysmon(device, ts, kind, a, b) VALUES(?, ?, ?, ?, ?)');
          for (final item in smList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['ts'], item['kind'], item['a'] ?? 0, item['b'] ?? 0]);
          }
          st.dispose();
        }

        final afkList = data['afk'] as List<dynamic>? ?? const [];
        if (afkList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_afk(device, day, slot, app, ms) VALUES(?, ?, ?, ?, ?)');
          for (final item in afkList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['day'], item['slot'], item['app'], item['ms'] ?? 0]);
          }
          st.dispose();
        }

        final seList = data['sys_events'] as List<dynamic>? ?? const [];
        if (seList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_sys_events(device, ts, kind, duration_ms, extra) VALUES(?, ?, ?, ?, ?)');
          for (final item in seList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['ts'], item['kind'], item['duration_ms'] ?? 0, item['extra'] ?? '']);
          }
          st.dispose();
        }

        final prList = data['presence'] as List<dynamic>? ?? const [];
        if (prList.isNotEmpty) {
          final st = db.prepare('INSERT OR REPLACE INTO remote_presence(device, ts, client_id, name, details, state, raw) VALUES(?, ?, ?, ?, ?, ?, ?)');
          for (final item in prList.whereType<Map<String, dynamic>>()) {
            st.execute([peerId, item['ts'], item['client_id'] ?? '', item['name'] ?? '', item['details'] ?? '', item['state'] ?? '', item['raw'] ?? '']);
          }
          st.dispose();
        }

        db.execute('COMMIT');
      } catch (_) {
        db.execute('ROLLBACK');
        rethrow;
      }
      db.execute('PRAGMA wal_checkpoint(TRUNCATE)');
    } finally {
      db.dispose();
    }

    final inIv = data['sync_interval'];
    final inMin = inIv is Map ? (inIv['min'] as num?)?.toInt() ?? 0 : 0;
    final inTs = inIv is Map ? (inIv['ts'] as num?)?.toInt() ?? 0 : 0;
    final updated = [
      for (final p in peers.value)
        if (p.id == peerId)
          PeerDevice(
            id: p.id,
            name: name,
            platform: plat,
            host: host,
            port: port,
            token: p.token,
            lastSync: nowSec,
            version: ver.isNotEmpty ? ver : p.version,
            intervalMin: inTs > p.intervalTs && inMin >= 15 && inMin <= 1440 ? inMin : p.intervalMin,
            intervalTs: inTs > p.intervalTs && inMin >= 15 && inMin <= 1440 ? inTs : p.intervalTs,
          )
        else
          p,
    ];
    _savePeers(updated);
    version.value++;
  }
}
