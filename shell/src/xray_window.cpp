#include "xray_window.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>

#include "zhuin.h"

namespace {

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

bool FileExistsW(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsW(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring ExeDir() {
  wchar_t buf[MAX_PATH * 2] = {};
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
  if (n == 0) return L".";
  std::wstring s(buf, n);
  size_t slash = s.find_last_of(L"\\/");
  return slash == std::wstring::npos ? L"." : s.substr(0, slash);
}

// Minimal JSON string/number/array helpers tailored to zhuin_session_xray_json output.
std::string JsonExtractString(const std::string& j, const std::string& key, size_t from = 0) {
  std::string pat = "\"" + key + "\":\"";
  size_t p = j.find(pat, from);
  if (p == std::string::npos) return {};
  p += pat.size();
  std::string out;
  while (p < j.size() && j[p] != '"') {
    if (j[p] == '\\' && p + 1 < j.size()) {
      ++p;
      if (j[p] == 'n') out.push_back('\n');
      else if (j[p] == 't') out.push_back('\t');
      else out.push_back(j[p]);
    } else {
      out.push_back(j[p]);
    }
    ++p;
  }
  return out;
}

std::string JsonExtractRaw(const std::string& j, const std::string& key, size_t from = 0) {
  std::string pat = "\"" + key + "\":";
  size_t p = j.find(pat, from);
  if (p == std::string::npos) return {};
  p += pat.size();
  size_t e = p;
  while (e < j.size() && j[e] != ',' && j[e] != '}' && j[e] != ']') ++e;
  return j.substr(p, e - p);
}

struct RankEntry {
  std::string text;
  std::string score;
  std::string neural;
};

std::vector<RankEntry> JsonExtractRankArray(const std::string& j, const std::string& key) {
  std::vector<RankEntry> out;
  std::string pat = "\"" + key + "\":[";
  size_t p = j.find(pat);
  if (p == std::string::npos) return out;
  p += pat.size();
  size_t endArr = j.find(']', p);
  if (endArr == std::string::npos) return out;
  while (p < endArr) {
    size_t ob = j.find('{', p);
    if (ob == std::string::npos || ob >= endArr) break;
    size_t cb = j.find('}', ob);
    if (cb == std::string::npos || cb > endArr) break;
    std::string obj = j.substr(ob, cb - ob + 1);
    RankEntry r;
    r.text = JsonExtractString(obj, "text");
    r.score = JsonExtractRaw(obj, "score");
    r.neural = JsonExtractRaw(obj, "neural");
    out.push_back(std::move(r));
    p = cb + 1;
  }
  return out;
}

std::vector<std::string> JsonExtractStringArray(const std::string& j, const std::string& key) {
  std::vector<std::string> out;
  std::string pat = "\"" + key + "\":[";
  size_t p = j.find(pat);
  if (p == std::string::npos) return out;
  p += pat.size();
  size_t endArr = j.find(']', p);
  if (endArr == std::string::npos) return out;
  while (p < endArr) {
    size_t q1 = j.find('"', p);
    if (q1 == std::string::npos || q1 >= endArr) break;
    size_t q2 = j.find('"', q1 + 1);
    if (q2 == std::string::npos || q2 > endArr) break;
    out.push_back(j.substr(q1 + 1, q2 - q1 - 1));
    p = q2 + 1;
  }
  return out;
}

struct XRayFfi {
  HMODULE dll = nullptr;
  ZhuinEngine* eng = nullptr;
  ZhuinSession* sess = nullptr;
  decltype(&zhuin_open) open = nullptr;
  decltype(&zhuin_close) close = nullptr;
  decltype(&zhuin_session_new) snew = nullptr;
  decltype(&zhuin_session_free) sfree = nullptr;
  decltype(&zhuin_session_reset) sreset = nullptr;
  decltype(&zhuin_session_clear_history) sclear = nullptr;
  decltype(&zhuin_session_set_option) sopt = nullptr;
  decltype(&zhuin_session_set_context) sctx = nullptr;
  decltype(&zhuin_session_key) skey = nullptr;
  decltype(&zhuin_session_reconvert) sreconv = nullptr;
  decltype(&zhuin_session_preedit) spreedit = nullptr;
  decltype(&zhuin_session_xray_json) sxray = nullptr;
  std::wstring status;

  bool Init() {
    std::wstring dir = ExeDir();
    std::vector<std::wstring> dllCands = {
        dir + L"\\zhuin_ffi.dll",
        dir + L"\\..\\..\\target\\release\\zhuin_ffi.dll",
        dir + L"\\..\\..\\..\\target\\release\\zhuin_ffi.dll",
    };
    for (const auto& p : dllCands) {
      if (FileExistsW(p)) {
        dll = LoadLibraryExW(p.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dll) break;
      }
    }
    if (!dll) {
      status = L"找不到 zhuin_ffi.dll（請確認已編譯或安裝 Zhuin）";
      return false;
    }
    auto sym = [&](const char* name) { return reinterpret_cast<void*>(GetProcAddress(dll, name)); };
    open = reinterpret_cast<decltype(open)>(sym("zhuin_open"));
    close = reinterpret_cast<decltype(close)>(sym("zhuin_close"));
    snew = reinterpret_cast<decltype(snew)>(sym("zhuin_session_new"));
    sfree = reinterpret_cast<decltype(sfree)>(sym("zhuin_session_free"));
    sreset = reinterpret_cast<decltype(sreset)>(sym("zhuin_session_reset"));
    sclear = reinterpret_cast<decltype(sclear)>(sym("zhuin_session_clear_history"));
    sopt = reinterpret_cast<decltype(sopt)>(sym("zhuin_session_set_option"));
    sctx = reinterpret_cast<decltype(sctx)>(sym("zhuin_session_set_context"));
    skey = reinterpret_cast<decltype(skey)>(sym("zhuin_session_key"));
    sreconv = reinterpret_cast<decltype(sreconv)>(sym("zhuin_session_reconvert"));
    spreedit = reinterpret_cast<decltype(spreedit)>(sym("zhuin_session_preedit"));
    sxray = reinterpret_cast<decltype(sxray)>(sym("zhuin_session_xray_json"));
    if (!open || !snew || !skey || !sxray) {
      status = L"zhuin_ffi.dll 版本過舊（缺少 zhuin_session_xray_json）";
      return false;
    }

    std::vector<std::wstring> modelCands = {
        dir + L"\\model",
        dir + L"\\..\\model",
        dir + L"\\..\\..\\build\\model-0.15.1",
        dir + L"\\..\\..\\..\\build\\model-0.15.1",
    };
    std::wstring modelDir;
    for (const auto& m : modelCands) {
      if (DirExistsW(m) && FileExistsW(m + L"\\model.bin")) {
        modelDir = m;
        break;
      }
    }
    if (modelDir.empty()) {
      status = L"找不到語言模型 model.bin";
      return false;
    }
    std::string mUtf8 = WideToUtf8(modelDir);
    eng = open(mUtf8.c_str(), nullptr);
    if (!eng) {
      status = L"載入模型失敗：" + modelDir;
      return false;
    }
    sess = snew(eng);
    if (!sess) {
      status = L"建立 Session 失敗";
      return false;
    }
    if (sopt) {
      sopt(sess, "rerank", 1);
      sopt(sess, "typo_adjacent", 1);
      sopt(sess, "mixed_english", 1);
      sopt(sess, "tai", 1);
    }
    // "rerank" loads rerank.zlm on a background thread (usually 1-3 ms): wait briefly so the first
    // demo shown when the window opens already includes the ZLM1 rerank.
    if (FileExistsW(modelDir + L"\\rerank\\rerank.zlm")) {
      const ULONGLONG until = GetTickCount64() + 300;
      for (;;) {
        const char* j = sxray(sess);
        if ((j && std::strstr(j, "\"neural_loaded\":true")) || GetTickCount64() >= until) break;
        Sleep(2);
      }
    }
    status = L"本機引擎就緒（完整 398 MB model.bin + 10.1 MB int8 ZLM1，100% 離線）";
    return true;
  }

  ~XRayFfi() {
    if (sess && sfree) sfree(sess);
    if (eng && close) close(eng);
    if (dll) FreeLibrary(dll);
  }
};

enum CtrlId : int {
  kIdCtx = 101,
  kIdKeys = 102,
  kIdChkRerank = 103,
  kIdChkToneless = 104,
  kIdBtnFlip = 105,
  kIdBtnToneless = 106,
  kIdBtnMixed = 107,
  kIdBtnTypo = 108,
  kIdBtnRescue = 109,
  kIdBtnClear = 110,
  kIdOutput = 111,
};

struct XRayWndState {
  XRayFfi ffi;
  HWND hCtx = nullptr;
  HWND hKeys = nullptr;
  HWND hChkRerank = nullptr;
  HWND hChkToneless = nullptr;
  HWND hOut = nullptr;
  HFONT hFont = nullptr;
  HFONT hMono = nullptr;
  bool rescueMode = false;
  bool updating = false;

  void RunEvaluation() {
    if (!ffi.sess || updating) return;
    wchar_t ctxBuf[512] = {};
    wchar_t keyBuf[512] = {};
    GetWindowTextW(hCtx, ctxBuf, 511);
    GetWindowTextW(hKeys, keyBuf, 511);

    const bool useRerank = SendMessageW(hChkRerank, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool toneless = SendMessageW(hChkToneless, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (ffi.sopt) {
      ffi.sopt(ffi.sess, "rerank", useRerank ? 1 : 0);
      ffi.sopt(ffi.sess, "toneless", toneless ? 1 : 0);
      ffi.sopt(ffi.sess, "mixed_english", toneless ? 0 : 1);
    }
    // clear_history only drops the typing context; reset also clears the composition, otherwise
    // every re-evaluation appends its keys to the previous preedit.
    if (ffi.sreset) ffi.sreset(ffi.sess);
    if (ffi.sclear) ffi.sclear(ffi.sess);

    std::string ctxUtf8 = WideToUtf8(ctxBuf);
    if (ffi.sctx) ffi.sctx(ffi.sess, ctxUtf8.c_str());

    std::wstring keysW(keyBuf);
    std::string keysUtf8 = WideToUtf8(keysW);
    if (!keysUtf8.empty()) {
      if (rescueMode && ffi.sreconv) {
        ffi.sreconv(ffi.sess, keysUtf8.c_str());
      } else {
        for (unsigned char ch : keysUtf8) {
          if (ch < 0x20 || ch > 0x7E) continue;  // keys are printable ASCII only
          if (ch >= 'A' && ch <= 'Z') {
            ffi.skey(ffi.sess, static_cast<uint32_t>(ch - 'A' + 'a'), 1);  // as Shift+letter
          } else {
            ffi.skey(ffi.sess, static_cast<uint32_t>(ch), 0);
          }
        }
      }
    }

    const char* rawJson = ffi.sxray(ffi.sess);
    std::string j = rawJson ? rawJson : "{}";

    std::string preedit = JsonExtractString(j, "preedit");
    std::string mode = JsonExtractString(j, "mode");
    std::string ctxUsed = JsonExtractString(j, "context");
    std::string latStr = JsonExtractRaw(j, "latency_us");
    std::string flipStr = JsonExtractRaw(j, "flipped");
    bool flipped = (flipStr == "true");
    double latMs = 0.0;
    if (!latStr.empty()) latMs = std::strtod(latStr.c_str(), nullptr) / 1000.0;

    auto ng = JsonExtractRankArray(j, "ngram_top");
    auto nn = JsonExtractRankArray(j, "neural_top");
    auto tags = JsonExtractStringArray(j, "tags");

    std::wstring report;
    report += L"══════════════════════════════════════════════════════════════\r\n";
    report += L"  組字輸出：" + (preedit.empty() ? L"（請在上方輸入大千按鍵或點選示範按鈕）" : Utf8ToWide(preedit)) + L"\r\n";
    wchar_t kpi[256] = {};
    swprintf_s(kpi, L"  推論耗時：%.2f ms    │    ZLM1 翻盤狀態：%s    │    模式：%s\r\n",
               latMs,
               flipped ? L"★ ZLM1 翻盤成功！" : (nn.empty() ? L"待命中" : L"共識一致"),
               mode == "toneless" ? L"免打聲調格圖" : (mode == "toned" ? L"大千整句" : L"待命"));
    report += kpi;
    if (!tags.empty()) {
      report += L"  特性標籤：";
      for (size_t i = 0; i < tags.size(); ++i) {
        if (i > 0) report += L"  ·  ";
        report += L"[" + Utf8ToWide(tags[i]) + L"]";
      }
      report += L"\r\n";
    }
    report += L"  64字前文：" + (ctxUsed.empty() ? L"（無）" : L"「" + Utf8ToWide(ctxUsed) + L"」") + L"\r\n";
    report += L"══════════════════════════════════════════════════════════════\r\n\r\n";

    report += L"【純 N-gram 統計模型 Top-5】\r\n";
    if (ng.empty()) {
      report += L"  （尚無候選）\r\n";
    } else {
      for (size_t i = 0; i < ng.size(); ++i) {
        report += L"  #" + std::to_wstring(i + 1) + L"  " + Utf8ToWide(ng[i].text) +
                  L"    (n-gram " + Utf8ToWide(ng[i].score) + L")\r\n";
      }
    }

    report += L"\r\n【加上 10.1 MB int8 ZLM1 神經網路重排 Top-5】\r\n";
    if (nn.empty()) {
      report += useRerank ? L"  （打滿 2 字以上自動啟動 ZLM1 重排）\r\n" : L"  （已關閉 ZLM1 神經網路重排）\r\n";
    } else {
      for (size_t i = 0; i < nn.size(); ++i) {
        std::wstring mark = (i == 0 && flipped) ? L" ★ 翻盤勝出" : L"";
        report += L"  #" + std::to_wstring(i + 1) + L"  " + Utf8ToWide(nn[i].text) +
                  L"    (總分 " + Utf8ToWide(nn[i].score) + L", ZLM1 " + Utf8ToWide(nn[i].neural) + L")" + mark + L"\r\n";
      }
    }
    SetWindowTextW(hOut, report.c_str());
  }

  void ApplyDemo(int id) {
    updating = true;
    rescueMode = (id == kIdBtnRescue);
    SendMessageW(hChkRerank, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(hChkToneless, BM_SETCHECK, id == kIdBtnToneless ? BST_CHECKED : BST_UNCHECKED, 0);
    if (id == kIdBtnFlip) {
      SetWindowTextW(hCtx, L"這家餐廳的裝潢很漂亮，可是門口寫著");
      SetWindowTextW(hKeys, L"y04wu/6u/6u,4");
    } else if (id == kIdBtnToneless) {
      SetWindowTextW(hCtx, L"");
      SetWindowTextW(hKeys, L"rupwu0wu0fucpcl");
    } else if (id == kIdBtnMixed) {
      SetWindowTextW(hCtx, L"");
      SetWindowTextW(hKeys, L"ji3vu;3a93iphone2jo4187");
    } else if (id == kIdBtnTypo) {
      SetWindowTextW(hCtx, L"");
      SetWindowTextW(hKeys, L"suu3cll3jji372kqq/6uu.3");
    } else if (id == kIdBtnRescue) {
      SetWindowTextW(hCtx, L"");
      SetWindowTextW(hKeys, L"ji3vu;3ul4a93u w96iPhoneyji4jo6g/ b4xu3j4");
    } else if (id == kIdBtnClear) {
      SetWindowTextW(hCtx, L"");
      SetWindowTextW(hKeys, L"");
    }
    updating = false;
    RunEvaluation();
  }
};

LRESULT CALLBACK XRayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<XRayWndState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_CREATE: {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      st = reinterpret_cast<XRayWndState*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

      st->hFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft JhengHei UI");
      st->hMono = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                              FIXED_PITCH, L"Consolas");

      auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id,
                    HFONT font = nullptr) {
        HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), cs->hInstance, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : st->hFont), TRUE);
        return c;
      };

      mk(L"STATIC", st->ffi.status.c_str(), 0, 20, 14, 840, 22, 0);

      mk(L"BUTTON", L"示範1：64字前文翻盤", BS_PUSHBUTTON, 20, 44, 155, 32, kIdBtnFlip);
      mk(L"BUTTON", L"示範2：免打聲調盲打", BS_PUSHBUTTON, 182, 44, 155, 32, kIdBtnToneless);
      mk(L"BUTTON", L"示範3：中英混打", BS_PUSHBUTTON, 344, 44, 130, 32, kIdBtnMixed);
      mk(L"BUTTON", L"示範4：重複鍵容錯", BS_PUSHBUTTON, 481, 44, 140, 32, kIdBtnTypo);
      mk(L"BUTTON", L"示範5：忘切英文救回", BS_PUSHBUTTON, 628, 44, 155, 32, kIdBtnRescue);
      mk(L"BUTTON", L"清空", BS_PUSHBUTTON, 790, 44, 70, 32, kIdBtnClear);

      st->hChkRerank = mk(L"BUTTON", L"啟用 10.1 MB int8 ZLM1 神經網路重排", BS_AUTOCHECKBOX, 20, 86, 290, 24, kIdChkRerank);
      SendMessageW(st->hChkRerank, BM_SETCHECK, BST_CHECKED, 0);
      st->hChkToneless = mk(L"BUTTON", L"免打聲調模式（符號級格圖）", BS_AUTOCHECKBOX, 320, 86, 240, 24, kIdChkToneless);

      mk(L"STATIC", L"游標前段落前文（最多 64 字，送入 ZLM1 語境）：", 0, 20, 120, 400, 20, 0);
      st->hCtx = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 20, 142, 840, 28, kIdCtx);

