import 'dart:convert';
import 'dart:ffi';
import 'posix.dart';
import 'dart:io';
import 'dart:typed_data';
import 'package:ffi/ffi.dart';

const _fileMapRead = 4;
const _eventModify = 2;
const _synchronize = 0x00100000;
const _swShow = 5;
const _swRestore = 9;

final DynamicLibrary? _k32 = Platform.isWindows ? DynamicLibrary.open('kernel32.dll') : null;
final DynamicLibrary? _u32 = Platform.isWindows ? DynamicLibrary.open('user32.dll') : null;

final _openMapping = _k32?.lookupFunction<IntPtr Function(Uint32, Int32, Pointer<Utf16>), int Function(int, int, Pointer<Utf16>)>('OpenFileMappingW');
final _mapView = _k32?.lookupFunction<Pointer<Void> Function(IntPtr, Uint32, Uint32, Uint32, IntPtr), Pointer<Void> Function(int, int, int, int, int)>('MapViewOfFile');
final _unmapView = _k32?.lookupFunction<Int32 Function(Pointer<Void>), int Function(Pointer<Void>)>('UnmapViewOfFile');
final _closeHandle = _k32?.lookupFunction<Int32 Function(IntPtr), int Function(int)>('CloseHandle');
final _powerStatus = _k32?.lookupFunction<Int32 Function(Pointer<Uint8>), int Function(Pointer<Uint8>)>('GetSystemPowerStatus');
final _tick = _k32?.lookupFunction<Uint64 Function(), int Function()>('GetTickCount64');
final _openEvent = _k32?.lookupFunction<IntPtr Function(Uint32, Int32, Pointer<Utf16>), int Function(int, int, Pointer<Utf16>)>('OpenEventW');
final _setEvent = _k32?.lookupFunction<Int32 Function(IntPtr), int Function(int)>('SetEvent');
final _openMutex = _k32?.lookupFunction<IntPtr Function(Uint32, Int32, Pointer<Utf16>), int Function(int, int, Pointer<Utf16>)>('OpenMutexW');
final _createMutex = _k32?.lookupFunction<IntPtr Function(Pointer<Void>, Int32, Pointer<Utf16>), int Function(Pointer<Void>, int, Pointer<Utf16>)>('CreateMutexW');
final _findWindow = _u32?.lookupFunction<IntPtr Function(Pointer<Utf16>, Pointer<Utf16>), int Function(Pointer<Utf16>, Pointer<Utf16>)>('FindWindowW');
final _isIconic = _u32?.lookupFunction<Int32 Function(IntPtr), int Function(int)>('IsIconic');
final _showWindow = _u32?.lookupFunction<Int32 Function(IntPtr, Int32), int Function(int, int)>('ShowWindow');
final _setForeground = _u32?.lookupFunction<Int32 Function(IntPtr), int Function(int)>('SetForegroundWindow');

int? heartbeatAgeMs() {
  if (!Platform.isWindows) return Platform.isAndroid ? 0 : posixHeartbeatAgeMs();
  if (_openMapping == null) return null;
  final name = r'Local\TrackWolium.Heartbeat'.toNativeUtf16();
  try {
    final map = _openMapping!(_fileMapRead, 0, name);
    if (map == 0) return null;
    try {
      final view = _mapView!(map, _fileMapRead, 0, 0, 8);
      if (view == nullptr) return null;
      final value = view.cast<Int64>().value;
      _unmapView!(view);
      if (value == 0) return null;
      return _tick!() - value;
    } finally {
      _closeHandle!(map);
    }
  } finally {
    calloc.free(name);
  }
}

void requestFlush() {
  if (!Platform.isWindows) {
    if (Platform.isLinux || Platform.isMacOS) posixRequestFlush();
    return;
  }
  if (_openEvent == null) return;
  final name = r'Local\TrackWolium.CoreFlush'.toNativeUtf16();
  try {
    final ev = _openEvent!(_eventModify, 0, name);
    if (ev == 0) return;
    _setEvent!(ev);
    _closeHandle!(ev);
  } finally {
    calloc.free(name);
  }
}

bool claimSingleInstance() {
  if (!Platform.isWindows) return Platform.isLinux || Platform.isMacOS ? posixClaimSingleInstance() : true;
  if (_openMutex == null) return true;
  final name = r'Local\Wolium.Ui'.toNativeUtf16();
  try {
    final existing = _openMutex!(_synchronize, 0, name);
    if (existing != 0) {
      _closeHandle!(existing);
      focusExistingWindow();
      return false;
    }
    _createMutex!(nullptr, 0, name);
    return true;
  } finally {
    calloc.free(name);
  }
}

void focusExistingWindow() {
  if (_findWindow == null) return;
  final title = 'Wolium'.toNativeUtf16();
  final cls = 'FLUTTER_RUNNER_WIN32_WINDOW'.toNativeUtf16();
  try {
    final hwnd = _findWindow!(cls, title);
    if (hwnd == 0) return;
    final iconic = _isIconic != null && _isIconic!(hwnd) != 0;
    _showWindow!(hwnd, iconic ? _swRestore : _swShow);
    _setForeground!(hwnd);
  } finally {
    calloc.free(title);
    calloc.free(cls);
  }
}

