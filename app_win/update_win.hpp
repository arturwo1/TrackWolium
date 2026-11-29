#pragma once
#include <cstdio>
#include <string>
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <ws2ipdef.h>
#include <winhttp.h>
#include <iphlpapi.h>
#include <ntddndis.h>
#include <netioapi.h>
#include <objbase.h>
#include <netlistmgr.h>
#include "common_win.hpp"

namespace app {

inline void set_tls_protocols(HINTERNET session) {
  DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
  protos |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos))) {
    protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
  }
}

inline std::wstring resolve_redirect_url(const std::wstring& host, INTERNET_SCHEME scheme, INTERNET_PORT port, const std::wstring& cur_path, const std::wstring& loc) {
  if (loc.rfind(L"http://", 0) == 0 || loc.rfind(L"https://", 0) == 0) return loc;
  std::wstring sch = scheme == INTERNET_SCHEME_HTTPS ? L"https" : L"http";
  if (loc.rfind(L"//", 0) == 0) return sch + L":" + loc;
  std::wstring base = sch + L"://" + host;
  bool def_port = (scheme == INTERNET_SCHEME_HTTPS && port == 443) || (scheme == INTERNET_SCHEME_HTTP && port == 80);
  if (!def_port && port > 0) base += L":" + std::to_wstring(port);
  if (!loc.empty() && loc[0] == L'/') return base + loc;
  size_t qm = cur_path.find(L'?');
  std::wstring p = qm == std::wstring::npos ? cur_path : cur_path.substr(0, qm);
  size_t sl = p.find_last_of(L'/');
  std::wstring dir = sl == std::wstring::npos ? L"/" : p.substr(0, sl + 1);
  return base + dir + loc;
}

inline bool http_get(const std::wstring& url, std::string& out) {
  HINTERNET session = WinHttpOpen(L"Wolium", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return false;
  set_tls_protocols(session);
  WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
  std::wstring cur = url;
  bool ok = false;
  for (int hop = 0; hop < 8; ++hop) {
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(cur.c_str(), 0, 0, &uc)) break;
    HINTERNET con = WinHttpConnect(session, host, uc.nPort, 0);
    if (!con) break;
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    bool redirect = false;
    std::wstring next_url;
    if (req) {
      DWORD disable = WINHTTP_DISABLE_REDIRECTS;
      WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
      const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
      if (WinHttpSendRequest(req, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
        DWORD code = 0;
        DWORD size = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
          std::vector<wchar_t> loc(4096, 0);
          DWORD loc_sz = static_cast<DWORD>(loc.size() * sizeof(wchar_t));
          if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc.data(), &loc_sz, WINHTTP_NO_HEADER_INDEX)) {
            std::wstring lw(loc.data());
            if (!lw.empty()) {
              next_url = resolve_redirect_url(host, uc.nScheme, uc.nPort, path, lw);
              redirect = true;
            }
          }
        } else if (code == 200) {
          ok = true;
          out.clear();
          char buf[8192];
          DWORD got = 0;
          while (WinHttpReadData(req, buf, sizeof(buf), &got) && got > 0) out.append(buf, got);
        }
      }
      WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(con);
    if (!redirect) break;
    cur = next_url;
  }
  WinHttpCloseHandle(session);
  return ok;
}

inline bool http_download(const std::wstring& url, const std::wstring& target, unsigned long long min_size) {
  HINTERNET session = WinHttpOpen(L"Wolium", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return false;
  set_tls_protocols(session);
  WinHttpSetTimeouts(session, 15000, 15000, 30000, 180000);
  std::wstring part = target + L".part";
  std::wstring cur = url;
  bool ok = false;
  for (int hop = 0; hop < 8; ++hop) {
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(cur.c_str(), 0, 0, &uc)) break;
    HINTERNET con = WinHttpConnect(session, host, uc.nPort, 0);
    if (!con) break;
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET req = WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    bool redirect = false;
    std::wstring next_url;
    if (req) {
      DWORD disable = WINHTTP_DISABLE_REDIRECTS;
      WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
      if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
        DWORD code = 0;
        DWORD size = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
          std::vector<wchar_t> loc(4096, 0);
          DWORD loc_sz = static_cast<DWORD>(loc.size() * sizeof(wchar_t));
          if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc.data(), &loc_sz, WINHTTP_NO_HEADER_INDEX)) {
            std::wstring lw(loc.data());
            if (!lw.empty()) {
              next_url = resolve_redirect_url(host, uc.nScheme, uc.nPort, path, lw);
              redirect = true;
            }
          }
        } else if (code == 200) {
          wchar_t lenText[32] = {};
          DWORD lenSize = sizeof(lenText);
          unsigned long long expected = 0;
          if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lenText, &lenSize, WINHTTP_NO_HEADER_INDEX)) expected = _wcstoui64(lenText, nullptr, 10);
          FILE* f = nullptr;
          if (_wfopen_s(&f, part.c_str(), L"wb") == 0 && f) {
            unsigned long long got = 0;
            std::vector<char> buf(65536);
            DWORD n = 0;
            bool clean = true;
            while (WinHttpReadData(req, buf.data(), static_cast<DWORD>(buf.size()), &n) && n > 0) {
              if (fwrite(buf.data(), 1, n, f) != n) {
                clean = false;
                break;
              }
              got += n;
            }
            fclose(f);
            ok = clean && got >= min_size && (expected == 0 || got == expected);
          }
        }
      }
      WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(con);
    if (!redirect) break;
    cur = next_url;
  }
  WinHttpCloseHandle(session);
  if (ok) ok = MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
  if (!ok) DeleteFileW(part.c_str());
  return ok;
}

