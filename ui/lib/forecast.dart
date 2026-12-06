const fallbackRowsPerDay = 2500;
const minHistoryDays = 3;
const rowBaseBytes = 40;
const timeRowBytes = 5;
const sysSamplesPerDay = 144;
const sysRamRowBytes = 24;
const sysDiskRowBytes = 28;
const defaultDiskCount = 2;
const forecastDays = 30;

const procMetricIds = ['cpu', 'ram', 'peak', 'ior', 'iow'];
const sysMetricIds = ['sysram', 'sysdisk'];
const allMetricIds = [...procMetricIds, ...sysMetricIds];

const fieldBytes = {'cpu': 3, 'ram': 4, 'peak': 3, 'ior': 4, 'iow': 4};

class Forecast {
  const Forecast({required this.rowsPerDay, required this.measured, required this.perMetric, required this.base, required this.time, required this.total});

  final int rowsPerDay;
  final bool measured;
  final Map<String, int> perMetric;
  final int base;
  final int time;
  final int total;
}

int _rows(int histRows, int histDays) => histDays >= minHistoryDays && histRows > 0 ? (histRows / histDays).ceil() : fallbackRowsPerDay;

Forecast forecastDb({required Set<String> enabled, bool timeOn = true, required int histRows, required int histDays, int disks = defaultDiskCount}) {
  final rows = _rows(histRows, histDays);
  final measured = histDays >= minHistoryDays && histRows > 0;
  final anyProc = procMetricIds.any(enabled.contains);
  final base = anyProc ? rows * forecastDays * rowBaseBytes : 0;
  final per = <String, int>{};
  final time = timeOn ? rows * forecastDays * timeRowBytes : 0;
  var total = base + time;
  for (final m in allMetricIds) {
    final on = enabled.contains(m);
    final cost = metricCost(m, rows: rows, disks: disks);
    per[m] = cost;
    if (on) total += cost;
  }
  return Forecast(rowsPerDay: rows, measured: measured, perMetric: per, base: base, time: time, total: total);
}

int metricCost(String id, {required int rows, int disks = defaultDiskCount}) {
  switch (id) {
    case 'sysram':
      return sysSamplesPerDay * forecastDays * sysRamRowBytes;
    case 'sysdisk':
      return sysSamplesPerDay * forecastDays * sysDiskRowBytes * (disks < 1 ? 1 : disks);
    default:
      return rows * forecastDays * (fieldBytes[id] ?? 0);
  }
}

int baseCost(int rows) => rows * forecastDays * rowBaseBytes;

String formatSize(int bytes, List<String> units) {
  if (bytes <= 0) return '0 ${units[0]}';
  const k = 1024;
  if (bytes < k * k) return '${(bytes / k).ceil()} ${units[0]}';
  if (bytes < k * k * k) {
    final v = bytes / (k * k);
    return '${v < 10 ? v.toStringAsFixed(1) : v.round()} ${units[1]}';
  }
  final g = bytes / (k * k * k);
  return '${g < 10 ? g.toStringAsFixed(1) : g.round()} ${units[2]}';
}


typedef BatteryItem = ({String key, double value, bool perHour});

List<BatteryItem> batteryImpact({
  required bool android,
  required bool resident,
  required bool localApi,
  required bool browser,
  required bool discord,
  required bool resources,
  required bool lowAlert,
  required List<int> peerIntervals,
}) {
  final out = <BatteryItem>[];
  if (android) {
    out.add((key: 'batBase', value: 0.15, perHour: false));
    if (resident) out.add((key: 'batResident', value: 0.5, perHour: false));
    if (localApi) out.add((key: 'batApi', value: 0.3, perHour: false));
    if (browser) out.add((key: 'batBrowser', value: 0.5, perHour: true));
    var sync = 0.0;
    for (final m in peerIntervals) {
      sync += 0.01 * 1440 / (m < 15 ? 15 : m);
    }
    if (peerIntervals.isNotEmpty) out.add((key: 'batSync', value: sync, perHour: false));
    if (lowAlert) out.add((key: 'batLowAlert', value: 0, perHour: false));
    return out;
  }
  out.add((key: 'batBase', value: 0.1, perHour: true));
  if (resources) out.add((key: 'batResources', value: 0.1, perHour: true));
  if (localApi) out.add((key: 'batApi', value: 0.02, perHour: true));
  if (discord) out.add((key: 'batRpc', value: 0.05, perHour: true));
  var sync = 0.0;
  for (final m in peerIntervals) {
    sync += 0.01 * 60 / (m < 15 ? 15 : m);
  }
  if (peerIntervals.isNotEmpty) out.add((key: 'batSync', value: sync, perHour: true));
  return out;
}

String formatPct(double v) => v < 0.05 ? '0' : v.toStringAsFixed(1);
