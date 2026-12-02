import 'data.dart';

/// Forecast for the activity chart. Builds a per weekday / 30-minute slot
/// profile (per app and state) from recent history and replays it into
/// the future and into the time before the first recorded data.
class Projection {
  const Projection(this.contribs, this.spans);

  static const empty = Projection([], []);

  final List<Contrib> contribs;
  final List<({double a, double b})> spans;

  static const slotSec = 1800;
  static const minActiveDays = 3;

  /// [hist] must come from `contribs(histFirst, ..., bin = 6)`; times are
  /// seconds relative to [histFirst]. [first] is the chart origin; the
  /// forecast covers [fromSec, toSec) relative to it where there is no
  /// real data: after [nowSec] or before [firstDataSec].
  static Projection build({
    required List<Contrib> hist,
    required DateTime histFirst,
    required DateTime first,
    required int fromSec,
    required int toSec,
    required int nowSec,
    required int? firstDataSec,
  }) {
    if (hist.isEmpty || toSec <= fromSec) return empty;
    final profile = List.generate(7, (_) => <int, Map<String, List<double>>>{});
    final wdDays = List<Set<int>>.generate(7, (_) => <int>{});
    final allDays = <int>{};
    final dayTotals = <int, double>{};
    for (final c in hist) {
      if (c.state < 0 || c.state > 2 || c.ms <= 0) continue;
      final day = c.start ~/ 86400;
      final d = DateTime(histFirst.year, histFirst.month, histFirst.day + day);
      final wd = d.weekday - 1;
      final slot = ((c.start % 86400) ~/ slotSec);
      wdDays[wd].add(day);
      allDays.add(day);
      dayTotals[day] = (dayTotals[day] ?? 0) + c.ms;
      final m = profile[wd].putIfAbsent(slot, () => {});
      m.putIfAbsent(c.app, () => [0, 0, 0])[c.state] += c.ms.toDouble();
    }
    if (allDays.length < minActiveDays) return empty;

    // Overall level: last week against the whole window, kept modest.
    final sorted = allDays.toList()..sort();
    final lastDay = sorted.last;
    final recent = sorted.where((d) => d > lastDay - 7).toList();
    var recentAvg = 0.0;
    for (final d in recent) {
      recentAvg += dayTotals[d] ?? 0;
    }
    recentAvg = recent.isEmpty ? 0 : recentAvg / recent.length;
    var allAvg = 0.0;
    for (final v in dayTotals.values) {
      allAvg += v;
    }
    allAvg /= allDays.length;
    final level = allAvg <= 0 ? 1.0 : (recentAvg / allAvg).clamp(0.75, 1.25).toDouble();

    // Weekdays without own history borrow the average of all weekdays.
    final fallback = <int, Map<String, List<double>>>{};
    for (final p in profile) {
      p.forEach((slot, apps) {
        final m = fallback.putIfAbsent(slot, () => {});
        apps.forEach((app, v) {
          final t = m.putIfAbsent(app, () => [0, 0, 0]);
          for (var i = 0; i < 3; i++) {
            t[i] += v[i];
          }
        });
      });
    }

    final out = <Contrib>[];
    final spans = <({double a, double b})>[];
    void addSpan(int a, int b) {
      if (spans.isNotEmpty && spans.last.b == a.toDouble()) {
        spans[spans.length - 1] = (a: spans.last.a, b: b.toDouble());
      } else {
        spans.add((a: a.toDouble(), b: b.toDouble()));
      }
    }

    if (toSec - fromSec > 31 * 86400) {
      Map<String, List<double>> sum(Iterable<Map<String, List<double>>> slots) {
        final m = <String, List<double>>{};
        for (final apps in slots) {
          apps.forEach((app, v) {
            final t = m.putIfAbsent(app, () => [0, 0, 0]);
            for (var i = 0; i < 3; i++) {
              t[i] += v[i];
            }
          });
        }
        return m;
      }

      final perWd = [for (var w = 0; w < 7; w++) sum(profile[w].values)];
      final all = sum(fallback.values);
      var day = DateTime(first.year, first.month, first.day + (fromSec ~/ 86400));
      for (var n = fromSec ~/ 86400; n * 86400 < toSec; n++) {
        final ds = day.difference(first).inSeconds;
        day = DateTime(first.year, first.month, first.day + n + 1);
        final de = day.difference(first).inSeconds;
        final future = ds >= nowSec;
        final past = firstDataSec != null && de <= firstDataSec;
        if (!future && !past) continue;
        final wd = DateTime(first.year, first.month, first.day + n).weekday - 1;
        final own = wdDays[wd].length;
        final apps = own > 0 ? perWd[wd] : all;
        final div = own > 0 ? own.toDouble() : allDays.length.toDouble();
        addSpan(ds, de);
        apps.forEach((app, v) {
          for (var st = 0; st < 3; st++) {
            final ms = (v[st] / div * level).round();
            if (ms > 0) out.add(Contrib(ds, de, app, st, ms));
          }
        });
      }
      return Projection(out, spans);
    }

    var s = (fromSec ~/ slotSec) * slotSec;
    for (; s < toSec; s += slotSec) {
      final e = s + slotSec;
      final future = s >= nowSec;
      final past = firstDataSec != null && e <= firstDataSec;
      if (!future && !past) continue;
      final t = first.add(Duration(seconds: s));
      final wd = t.weekday - 1;
      final slot = (t.hour * 3600 + t.minute * 60) ~/ slotSec;
      final n = wdDays[wd].length;
      Map<String, List<double>>? apps;
      var div = 1.0;
      if (n > 0) {
        apps = profile[wd][slot];
        div = n.toDouble();
      } else {
        apps = fallback[slot];
        div = allDays.length.toDouble();
      }
      addSpan(s, e);
      if (apps == null) continue;
      apps.forEach((app, v) {
        for (var st = 0; st < 3; st++) {
          final ms = (v[st] / div * level).round();
          if (ms > 0) out.add(Contrib(s, e, app, st, ms));
        }
      });
    }
    return Projection(out, spans);
  }
}