inline std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

inline bool ui_window_open() {
  HWND h = nullptr;
  while ((h = FindWindowExW(nullptr, h, L"FLUTTER_RUNNER_WIN32_WINDOW", nullptr)) != nullptr) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) continue;
    wchar_t name[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    bool match = false;
    if (QueryFullProcessImageNameW(p, 0, name, &n)) {
      std::wstring full(name, n);
      size_t slash = full.find_last_of(L"\\/");
      std::wstring leaf = slash == std::wstring::npos ? full : full.substr(slash + 1);
      for (auto& c : leaf) c = static_cast<wchar_t>(towlower(c));
      match = leaf == L"wolium.exe";
    }
    CloseHandle(p);
    if (match) return true;
  }
  return false;
}

inline bool do_not_disturb() {
  HMODULE lib = LoadLibraryW(L"shell32.dll");
  if (!lib) return false;
  using Query = HRESULT(WINAPI*)(int*);
  auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(lib, "SHQueryUserNotificationState")));
  int state = 5;
  bool busy = false;
  if (query && SUCCEEDED(query(&state))) busy = state == 2 || state == 3 || state == 4 || state == 6;
  return busy;
}

inline bool unmetered_connection() {
  bool ok = true;
  HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  INetworkCostManager* manager = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_INetworkCostManager, reinterpret_cast<void**>(&manager))) && manager) {
    DWORD cost = 0;
    if (SUCCEEDED(manager->GetCost(&cost, nullptr))) ok = cost == 0 || (cost & NLM_CONNECTION_COST_UNRESTRICTED) != 0;
    manager->Release();
  }
  if (SUCCEEDED(init)) CoUninitialize();
  return ok;
}

inline unsigned long long net_octets() {
  HMODULE lib = LoadLibraryW(L"iphlpapi.dll");
  if (!lib) return 0;
  using Get = ULONG(WINAPI*)(PMIB_IF_TABLE2*);
  using Free = VOID(WINAPI*)(PVOID);
  auto get = reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(lib, "GetIfTable2")));
  auto release = reinterpret_cast<Free>(reinterpret_cast<void*>(GetProcAddress(lib, "FreeMibTable")));
  unsigned long long sum = 0;
  PMIB_IF_TABLE2 table = nullptr;
  if (get && release && get(&table) == NO_ERROR && table) {
    for (ULONG i = 0; i < table->NumEntries; ++i) {
      const MIB_IF_ROW2& row = table->Table[i];
      if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.OperStatus != IfOperStatusUp) continue;
      sum += row.InOctets + row.OutOctets;
    }
    release(table);
  }
  FreeLibrary(lib);
  return sum;
}

inline bool traffic_flowing() {
  unsigned long long a = net_octets();
  Sleep(1000);
  unsigned long long b = net_octets();
  return b > a && b - a > 16 * 1024;
}

inline bool json_value(const std::string& s, const std::string& key, size_t& pos, std::string& value) {
  std::string needle = "\"" + key + "\"";
  size_t p = s.find(needle, pos);
  if (p == std::string::npos) return false;
  p = s.find(':', p + needle.size());
  if (p == std::string::npos) return false;
  ++p;
  while (p < s.size() && (s[p] == ' ' || s[p] == '\n' || s[p] == '\r' || s[p] == '\t')) ++p;
  if (p >= s.size() || s[p] != '"') {
    pos = p;
    return json_value(s, key, pos, value);
  }
  size_t e = s.find('"', p + 1);
  if (e == std::string::npos) return false;
  value = s.substr(p + 1, e - p - 1);
  pos = e + 1;
  return true;
}

inline std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \r\n\t");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \r\n\t");
  return s.substr(a, b - a + 1);
}

inline int compare_versions(const std::string& a, const std::string& b) {
  auto parts = [](const std::string& v) {
    std::vector<int> out;
    int cur = 0;
    bool any = false;
    for (char c : v) {
      if (c >= '0' && c <= '9') {
        cur = cur * 10 + (c - '0');
        any = true;
      } else if (c == '.') {
        out.push_back(any ? cur : 0);
        cur = 0;
        any = false;
      }
    }
    out.push_back(any ? cur : 0);
    return out;
  };
  std::vector<int> x = parts(a);
  std::vector<int> y = parts(b);
  size_t n = x.size() > y.size() ? x.size() : y.size();
  for (size_t i = 0; i < n; ++i) {
    int p = i < x.size() ? x[i] : 0;
    int q = i < y.size() ? y[i] : 0;
    if (p != q) return p < q ? -1 : 1;
  }
  return 0;
}

inline std::string latest_version() {
  std::string body;
  if (!http_get(L"https://github.com/arturwo1/trackwolium/releases/latest/download/version.txt", body)) return "";
  body = trim(body);
  if (body.empty() || body.size() > 32) return "";
  for (char c : body) {
    if (!(c == '.' || (c >= '0' && c <= '9'))) return "";
  }
  return body;
}

inline std::string installed_version() {
  std::string out;
  FILE* f = nullptr;
  if (_wfopen_s(&f, sibling(L"version.txt").c_str(), L"rb") == 0 && f) {
    char buf[128];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    out.assign(buf, n);
    out = trim(out);
    if (!out.empty()) return out;
  }
#ifdef TW_VERSION_STR
  return trim(std::string(TW_VERSION_STR));
#else
  return "";
#endif
}

}