String? readLive() {
  if (!Platform.isWindows) return Platform.isLinux || Platform.isMacOS ? posixReadLive() : null;
  if (_openMapping == null) return null;
  final name = r'Local\TrackWolium.Live'.toNativeUtf16();
  try {
    final map = _openMapping!(_fileMapRead, 0, name);
    if (map == 0) return null;
    try {
      final view = _mapView!(map, _fileMapRead, 0, 0, 0);
      if (view == nullptr) return null;
      try {
        final len = view.cast<Int32>().value;
        if (len <= 0 || len > 256 * 1024 - 8) return null;
        final bytes = Uint8List.fromList(view.cast<Uint8>().elementAt(8).asTypedList(len));
        if (view.cast<Int32>().value != len) return null;
        return utf8.decode(bytes, allowMalformed: true);
      } finally {
        _unmapView!(view);
      }
    } finally {
      _closeHandle!(map);
    }
  } finally {
    calloc.free(name);
  }
}

final _getPlacement = _u32?.lookupFunction<Int32 Function(IntPtr, Pointer<Int32>), int Function(int, Pointer<Int32>)>('GetWindowPlacement');
final _setPlacement = _u32?.lookupFunction<Int32 Function(IntPtr, Pointer<Int32>), int Function(int, Pointer<Int32>)>('SetWindowPlacement');
final _monitorFromRect = _u32?.lookupFunction<IntPtr Function(Pointer<Int32>, Uint32), int Function(Pointer<Int32>, int)>('MonitorFromRect');

int _mainWindow() {
  if (_findWindow == null) return 0;
  final cls = 'FLUTTER_RUNNER_WIN32_WINDOW'.toNativeUtf16();
  try {
    return _findWindow!(cls, Pointer<Utf16>.fromAddress(0));
  } finally {
    calloc.free(cls);
  }
}

class WindowBox {
  const WindowBox(this.left, this.top, this.right, this.bottom, this.maximized);

  final int left;
  final int top;
  final int right;
  final int bottom;
  final bool maximized;
}

WindowBox? readWindowBox() {
  final h = _mainWindow();
  if (h == 0 || _getPlacement == null) return null;
  final p = calloc<Int32>(11);
  try {
    p[0] = 44;
    if (_getPlacement!(h, p) == 0) return null;
    final show = p[2];
    if (show == 2) return null;
    return WindowBox(p[7], p[8], p[9], p[10], show == 3);
  } finally {
    calloc.free(p);
  }
}

bool boxVisible(WindowBox b) {
  if (_monitorFromRect == null) return true;
  if (b.right - b.left < 300 || b.bottom - b.top < 240) return false;
  final r = calloc<Int32>(4);
  try {
    r[0] = b.left;
    r[1] = b.top;
    r[2] = b.right;
    r[3] = b.top + 48;
    return _monitorFromRect!(r, 0) != 0;
  } finally {
    calloc.free(r);
  }
}

void applyWindowBox(WindowBox b) {
  final h = _mainWindow();
  if (h == 0 || _getPlacement == null || _setPlacement == null) return;
  final p = calloc<Int32>(11);
  try {
    p[0] = 44;
    if (_getPlacement!(h, p) == 0) return;
    p[1] = 0;
    p[2] = b.maximized ? 3 : 1;
    p[7] = b.left;
    p[8] = b.top;
    p[9] = b.right;
    p[10] = b.bottom;
    _setPlacement!(h, p);
  } finally {
    calloc.free(p);
  }
}

void maximizeMainWindow() {
  final h = _mainWindow();
  if (h != 0) _showWindow?.call(h, 3);
}

final DynamicLibrary? _comdlg = Platform.isWindows ? DynamicLibrary.open('comdlg32.dll') : null;
final _getOpen = _comdlg?.lookupFunction<Int32 Function(Pointer<Uint8>), int Function(Pointer<Uint8>)>('GetOpenFileNameW');
final _getSave = _comdlg?.lookupFunction<Int32 Function(Pointer<Uint8>), int Function(Pointer<Uint8>)>('GetSaveFileNameW');

Pointer<Uint16> _wide(String s, {int tail = 1}) {
  final units = s.codeUnits;
  final p = calloc<Uint16>(units.length + tail);
  for (var i = 0; i < units.length; i++) {
    p[i] = units[i];
  }
  return p;
}