      mk(L"STATIC", L"大千鍵盤輸入按鍵（直接敲英數鍵碼，例如 rup wu0 wu0 fu4cp3cl3）：", 0, 20, 180, 560, 20, 0);
      st->hKeys = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 20, 202, 840, 28, kIdKeys, st->hMono);

      st->hOut = mk(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                    20, 244, 840, 360, kIdOutput);

      st->ApplyDemo(kIdBtnFlip);
      return 0;
    }
    case WM_COMMAND: {
      if (!st) break;
      int id = LOWORD(wp);
      int code = HIWORD(wp);
      if ((id == kIdCtx || id == kIdKeys) && code == EN_CHANGE) {
        st->rescueMode = false;
        st->RunEvaluation();
      } else if (id == kIdChkRerank || id == kIdChkToneless) {
        st->RunEvaluation();
      } else if (id >= kIdBtnFlip && id <= kIdBtnClear) {
        st->ApplyDemo(id);
      }
      return 0;
    }
    case WM_DESTROY:
      if (st) {
        if (st->hFont) DeleteObject(st->hFont);
        if (st->hMono) DeleteObject(st->hMono);
      }
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int RunXRayWindow(HINSTANCE inst, int show) {
  XRayWndState state;
  state.ffi.Init();

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = XRayWndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = L"ZhuinXRayLab";
  RegisterClassExW(&wc);

  RECT r = {0, 0, 880, 624};
  DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  AdjustWindowRect(&r, style, FALSE);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Zhuin AI 決策透視實驗室（X-Ray View · 100% 本機離線）",
                              style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                              nullptr, nullptr, inst, &state);
  if (!hwnd) return 1;
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}
