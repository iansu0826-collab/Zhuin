#include "update_net.h"
#include "update_core.h"
#include <netlistmgr.h>
#include <vector>
#include <winhttp.h>

namespace {

struct Handle {
  HINTERNET h = nullptr;
  Handle(HINTERNET x) : h(x) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() {
    if (h) WinHttpCloseHandle(h);
  }
  operator HINTERNET() const { return h; }
};

// Sends one GET and hands the answer to `use(request, status)`.
template <class Use>
bool Get(const std::wstring& url, const std::wstring& headers, Use use) {
  URL_COMPONENTS u = {sizeof(u)};
  wchar_t host[256] = {}, path[2048] = {};
  u.lpszHostName = host;
  u.dwHostNameLength = 256;
  u.lpszUrlPath = path;
  u.dwUrlPathLength = 2048;
  if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u)) return false;
  bool secure = u.nScheme == INTERNET_SCHEME_HTTPS;
#ifndef ZHUIN_UPDATE_TEST
  if (!secure) return false;
#endif
  Handle session(WinHttpOpen(L"Zhuin-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session) return false;
  WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
  Handle conn(WinHttpConnect(session, host, u.nPort, 0));
  if (!conn) return false;
  Handle req(WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0));
  if (!req) return false;
  DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
  WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
  // GitHub sends downloads on to another host; never from https to http.
  DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
  WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
  if (!WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1),
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(req, nullptr))
    return false;
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                           WINHTTP_NO_HEADER_INDEX))
    return false;
  return use(static_cast<HINTERNET>(req), static_cast<int>(status));
}

}  // namespace

std::wstring UpdateBaseUrl() {
#ifdef ZHUIN_UPDATE_TEST
  wchar_t buf[512];
  const DWORD n = GetEnvironmentVariableW(L"ZHUIN_TEST_URL", buf, 512);
  return std::wstring(buf, n < 512 ? n : 0);
#else
  return std::wstring(kUpdateRepo) + L"/releases";
#endif
}

bool HttpGet(const std::wstring& url, size_t max, std::string* body, int* status) {
  body->clear();
  return Get(url, L"", [&](HINTERNET req, int code) {
    *status = code;
    std::vector<char> buf(16384);
    for (;;) {
      DWORD got = 0;
      if (!WinHttpReadData(req, buf.data(), static_cast<DWORD>(buf.size()), &got)) return false;
      if (got == 0) return true;
      if (body->size() + got > max) return false;
      body->append(buf.data(), got);
    }
  });
}

std::wstring HttpDownload(const std::wstring& url, const std::wstring& path, unsigned long long size,
                          const std::function<void(unsigned long long)>& progress) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return L"disk";
  LARGE_INTEGER have = {};
  GetFileSizeEx(f, &have);
  auto cut = [&](unsigned long long to) {
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(to);
    return SetFilePointerEx(f, at, nullptr, FILE_BEGIN) && SetEndOfFile(f);
  };
  unsigned long long done = static_cast<unsigned long long>(have.QuadPart);
  if (done > size) done = 0;
  std::wstring error = L"net";
  // A connection that breaks is continued a few times before giving up until the next run.
  for (int attempt = 0; attempt < 4 && done < size && error == L"net"; ++attempt) {
    if (attempt) Sleep(2000 * attempt);
    if (!cut(done)) {
      error = L"disk";
      break;
    }
    const std::wstring range = done ? L"Range: bytes=" + std::to_wstring(done) + L"-\r\n" : L"";
    Get(url, range, [&](HINTERNET req, int code) {
      if (code == 200 && done) {  // the whole file again
        done = 0;
        if (!cut(0)) {
          error = L"disk";
          return false;
        }
      } else if (code != 200 && code != 206) {
        return false;
      }
      std::vector<char> buf(1 << 18);
      while (done < size) {
        DWORD got = 0, wrote = 0;
        if (!WinHttpReadData(req, buf.data(), static_cast<DWORD>(buf.size()), &got)) return false;
        if (got == 0) return true;
        if (done + got > size) got = static_cast<DWORD>(size - done);  // longer than signed: the checksum fails
        if (!WriteFile(f, buf.data(), got, &wrote, nullptr) || wrote != got) {
          error = GetLastError() == ERROR_DISK_FULL ? L"space" : L"disk";
          return false;
        }
        done += got;
        progress(done);
      }
      return true;
    });
  }
  CloseHandle(f);
  return done == size ? L"" : error;
}

bool NetworkMetered() {
  INetworkCostManager* mgr = nullptr;
  DWORD cost = NLM_CONNECTION_COST_UNKNOWN;
  if (SUCCEEDED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&mgr)))) {
    mgr->GetCost(&cost, nullptr);
    mgr->Release();
  }
  return (cost & (NLM_CONNECTION_COST_FIXED | NLM_CONNECTION_COST_VARIABLE | NLM_CONNECTION_COST_ROAMING | NLM_CONNECTION_COST_OVERDATALIMIT)) != 0;
}