String? saveFileDialog({required String title, required String filter, required String name, required String ext, String? dir}) {
  if (_getSave == null) return null;
  final ofn = calloc<Uint8>(152);
  final file = calloc<Uint16>(1024);
  final nameUnits = name.codeUnits;
  for (var i = 0; i < nameUnits.length && i < 1000; i++) {
    file[i] = nameUnits[i];
  }
  final filterP = _wide(filter, tail: 2);
  final titleP = _wide(title);
  final extP = _wide(ext);
  final dirP = _wide(dir ?? '');
  try {
    final bd = ofn.asTypedList(152).buffer.asByteData();
    bd.setUint32(0, 152, Endian.little);
    bd.setUint64(8, _mainWindow(), Endian.little);
    bd.setUint64(24, filterP.address, Endian.little);
    bd.setUint32(44, 1, Endian.little);
    bd.setUint64(48, file.address, Endian.little);
    bd.setUint32(56, 1024, Endian.little);
    if (dir != null) bd.setUint64(80, dirP.address, Endian.little);
    bd.setUint64(88, titleP.address, Endian.little);
    bd.setUint32(96, 0x2 | 0x8 | 0x800 | 0x80000, Endian.little);
    bd.setUint64(104, extP.address, Endian.little);
    if (_getSave!(ofn) == 0) return null;
    return file.cast<Utf16>().toDartString();
  } finally {
    calloc.free(ofn);
    calloc.free(file);
    calloc.free(filterP);
    calloc.free(titleP);
    calloc.free(extP);
    calloc.free(dirP);
  }
}

final _snapshot = _k32?.lookupFunction<IntPtr Function(Uint32, Uint32), int Function(int, int)>('CreateToolhelp32Snapshot');
final _procFirst = _k32?.lookupFunction<Int32 Function(IntPtr, Pointer<Uint8>), int Function(int, Pointer<Uint8>)>('Process32FirstW');
final _procNext = _k32?.lookupFunction<Int32 Function(IntPtr, Pointer<Uint8>), int Function(int, Pointer<Uint8>)>('Process32NextW');
final _openProcess = _k32?.lookupFunction<IntPtr Function(Uint32, Int32, Uint32), int Function(int, int, int)>('OpenProcess');
final _queryImage = _k32?.lookupFunction<Int32 Function(IntPtr, Uint32, Pointer<Utf16>, Pointer<Uint32>), int Function(int, int, Pointer<Utf16>, Pointer<Uint32>)>('QueryFullProcessImageNameW');

List<String> runningProcessPaths(bool Function(String exeName) match) {
  if (!Platform.isWindows || _snapshot == null || _procFirst == null || _procNext == null || _openProcess == null || _queryImage == null) return [];
  const entrySize = 568;
  final out = <String>[];
  final seen = <String>{};
  final snap = _snapshot!(2, 0);
  if (snap == 0 || snap == -1) return out;
  final entry = calloc<Uint8>(entrySize);
  final buf = calloc<Uint16>(32768).cast<Utf16>();
  final len = calloc<Uint32>();
  try {
    entry.cast<Uint32>().value = entrySize;
    var ok = _procFirst!(snap, entry) != 0;
    while (ok) {
      final pid = entry.elementAt(8).cast<Uint32>().value;
      final name = entry.elementAt(44).cast<Utf16>().toDartString();
      if (match(name)) {
        final h = _openProcess!(0x1000, 0, pid);
        if (h != 0) {
          len.value = 32768;
          if (_queryImage!(h, 0, buf, len) != 0) {
            final path = buf.toDartString(length: len.value);
            if (seen.add(path.toLowerCase())) out.add(path);
          }
          _closeHandle!(h);
        }
      }
      ok = _procNext!(snap, entry) != 0;
    }
  } finally {
    _closeHandle!(snap);
    calloc.free(entry);
    calloc.free(buf);
    calloc.free(len);
  }
  return out;
}

List<String> runningDiscordPaths() => runningProcessPaths((n) {
      final l = n.toLowerCase();
      return l.startsWith('discord') && l.endsWith('.exe') && l != 'discord rpc.exe';
    });

String? openFileDialog({required String title, required String filter}) {
  if (_getOpen == null) return null;
  final ofn = calloc<Uint8>(152);
  final file = calloc<Uint16>(1024);
  final filterP = _wide(filter, tail: 2);
  final titleP = _wide(title);
  try {
    final bd = ofn.asTypedList(152).buffer.asByteData();
    bd.setUint32(0, 152, Endian.little);
    bd.setUint64(8, _mainWindow(), Endian.little);
    bd.setUint64(24, filterP.address, Endian.little);
    bd.setUint32(44, 1, Endian.little);
    bd.setUint64(48, file.address, Endian.little);
    bd.setUint32(56, 1024, Endian.little);
    bd.setUint64(88, titleP.address, Endian.little);
    bd.setUint32(96, 0x4 | 0x800 | 0x1000 | 0x80000, Endian.little);
    if (_getOpen!(ofn) == 0) return null;
    return file.cast<Utf16>().toDartString();
  } finally {
    calloc.free(ofn);
    calloc.free(file);
    calloc.free(filterP);
    calloc.free(titleP);
  }
}


bool winHasBattery() {
  final fn = _powerStatus;
  if (fn == null) return true;
  final buf = calloc<Uint8>(16);
  try {
    if (fn(buf) == 0) return true;
    final ac = buf[0];
    final flag = buf[1];
    final pct = buf[2];
    return flag != 255 && (flag & 128) == 0 && pct <= 100 && !(ac == 1 && flag == 0 && pct == 0);
  } finally {
    calloc.free(buf);
  }
}
