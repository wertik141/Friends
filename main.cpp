// Wi-Fy Launcher - Minecraft launcher for Windows (C++17, Win32 + GDI+, no external libs)
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
using std::min;
using std::max;
#include <objidl.h>
#include <gdiplus.h>
#include <winhttp.h>
#include <shlobj.h>
#include <shellapi.h>
#include <winver.h>
#include <commdlg.h>
#include <cwctype>
#include <cctype>
#include <random>
#include <cstdlib>
#include <cmath>
#include <atomic>
#include <thread>
#include <mutex>
#include <set>
#include <wincrypt.h>
#include <mmsystem.h>
#include "core.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "winmm.lib")

using namespace Gdiplus;
typedef std::wstring wstr;

static str g_ownVer = "1.13.0";           // replaced at startup by the version of the running exe (app.rc)
static const int WW = 1180, WH = 690;   // logical window size

// ============================================================ utils
static wstr W(const str& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    wstr w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n); return w;
}
static str U(const wstr& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    str s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr); return s;
}
static str fwd(str s) { for (auto& c : s) if (c == '\\') c = '/'; return s; }
static bool exists(const str& p) { return GetFileAttributesW(W(p).c_str()) != INVALID_FILE_ATTRIBUTES; }
static str parent(const str& p) { size_t i = p.find_last_of('/'); return i == str::npos ? "" : p.substr(0, i); }
static void mkdirs(const str& p) {
    for (size_t i = 1; i <= p.size(); i++)
        if (i == p.size() || p[i] == '/') CreateDirectoryW(W(p.substr(0, i)).c_str(), nullptr);
}
static bool readf(const str& p, str& out) {
    FILE* f = _wfopen(W(p).c_str(), L"rb"); if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.assign((size_t)n, 0); size_t r = n ? fread(&out[0], 1, (size_t)n, f) : 0; fclose(f); return r == (size_t)n;
}
static bool writef(const str& p, const str& s) {
    mkdirs(parent(p)); FILE* f = _wfopen(W(p).c_str(), L"wb"); if (!f) return false;
    fwrite(s.data(), 1, s.size(), f); fclose(f); return true;
}
static std::vector<str> listdir(const str& dir, bool dirs) {
    std::vector<str> r; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(W(dir + "/*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        bool isd = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; str n = U(fd.cFileName);
        if (n == "." || n == "..") continue;
        if (isd == dirs) r.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h); return r;
}
static std::map<str, str> readkv(const str& p) {
    std::map<str, str> m; str t; if (!readf(p, t)) return m;
    for (auto ln : split(t, '\n')) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        size_t e = ln.find('='); if (e != str::npos) m[ln.substr(0, e)] = ln.substr(e + 1);
    }
    return m;
}
static void writekv(const str& p, const std::map<str, str>& m) { str t; for (auto& kv : m) t += kv.first + "=" + kv.second + "\n"; writef(p, t); }
static void openPath(const str& p) { ShellExecuteW(nullptr, L"open", W(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
static int runHidden(const wstr& cmd, const str& cwd) {
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{}; wstr c = cmd;
    if (!CreateProcessW(nullptr, &c[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : W(cwd).c_str(), &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); return (int)code;
}
static wstr quoteW(const str& s) {
    wstr w = W(s);
    if (!w.empty() && w.find_first_of(L" \t\"") == wstr::npos) return w;
    wstr r = L"\""; for (wchar_t c : w) { if (c == L'"') r += L"\\\""; else r += c; } r += L"\""; return r;
}

// ============================================================ globals / config
struct VerInfo { str id, type, url; };
struct Build { str name, ver, loader = "vanilla"; int ram = 4096; };
static HWND g_hwnd; static float S = 1.0f;
static str g_root, g_exe, g_appdata, g_nick = "Player", g_java, g_selVer = "1.21.4", g_selBuild;
static int g_ram = 4096; static bool g_snap = false;
static int g_banner = 0; static str g_bannerImg;
// ---- themes: neutral grays are multiplied by g_t*, accent colour comes from THEMES[g_theme]
struct ThemeDef { const wchar_t* name; int tr, tg, tb, ar, ag, ab; };
static const ThemeDef THEMES[5] = {
    { L"Графит", 255, 255, 255, 238, 238, 238 }, { L"Океан", 200, 220, 255, 110, 170, 255 },
    { L"Сирень", 245, 205, 255, 190, 130, 255 }, { L"Изумруд", 205, 255, 220, 100, 220, 140 },
    { L"Закат", 255, 225, 195, 255, 160, 90 } };
static int g_tr = 255, g_tg = 255, g_tb = 255, g_theme = 0;
static void applyTheme(int i) { if (i < 0 || i >= 5) i = 0; g_theme = i; g_tr = THEMES[i].tr; g_tg = THEMES[i].tg; g_tb = THEMES[i].tb; }
// ---- accounts: offline (nick) or licensed (Microsoft)
struct Acc { str type, name, uuid, mcTok; };   // type: "" (none) / "offline" / "ms"
static Acc g_acc;
static std::atomic<bool> g_needLogin{ false }, g_msBusy{ false }, g_msCancel{ false };
static std::atomic<ULONGLONG> g_welcomeAt{ 0 };   // 0 = welcome screen is off
static wstr g_msCodeW, g_authMsg;
// ---- background music (MCI plays the MP3 on loop)
static bool g_musicOn = false, g_musicPlaying = false; static str g_musicName; static wstr g_musicMsg;                  // guarded by g_mx
static std::mutex g_mx; static wstr g_status; static std::atomic<float> g_prog{ 0 };
static std::atomic<bool> g_busy{ false }, g_online{ false };
static std::vector<VerInfo> g_vers; static std::vector<Build> g_builds;
static HINTERNET g_ses = nullptr;

static void poke() { if (g_hwnd) PostMessageW(g_hwnd, WM_APP, 0, 0); }
static void setst(const wstr& s, float p = -1) { { std::lock_guard<std::mutex> l(g_mx); g_status = s; } if (p >= 0) g_prog = p; poke(); }
static wstr getst() { std::lock_guard<std::mutex> l(g_mx); return g_status; }

static str g_elyClient;                  // clientToken for Ely.by (random, kept in config.ini)
static void loadCfg() {
    auto m = readkv(g_root + "/config.ini");
    if (m.count("nick")) g_nick = m["nick"]; if (m.count("ram")) g_ram = std::max(1024, atoi(m["ram"].c_str()));
    if (m.count("java")) g_java = m["java"]; if (m.count("snap")) g_snap = m["snap"] == "1";
    if (m.count("ver")) g_selVer = m["ver"]; if (m.count("build")) g_selBuild = m["build"];
    if (m.count("banner")) g_banner = atoi(m["banner"].c_str()); if (m.count("bannerimg")) g_bannerImg = m["bannerimg"];
    if (m.count("music_on")) g_musicOn = m["music_on"] == "1";
    if (m.count("music_name")) g_musicName = m["music_name"];
    if (m.count("theme")) applyTheme(atoi(m["theme"].c_str()));
    if (m.count("acc_type")) g_acc.type = m["acc_type"];
    if (m.count("acc_name")) g_acc.name = m["acc_name"];
    if (m.count("acc_uuid")) g_acc.uuid = m["acc_uuid"];
    if (m.count("ely_client")) g_elyClient = m["ely_client"];
    g_needLogin = g_acc.type.empty();
}
static void saveCfg() {
    writekv(g_root + "/config.ini", { {"nick", g_nick}, {"ram", std::to_string(g_ram)}, {"java", g_java}, {"snap", g_snap ? "1" : "0"}, {"ver", g_selVer}, {"build", g_selBuild}, {"banner", std::to_string(g_banner)}, {"bannerimg", g_bannerImg},
        {"music_on", g_musicOn ? "1" : "0"}, {"music_name", g_musicName},
        {"theme", std::to_string(g_theme)}, {"acc_type", g_acc.type}, {"acc_name", g_acc.name}, {"acc_uuid", g_acc.uuid}, {"ely_client", g_elyClient} });
}
static void loadBuilds() {
    g_builds.clear();
    for (auto& n : listdir(g_root + "/builds", true)) {
        auto kv = readkv(g_root + "/builds/" + n + "/build.ini"); if (!kv.count("version")) continue;
        Build b; b.name = n; b.ver = kv["version"]; b.loader = kv.count("loader") ? kv["loader"] : "vanilla";
        b.ram = kv.count("ram") ? atoi(kv["ram"].c_str()) : 4096; g_builds.push_back(b);
    }
}
static Build* findBuild(const str& n) { for (auto& b : g_builds) if (b.name == n) return &b; return nullptr; }
static str curVer() { Build* b = findBuild(g_selBuild); return b ? b->ver : g_selVer; }
static wstr loaderName(const str& l) { return l == "fabric" ? L"Fabric" : l == "wify" ? L"Wi-Fy Client" : L"Vanilla"; }

// ============================================================ HTTP
static bool http_get(const str& url, str* body, const str& file) {
    wstr wu = W(url); wchar_t host[256] = {}, path[2048] = {}, extra[2048] = {};
    URL_COMPONENTSW uc{}; uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048; uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wu.c_str(), 0, 0, &uc)) return false;
    HINTERNET c = WinHttpConnect(g_ses, host, uc.nPort, 0); if (!c) return false;
    wstr full = wstr(path) + extra;
    HINTERNET r = WinHttpOpenRequest(c, L"GET", full.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    bool ok = r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr);
    if (ok) { DWORD code = 0, sz = sizeof(code); WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX); ok = code == 200; }
    FILE* f = nullptr; str tmp;
    if (ok && !file.empty()) { mkdirs(parent(file)); tmp = file + ".part"; f = _wfopen(W(tmp).c_str(), L"wb"); if (!f) ok = false; }
    while (ok) {
        DWORD av = 0; if (!WinHttpQueryDataAvailable(r, &av)) { ok = false; break; } if (!av) break;
        std::vector<char> buf(av); DWORD rd = 0; if (!WinHttpReadData(r, buf.data(), av, &rd)) { ok = false; break; }
        if (f) fwrite(buf.data(), 1, rd, f); else if (body) body->append(buf.data(), rd);
    }
    if (f) { fclose(f); if (ok) { DeleteFileW(W(file).c_str()); MoveFileW(W(tmp).c_str(), W(file).c_str()); } else DeleteFileW(W(tmp).c_str()); }
    if (r) WinHttpCloseHandle(r); WinHttpCloseHandle(c); return ok;
}
static bool http_retry(const str& url, str* body, const str& file) {
    for (int i = 0; i < 3; i++) { if (body) body->clear(); if (http_get(url, body, file)) return true; Sleep(300); } return false;
}
// Generic request: returns false only on transport failure; `code` is the HTTP status (JSON errors are still read).
static bool http_do(const char* verb, const str& url, const str& headers, const str& body, str& out, DWORD* codeOut) {
    wstr wu = W(url); wchar_t host[256] = {}, path[2048] = {}, extra[2048] = {};
    URL_COMPONENTSW uc{}; uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048; uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wu.c_str(), 0, 0, &uc)) return false;
    HINTERNET c = WinHttpConnect(g_ses, host, uc.nPort, 0); if (!c) return false;
    wstr full = wstr(path) + extra, hw = W(headers);
    HINTERNET r = WinHttpOpenRequest(c, W(verb).c_str(), full.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    bool ok = r && WinHttpSendRequest(r, hw.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hw.c_str(), hw.empty() ? 0 : (DWORD)-1L,
                                      body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
    if (ok) ok = WinHttpReceiveResponse(r, nullptr);
    DWORD code = 0;
    if (ok) { DWORD sz = sizeof(code); WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX); }
    while (ok) {
        DWORD av = 0; if (!WinHttpQueryDataAvailable(r, &av)) { ok = false; break; } if (!av) break;
        std::vector<char> buf(av); DWORD rd = 0; if (!WinHttpReadData(r, buf.data(), av, &rd)) { ok = false; break; }
        out.append(buf.data(), rd);
    }
    if (codeOut) *codeOut = code;
    if (r) WinHttpCloseHandle(r); WinHttpCloseHandle(c); return ok;
}
static void load_manifest(bool online) {
    str cache = g_root + "/shared/version_manifest.json", body; bool ok = false;
    if (online) ok = http_get("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json", &body, "");
    if (ok) writef(cache, body); else readf(cache, body);
    J j; if (!jparse(body, j)) { g_online = false; return; }
    g_online = ok; std::vector<VerInfo> v;
    for (auto& e : j["versions"].a) v.push_back({ e["id"].s, e["type"].s, e["url"].s });
    std::lock_guard<std::mutex> l(g_mx); g_vers = v;
}
static std::vector<str> verList() {
    std::vector<str> r; { std::lock_guard<std::mutex> l(g_mx); for (auto& v : g_vers) if (v.type == "release" || (g_snap && v.type == "snapshot")) r.push_back(v.id); }
    if (r.empty()) r = { "1.21.4", "1.21.1", "1.20.4", "1.20.1", "1.19.4", "1.18.2", "1.16.5", "1.12.2", "1.8.9" };
    return r;
}
static str verType(const str& id) { std::lock_guard<std::mutex> l(g_mx); for (auto& v : g_vers) if (v.id == id) return v.type; return ""; }

// ============================================================ licensed account (Microsoft device-code login)
// Нужен Client ID твоего приложения в Azure (portal.azure.com -> App registrations -> "Personal Microsoft accounts",
// Authentication -> "Allow public client flows" = Yes). Minecraft-сервисы пускают только одобренные Mojang Client ID.
// Пока пусто, кнопка входа по лицензии покажет подсказку.
static const char* MS_CLIENT_ID = "";
static const char* MS_DEVICE_URL = "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode";
static const char* MS_TOKEN_URL = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
static const char* MS_SCOPE = "XboxLive.signin%20offline_access";

static void setAuthMsg(const wstr& s) { { std::lock_guard<std::mutex> l(g_mx); g_authMsg = s; } poke(); }
static void startWelcome() { g_welcomeAt = GetTickCount64(); poke(); }
static str hexOf(const BYTE* p, size_t n) { str h; char b[3]; for (size_t i = 0; i < n; i++) { snprintf(b, sizeof b, "%02x", p[i]); h += b; } return h; }
// The refresh token is encrypted with DPAPI, so only this Windows user can read it.
static str secretSave(const str& plain) {
    DATA_BLOB in{ (DWORD)plain.size(), (BYTE*)plain.data() }, out{};
    if (!CryptProtectData(&in, L"WiFy", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    str h = hexOf(out.pbData, out.cbData); LocalFree(out.pbData); return h;
}
static str secretLoad(const str& hex) {
    str bin; for (size_t i = 0; i + 1 < hex.size(); i += 2) bin += (char)strtol(hex.substr(i, 2).c_str(), nullptr, 16);
    DATA_BLOB in{ (DWORD)bin.size(), (BYTE*)bin.data() }, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    str r((const char*)out.pbData, out.cbData); LocalFree(out.pbData); return r;
}
static void saveRefresh(const str& rt) { writef(g_root + "/profile/ms.dat", secretSave(rt)); }
static str loadRefresh() { str h; readf(g_root + "/profile/ms.dat", h); return secretLoad(h); }
static str formEnc(const str& s) {
    str r; char b[4];
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r += (char)c;
        else { snprintf(b, sizeof b, "%%%02X", c); r += b; }
    }
    return r;
}
static bool msCall(const char* verb, const str& url, const str& ctype, const str& body, const str& bearer, J& out, DWORD& code) {
    str resp, hdr = "Accept: application/json\r\n";
    if (!ctype.empty()) hdr += "Content-Type: " + ctype + "\r\n";
    if (!bearer.empty()) hdr += "Authorization: Bearer " + bearer + "\r\n";
    if (!http_do(verb, url, hdr, body, resp, &code)) return false;
    return jparse(resp, out) || resp.empty();
}
// Microsoft token -> Xbox Live -> XSTS -> Minecraft token -> Minecraft profile (name + uuid)
static bool msChain(const str& msTok, Acc& out, str& err) {
    J j; DWORD code = 0;
    str xbl = "{\"Properties\":{\"AuthMethod\":\"RPS\",\"SiteName\":\"user.auth.xboxlive.com\",\"RpsTicket\":\"d=" + msTok +
              "\"},\"RelyingParty\":\"http://auth.xboxlive.com\",\"TokenType\":\"JWT\"}";
    if (!msCall("POST", "https://user.auth.xboxlive.com/user/authenticate", "application/json", xbl, "", j, code) || !j.has("Token")) { err = "Не удалось войти в Xbox Live"; return false; }
    str xblTok = j["Token"].s;
    str xsts = "{\"Properties\":{\"SandboxId\":\"RETAIL\",\"UserTokens\":[\"" + xblTok + "\"]},\"RelyingParty\":\"rp://api.minecraftservices.com/\",\"TokenType\":\"JWT\"}";
    J x;
    if (!msCall("POST", "https://xsts.auth.xboxlive.com/xsts/authorize", "application/json", xsts, "", x, code) || !x.has("Token")) {
        err = (x.has("XErr") && x["XErr"].n == 2148916233.0) ? "У аккаунта нет профиля Xbox. Создай его на xbox.com" : "Xbox отказал во входе (XSTS)";
        return false;
    }
    str xstsTok = x["Token"].s, uhs = x["DisplayClaims"]["xui"].at(0)["uhs"].s;
    str mcLogin = "{\"identityToken\":\"XBL3.0 x=" + uhs + ";" + xstsTok + "\"}";
    J m;
    if (!msCall("POST", "https://api.minecraftservices.com/authentication/login_with_xbox", "application/json", mcLogin, "", m, code) || !m.has("access_token")) {
        err = "Minecraft-сервисы не приняли вход"; return false;
    }
    str mcTok = m["access_token"].s;
    J p;
    if (!msCall("GET", "https://api.minecraftservices.com/minecraft/profile", "", "", mcTok, p, code) || code != 200 || !p.has("id")) {
        err = "На этом аккаунте нет лицензии Minecraft Java"; return false;
    }
    str id = p["id"].s;
    if (id.size() != 32) { err = "Непонятный профиль Minecraft"; return false; }
    out.type = "ms"; out.name = p["name"].s;
    out.uuid = id.substr(0, 8) + "-" + id.substr(8, 4) + "-" + id.substr(12, 4) + "-" + id.substr(16, 4) + "-" + id.substr(20);
    out.mcTok = mcTok;
    return true;
}
static void finishLogin(const str& msAccess, const str& refresh) {
    Acc a; str err;
    if (!msChain(msAccess, a, err)) { setAuthMsg(W(err)); return; }
    saveRefresh(refresh);
    g_acc = a; g_nick = a.name; g_needLogin = false; saveCfg();
    setAuthMsg(L"Вход выполнен: " + W(a.name));
    startWelcome();
}
// Refreshes the licensed session before launch. Fills `out` with a fresh Minecraft token and profile.
static bool msRefresh(Acc& out) {
    str rt = loadRefresh(); if (rt.empty()) return false;
    J t; DWORD code = 0; str err;
    if (!msCall("POST", MS_TOKEN_URL, "application/x-www-form-urlencoded",
                "grant_type=refresh_token&client_id=" + str(MS_CLIENT_ID) + "&refresh_token=" + formEnc(rt) + "&scope=" + MS_SCOPE, "", t, code)
        || !t.has("access_token")) return false;
    if (!msChain(t["access_token"].s, out, err)) return false;
    if (t.has("refresh_token")) saveRefresh(t["refresh_token"].s);
    return true;
}
static void msLoginThread() {
    struct Fin { ~Fin() { { std::lock_guard<std::mutex> l(g_mx); g_msCodeW.clear(); } g_msBusy = false; poke(); } } fin;
    if (str(MS_CLIENT_ID).empty()) { setAuthMsg(L"Вход по лицензии ещё не настроен: впиши MS_CLIENT_ID в main.cpp (см. README)."); return; }
    J d; DWORD code = 0;
    if (!msCall("POST", MS_DEVICE_URL, "application/x-www-form-urlencoded", "client_id=" + str(MS_CLIENT_ID) + "&scope=" + MS_SCOPE, "", d, code) || !d.has("device_code")) {
        setAuthMsg(L"Не удалось связаться с Microsoft. Проверь интернет."); return;
    }
    str devCode = d["device_code"].s;
    double interval = d["interval"].n > 0 ? d["interval"].n : 5.0;
    double left = d["expires_in"].n > 0 ? d["expires_in"].n : 900.0;
    { std::lock_guard<std::mutex> l(g_mx); g_msCodeW = W(d["user_code"].s); }
    openPath(d["verification_uri"].s);
    setAuthMsg(L"Введи код на открывшейся странице и разреши вход");
    while (left > 0 && !g_msCancel) {
        Sleep((DWORD)(interval * 1000)); left -= interval;
        if (g_msCancel) break;
        J t;
        if (!msCall("POST", MS_TOKEN_URL, "application/x-www-form-urlencoded",
                    "grant_type=urn:ietf:params:oauth:grant-type:device_code&client_id=" + str(MS_CLIENT_ID) + "&device_code=" + formEnc(devCode), "", t, code)) continue;
        if (t.has("access_token")) { finishLogin(t["access_token"].s, t["refresh_token"].s); return; }
        str e = t["error"].s;
        if (e == "slow_down") interval += 5;
        else if (e != "authorization_pending") { setAuthMsg(W("Ошибка входа: " + e)); return; }
    }
    setAuthMsg(g_msCancel ? L"Вход отменён." : L"Время на вход вышло. Попробуй ещё раз.");
}

// ============================================================ launch
// ============================================================ Ely.by account (login + password, Yggdrasil-style API)
static std::atomic<bool> g_elyBusy{ false };
static str newClientToken() {
    std::mt19937_64 rng((unsigned long long)GetTickCount64() ^ ((unsigned long long)GetCurrentProcessId() << 32));
    static const char* hx = "0123456789abcdef"; str s;
    for (int i = 0; i < 32; i++) s += hx[rng() % 16];
    return s;
}
static void elySave(const str& tok) { writef(g_root + "/profile/ely.dat", secretSave(tok)); }
static str elyLoad() { str h; readf(g_root + "/profile/ely.dat", h); return secretLoad(h); }
// Fills `out` from an authenticate/refresh answer. False if there is no token or no game profile.
static bool elyApply(const J& j, Acc& out) {
    str tok = j["accessToken"].s; const J& p = j["selectedProfile"];
    if (tok.empty() || p["id"].s.empty()) return false;
    out.type = "ely"; out.name = p["name"].s; out.uuid = p["id"].s; out.mcTok = tok;
    return true;
}
static str elyErr(const J& j, DWORD code) {
    str m = j["errorMessage"].s;
    if (m.find("Invalid credentials") != str::npos) return "Неверный логин или пароль (для 2FA введи пароль:код).";
    return m.empty() ? str("Ely.by ответил ошибкой HTTP ") + std::to_string(code) : m;
}
// Renews the session from the stored access token. Returns false if the login has to be repeated.
static bool elyRefresh(Acc& out) {
    str tok = elyLoad(); if (tok.empty() || g_elyClient.empty()) return false;
    str body = "{\"accessToken\":\"" + jsonEsc(tok) + "\",\"clientToken\":\"" + jsonEsc(g_elyClient) + "\",\"requestUser\":true}", res;
    DWORD code = 0;
    if (!http_do("POST", "https://authserver.ely.by/auth/refresh", "Content-Type: application/json\r\n", body, res, &code)) return false;
    J j; if (!jparse(res, j) || code != 200) return false;
    if (!elyApply(j, out)) return false;
    elySave(out.mcTok); return true;
}
static void elyLoginThread(str login, str pass) {
    str body = "{\"agent\":{\"name\":\"Minecraft\",\"version\":1},\"username\":\"" + jsonEsc(login) + "\",\"password\":\"" + jsonEsc(pass)
             + "\",\"clientToken\":\"" + jsonEsc(g_elyClient) + "\",\"requestUser\":true}";
    str res; DWORD code = 0; Acc acc;
    bool ok = http_do("POST", "https://authserver.ely.by/auth/authenticate", "Content-Type: application/json\r\n", body, res, &code);
    J j; jparse(res, j);
    if (!ok) setAuthMsg(L"Нет связи с authserver.ely.by. Проверь интернет.");
    else if (code != 200) setAuthMsg(W(elyErr(j, code)));
    else if (!elyApply(j, acc)) setAuthMsg(L"На этом аккаунте Ely.by нет профиля игрока.");
    else {
        elySave(acc.mcTok); g_acc = acc; g_nick = acc.name; g_needLogin = false;
        saveCfg(); setAuthMsg(L""); startWelcome();
    }
    g_elyBusy = false; poke();
}
// authlib-injector makes the game use Ely.by's session server. Downloaded once from its GitHub release.
static str ensureAuthlib() {
    str jar = g_root + "/shared/authlib-injector.jar";
    if (exists(jar)) return jar;
    setst(L"Скачиваю authlib-injector (нужен для Ely.by)…", 0.02f);
    str body;
    if (!http_retry("https://api.github.com/repos/yushijinhun/authlib-injector/releases/latest", &body, "")) return "";
    J j; if (!jparse(body, j)) return "";
    for (auto& a : j["assets"].a) {
        str name = a["name"].s, url = a["browser_download_url"].s;
        if (name.find("authlib-injector") == 0 && ends(name, ".jar") && !url.empty() && http_retry(url, nullptr, jar)) return jar;
    }
    return "";
}

static bool any_match(const str& pattern) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(W(pattern).c_str(), &fd); if (h == INVALID_HANDLE_VALUE) return false; FindClose(h); return true;
}
static str find_javaw(const str& dir, int depth, const str& pref) {
    if (exists(dir + "/bin/javaw.exe")) return dir + "/bin/javaw.exe";
    if (depth <= 0) return "";
    auto subs = listdir(dir, true);
    std::sort(subs.begin(), subs.end(), [&](const str& a, const str& b) {
        bool pa = !pref.empty() && a.find(pref) != str::npos, pb = !pref.empty() && b.find(pref) != str::npos;
        if (pa != pb) return pa; return a > b; });
    for (auto& s : subs) { str r = find_javaw(dir + "/" + s, depth - 1, pref); if (!r.empty()) return r; }
    return "";
}
static str findJava(const str& component, int major) {
    if (!g_java.empty() && exists(g_java)) return g_java;
    str pref = std::to_string(major);
    if (!component.empty()) { str r = find_javaw(g_appdata + "/.minecraft/runtime/" + component, 3, ""); if (!r.empty()) return r; }
    wchar_t jh[MAX_PATH]; if (GetEnvironmentVariableW(L"JAVA_HOME", jh, MAX_PATH)) { str p = fwd(U(jh)) + "/bin/javaw.exe"; if (exists(p)) return p; }
    const char* roots[] = { "C:/Program Files/Java", "C:/Program Files/Eclipse Adoptium", "C:/Program Files/Microsoft", "C:/Program Files/Zulu",
        "C:/Program Files/BellSoft", "C:/Program Files/Amazon Corretto", "C:/Program Files/Semeru", "C:/Program Files (x86)/Java" };
    for (auto r : roots) { str f = find_javaw(r, 2, pref); if (!f.empty()) return f; }
    wchar_t buf[MAX_PATH]; if (SearchPathW(nullptr, L"javaw.exe", nullptr, MAX_PATH, buf, nullptr)) return fwd(U(buf));
    return "";
}
static int run_tasks(std::vector<Task>& t, float p0, float p1) {
    std::vector<Task> todo; for (auto& x : t) if (!x.url.empty() && !exists(x.path)) todo.push_back(x);
    if (todo.empty()) return 0;
    std::atomic<size_t> next{ 0 }, done{ 0 }; std::atomic<int> fails{ 0 }; size_t total = todo.size();
    auto worker = [&]() {
        for (;;) {
            size_t i = next++; if (i >= total) break;
            if (!http_retry(todo[i].url, nullptr, todo[i].path)) fails++;
            size_t d = ++done; g_prog = p0 + (p1 - p0) * (float)d / (float)total;
            if (d % 8 == 0 || d == total) { setst(L"Скачиваю файлы игры: " + std::to_wstring(d) + L" / " + std::to_wstring(total)); }
        }
    };
    std::vector<std::thread> th; int n = (int)std::min<size_t>(12, total);
    for (int i = 0; i < n; i++) th.emplace_back(worker);
    for (auto& x : th) x.join();
    return fails;
}
static void ensure_fabric_api(const str& mc, const str& modsDir) {
    if (any_match(modsDir + "/fabric-api*")) return;
    setst(L"Скачиваю Fabric API…");
    str body, url = "https://api.modrinth.com/v2/project/fabric-api/version?game_versions=%5B%22" + mc + "%22%5D&loaders=%5B%22fabric%22%5D";
    if (!http_retry(url, &body, "")) return;
    J j; if (!jparse(body, j) || j.a.empty()) return;
    const J& files = j.at(0)["files"]; const J* pick = &files.at(0);
    for (auto& f : files.a) if (f["primary"].b) { pick = &f; break; }
    if (pick->has("url")) http_retry((*pick)["url"].s, nullptr, modsDir + "/" + (*pick)["filename"].s);
}

// ============================================================ per-version Java (Mojang java-runtime)
static const char* JAVA_ALL_URL = "https://launchermeta.mojang.com/v1/products/java-runtime/2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json";
// Adds every file of the Mojang Java runtime `component` to `tasks`; files go into `dir` (one copy per version).
static bool plan_runtime(const str& component, std::vector<Task>& tasks, const str& dir) {
    str all, cache = g_root + "/shared/java_all.json";
    if (http_retry(JAVA_ALL_URL, &all, "")) writef(cache, all); else if (!readf(cache, all)) return false;
    J aj; if (!jparse(all, aj)) return false;
    const J& list = aj["windows-x64"][component.c_str()];
    if (list.t != 'a' || list.a.empty()) return false;
    str mj; if (!http_retry(list.at(0)["manifest"]["url"].s, &mj, "")) return false;
    J mf; if (!jparse(mj, mf)) return false;
    for (auto& kv : mf["files"].o) {
        const J& f = kv.second; str type = f["type"].s;
        if (type == "directory") { mkdirs(dir + "/" + kv.first); continue; }
        if (type != "file") continue;                  // symlinks are not needed on Windows
        str raw = f["downloads"]["raw"]["url"].s;
        if (!raw.empty()) tasks.push_back({ raw, dir + "/" + kv.first });
    }
    return true;
}

static str g_joinAddr;                                  // server to join on the next launch (friends)
// True if the Minecraft version "a.b.c" is at least a.b (quick play needs 1.20+).
static bool verAtLeast(const str& v, int maj, int mn) {
    int a = 0, b = 0; if (sscanf(v.c_str(), "%d.%d", &a, &b) < 2) return false;
    return a > maj || (a == maj && b >= mn);
}
// Sets the game's FPS limit to 60 unless options.txt already has one (changes made in the game are kept).
static void ensureMaxFps(const str& path) {
    str t; readf(path, t);
    if (t.find("maxFps:") != str::npos) return;
    if (!t.empty() && t.back() != '\n') t += "\n";
    t += "maxFps:60\n";
    writef(path, t);
}
static void do_launch(Build b) {
    str join = g_joinAddr; g_joinAddr.clear();
    struct Fin { ~Fin() { g_busy = false; poke(); } } fin;
    auto fail = [&](const wstr& m) { setst(m, 0); };
    Acc acc = g_acc; bool isMs = acc.type == "ms"; bool isEly = acc.type == "ely";
    if (isEly) { setst(L"Обновляю сессию Ely.by…", 0.01f); if (!elyRefresh(acc)) return fail(L"Сессия Ely.by истекла. Войди заново: Настройки → Аккаунт."); }
    if (isMs) { setst(L"Обновляю сессию лицензии…", 0.01f); if (!msRefresh(acc)) return fail(L"Сессия лицензии истекла. Войди заново: Настройки → Аккаунт."); }
    str pname = acc.name.empty() ? str("Player") : acc.name;
    str mc = b.ver;
    str gdir = b.name.empty() ? g_root + "/vanilla" : g_root + "/builds/" + b.name + "/minecraft";
    str vdir = g_root + "/shared/versions", ldir = g_root + "/shared/libraries", adir = g_root + "/shared/assets";
    mkdirs(gdir); setst(L"Получаю данные версии…", 0.02f);

    str vpath = vdir + "/" + mc + "/" + mc + ".json";
    if (!exists(vpath)) {
        str url; { std::lock_guard<std::mutex> l(g_mx); for (auto& v : g_vers) if (v.id == mc) url = v.url; }
        if (url.empty()) { load_manifest(true); std::lock_guard<std::mutex> l(g_mx); for (auto& v : g_vers) if (v.id == mc) url = v.url; }
        if (url.empty() || !http_retry(url, nullptr, vpath)) return fail(L"Не удалось получить версию " + W(mc) + L". Проверь интернет.");
    }
    str txt; J vj; if (!readf(vpath, txt) || !jparse(txt, vj)) return fail(L"Файл версии повреждён: " + W(vpath));
    VData vd; absorb(vd, vj); str vname = mc;

    if (b.loader != "vanilla") {
        setst(L"Fabric: ищу загрузчик…", 0.04f);
        str lj; if (!http_retry("https://meta.fabricmc.net/v2/versions/loader/" + mc, &lj, "")) return fail(L"Нет связи с meta.fabricmc.net");
        J lv; jparse(lj, lv); str lver;
        for (auto& e : lv.a) if (e["loader"]["stable"].b) { lver = e["loader"]["version"].s; break; }
        if (lver.empty() && !lv.a.empty()) lver = lv.at(0)["loader"]["version"].s;
        if (lver.empty()) return fail(L"Для версии " + W(mc) + L" нет Fabric");
        vname = "fabric-loader-" + lver + "-" + mc; str fp = vdir + "/" + vname + "/" + vname + ".json";
        if (!exists(fp) && !http_retry("https://meta.fabricmc.net/v2/versions/loader/" + mc + "/" + lver + "/profile/json", nullptr, fp)) return fail(L"Не скачался профиль Fabric");
        str ft; J fj; if (!readf(fp, ft) || !jparse(ft, fj)) return fail(L"Профиль Fabric повреждён");
        absorb(vd, fj);
    }

    std::vector<Task> tasks; std::vector<str> cp, natives;
    str jar = vdir + "/" + mc + "/" + mc + ".jar";
    if (vd.clientUrl.empty() && !exists(jar)) return fail(L"У версии нет client.jar");
    tasks.push_back({ vd.clientUrl, jar });
    plan_libs(vd, ldir, tasks, cp, natives);
    cp.push_back(jar);
    str rtJava = vdir + "/" + mc + "/java/bin/javaw.exe";   // this version's own Java
    if (g_java.empty() && !exists(rtJava)) {
        setst(L"Готовлю отдельную Java для " + W(mc) + L"…", 0.05f);
        plan_runtime(vd.component.empty() ? str("jre-legacy") : vd.component, tasks, vdir + "/" + mc + "/java");
    }

    setst(L"Получаю список ресурсов…", 0.06f);
    str aidx = adir + "/indexes/" + vd.assetsId + ".json";
    if (!exists(aidx) && !http_retry(vd.assetsUrl, nullptr, aidx)) return fail(L"Не скачался индекс ресурсов");
    { str at; J aj; if (readf(aidx, at) && jparse(at, aj))
        for (auto& kv : aj["objects"].o) { str h = kv.second["hash"].s; if (h.size() < 2) continue; str pre = h.substr(0, 2);
            tasks.push_back({ "https://resources.download.minecraft.net/" + pre + "/" + h, adir + "/objects/" + pre + "/" + h }); } }

    if (run_tasks(tasks, 0.08f, 0.9f) > 0) return fail(L"Часть файлов не скачалась. Запусти ещё раз.");

    str ndir = vdir + "/" + vname + "/natives"; mkdirs(ndir);
    if (!natives.empty() && !exists(ndir + "/.done")) {
        setst(L"Распаковываю natives…", 0.92f);
        for (auto& n : natives) runHidden(L"tar.exe -xf " + quoteW(n) + L" -C " + quoteW(ndir), "");
        writef(ndir + "/.done", "1");
    }

    if (b.loader != "vanilla") {
        mkdirs(gdir + "/mods"); ensure_fabric_api(mc, gdir + "/mods");
        if (b.loader == "wify") for (auto& f : listdir(g_exe + "/client-mods", false))
            if (ends(f, ".jar") && !exists(gdir + "/mods/" + f + ".disabled")) CopyFileW(W(g_exe + "/client-mods/" + f).c_str(), W(gdir + "/mods/" + f).c_str(), FALSE);
    }

    str java = (g_java.empty() && exists(rtJava)) ? rtJava : findJava(vd.component, vd.javaMajor);
    if (java.empty()) return fail(L"Java не найдена. Установи Java " + std::to_wstring(vd.javaMajor) + L" (Adoptium) или укажи путь в Настройках.");

    std::map<str, str> ph = { {"auth_player_name", pname}, {"version_name", vname}, {"game_directory", gdir}, {"assets_root", adir},
        {"assets_index_name", vd.assetsId}, {"auth_uuid", (isMs || isEly) ? acc.uuid : offline_uuid(pname)}, {"auth_access_token", (isMs || isEly) ? acc.mcTok : str("0")}, {"clientid", "0"}, {"auth_xuid", "0"},
        {"user_type", isMs ? str("msa") : isEly ? str("mojang") : str("legacy")}, {"version_type", "Wi-Fy"}, {"natives_directory", ndir}, {"launcher_name", "Wi-Fy"}, {"launcher_version", g_ownVer},
        {"classpath_separator", ";"}, {"library_directory", ldir}, {"user_properties", "{}"}, {"game_assets", adir + "/virtual/legacy"} };
    str cps; for (size_t i = 0; i < cp.size(); i++) { if (i) cps += ";"; cps += cp[i]; } ph["classpath"] = cps;

    std::vector<str> jv, gm; collect_args(vd.jvm, jv); collect_args(vd.game, gm);
    if (jv.empty()) jv = { "-Djava.library.path=${natives_directory}", "-Dminecraft.launcher.brand=${launcher_name}", "-Dminecraft.launcher.version=${launcher_version}", "-cp", "${classpath}" };
    if (gm.empty() && !vd.legacyArgs.empty()) gm = split(vd.legacyArgs, ' ');
    jv.push_back("-Dwify.nick=${auth_player_name}");                 // nick for the client mod
    { str sk = g_root + "/profile/skin.png"; if (exists(sk)) jv.push_back("-Dwify.skin=" + sk); }   // skin for the client mod
    bool hasCp = false; for (auto& a : jv) if (a.find("${classpath}") != str::npos) hasCp = true;
    if (!hasCp) { jv.push_back("-cp"); jv.push_back("${classpath}"); }
    if (isEly) {
        str agent = ensureAuthlib();
        if (agent.empty()) return fail(L"Не удалось скачать authlib-injector для Ely.by. Проверь интернет.");
        jv.insert(jv.begin(), "-javaagent:" + agent + "=https://authserver.ely.by/api/authlib-injector");
    }

    ensureMaxFps(gdir + "/options.txt");
    if (!join.empty()) {
        if (verAtLeast(b.ver, 1, 20)) { gm.push_back("--quickPlayMultiplayer"); gm.push_back(join); }
        else setst(L"Вход к другу напрямую работает с 1.20. Для старых версий добавь сервер вручную: " + W(join), 0.0f);
    }
    if (vd.javaMajor >= 17 && b.ram >= 2048) {                         // tuned G1 flags for the game (skipped on old Java)
        for (const char* f : { "-XX:+UseG1GC", "-XX:+ParallelRefProcEnabled", "-XX:MaxGCPauseMillis=200",
                               "-XX:+UnlockExperimentalVMOptions", "-XX:+DisableExplicitGC", "-XX:G1NewSizePercent=30",
                               "-XX:G1MaxNewSizePercent=40", "-XX:G1HeapRegionSize=8M", "-XX:G1ReservePercent=20",
                               "-XX:G1HeapWastePercent=5", "-XX:G1MixedGCCountTarget=4", "-XX:InitiatingHeapOccupancyPercent=15",
                               "-XX:G1MixedGCLiveThresholdPercent=90", "-XX:G1RSetUpdatingPauseTimePercent=5",
                               "-XX:SurvivorRatio=32", "-XX:+PerfDisableSharedMem", "-XX:MaxTenuringThreshold=1" })
            jv.push_back(f);
    }
    wstr cmd = quoteW(java) + L" -Xmx" + std::to_wstring(b.ram) + L"M -Xms512M";
    for (auto a : jv) { expand(a, ph); cmd += L" " + quoteW(a); }
    cmd += L" " + quoteW(vd.mainClass);
    for (auto a : gm) { if (a.empty()) continue; expand(a, ph); cmd += L" " + quoteW(a); }

    setst(L"Запускаю Minecraft…", 0.97f);
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, W(gdir).c_str(), &si, &pi)) return fail(L"Не удалось запустить Java: " + W(java));
    setst(L"Minecraft запущен — приятной игры!", 1.0f);
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (code != 0) setst(L"Игра закрылась с ошибкой (код " + std::to_wstring(code) + L"). Нужна Java " + std::to_wstring(vd.javaMajor) + L"; лог: logs/latest.log", 0);
    else setst(L"Игра закрыта", 0);
}
static void startLaunch() {
    if (g_busy || g_needLogin) return; saveCfg(); Build b; Build* sb = findBuild(g_selBuild);
    if (sb) b = *sb; else { b.name = ""; b.ver = g_selVer; b.loader = "vanilla"; b.ram = g_ram; }
    g_busy = true; g_prog = 0; setst(L"Подготовка…", 0); std::thread(do_launch, b).detach();
}

// ============================================================ mod catalog (Modrinth)
struct CatHit { str pid, slug, icon; wstr title, author, desc; long long downloads = 0; };
static std::vector<CatHit> g_cat;          // guarded by g_mx
static wstr g_catMsg;                       // guarded by g_mx
static std::atomic<bool> g_catDirty{ true }; // installed-mods cache must be re-read
static void setCat(const wstr& s) { { std::lock_guard<std::mutex> l(g_mx); g_catMsg = s; } g_catDirty = true; poke(); }
static str modsDirOf(const str& build) { return g_root + "/builds/" + build + "/minecraft/mods"; }

// Searches Modrinth for Fabric mods of Minecraft `ver` and caches the icons on disk.
static void catSearch(str q, str ver) {
    setCat(L"Ищу моды на Modrinth…");
    str facets = "[[\"project_type:mod\"],[\"versions:" + ver + "\"],[\"categories:fabric\"]]";
    str url = "https://api.modrinth.com/v2/search?limit=30&index=downloads&query=" + urlenc(q) + "&facets=" + urlenc(facets);
    str body;
    if (!http_retry(url, &body, "")) { setCat(L"Нет связи с Modrinth. Проверь интернет."); return; }
    J j;
    if (!jparse(body, j)) { setCat(L"Modrinth вернул непонятный ответ."); return; }
    std::vector<CatHit> v;
    for (auto& h : j["hits"].a) {
        CatHit c;
        c.pid = h["project_id"].s; c.slug = h["slug"].s; c.icon = h["icon_url"].s;
        c.title = W(h["title"].s); c.author = W(h["author"].s); c.desc = W(h["description"].s);
        c.downloads = (long long)h["downloads"].n;
        if (!c.pid.empty()) v.push_back(c);
    }
    { std::lock_guard<std::mutex> l(g_mx); g_cat = v; }
    mkdirs(g_root + "/cache/mods");
    for (auto& c : v) if (!c.icon.empty()) {
        str f = g_root + "/cache/mods/" + c.pid + ".img";
        if (!exists(f)) http_get(c.icon, nullptr, f);
    }
    setCat(v.empty() ? wstr(L"Ничего не найдено. Попробуй другой запрос.")
                     : L"Найдено модов: " + std::to_wstring(v.size()) + L". Нажми «Установить».");
}

// Installs a mod and its required dependencies into the build's mods folder.
// Records installed files in .wify_catalog (pid=filename) so they can be removed later.
static bool catInstallTree(const Build& b, const str& pid, int depth, std::set<str>& seen, wstr& err) {
    if (depth > 4 || seen.count(pid)) return true;
    seen.insert(pid);
    str dir = modsDirOf(b.name); mkdirs(dir);
    if (readkv(dir + "/.wify_catalog").count(pid)) return true;
    str url = "https://api.modrinth.com/v2/project/" + pid + "/version?loaders=" + urlenc("[\"fabric\"]")
            + "&game_versions=" + urlenc("[\"" + b.ver + "\"]");
    str body;
    if (!http_retry(url, &body, "")) { err = L"нет связи с Modrinth"; return false; }
    J j;
    if (!jparse(body, j) || j.t != 'a' || j.a.empty()) { err = L"нет версии " + W(b.ver) + L" для Fabric"; return false; }
    const J& v = j.a[0];
    const J* pick = nullptr;
    for (auto& f : v["files"].a) if (f["primary"].b) { pick = &f; break; }
    if (!pick && !v["files"].a.empty()) pick = &v["files"].a[0];
    if (!pick || (*pick)["url"].s.empty()) { err = L"у мода нет файла для загрузки"; return false; }
    str fname = (*pick)["filename"].s;
    if (fname.empty() || fname.find_first_of("/\\") != str::npos) { err = L"странное имя файла мода"; return false; }
    if (!http_retry((*pick)["url"].s, nullptr, dir + "/" + fname)) { err = L"не скачался файл " + W(fname); return false; }
    auto rec = readkv(dir + "/.wify_catalog"); rec[pid] = fname; writekv(dir + "/.wify_catalog", rec);
    for (auto& d : v["dependencies"].a)
        if (d["dependency_type"].s == "required" && !d["project_id"].s.empty())
            if (!catInstallTree(b, d["project_id"].s, depth + 1, seen, err)) return false;
    return true;
}
// Removes the mod recorded for `pid` (its dependencies are kept, they may be used by other mods).
static void catRemove(const Build& b, const str& pid) {
    str dir = modsDirOf(b.name); auto rec = readkv(dir + "/.wify_catalog");
    auto it = rec.find(pid); if (it == rec.end()) return;
    DeleteFileW(W(dir + "/" + it->second).c_str()); DeleteFileW(W(dir + "/" + it->second + ".disabled").c_str()); rec.erase(it); writekv(dir + "/.wify_catalog", rec);
}

// Writes build.ini of a build (name is the folder name).
static void writeBuildIni(const Build& b) {
    writekv(g_root + "/builds/" + b.name + "/build.ini", { {"name", b.name}, {"version", b.ver}, {"loader", b.loader}, {"ram", std::to_string(b.ram)} });
}
// Forgets a catalog record when its mod file was removed by hand in the editor.
static void catForget(const str& dir, const str& base) {
    str p = dir + "/.wify_catalog"; auto rec = readkv(p); bool changed = false;
    for (auto it = rec.begin(); it != rec.end();) {
        if (it->second == base || it->second == base + ".disabled") { it = rec.erase(it); changed = true; }
        else ++it;
    }
    if (changed) { writekv(p, rec); g_catDirty = true; }
}

// ============================================================ UI primitives
enum { P_HOME, P_FRIENDS, P_BUILDS, P_MODS, P_VERS, P_PROFILE, P_SET, P_ABOUT };
enum { H_NAV = 1, H_MIN, H_CLOSE, H_REFRESH, H_MANAGE, H_LAUNCH, H_DD_VER, H_DD_BUILD, H_POP, H_BUILD_SEL, H_NEWBUILD, H_FIELD, H_RAM, H_LOADER,
       H_NB_VER, H_CREATE, H_B_LAUNCH, H_B_FOLDER, H_B_MOD, H_B_ZIP, H_B_DEL, H_VER_ROW, H_SNAP, H_JAVA_PICK, H_JAVA_AUTO, H_OPEN_DATA, H_OPEN_CLIENT,
       H_SKIN_PICK, H_SKIN_CLEAR, H_BANNER_SET, H_BANNER_PICK,
       H_THEME, H_AUTH_BASE, H_AUTH_OFFLINE, H_AUTH_MS, H_AUTH_CANCEL, H_ACC_LOGOUT, H_MUSIC_PICK, H_MUSIC_TOGGLE,
       H_RAM_SET, H_CAT_SEARCH, H_CAT_INSTALL,
       H_B_EDIT, H_ED_CLOSE, H_ED_TAB, H_ED_RENAME, H_ED_VER, H_ED_RAM, H_ED_ICON, H_ED_ICON_CLEAR,
       H_ED_TOGGLE, H_ED_DEL, H_ED_ADD, H_ED_OPENDIR, H_AUTH_ELY, H_AUTH_REG, H_CLEAR_CACHE, H_ED_CHECK, H_ED_LOG, H_SKIN_ELY, H_UPDATE, H_FR_LOGIN, H_FR_REGISTER, H_FR_ADD, H_FR_REMOVE, H_FR_JOIN, H_FR_SAVE_ADDR, H_FR_LOGOUT, H_FR_ACCEPT, H_FR_DECLINE, H_FR_CANCEL };
struct Hit { RectF r; int id, arg; };
struct Popup { bool open = false; int kind = 0; RectF a; std::vector<wstr> items; std::vector<str> vals; int scroll = 0; float t = 0; };

static Graphics* G; static std::vector<Hit> hits; static Popup pop;
static long long g_hoverKey = -2;
static int g_page = P_HOME, focus = 0, g_bscroll = 0, g_vscroll = 0; static float mx = -1, my = -1; static bool caretOn = true, g_hoverHit = false;
static wstr fNick, fName, fJava, g_formMsg, fElyLogin, fElyPass; static int nbLoader = 0, nbRam = 4096; static str nbVer;
static std::vector<str> g_verIds;
static wstr fSearch;                                   // catalog search field
static int g_cscroll = 0;                              // catalog scroll (rows)
static std::map<str, Bitmap*> g_icons;                 // mod icons, loaded from cache/mods
static std::map<str, str> g_catRec;                    // installed mods of the selected build (pid -> file)
static str g_catRecBuild;
static bool g_catLoaded = false;
// build editor state
static const float ED_X = 230.0f, ED_Y = 96.0f, ED_W = 912.0f, ED_H = 560.0f;
static str g_edBuild; static int g_edTab = 0;
static float g_edT = 0.0f; static int g_edTarget = 0;    // animation: 0 closed .. 1 open
static size_t g_edHitStart = 0;                          // hits from this index belong to the editor
static wstr fEdName, g_edMsg; static int g_edScroll = 0;
struct EdFile { str base, file; bool on; };              // base = name without .disabled
static std::vector<EdFile> g_edFiles; static bool g_edFilesDirty = true;
static std::map<str, Bitmap*> g_buildIcons;              // build avatars (builds/<name>/icon.png)
static Bitmap *imgLogo = nullptr, *imgIcon = nullptr, *imgWord = nullptr, *imgAvatar = nullptr;

static Color C(int r, int g, int b, int a = 255) {
    if (r == g && g == b) { r = r * g_tr / 255; g = g * g_tg / 255; b = b * g_tb / 255; }   // neutral greys take the theme tint
    return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b);
}
static Color cW() { return C(244, 244, 244); }
static Color cM() { return C(150, 150, 150); }
static Color cD() { return C(100, 100, 100); }
// ---- animation state
static std::map<unsigned long long, float> g_anim; static bool g_animating = false;
static float g_pageT = 1.0f, g_navY = 106.0f, g_progShown = 0.0f;
// ---- profile state
static Bitmap *imgSkin = nullptr, *imgBannerCustom = nullptr;
static wstr g_profMsg;
static Color mix(const Color& a, const Color& b, float t) {
    auto L = [t](int x, int y) { return (int)(x + (y - x) * t + 0.5f); };
    return C(L(a.GetR(), b.GetR()), L(a.GetG(), b.GetG()), L(a.GetB(), b.GetB()));
}
// accent colour of the current theme, lifted toward white by `lift` (0..1)
static Color accent(float lift) { const ThemeDef& t = THEMES[g_theme]; return mix(C(t.ar, t.ag, t.ab), C(255, 255, 255), lift); }
static float animTo(unsigned long long key, float target) {
    auto it = g_anim.find(key); if (it == g_anim.end()) it = g_anim.emplace(key, target).first;
    float& v = it->second; float d = target - v;
    if (std::fabs(d) > 0.004f) { v += d * 0.25f; g_animating = true; } else v = target;
    return v;
}
static float hov(const RectF& r, int id, int arg, bool h) {
    unsigned long long k = ((unsigned long long)(id & 0xffff) << 48) ^ ((unsigned long long)(arg & 0xffff) << 32)
        ^ ((unsigned long long)((int)r.X & 0xffff) << 16) ^ (unsigned long long)((int)r.Y & 0xffff);
    return animTo(k, h ? 1.0f : 0.0f);
}
static void hit(RectF r, int id, int arg = 0) { hits.push_back({ r, id, arg }); }
static void RR(GraphicsPath& p, RectF r, float rad) {
    float d = rad * 2; p.AddArc(r.X, r.Y, d, d, 180, 90); p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90); p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90); p.CloseFigure();
}
static void panel(RectF r, float rad, Color fill, Color border) {
    GraphicsPath p; RR(p, r, rad); SolidBrush b(fill); G->FillPath(&b, &p); Pen pen(border, 1.0f); G->DrawPath(&pen, &p);
}
// Fonts, font families and string formats are created once and reused.
// Creating them on every text() call was the main per-frame cost of the UI.
static FontFamily* famOf(const wchar_t* fam) {
    static std::map<wstr, FontFamily*> cache;
    wstr key = fam ? wstr(fam) : wstr(L"Segoe UI");
    auto it = cache.find(key); if (it != cache.end()) return it->second;
    FontFamily* f = new FontFamily(key.c_str()); cache[key] = f; return f;
}
static Font* fontOf(const wchar_t* fam, float px, int style) {
    static std::map<wstr, Font*> cache;
    wstr key = (fam ? wstr(fam) : wstr(L"Segoe UI")) + L"|" + std::to_wstring((int)(px * 10)) + L"|" + std::to_wstring(style);
    auto it = cache.find(key); if (it != cache.end()) return it->second;
    Font* f = new Font(famOf(fam), px, style, UnitPixel); cache[key] = f; return f;
}
static StringFormat* fmtOf(int al) {
    static StringFormat* fm[3] = { nullptr, nullptr, nullptr };
    int k = al < 0 ? 0 : al > 2 ? 2 : al;
    if (!fm[k]) {
        fm[k] = new StringFormat();
        fm[k]->SetAlignment(k == 0 ? StringAlignmentNear : k == 1 ? StringAlignmentCenter : StringAlignmentFar);
        fm[k]->SetLineAlignment(StringAlignmentCenter); fm[k]->SetTrimming(StringTrimmingEllipsisCharacter); fm[k]->SetFormatFlags(StringFormatFlagsNoWrap);
    }
    return fm[k];
}
static void text(const wstr& s, RectF r, float px, Color c, int style = 0, int al = 0, const wchar_t* fam = nullptr) {
    SolidBrush b(c); G->DrawString(s.c_str(), -1, fontOf(fam, px, style), r, fmtOf(al), &b);
}
static void icon(wchar_t g, RectF r, float px, Color c) { text(wstr(1, g), r, px, c, 0, 1, L"Segoe MDL2 Assets"); }
static void btn(RectF r, int id, int arg, const wstr& label, wchar_t ic, int style) {
    bool h = r.Contains(mx, my); float hv = hov(r, id, arg, h); Color fill, border, tc;
    if (style == 1) { fill = accent(hv * 0.2f); border = fill; tc = C(10, 10, 10); }
    else if (style == 2) { fill = mix(C(36, 20, 20), C(64, 26, 26), hv); border = C(84, 38, 38); tc = C(255, 150, 150); }
    else { fill = mix(C(22, 22, 22), C(34, 34, 34), hv); border = C(44, 44, 44); tc = C(236, 236, 236); }
    panel(r, 10, fill, border);
    if (ic) { icon(ic, RectF(r.X + 10, r.Y, 26, r.Height), 16, tc); text(label, RectF(r.X + 40, r.Y, r.Width - 46, r.Height), 13, tc); }
    else text(label, r, 13, tc, 0, 1);
    hit(r, id, arg);
}
static void ibtn(RectF r, int id, int arg, wchar_t ic, bool danger = false) {
    bool h = r.Contains(mx, my); float hv = hov(r, id, arg, h);
    panel(r, 9, danger ? mix(C(36, 20, 20), C(64, 26, 26), hv) : mix(C(24, 24, 24), C(40, 40, 40), hv), danger ? C(84, 38, 38) : C(46, 46, 46));
    icon(ic, r, 15, danger ? C(255, 150, 150) : cW()); hit(r, id, arg);
}
static void tfield(RectF r, int fid, const wstr& val, const wchar_t* ph) {
    bool f = focus == fid; panel(r, 10, C(18, 18, 18), f ? C(200, 200, 200) : C(44, 44, 44));
    wstr s = val; if (f && caretOn) s += L"|";
    if (val.empty() && !f) text(ph, RectF(r.X + 14, r.Y, r.Width - 28, r.Height), 13, cD()); else text(s, RectF(r.X + 14, r.Y, r.Width - 28, r.Height), 13, cW());
    hit(r, H_FIELD, fid);
}
static void dropdown(RectF r, int id, const wstr& val, wchar_t ic) {
    bool h = r.Contains(mx, my); panel(r, 10, h ? C(26, 26, 26) : C(20, 20, 20), C(40, 40, 40));
    icon(ic, RectF(r.X + 10, r.Y, 30, r.Height), 17, cM()); text(val, RectF(r.X + 48, r.Y, r.Width - 90, r.Height), 14, cW());
    icon(0xE70D, RectF(r.GetRight() - 40, r.Y, 30, r.Height), 12, cM()); hit(r, id);
}
static void thumb(RectF r, int seed) {
    GraphicsPath p; RR(p, r, 9); G->SetClip(&p); SolidBrush bg(C(30, 30, 30)); G->FillRectangle(&bg, r);
    unsigned s = (unsigned)seed * 2654435761u + 7; float cw = r.Width / 6, ch = r.Height / 6;
    for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) { s = s * 1103515245u + 12345u; int v = 22 + (int)((s >> 16) % 60); SolidBrush b(C(v, v, v)); G->FillRectangle(&b, r.X + i * cw, r.Y + j * ch, cw + 0.5f, ch + 0.5f); }
    G->ResetClip(); Pen pen(C(52, 52, 52), 1); G->DrawPath(&pen, &p);
}
static void banner(RectF r) {
    GraphicsPath p; RR(p, r, 14); G->SetClip(&p);
    LinearGradientBrush lg(r, C(46, 46, 46), C(12, 12, 12), 90.0f); G->FillRectangle(&lg, r);
    unsigned sd = 7; auto rnd = [&]() { sd = sd * 1103515245u + 12345u; return (sd >> 16) & 0x7fff; };
    SolidBrush b1(C(20, 20, 20)), b2(C(28, 28, 28)), b3(C(9, 9, 9));
    for (float tx = r.X - 10; tx < r.GetRight(); tx += 55 + rnd() % 50) {
        float th = 50 + rnd() % 70, cw = 70 + rnd() % 60;
        G->FillRectangle(&b3, tx + cw / 2 - 8, r.GetBottom() - th, 16.0f, th);
        for (int cy = 0; cy < 4; cy++) for (int cx = 0; cx < (int)(cw / 14); cx++) { if (rnd() % 5 == 0) continue; G->FillRectangle((rnd() & 1) ? &b1 : &b2, tx + cx * 14, r.GetBottom() - th - cy * 14 - 10, 14.0f, 14.0f); }
    }
    G->FillRectangle(&b3, r.X, r.GetBottom() - 20, r.Width, 20.0f);
    for (int i = 3; i >= 1; i--) { SolidBrush g(C(255, 255, 255, 14)); float e = i * 14; G->FillRectangle(&g, r.GetRight() - 128 - e, r.Y + 24 - e, 60 + e * 2, 60 + e * 2); }
    SolidBrush sun(C(246, 246, 246)); G->FillRectangle(&sun, r.GetRight() - 128, r.Y + 24, 60.0f, 60.0f);
    if (imgWord && imgWord->GetLastStatus() == Ok) { float h = 58, w = h * imgWord->GetWidth() / (float)imgWord->GetHeight(); G->DrawImage(imgWord, RectF(r.X + (r.Width - w) / 2, r.Y + 38, w, h)); }
    text(L"Твой Minecraft. Твои правила.", RectF(r.X, r.Y + 104, r.Width, 28), 17, C(200, 200, 200), 0, 1);
    G->ResetClip(); Pen pen(C(40, 40, 40), 1); G->DrawPath(&pen, &p);
}

static void drawCover(Bitmap* im, RectF r) {
    float iw = (float)im->GetWidth(), ih = (float)im->GetHeight(); if (iw <= 0 || ih <= 0) return;
    float s = std::max(r.Width / iw, r.Height / ih), dw = iw * s, dh = ih * s;
    G->DrawImage(im, RectF(r.X + (r.Width - dw) / 2, r.Y + (r.Height - dh) / 2, dw, dh));
}
static Bitmap* buildIcon(const str& name) {
    auto it = g_buildIcons.find(name); if (it != g_buildIcons.end()) return it->second;
    str f = g_root + "/builds/" + name + "/icon.png";
    if (!exists(f)) return nullptr;
    Bitmap* b = new Bitmap(W(f).c_str());
    if (b->GetLastStatus() != Ok) { delete b; b = nullptr; }
    g_buildIcons[name] = b; return b;
}
static void drawBuildAvatar(RectF r, const str& name, int seed) {
    if (Bitmap* im = buildIcon(name)) {
        GraphicsPath gp; RR(gp, r, 9); G->SetClip(&gp); drawCover(im, r); G->ResetClip();
        Pen pen(C(52, 52, 52), 1); G->DrawPath(&pen, &gp);
    } else thumb(r, seed);
}
static void bgFill(RectF r, int p) {
    if (p == 4 && imgBannerCustom) { drawCover(imgBannerCustom, r); return; }
    Color a = C(46, 46, 46), b = C(12, 12, 12);
    if (p == 1) { a = C(40, 80, 150); b = C(12, 22, 52); }
    else if (p == 2) { a = C(110, 50, 150); b = C(30, 12, 46); }
    else if (p == 3) { a = C(40, 130, 80); b = C(10, 36, 24); }
    else if (p == 4) { a = C(60, 60, 60); b = C(20, 20, 20); }
    LinearGradientBrush lg(r, a, b, 90.0f); G->FillRectangle(&lg, r);
}
static void bannerView(RectF r) {
    if (g_banner == 0 || (g_banner == 4 && !imgBannerCustom)) { banner(r); return; }
    GraphicsPath p; RR(p, r, 14); G->SetClip(&p);
    bgFill(r, g_banner);
    if (g_banner != 4) {
        if (imgWord && imgWord->GetLastStatus() == Ok) { float h = 58, w = h * imgWord->GetWidth() / (float)imgWord->GetHeight(); G->DrawImage(imgWord, RectF(r.X + (r.Width - w) / 2, r.Y + 38, w, h)); }
        text(L"Твой Minecraft. Твои правила.", RectF(r.X, r.Y + 104, r.Width, 28), 17, C(220, 220, 220), 0, 1);
    }
    G->ResetClip(); Pen pen(C(40, 40, 40), 1); G->DrawPath(&pen, &p);
}
static void drawSkinHead(RectF r) {
    panel(r, 14, C(18, 18, 18), C(44, 44, 44));
    if (!imgSkin || imgSkin->GetLastStatus() != Ok) {          // no skin: show the default avatar
        if (imgAvatar && imgAvatar->GetLastStatus() == Ok) {
            RectF ar(r.X + 16, r.Y + 16, r.Width - 32, r.Height - 32);
            float d = std::min(ar.Width, ar.Height); RectF cr(ar.X + (ar.Width - d) / 2, ar.Y + (ar.Height - d) / 2, d, d);
            GraphicsPath gp; gp.AddEllipse(cr); G->SetClip(&gp); drawCover(imgAvatar, cr); G->ResetClip();
            Pen ring(accent(0.0f), 2.0f); G->DrawEllipse(&ring, cr);
        } else text(L"Скин не выбран", r, 13, cD(), 0, 1);
        return;
    }
    float sc = imgSkin->GetWidth() / 64.0f;
    RectF face(r.X + r.Width * 0.12f, r.Y + r.Height * 0.12f, r.Width * 0.76f, r.Height * 0.76f);
    G->SetInterpolationMode(InterpolationModeNearestNeighbor);
    G->DrawImage(imgSkin, face, 8 * sc, 8 * sc, 8 * sc, 8 * sc, UnitPixel);     // face
    G->DrawImage(imgSkin, face, 40 * sc, 8 * sc, 8 * sc, 8 * sc, UnitPixel);    // hat layer
    G->SetInterpolationMode(InterpolationModeHighQualityBicubic);
}

// ============================================================ popup
static void openPopup(int kind, RectF a) {
    pop = Popup(); pop.open = true; pop.kind = kind; pop.a = a;
    if (kind == 2) {
        pop.items.push_back(L"Vanilla"); pop.vals.push_back("");
        for (auto& b : g_builds) { pop.items.push_back(W(b.name) + L"  •  " + W(b.ver) + L"  •  " + loaderName(b.loader)); pop.vals.push_back(b.name); }
    } else {
        for (auto& v : verList()) { pop.items.push_back(W(v) + (verType(v) == "snapshot" ? L"  (снапшот)" : L"")); pop.vals.push_back(v); }
    }
}
static void drawPopup() {
    if (!pop.open && pop.t <= 0.01f) return;
    int n = (int)pop.items.size(), rows = std::min(7, n); if (rows <= 0) return;
    pop.scroll = std::max(0, std::min(pop.scroll, n - rows));
    if (pop.open) { pop.t += (1.0f - pop.t) * 0.3f; if (pop.t < 0.99f) g_animating = true; else pop.t = 1.0f; }
    else { pop.t += (0.0f - pop.t) * 0.35f; g_animating = true; if (pop.t < 0.02f) { pop.t = 0.0f; return; } }
    float off = (1.0f - pop.t) * -10.0f;
    RectF r(pop.a.X, pop.a.GetBottom() + 4 + off, pop.a.Width, rows * 34.0f + 8);
    GraphicsState gs = G->Save();
    if (!pop.open) { float px = r.X + r.Width / 2, py = r.Y, sc = 0.92f + 0.08f * pop.t; G->TranslateTransform(px, py); G->ScaleTransform(sc, sc); G->TranslateTransform(-px, -py); }
    panel(r, 10, C(18, 18, 18), C(70, 70, 70));
    for (int i = 0; i < rows; i++) {
        int idx = pop.scroll + i; RectF ir(r.X + 4, r.Y + 4 + i * 34, r.Width - 8, 34);
        if (pop.open && ir.Contains(mx, my)) panel(ir, 8, C(42, 42, 42), C(42, 42, 42));
        text(pop.items[idx], RectF(ir.X + 12, ir.Y, ir.Width - 24, 34), 13, cW());
        if (pop.open) hit(ir, H_POP, idx);                // no hits while the popup is closing
    }
    G->Restore(gs);
}

// ============================================================ pages
static void textWrap(const wstr& s, RectF r, float px, Color c);   // defined with the other text helpers below
static void drawHome() {
    const float x = 208, w = 958;
    text(L"Привет, " + W(g_nick) + L"!", RectF(x, 84, w, 40), 26, cW(), FontStyleBold);
    text(L"Выбери сборку и запускай игру", RectF(x, 118, w, 22), 13, cM());

    // hero: the selected build and the launch button
    RectF hr(x, 150, w, 214); panel(hr, 18, C(16, 16, 16), C(34, 34, 34));
    Build* sb = findBuild(g_selBuild);
    drawBuildAvatar(RectF(hr.X + 26, hr.Y + 26, 120, 120), sb ? sb->name : str("vanilla"), 3);
    text(sb ? W(sb->name) : wstr(L"Vanilla"), RectF(hr.X + 170, hr.Y + 26, 520, 34), 26, cW(), FontStyleBold);
    text(sb ? W(sb->ver) + L"  •  " + loaderName(sb->loader) + L"  •  " + std::to_wstring(sb->ram) + L" МБ"
            : W(curVer()) + L"  •  Vanilla", RectF(hr.X + 170, hr.Y + 64, 520, 22), 13, cM());
    dropdown(RectF(hr.X + 170, hr.Y + 104, 300, 40), H_DD_BUILD, sb ? W(sb->name) : wstr(L"Vanilla"), 0xE7B8);
    dropdown(RectF(hr.X + 482, hr.Y + 104, 200, 40), H_DD_VER, W(curVer()), 0xE7B8);
    RectF lb(hr.X + 170, hr.Y + 158, w - 196, 42);
    if (g_busy) {
        panel(lb, 12, C(34, 34, 34), C(60, 60, 60)); float p = std::max(0.0f, std::min(1.0f, g_prog.load())); g_progShown += (p - g_progShown) * 0.2f; if (std::fabs(p - g_progShown) > 0.002f) g_animating = true; else g_progShown = p;
        GraphicsPath pp; RR(pp, lb, 12); G->SetClip(&pp); SolidBrush fb(C(255, 255, 255, 46)); G->FillRectangle(&fb, lb.X, lb.Y, lb.Width * g_progShown, lb.Height); G->ResetClip();
        text(getst() + L"   " + std::to_wstring((int)(p * 100)) + L"%", lb, 14, cW(), FontStyleBold, 1);
    } else {
        bool h = lb.Contains(mx, my); panel(lb, 12, accent(h ? 0.2f : 0.0f), accent(0.0f));
        icon(0xE768, RectF(lb.X + lb.Width / 2 - 110, lb.Y, 30, lb.Height), 18, C(8, 8, 8));
        text(L"Запустить Minecraft", RectF(lb.X + lb.Width / 2 - 74, lb.Y, 240, lb.Height), 17, C(8, 8, 8), FontStyleBold);
        hit(lb, H_LAUNCH);
        text(getst(), RectF(hr.X + 26, hr.Y + 184, w - 52, 20), 12, cM());
    }

    // recent builds
    text(L"Недавние сборки", RectF(x, 384, 400, 26), 15, cW(), FontStyleBold);
    RectF all(x + w - 200, 384, 200, 26); text(L"Все сборки  →", all, 12, all.Contains(mx, my) ? cW() : cM(), 0, 2); hit(all, H_NAV, P_BUILDS);
    float cw = (w - 24) / 3, y = 420, ch = 74;
    for (int i = 0; i < 2 && i < (int)g_builds.size(); i++) {
        Build& b = g_builds[i]; RectF r(x + i * (cw + 12), y, cw, ch); bool sel = b.name == g_selBuild;
        panel(r, 12, r.Contains(mx, my) ? C(26, 26, 26) : C(18, 18, 18), sel ? C(220, 220, 220) : C(40, 40, 40));
        drawBuildAvatar(RectF(r.X + 14, r.Y + 16, 42, 42), b.name, i * 7 + (int)b.name.size());
        text(W(b.name), RectF(r.X + 68, r.Y + 14, cw - 80, 24), 15, cW(), FontStyleBold);
        text(W(b.ver) + L"  •  " + loaderName(b.loader), RectF(r.X + 68, r.Y + 38, cw - 80, 22), 12, cM());
        hit(r, H_BUILD_SEL, i);
    }
    RectF cr(x + 2 * (cw + 12), y, cw, ch); bool hc = cr.Contains(mx, my);
    panel(cr, 12, hc ? C(26, 26, 26) : C(18, 18, 18), C(40, 40, 40));
    icon(0xE710, RectF(cr.X + 22, cr.Y, 24, ch), 16, cM());
    text(L"Создать сборку", RectF(cr.X + 56, cr.Y, cw - 66, ch), 15, cM());
    hit(cr, H_NEWBUILD);

}

static void stepper(RectF r, int id, int a0, int a1, int val) {
    ibtn(RectF(r.X, r.Y, 38, r.Height), id, a0, 0xE738); panel(RectF(r.X + 44, r.Y, r.Width - 88, r.Height), 10, C(18, 18, 18), C(44, 44, 44));
    text(std::to_wstring(val) + L" МБ", RectF(r.X + 44, r.Y, r.Width - 88, r.Height), 13, cW(), 0, 1); ibtn(RectF(r.GetRight() - 38, r.Y, 38, r.Height), id, a1, 0xE710);
}
static void drawBuilds() {
    const float x = 208, w = 632;
    text(L"Сборки", RectF(x, 84, 300, 36), 26, cW(), FontStyleBold);
    text(L"Версия + загрузчик + твои моды. У каждой сборки своя папка.", RectF(x, 118, w, 22), 13, cM());
    float y0 = 150, y1 = 672; int vis = (int)((y1 - y0) / 96), n = (int)g_builds.size(); g_bscroll = std::max(0, std::min(g_bscroll, n - vis));
    if (n == 0) { panel(RectF(x, y0, w, 110), 14, C(16, 16, 16), C(34, 34, 34)); text(L"Пока нет сборок. Создай первую справа  →", RectF(x, y0, w, 110), 15, cM(), 0, 1); }
    for (int k = 0; k < vis && g_bscroll + k < n; k++) {
        int i = g_bscroll + k; Build& b = g_builds[i]; RectF r(x, y0 + k * 96, w, 86); bool sel = b.name == g_selBuild;
        panel(r, 14, r.Contains(mx, my) ? C(22, 22, 22) : C(16, 16, 16), sel ? C(220, 220, 220) : C(34, 34, 34)); hit(r, H_BUILD_SEL, i);
        drawBuildAvatar(RectF(r.X + 14, r.Y + 14, 58, 58), b.name, i * 7 + (int)b.name.size());
        text(W(b.name), RectF(r.X + 86, r.Y + 14, 280, 26), 17, cW(), FontStyleBold);
        text(W(b.ver) + L"  •  " + loaderName(b.loader) + L"  •  " + std::to_wstring(b.ram) + L" МБ", RectF(r.X + 86, r.Y + 42, 280, 22), 12, cM());
        float bx = r.GetRight() - 14 - (6 * 34 + 5 * 6), by = r.Y + 26;
        ibtn(RectF(bx, by, 34, 34), H_B_EDIT, i, 0xE713); ibtn(RectF(bx + 40, by, 34, 34), H_B_LAUNCH, i, 0xE768);
        ibtn(RectF(bx + 80, by, 34, 34), H_B_FOLDER, i, 0xE838); ibtn(RectF(bx + 120, by, 34, 34), H_B_MOD, i, 0xE896);
        ibtn(RectF(bx + 160, by, 34, 34), H_B_ZIP, i, 0xE72D); ibtn(RectF(bx + 200, by, 34, 34), H_B_DEL, i, 0xE74D, true);
    }
    RectF fp(862, 90, 304, 580); panel(fp, 14, C(16, 16, 16), C(34, 34, 34));
    text(L"Создать сборку", RectF(fp.X + 18, fp.Y + 12, 260, 34), 19, cW(), FontStyleBold);
    float fx = fp.X + 18, fw = fp.Width - 36;
    text(L"Название", RectF(fx, fp.Y + 54, fw, 20), 12, cM()); tfield(RectF(fx, fp.Y + 76, fw, 38), 2, fName, L"Например: PVP Pack");
    text(L"Версия Minecraft", RectF(fx, fp.Y + 126, fw, 20), 12, cM()); dropdown(RectF(fx, fp.Y + 148, fw, 38), H_NB_VER, W(nbVer), 0xE7B8);
    text(L"Загрузчик", RectF(fx, fp.Y + 198, fw, 20), 12, cM());
    const wchar_t* ln[3] = { L"Vanilla", L"Fabric", L"Wi-Fy Client" }; float cwid = (fw - 12) / 3;
    for (int i = 0; i < 3; i++) {
        RectF c(fx + i * (cwid + 6), fp.Y + 220, cwid, 36); bool on = nbLoader == i;
        panel(c, 10, on ? accent(0.0f) : (c.Contains(mx, my) ? C(30, 30, 30) : C(22, 22, 22)), on ? accent(0.0f) : C(44, 44, 44));
        text(ln[i], c, 12, on ? C(8, 8, 8) : cW(), FontStyleBold, 1); hit(c, H_LOADER, i);
    }
    const wchar_t* hint[3] = { L"Чистая игра без модов.", L"Fabric + Fabric API. Моды клади в папку mods.", L"Fabric + Fabric API + все .jar из client-mods (твои визуалы)." };
    text(hint[nbLoader], RectF(fx, fp.Y + 262, fw, 40), 11, cD());
    text(L"Оперативная память", RectF(fx, fp.Y + 310, fw, 20), 12, cM()); stepper(RectF(fx, fp.Y + 332, fw, 38), H_RAM, 2, 3, nbRam);
    btn(RectF(fx, fp.Y + 400, fw, 44), H_CREATE, 0, L"Создать сборку", 0xE710, 1);
    if (!g_formMsg.empty()) text(g_formMsg, RectF(fx, fp.Y + 452, fw, 44), 12, cM());
}
static void drawVers() {
    const float x = 208, w = 958;
    text(L"Версии", RectF(x, 84, 300, 36), 26, cW(), FontStyleBold);
    RectF sn(x + w - 260, 88, 260, 30); bool hs = sn.Contains(mx, my);
    panel(RectF(sn.X, sn.Y + 3, 24, 24), 7, g_snap ? C(236, 236, 236) : C(22, 22, 22), C(60, 60, 60)); if (g_snap) icon(0xE73E, RectF(sn.X, sn.Y + 3, 24, 24), 13, C(8, 8, 8));
    text(L"Показывать снапшоты", RectF(sn.X + 34, sn.Y, 220, 30), 13, hs ? cW() : cM()); hit(sn, H_SNAP);
    g_verIds = verList(); float y0 = 140, rh = 46; int vis = (int)((672 - y0) / rh), n = (int)g_verIds.size(); g_vscroll = std::max(0, std::min(g_vscroll, n - vis));
    for (int k = 0; k < vis && g_vscroll + k < n; k++) {
        int i = g_vscroll + k; const str& id = g_verIds[i]; RectF r(x, y0 + k * rh, w - 14, rh - 6); bool sel = (id == g_selVer && g_selBuild.empty());
        panel(r, 10, r.Contains(mx, my) ? C(24, 24, 24) : C(16, 16, 16), sel ? C(220, 220, 220) : C(34, 34, 34));
        icon(0xE7B8, RectF(r.X + 8, r.Y, 36, r.Height), 16, cM()); text(W(id), RectF(r.X + 52, r.Y, 300, r.Height), 14, cW(), FontStyleBold);
        str t = verType(id); text(t == "snapshot" ? L"снапшот" : L"релиз", RectF(r.X + 200, r.Y, 120, r.Height), 12, cD());
        if (exists(g_root + "/shared/versions/" + id + "/" + id + ".jar")) text(L"установлена", RectF(r.GetRight() - 160, r.Y, 146, r.Height), 12, cM(), 0, 2);
        hit(r, H_VER_ROW, i);
    }
    if (n > vis) { float th = (672 - y0), bh = std::max(30.0f, th * vis / n), by = y0 + (th - bh) * g_vscroll / std::max(1, n - vis); panel(RectF(x + w - 6, by, 5, bh), 2, C(70, 70, 70), C(70, 70, 70)); }
}
static void textWrap(const wstr& s, RectF r, float px, Color c) {
    static StringFormat* sfw = nullptr;
    if (!sfw) { sfw = new StringFormat(); sfw->SetTrimming(StringTrimmingEllipsisWord); }
    SolidBrush b(c); G->DrawString(s.c_str(), -1, fontOf(nullptr, px, 0), r, sfw, &b);
}
static wstr fmtNum(long long n) {
    wchar_t b[32];
    if (n >= 1000000) _snwprintf(b, 32, L"%.1f млн", n / 1e6);
    else if (n >= 1000) _snwprintf(b, 32, L"%.1f тыс.", n / 1e3);
    else return std::to_wstring(n);
    return b;
}
static void refreshCatRec() {
    if (!g_catDirty && g_catRecBuild == g_selBuild) return;
    g_catDirty = false; g_catRecBuild = g_selBuild; g_catRec.clear();
    if (Build* sb = findBuild(g_selBuild)) g_catRec = readkv(modsDirOf(sb->name) + "/.wify_catalog");
}
static Bitmap* catIcon(const str& pid) {
    auto it = g_icons.find(pid); if (it != g_icons.end()) return it->second;
    str f = g_root + "/cache/mods/" + pid + ".img";
    if (!exists(f)) return nullptr;                       // not downloaded yet; check again next frame
    Bitmap* b = new Bitmap(W(f).c_str());
    if (b->GetLastStatus() != Ok) { delete b; b = nullptr; }   // e.g. webp: GDI+ cannot read it
    g_icons[pid] = b; return b;
}
static void drawCatalog() {
    const float x = 208, w = 958;
    text(L"Каталог модов", RectF(x, 84, 400, 36), 26, cW(), FontStyleBold);
    refreshCatRec();
    Build* sb = findBuild(g_selBuild);
    wstr sub;
    if (!sb) sub = L"Выбери сборку справа: моды ставятся именно в неё. Создать можно на странице «Сборки».";
    else if (sb->loader == "vanilla") sub = L"Сборка «" + W(sb->name) + L"» без загрузчика. Для модов нужна сборка Fabric или Wi-Fy Client.";
    else sub = L"Установка в «" + W(sb->name) + L"»  •  Minecraft " + W(sb->ver) + L"  •  " + loaderName(sb->loader);
    text(sub, RectF(x, 118, w, 22), 13, cM());

    tfield(RectF(x, 150, 500, 40), 4, fSearch, L"Название мода, например: Sodium");
    btn(RectF(x + 512, 150, 130, 40), H_CAT_SEARCH, 0, L"Найти", 0xE721, 1);
    dropdown(RectF(x + 654, 150, w - 654, 40), H_DD_BUILD, sb ? W(sb->name) : wstr(L"Выбери сборку"), 0xE7B8);

    wstr msg; std::vector<CatHit> items;
    { std::lock_guard<std::mutex> l(g_mx); msg = g_catMsg; items = g_cat; }
    text(msg, RectF(x, 196, w, 20), 12, cM());

    const float y0 = 226, rh = 114, cw = (w - 12) / 2;
    const int vis = (int)((672 - y0 + 10) / rh);
    int rows = (int)((items.size() + 1) / 2);
    g_cscroll = std::max(0, std::min(g_cscroll, std::max(0, rows - vis)));
    if (items.empty()) {
        panel(RectF(x, y0, w, 120), 14, C(16, 16, 16), C(34, 34, 34));
        text(L"Здесь появятся моды с Modrinth. Введи название или нажми «Найти».", RectF(x, y0, w, 120), 15, cM(), 0, 1);
    }
    for (int k = 0; k < vis * 2; k++) {
        size_t i = (size_t)g_cscroll * 2 + k; if (i >= items.size()) break;
        int col = k % 2, row = k / 2; const CatHit& c = items[i];
        RectF r(x + col * (cw + 12), y0 + row * rh, cw, rh - 10);
        panel(r, 12, r.Contains(mx, my) ? C(24, 24, 24) : C(16, 16, 16), C(34, 34, 34));
        RectF ir(r.X + 12, r.Y + 12, 64, 64);
        if (Bitmap* bm = catIcon(c.pid)) { GraphicsPath gp; RR(gp, ir, 10); G->SetClip(&gp); G->DrawImage(bm, ir); G->ResetClip(); }
        else thumb(ir, (int)i * 7 + (int)c.slug.size());
        bool inst = g_catRec.count(c.pid) > 0;
        text(c.title, RectF(r.X + 88, r.Y + 10, cw - 88 - 172, 24), 15, cW(), FontStyleBold);
        btn(RectF(r.GetRight() - 162, r.Y + 10, 150, 30), H_CAT_INSTALL, (int)i,
            inst ? L"Удалить" : L"Установить", inst ? (wchar_t)0xE74D : (wchar_t)0xE896, inst ? 2 : 1);
        text(c.author + L"  •  " + fmtNum(c.downloads) + L" загрузок", RectF(r.X + 88, r.Y + 42, cw - 100, 18), 12, cM());
        textWrap(c.desc, RectF(r.X + 88, r.Y + 62, cw - 100, 34), 12, C(130, 130, 130));
    }
    if (rows > vis) {
        float th = (float)(vis * rh), bh = std::max(30.0f, th * vis / rows);
        float by = y0 + (th - bh) * g_cscroll / std::max(1, rows - vis);
        panel(RectF(x + w - 5, by, 5, bh), 2, C(70, 70, 70), C(70, 70, 70));
    }
}

static void sectionCard(RectF r, wchar_t ic, const wchar_t* title) {
    panel(r, 14, C(16, 16, 16), C(34, 34, 34));
    icon(ic, RectF(r.X + 18, r.Y + 14, 26, 26), 16, cW());
    text(title, RectF(r.X + 48, r.Y + 14, r.Width - 66, 26), 16, cW(), FontStyleBold);
}
static void drawSettings() {
    const float x = 208, w = 958;
    text(L"Настройки", RectF(x, 84, 300, 36), 26, cW(), FontStyleBold);

    // --- memory (left, top)
    RectF mem(x, 140, 464, 220); sectionCard(mem, 0xE9D9, L"Память");
    text(L"Для Vanilla. Сборки используют свою память", RectF(mem.X + 18, mem.Y + 46, mem.Width - 36, 20), 12, cM());
    text(std::to_wstring(g_ram) + L" МБ", RectF(mem.X + 18, mem.Y + 70, mem.Width - 36, 44), 30, cW(), FontStyleBold);
    stepper(RectF(mem.X + 18, mem.Y + 124, mem.Width - 36, 40), H_RAM, 0, 1, g_ram);
    const int presets[4] = { 2048, 4096, 6144, 8192 };
    float pw = (mem.Width - 36 - 3 * 8) / 4;
    for (int i = 0; i < 4; i++) {
        RectF pr(mem.X + 18 + i * (pw + 8), mem.Y + 174, pw, 30);
        bool on = g_ram == presets[i];
        panel(pr, 8, on ? accent(0.0f) : (pr.Contains(mx, my) ? C(30, 30, 30) : C(22, 22, 22)), on ? accent(0.0f) : C(44, 44, 44));
        text(std::to_wstring(presets[i] / 1024) + L" ГБ", pr, 12, on ? C(8, 8, 8) : cW(), FontStyleBold, 1);
        hit(pr, H_RAM_SET, presets[i]);
    }

    // --- java (right, top)
    RectF jv(686, 140, 480, 220); sectionCard(jv, 0xE943, L"Java");
    textWrap(L"Свой javaw.exe. Если пусто, каждая версия получает свою Java автоматически.", RectF(jv.X + 18, jv.Y + 46, jv.Width - 36, 34), 12, cM());
    tfield(RectF(jv.X + 18, jv.Y + 88, jv.Width - 36, 40), 3, fJava, L"Авто");
    btn(RectF(jv.X + 18, jv.Y + 140, 200, 40), H_JAVA_PICK, 0, L"Выбрать…", 0xE838, 0);
    btn(RectF(jv.X + 230, jv.Y + 140, jv.Width - 248, 40), H_JAVA_AUTO, 0, L"Авто", 0xE72C, 0);

    // --- account (left, middle)
    RectF ac(x, 372, 464, 160); sectionCard(ac, 0xE77B, L"Аккаунт");
    wstr who = L"Не выбран";
    if (g_acc.type == "ms") who = L"Лицензия Microsoft: " + W(g_acc.name);
    else if (g_acc.type == "offline") who = L"Офлайн-аккаунт: " + W(g_acc.name);
    else if (g_acc.type == "ely") who = L"Ely.by: " + W(g_acc.name);
    text(who, RectF(ac.X + 18, ac.Y + 54, ac.Width - 36, 22), 14, cW());
    btn(RectF(ac.X + 18, ac.Y + 96, 220, 40), H_ACC_LOGOUT, 0, L"Сменить аккаунт", 0xE77B, 0);

    // --- music (right, middle)
    RectF mu(686, 372, 480, 160); sectionCard(mu, 0xE8D6, L"Фоновая музыка");
    text(g_musicName.empty() ? wstr(L"Файл не выбран") : L"Файл: " + W(g_musicName), RectF(mu.X + 18, mu.Y + 54, mu.Width - 36, 22), 14, cW());
    btn(RectF(mu.X + 18, mu.Y + 96, 200, 40), H_MUSIC_PICK, 0, L"Выбрать MP3…", 0xE8D6, 0);
    if (g_musicOn) btn(RectF(mu.X + 230, mu.Y + 96, mu.Width - 248, 40), H_MUSIC_TOGGLE, 0, L"Выключить", 0xE74F, 2);
    else btn(RectF(mu.X + 230, mu.Y + 96, mu.Width - 248, 40), H_MUSIC_TOGGLE, 0, L"Включить", 0xE767, 1);
    text(g_musicMsg, RectF(mu.X + 18, mu.Y + 140, mu.Width - 36, 18), 12, cM());

    // --- theme (left, bottom)
    RectF th(x, 544, 620, 128); sectionCard(th, 0xE790, L"Оформление");
    float tw = (th.Width - 36 - 4 * 10) / 5;
    for (int i = 0; i < 5; i++) {
        RectF r(th.X + 18 + i * (tw + 10), th.Y + 54, tw, 58); bool on = g_theme == i;
        panel(r, 12, C(THEMES[i].ar, THEMES[i].ag, THEMES[i].ab), on ? C(255, 255, 255) : C(60, 60, 60));
        text((on ? wstr(L"✓  ") : wstr()) + THEMES[i].name, r, 13, C(10, 10, 10), FontStyleBold, 1);
        hit(r, H_THEME, i);
    }

    // --- data (right, bottom)
    RectF dt(840, 544, 326, 128); sectionCard(dt, 0xE838, L"Данные");
    btn(RectF(dt.X + 18, dt.Y + 54, dt.Width - 36, 32), H_OPEN_DATA, 0, L"Папка данных лаунчера", 0xE838, 0);
    btn(RectF(dt.X + 18, dt.Y + 92, dt.Width - 36, 32), H_OPEN_CLIENT, 0, L"Папка client-mods", 0xE838, 0);
}
static void drawProfile() {
    const float x = 208, w = 958;
    text(L"Профиль", RectF(x, 84, 300, 36), 26, cW(), FontStyleBold);
    RectF card(x, 140, 300, 520); panel(card, 14, C(16, 16, 16), C(34, 34, 34));
    drawSkinHead(RectF(card.X + 50, card.Y + 24, 200, 200));
    text(L"Ник в игре", RectF(card.X + 24, card.Y + 240, 252, 20), 12, cM());
    if (focus != 1) fNick = W(g_nick);
    tfield(RectF(card.X + 24, card.Y + 262, 252, 40), 1, fNick, L"Player");
    btn(RectF(card.X + 24, card.Y + 322, 252, 40), H_SKIN_PICK, 0, L"Выбрать скин…", 0xE838, 0);
    if (g_acc.type == "ely") btn(RectF(card.X + 24, card.Y + 368, 252, 36), H_SKIN_ELY, 0, L"Загрузить с Ely.by", 0xE896, 0);
    if (imgSkin) btn(RectF(card.X + 24, card.Y + 412, 252, 36), H_SKIN_CLEAR, 0, L"Убрать скин", 0xE74D, 2);
    text(L"PNG 64×64 или 64×32", RectF(card.X + 24, card.Y + 456, 252, 20), 12, cD());
    text(L"Ник и скин передаются в игру при запуске", RectF(card.X + 24, card.Y + 478, 252, 20), 12, cD());

    const float bx = x + 320, bw = w - 320;
    bannerView(RectF(bx, 140, bw, 200));
    text(L"Баннер", RectF(bx, 358, 300, 24), 15, cW(), FontStyleBold);
    const wchar_t* names[5] = { L"Тёмный", L"Ночной", L"Пурпур", L"Лес", L"Своя" };
    float tw = (bw - 4 * 10) / 5;
    for (int i = 0; i < 5; i++) {
        RectF t(bx + i * (tw + 10), 390, tw, 76); bool on = g_banner == i;
        GraphicsPath pth; RR(pth, t, 10); G->SetClip(&pth); bgFill(t, i); G->ResetClip();
        Pen pen(on ? C(236, 236, 236) : C(44, 44, 44), on ? 2.0f : 1.0f); G->DrawPath(&pen, &pth);
        text(names[i], RectF(t.X + 8, t.GetBottom() - 26, t.Width - 16, 20), 11, C(235, 235, 235));
        hit(t, i == 4 ? H_BANNER_PICK : H_BANNER_SET, i);
    }
    btn(RectF(bx, 486, 260, 40), H_BANNER_PICK, 0, L"Загрузить картинку…", 0xE91B, 0);
    text(L"Баннер показывается на главной странице.", RectF(bx, 540, bw, 20), 12, cD());
    if (!g_profMsg.empty()) text(g_profMsg, RectF(bx, 572, bw, 22), 12, cM());
}
// ============================================================ launcher updates
// New builds go into the folder "Version" next to the exe: WiFyLauncher.exe + version.txt.
static bool g_updAvail = false; static str g_updVer;
static str verFromFile(const str& t) {                    // first line of version.txt without spaces
    str v = t.substr(0, t.find_first_of("\r\n"));
    while (!v.empty() && isspace((unsigned char)v.back())) v.pop_back();
    size_t i = 0; while (i < v.size() && isspace((unsigned char)v[i])) i++;
    return v.substr(i);
}
static bool verNewer(const str& a, const str& b) {         // true if a > b, numbers a.b.c
    int pa[3] = { 0, 0, 0 }, pb[3] = { 0, 0, 0 };
    sscanf(a.c_str(), "%d.%d.%d", &pa[0], &pa[1], &pa[2]);
    sscanf(b.c_str(), "%d.%d.%d", &pb[0], &pb[1], &pb[2]);
    for (int i = 0; i < 3; i++) if (pa[i] != pb[i]) return pa[i] > pb[i];
    return false;
}
// Version stored in an exe's resources (VERSIONINFO from app.rc). Empty if the exe has none.
static str exeVersion(const str& path) {
    DWORD h = 0; DWORD sz = GetFileVersionInfoSizeW(W(path).c_str(), &h);
    if (!sz) return "";
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(W(path).c_str(), 0, sz, buf.data())) return "";
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (LPVOID*)&fi, &len) || !fi) return "";
    return std::to_string(HIWORD(fi->dwFileVersionMS)) + "." + std::to_string(LOWORD(fi->dwFileVersionMS)) + "." + std::to_string(HIWORD(fi->dwFileVersionLS));
}
static void checkLauncherUpdate() {
    wchar_t mp[MAX_PATH] = {}; GetModuleFileNameW(nullptr, mp, MAX_PATH);
    str own = exeVersion(U(wstr(mp))); if (!own.empty()) g_ownVer = own;   // version of the running exe
    g_updAvail = false;
    str dir = g_exe + "/Version", other = dir + "/WiFyLauncher.exe";
    if (!exists(other)) return;                                  // no new exe in the folder: nothing to update to
    str t, v; if (readf(dir + "/version.txt", t)) v = verFromFile(t);
    if (v.empty()) v = exeVersion(other);                        // no version.txt: use the number inside the exe
    if (!v.empty() && verNewer(v, g_ownVer)) { g_updAvail = true; g_updVer = v; }
}
// A running exe cannot be overwritten, so a small script waits until the launcher has closed,
// replaces the exe, starts the new one and deletes itself.
static void startUpdate() {
    str dir = g_exe + "/Version";
    if (!CopyFileW(W(dir + "/WiFyLauncher.exe").c_str(), W(g_exe + "/WiFyLauncher_new.exe").c_str(), FALSE)) {
        setst(L"Не удалось скопировать новую версию из папки Version.", 0.0f); return;
    }
    str bat = g_exe + "/update_wify.bat";
    writef(bat, "@echo off\r\n:wait\r\nping -n 2 127.0.0.1 >nul\r\nmove /y \"WiFyLauncher_new.exe\" \"WiFyLauncher.exe\" >nul 2>&1\r\nif errorlevel 1 goto wait\r\nstart \"\" \"WiFyLauncher.exe\"\r\ndel \"%~f0\"\r\n");
    ShellExecuteW(nullptr, L"open", W(bat).c_str(), nullptr, W(g_exe).c_str(), SW_HIDE);
    PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

static void drawAbout() {
    const float x = 208, w = 958;
    if (imgLogo && imgLogo->GetLastStatus() == Ok) G->DrawImage(imgLogo, RectF(x + w / 2 - 180, 90, 360, 360));
    text(L"Wi-Fy Launcher  v" + W(g_ownVer), RectF(x, 460, w, 32), 20, cW(), FontStyleBold, 1);
    text(L"Твой Minecraft. Твои правила.", RectF(x, 494, w, 26), 14, cM(), 0, 1);
    text(L"Vanilla • Fabric • Wi-Fy Client • свои сборки • экспорт в ZIP", RectF(x, 524, w, 26), 13, cD(), 0, 1);
    btn(RectF(x + w / 2 - 210, 572, 200, 40), H_REFRESH, 0, L"Проверить обновления", 0xE72C, 0);
    btn(RectF(x + w / 2 + 10, 572, 200, 40), H_CLEAR_CACHE, 0, L"Очистить кэш", 0xE74D, 0);
    if (g_updAvail) {
        text(L"Доступно обновление v" + W(g_updVer) + L"  (у тебя v" + W(g_ownVer) + L")", RectF(x, 538, w, 24), 14, accent(0.0f), FontStyleBold, 1);
        btn(RectF(x + w / 2 + 220, 572, 200, 40), H_UPDATE, 0, L"Обновить", 0xE896, 1);
    }
}
static float ease(float x) { x = std::max(0.0f, std::min(1.0f, x)); return 1 - (1 - x) * (1 - x) * (1 - x); }
// Welcome screen after login: "Привет, <ник>!" + typed "На какой версии поиграем сегодня?"
static void drawWelcome() {
    ULONGLONG at = g_welcomeAt.load(); if (!at) return;
    float t = (float)(GetTickCount64() - at) / 1000.0f;
    if (t > 4.4f) { g_welcomeAt = 0; return; }
    g_animating = true;
    float fadeIn = std::min(1.0f, t / 0.5f), fadeOut = t > 3.7f ? (4.4f - t) / 0.7f : 1.0f;
    float a = std::max(0.0f, std::min(fadeIn, fadeOut)); int A = (int)(a * 255);
    SolidBrush veil(C(10, 10, 10, (int)(a * 245))); G->FillRectangle(&veil, 0.0f, 0.0f, (float)WW, (float)WH);
    float dy = (1.0f - ease(t / 0.9f)) * 24.0f;
    wstr nm = W(g_acc.name.empty() ? g_nick : g_acc.name);
    text(L"Привет, " + nm + L"!", RectF(0, 246 + dy, (float)WW, 70), 46, C(244, 244, 244, A), FontStyleBold, 1);
    Color ac = accent(0.0f); float lw = 160.0f * ease((t - 0.3f) / 0.6f);
    SolidBrush bar(Color((BYTE)A, ac.GetR(), ac.GetG(), ac.GetB())); G->FillRectangle(&bar, WW / 2.0f - lw / 2, 336.0f, lw, 3.0f);
    const wstr sub = L"На какой версии поиграем сегодня?";
    size_t n = t < 1.2f ? 0 : std::min(sub.size(), (size_t)((t - 1.2f) / 0.045f));   // typewriter
    wstr shown = sub.substr(0, n); if (n < sub.size() && ((int)(t * 4) & 1)) shown += L"|";
    text(shown, RectF(0, 360, (float)WW, 30), 22, C(170, 170, 170, A), 0, 1);
    if (t > 1.5f) text(L"Нажми в любом месте, чтобы продолжить", RectF(0, WH - 60.0f, (float)WW, 20), 12, C(110, 110, 110, A), 0, 1);
}
// Registration / login screen: offline nick or licensed Microsoft account
// ============================================================ friends (Node.js server, see server/server.js)
struct FrEntry { str nick; bool online; str joinAddr; int kind; };   // kind: 0 incoming, 1 friend, 2 outgoing
static std::mutex g_frMx;                                // guards the values below: the poll thread uses them too
static std::vector<FrEntry> g_frList;
static wstr g_frMsg;
// Address of the public friends server (see server/README.txt). Set it once, before building.
static const char* FRIENDS_SERVER = "";
static str g_frServer = FRIENDS_SERVER, g_frNick, g_frToken, g_frJoinAddr;
static std::atomic<int> g_frGen{ 0 };                    // a new login or logout bumps it; older pollers stop
static wstr fFrNick, fFrPass, fFrAdd, fFrAddr, fFrServer;
static str trimSp(str t) {
    while (!t.empty() && isspace((unsigned char)t.back())) t.pop_back();
    size_t i = 0; while (i < t.size() && isspace((unsigned char)t[i])) i++;
    return t.substr(i);
}
static void frMsg(const wstr& m) { { std::lock_guard<std::mutex> l(g_frMx); g_frMsg = m; } poke(); }
static str frErr(const J& j, DWORD code) {
    str e = j["error"].s;
    return e.empty() ? str("Ошибка сервера, код ") + std::to_string(code) : e;
}
static bool frReq(const char* verb, const str& server, const str& token, const str& path, const str& body, J& out, DWORD& code) {
    str res; code = 0;
    str hdr = "Content-Type: application/json\r\nX-Token: " + token + "\r\n";
    if (!http_do(verb, server + path, hdr, body, res, &code)) return false;
    out = J(); jparse(res, out);
    return true;
}
static void frSaveCfg() {
    str tok, server, nick, addr;
    { std::lock_guard<std::mutex> l(g_frMx); tok = g_frToken; server = g_frServer; nick = g_frNick; addr = g_frJoinAddr; }
    mkdirs(g_root + "/profile");
    writekv(g_root + "/profile/friends.ini", { {"server", server}, {"nick", nick}, {"joinAddr", addr}, {"token", tok.empty() ? str() : secretSave(tok)} });
}
static void frLoadCfg() {
    auto kv = readkv(g_root + "/profile/friends.ini");
    std::lock_guard<std::mutex> l(g_frMx);
    if (kv.count("server") && !kv["server"].empty()) g_frServer = kv["server"];
    if (kv.count("nick")) g_frNick = kv["nick"];
    if (kv.count("joinAddr")) g_frJoinAddr = kv["joinAddr"];
    if (kv.count("token") && !kv["token"].empty()) g_frToken = secretLoad(kv["token"]);
}
static void frFetch(const str& server, const str& token) {
    J j; DWORD code = 0;
    if (!frReq("GET", server, token, "/friends", "", j, code)) { frMsg(L"Нет связи с сервером. Проверь адрес сервера."); return; }
    if (code == 401) { frMsg(L"Сессия истекла, войди заново."); return; }
    if (code != 200) return;
    std::vector<FrEntry> v;
    for (auto& e : j["incoming"].a) v.push_back({ e.s, false, "", 0 });
    for (auto& e : j["friends"].a) v.push_back({ e["nick"].s, e["online"].b, e["joinAddr"].s, 1 });
    for (auto& e : j["outgoing"].a) v.push_back({ e.s, false, "", 2 });
    { std::lock_guard<std::mutex> l(g_frMx); g_frList = v; }
    poke();
}
// Every 30 seconds: send our status and fetch the friends list. Stops when the token is no longer valid.
static void frPoll(str server, str token, int gen) {
    while (g_frGen == gen) {                                  // stops as soon as the session changes
        str join; { std::lock_guard<std::mutex> l(g_frMx); join = g_frJoinAddr; }
        J j; DWORD code = 0;
        bool ok = frReq("POST", server, token, "/heartbeat", "{\"joinAddr\":\"" + jsonEsc(join) + "\"}", j, code);
        if (g_frGen != gen) break;
        if (ok && code == 401) { frMsg(L"Сессия истекла, войди заново."); break; }
        if (ok) frFetch(server, token);
        for (int i = 0; i < 30 && g_frGen == gen; i++) Sleep(1000);
    }
}
static void frStartPoll() {
    str s, t; { std::lock_guard<std::mutex> l(g_frMx); s = g_frServer; t = g_frToken; }
    if (t.empty()) return;
    int gen = ++g_frGen;                                      // any earlier poller stops
    std::thread([s, t, gen] { frPoll(s, t, gen); }).detach();
}
static void frAuth(bool reg, str server, str nick, str pass) {
    frMsg(reg ? L"Регистрирую…" : L"Вхожу…");
    J j; DWORD code = 0;
    str body = "{\"nick\":\"" + jsonEsc(nick) + "\",\"password\":\"" + jsonEsc(pass) + "\"}";
    if (!frReq("POST", server, "", reg ? "/register" : "/login", body, j, code)) { frMsg(L"Нет связи с сервером. Проверь адрес сервера."); return; }
    if (code != 200) { frMsg(W(frErr(j, code))); return; }
    { std::lock_guard<std::mutex> l(g_frMx); g_frToken = j["token"].s; g_frNick = nick; g_frServer = server; }
    frSaveCfg(); frMsg(L"Вход выполнен."); frStartPoll();
}
static void frAction(str path, str body, wstr okMsg) {
    str s, t; { std::lock_guard<std::mutex> l(g_frMx); s = g_frServer; t = g_frToken; }
    J j; DWORD code = 0;
    if (!frReq("POST", s, t, path, body, j, code)) { frMsg(L"Нет связи с сервером."); return; }
    if (code != 200) { frMsg(W(frErr(j, code))); return; }
    frMsg(okMsg); frFetch(s, t);
}
static void frLogout() {
    ++g_frGen;                                                // stops the poller
    { std::lock_guard<std::mutex> l(g_frMx); g_frToken.clear(); g_frList.clear(); g_frMsg = L"Ты вышел из аккаунта."; }
    frSaveCfg(); poke();
}
static void frJoin(int idx) {
    str addr, nick;
    {
        std::lock_guard<std::mutex> l(g_frMx);
        if (idx < 0 || idx >= (int)g_frList.size()) return;
        const FrEntry& e = g_frList[idx];
        if (!e.online || e.joinAddr.empty()) { g_frMsg = L"Друг сейчас не в сети или не указал адрес."; return; }
        addr = e.joinAddr; nick = e.nick;
    }
    if (g_busy) { frMsg(L"Лаунчер занят, подожди."); return; }
    g_joinAddr = addr;
    frMsg(L"Захожу к " + W(nick) + L"…");
    startLaunch();
}
static void drawFriends() {
    const float x = 208, w = 958;
    text(L"Друзья", RectF(x, 84, 400, 36), 26, cW(), FontStyleBold);
    bool logged; str nick, addr, server; wstr msg; std::vector<FrEntry> list;
    { std::lock_guard<std::mutex> l(g_frMx); logged = !g_frToken.empty(); nick = g_frNick; addr = g_frJoinAddr; server = g_frServer; msg = g_frMsg; list = g_frList; }
    if (focus != 14) fFrServer = W(server);
    if (focus != 13) fFrAddr = W(addr);
    if (!logged) {
        text(L"Войди или зарегистрируйся, чтобы видеть друзей и их статус", RectF(x, 118, w, 22), 13, cM());
        RectF card(x, 150, w, 300); panel(card, 16, C(16, 16, 16), C(34, 34, 34));
        text(L"Адрес сервера друзей", RectF(card.X + 24, card.Y + 22, 400, 20), 12, cM());
        tfield(RectF(card.X + 24, card.Y + 44, w - 48, 40), 14, fFrServer, L"http://адрес-сервера:3000");
        text(L"Ник (латиница, цифры, _)", RectF(card.X + 24, card.Y + 100, 300, 20), 12, cM());
        tfield(RectF(card.X + 24, card.Y + 122, 300, 40), 10, fFrNick, L"Ник");
        text(L"Пароль", RectF(card.X + 344, card.Y + 100, 300, 20), 12, cM());
        tfield(RectF(card.X + 344, card.Y + 122, 300, 40), 11, wstr(fFrPass.size(), L'•'), L"Пароль");
        btn(RectF(card.X + 24, card.Y + 184, 220, 42), H_FR_LOGIN, 0, L"Войти", 0xE768, 1);
        btn(RectF(card.X + 256, card.Y + 184, 220, 42), H_FR_REGISTER, 0, L"Регистрация", 0xE710, 0);
        textWrap(msg, RectF(card.X + 24, card.Y + 240, w - 48, 40), 13, cM());
        return;
    }
    text(L"Ты: " + W(nick), RectF(x, 118, 500, 22), 13, cM());
    btn(RectF(x + w - 180, 84, 180, 36), H_FR_LOGOUT, 0, L"Выйти", 0xE77B, 0);
    RectF ap(x, 150, w, 92); panel(ap, 14, C(16, 16, 16), C(34, 34, 34));
    tfield(RectF(ap.X + 18, ap.Y + 16, 300, 40), 12, fFrAdd, L"Ник друга");
    btn(RectF(ap.X + 330, ap.Y + 16, 180, 40), H_FR_ADD, 0, L"Добавить", 0xE710, 1);
    tfield(RectF(ap.X + 522, ap.Y + 16, 300, 40), 13, fFrAddr, L"Мой адрес: host:port");
    btn(RectF(ap.X + 834, ap.Y + 16, 106, 40), H_FR_SAVE_ADDR, 0, L"Сохранить", 0xE72E, 0);
    text(L"Мой адрес — куда друзья смогут зайти (твой сервер или открытый мир для сети).", RectF(ap.X + 18, ap.Y + 62, w - 36, 20), 12, cM());
    text(msg, RectF(x, 252, w, 22), 13, cM());
    const float y0 = 290, rh = 70;
    int n = (int)list.size(); int vis = (int)((ED_Y + ED_H + 40 - y0) / rh);
    if (n == 0) text(L"Друзей пока нет. Напиши ник друга и отправь запрос.", RectF(x, y0, w, 60), 15, cM(), 0, 1);
    for (int k = 0; k < n && k < vis; k++) {
        const FrEntry& e = list[k];
        RectF r(x, y0 + k * rh, w, rh - 8);
        panel(r, 12, r.Contains(mx, my) ? C(26, 26, 26) : C(18, 18, 18), C(40, 40, 40));
        thumb(RectF(r.X + 14, r.Y + 11, 40, 40), k * 5 + 7);
        text(W(e.nick), RectF(r.X + 70, r.Y + 8, 360, 22), 15, cW(), FontStyleBold);
        if (e.kind == 1) {
            text(e.online ? wstr(L"● В сети") : wstr(L"Не в сети"), RectF(r.X + 70, r.Y + 32, 360, 18), 12, e.online ? accent(0.0f) : cD());
            if (e.online && !e.joinAddr.empty()) btn(RectF(r.GetRight() - 330, r.Y + 11, 200, 40), H_FR_JOIN, k, L"Присоединиться", 0xE768, 1);
            ibtn(RectF(r.GetRight() - 112, r.Y + 11, 40, 40), H_FR_REMOVE, k, 0xE74D, true);
        } else if (e.kind == 0) {
            text(L"Хочет добавить тебя в друзья", RectF(r.X + 70, r.Y + 32, 360, 18), 12, cM());
            btn(RectF(r.GetRight() - 330, r.Y + 11, 150, 40), H_FR_ACCEPT, k, L"Принять", 0xE73E, 1);
            btn(RectF(r.GetRight() - 170, r.Y + 11, 150, 40), H_FR_DECLINE, k, L"Отклонить", 0xE711, 0);
        } else {
            text(L"Запрос отправлен, ждём ответа", RectF(r.X + 70, r.Y + 32, 360, 18), 12, cM());
            btn(RectF(r.GetRight() - 170, r.Y + 11, 150, 40), H_FR_CANCEL, k, L"Отменить", 0xE711, 0);
        }
    }
}

static void drawLogin() {
    SolidBrush bg(C(10, 10, 10)); G->FillRectangle(&bg, 0.0f, 0.0f, (float)WW, (float)WH);
    text(L"Добро пожаловать", RectF(0, 104, (float)WW, 44), 30, cW(), FontStyleBold, 1);
    text(L"Выбери, как будешь играть. Поменять можно в Настройках → Аккаунт.", RectF(0, 152, (float)WW, 24), 14, cM(), 0, 1);
    const float cw = 300, gap = 20, y = 210, ch = 340, x0 = (WW - (3 * cw + 2 * gap)) / 2.0f;
    wstr msg, code;
    { std::lock_guard<std::mutex> l(g_mx); msg = g_authMsg; code = g_msCodeW; }

    // 1) offline nick
    RectF a(x0, y, cw, ch); panel(a, 16, C(16, 16, 16), C(34, 34, 34));
    icon(0xE77B, RectF(a.X + 24, a.Y + 22, 28, 30), 20, cW());
    text(L"Офлайн-аккаунт", RectF(a.X + 60, a.Y + 22, a.Width - 70, 30), 18, cW(), FontStyleBold);
    textWrap(L"Играй под любым ником без входа в Microsoft. Серверы с online-mode такой вход не пустят.", RectF(a.X + 24, a.Y + 62, a.Width - 48, 40), 12, cM());
    text(L"Ник", RectF(a.X + 24, a.Y + 118, 200, 20), 12, cM());
    tfield(RectF(a.X + 24, a.Y + 140, a.Width - 48, 40), 1, fNick, L"Player");
    text(L"От 3 до 16 символов: буквы, цифры и _", RectF(a.X + 24, a.Y + 188, a.Width - 48, 20), 11, cD());
    btn(RectF(a.X + 24, a.Y + 262, a.Width - 48, 46), H_AUTH_OFFLINE, 0, L"Продолжить", 0xE768, 1);

    // 2) Microsoft licence
    RectF b(x0 + cw + gap, y, cw, ch); panel(b, 16, C(16, 16, 16), C(34, 34, 34));
    icon(0xE8D7, RectF(b.X + 24, b.Y + 22, 28, 30), 20, cW());
    text(L"Лицензия Microsoft", RectF(b.X + 60, b.Y + 22, b.Width - 70, 30), 18, cW(), FontStyleBold);
    textWrap(L"Вход в аккаунт Minecraft Java с лицензией. Откроется страница входа Microsoft в браузере.", RectF(b.X + 24, b.Y + 62, b.Width - 48, 40), 12, cM());
    if (!code.empty()) {
        text(L"Введи этот код на странице Microsoft", RectF(b.X + 24, b.Y + 112, b.Width - 48, 20), 12, cM(), 0, 1);
        text(code, RectF(b.X + 24, b.Y + 136, b.Width - 48, 44), 30, accent(0.0f), FontStyleBold, 1);
    }
    if (g_msBusy) btn(RectF(b.X + 24, b.Y + 262, b.Width - 48, 46), H_AUTH_CANCEL, 0, L"Отмена", 0xE711, 0);
    else btn(RectF(b.X + 24, b.Y + 262, b.Width - 48, 46), H_AUTH_MS, 0, L"Войти с лицензией", 0xE8D7, 1);

    // 3) Ely.by (login + password, or registration on the Ely.by website)
    RectF e(x0 + 2 * (cw + gap), y, cw, ch); panel(e, 16, C(16, 16, 16), C(34, 34, 34));
    icon(0xE716, RectF(e.X + 24, e.Y + 22, 28, 30), 20, cW());
    text(L"Ely.by", RectF(e.X + 60, e.Y + 22, e.Width - 70, 30), 18, cW(), FontStyleBold);
    textWrap(L"Аккаунт Ely.by. Если включена 2FA, введи пароль и код через двоеточие: пароль:123456", RectF(e.X + 24, e.Y + 62, e.Width - 48, 52), 11, cM());
    text(L"Логин или email", RectF(e.X + 24, e.Y + 118, e.Width - 48, 20), 12, cM());
    tfield(RectF(e.X + 24, e.Y + 138, e.Width - 48, 40), 6, fElyLogin, L"Логин");
    text(L"Пароль", RectF(e.X + 24, e.Y + 186, e.Width - 48, 20), 12, cM());
    tfield(RectF(e.X + 24, e.Y + 204, e.Width - 48, 40), 7, wstr(fElyPass.size(), L'•'), L"Пароль");
    btn(RectF(e.X + 24, e.Y + 254, e.Width - 48, 40), H_AUTH_ELY, 0, g_elyBusy ? L"Вхожу…" : L"Войти в Ely.by", 0xE768, 1);
    btn(RectF(e.X + 24, e.Y + 300, e.Width - 48, 32), H_AUTH_REG, 0, L"Нет аккаунта? Зарегистрироваться", 0xE710, 0);

    text(msg, RectF(0, 572, (float)WW, 22), 13, cM(), 0, 1);
}
static str sanitize(wstr w);                          // defined in the actions section below
static str edFolder() {
    Build* eb = findBuild(g_edBuild); if (!eb) return g_root;
    return g_root + "/builds/" + eb->name + "/minecraft/" + (g_edTab == 1 ? "mods" : "resourcepacks");
}
static void edRefreshFiles() {
    if (!g_edFilesDirty) return;
    g_edFilesDirty = false; g_edFiles.clear();
    str dir = edFolder(); str ext = g_edTab == 1 ? ".jar" : ".zip";
    for (auto& n : listdir(dir, false)) {
        bool dis = ends(n, ".disabled");
        str base = dis ? n.substr(0, n.size() - 9) : n;
        if (!ends(base, ext)) continue;
        g_edFiles.push_back({ base, n, !dis });
    }
    std::sort(g_edFiles.begin(), g_edFiles.end(), [](const EdFile& a, const EdFile& b) { return a.base < b.base; });
}
static void edTick() {                                   // open/close animation step
    float tg = (float)g_edTarget;
    if (std::fabs(tg - g_edT) > 0.002f) { g_edT += (tg - g_edT) * 0.22f; g_animating = true; }
    else g_edT = tg;
}
static void drawEditor() {
    if (g_edT <= 0.001f) return;
    Build* eb = findBuild(g_edBuild); if (!eb) return;
    if (g_edTab > 0) edRefreshFiles();
    float t = ease(g_edT);
    SolidBrush veil(C(0, 0, 0, (int)(t * 170))); G->FillRectangle(&veil, 0.0f, 0.0f, (float)WW, (float)WH);
    g_edHitStart = hits.size();
    GraphicsState gs = G->Save();
    float ccx = ED_X + ED_W / 2, ccy = ED_Y + ED_H / 2, sc = 0.94f + 0.06f * t;   // grow from the centre
    G->TranslateTransform(ccx, ccy); G->ScaleTransform(sc, sc); G->TranslateTransform(-ccx, -ccy);

    panel(RectF(ED_X, ED_Y, ED_W, ED_H), 18, C(18, 18, 18), C(44, 44, 44));
    drawBuildAvatar(RectF(ED_X + 20, ED_Y + 18, 56, 56), eb->name, (int)eb->name.size() * 13);
    text(W(eb->name), RectF(ED_X + 92, ED_Y + 18, 640, 30), 22, cW(), FontStyleBold);
    text(W(eb->ver) + L"  •  " + loaderName(eb->loader) + L"  •  " + std::to_wstring(eb->ram) + L" МБ", RectF(ED_X + 92, ED_Y + 50, 640, 20), 12, cM());
    ibtn(RectF(ED_X + ED_W - 56, ED_Y + 18, 36, 36), H_ED_CLOSE, 0, 0xE8BB);

    const wchar_t* tabs[3] = { L"Общие", L"Моды", L"Ресурс-паки" };
    for (int i = 0; i < 3; i++) btn(RectF(ED_X + 20 + i * 160, ED_Y + 96, 150, 36), H_ED_TAB, i, tabs[i], 0, g_edTab == i ? 1 : 0);

    const float cx0 = ED_X + 24, cy0 = ED_Y + 146, cwid = ED_W - 48;
    if (g_edTab == 0) {
        text(L"Название", RectF(cx0, cy0, 300, 20), 12, cM());
        tfield(RectF(cx0, cy0 + 22, 520, 40), 5, fEdName, L"Название сборки");
        btn(RectF(cx0 + 532, cy0 + 22, 200, 40), H_ED_RENAME, 0, L"Переименовать", 0xE70F, 1);
        text(L"Версия Minecraft", RectF(cx0, cy0 + 80, 300, 20), 12, cM());
        dropdown(RectF(cx0, cy0 + 102, 300, 38), H_ED_VER, W(eb->ver), 0xE7B8);
        text(L"Оперативная память", RectF(cx0 + 330, cy0 + 80, 300, 20), 12, cM());
        stepper(RectF(cx0 + 330, cy0 + 102, 300, 38), H_ED_RAM, 0, 1, eb->ram);
        text(L"Иконка сборки", RectF(cx0, cy0 + 160, 300, 20), 12, cM());
        btn(RectF(cx0, cy0 + 182, 220, 40), H_ED_ICON, 0, L"Выбрать картинку…", 0xE91B, 0);
        btn(RectF(cx0 + 232, cy0 + 182, 180, 40), H_ED_ICON_CLEAR, 0, L"Сбросить", 0xE74D, 2);
        text(L"Загрузчик: " + loaderName(eb->loader) + L". Сменить его можно только пересозданием сборки.", RectF(cx0, cy0 + 240, cwid, 20), 12, cM());
        btn(RectF(cx0, cy0 + 272, 220, 40), H_ED_CHECK, 0, L"Проверить сборку", 0xE73E, 0);
        btn(RectF(cx0 + 232, cy0 + 272, 220, 40), H_ED_LOG, 0, L"Открыть лог игры", 0xE8A5, 0);
    } else {
        btn(RectF(cx0, cy0, 200, 36), H_ED_ADD, 0, L"Добавить файл…", 0xE710, 1);
        btn(RectF(cx0 + 212, cy0, 200, 36), H_ED_OPENDIR, 0, L"Открыть папку", 0xE838, 0);
        text(std::to_wstring(g_edFiles.size()) + L" шт.", RectF(cx0 + 420, cy0, cwid - 420, 36), 12, cM(), 0, 2);
        const float ry = cy0 + 48, rh = 46;
        const int vis = (int)((ED_Y + ED_H - 44 - ry) / rh);
        int n = (int)g_edFiles.size();
        g_edScroll = std::max(0, std::min(g_edScroll, std::max(0, n - vis)));
        if (n == 0) text(L"Папка пуста. Нажми «Добавить файл…», чтобы положить сюда файлы.", RectF(cx0, ry, cwid, 60), 14, cM(), 0, 1);
        for (int k = 0; k < vis; k++) {
            int idx = g_edScroll + k; if (idx >= n) break;
            const EdFile& f = g_edFiles[idx];
            RectF r(cx0, ry + k * rh, cwid, rh - 6);
            panel(r, 10, r.Contains(mx, my) ? C(24, 24, 24) : C(16, 16, 16), C(34, 34, 34));
            text(W(f.base) + (f.on ? wstr() : wstr(L"   (выключен)")), RectF(r.X + 14, r.Y, cwid - 300, r.Height), 14, f.on ? cW() : cD());
            btn(RectF(r.GetRight() - 232, r.Y + 6, 120, r.Height - 12), H_ED_TOGGLE, idx, f.on ? L"Выключить" : L"Включить", f.on ? (wchar_t)0xE74F : (wchar_t)0xE768, 0);
            btn(RectF(r.GetRight() - 104, r.Y + 6, 96, r.Height - 12), H_ED_DEL, idx, L"Удалить", 0xE74D, 2);
        }
    }
    text(g_edMsg, RectF(cx0, ED_Y + ED_H - 40, cwid, 22), 12, cM());
    G->Restore(gs);
}

// Back buffer: reused between frames instead of allocating a new window-sized bitmap each time.
static Bitmap* g_back = nullptr; static int g_backW = 0, g_backH = 0;
// Copies the rendered frame to the window.
static std::atomic<bool> g_skinReload{ false };        // set by the download thread, read by the UI thread
static void loadProfileImages();                       // defined with the profile code below
static void composeFrame(HDC hdc, int pw, int ph) {
    Graphics sc(hdc); sc.DrawImage(g_back, 0, 0, pw, ph);
}

static void paintAll(HDC hdc) {
    RECT rc; GetClientRect(g_hwnd, &rc); int pw = rc.right, ph = rc.bottom; if (pw <= 0 || ph <= 0) return;
    if (g_skinReload.exchange(false)) { loadProfileImages(); g_profMsg = L"Скин обновлён."; }
    if (!g_back || g_backW != pw || g_backH != ph) { delete g_back; g_back = new Bitmap(pw, ph, PixelFormat32bppPARGB); g_backW = pw; g_backH = ph; }
    Graphics g(g_back); G = &g;
    g.Clear(C(10, 10, 10));
    g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit); g.SetInterpolationMode(InterpolationModeHighQualityBicubic); g.ScaleTransform(S, S);
    SolidBrush bg(C(10, 10, 10)); g.FillRectangle(&bg, 0.0f, 0.0f, (float)WW, (float)WH);
    hits.clear(); g_animating = false;
    if (imgIcon && imgIcon->GetLastStatus() == Ok) g.DrawImage(imgIcon, RectF(20, 12, 48, 48));
    if (imgWord && imgWord->GetLastStatus() == Ok) { float h = 40, w = h * imgWord->GetWidth() / (float)imgWord->GetHeight(); g.DrawImage(imgWord, RectF(88, 18, w, h)); }
    // window buttons
    RectF bm(WW - 100, 8, 40, 30), bc(WW - 54, 8, 40, 30);
    if (bm.Contains(mx, my)) panel(bm, 8, C(34, 34, 34), C(34, 34, 34)); if (bc.Contains(mx, my)) panel(bc, 8, C(150, 30, 30), C(150, 30, 30));
    icon(0xE921, bm, 12, cW()); icon(0xE8BB, bc, 12, cW()); hit(bm, H_MIN); hit(bc, H_CLOSE);
    // sidebar
    const wchar_t* nav[8] = { L"Главная", L"Друзья", L"Сборки", L"Моды", L"Версии", L"Профиль", L"Настройки", L"О лаунчере" }; const wchar_t ic[8] = { 0xE80F, 0xE716, 0xE7B8, 0xE896, 0xE81E, 0xE77B, 0xE713, 0xE946 };
    for (int i = 0; i < 8; i++) {
        RectF r(14, 96 + i * 60.0f, 176, 48); bool on = g_page == i, h = r.Contains(mx, my); float hv = hov(r, H_NAV, i, h);
        if (on || h) panel(r, 12, on ? C(26, 26, 26) : mix(C(18, 18, 18), C(26, 26, 26), hv), on ? C(44, 44, 44) : C(26, 26, 26));
        icon(ic[i], RectF(r.X + 14, r.Y, 30, r.Height), 19, on ? cW() : cM()); text(nav[i], RectF(r.X + 54, r.Y, 116, r.Height), 15, on ? cW() : C(200, 200, 200)); hit(r, H_NAV, i);
    }
    { float ty = 106 + g_page * 60.0f; g_navY += (ty - g_navY) * 0.3f; if (std::fabs(ty - g_navY) > 0.3f) g_animating = true; else g_navY = ty;
      SolidBrush bar(accent(0.0f)); g.FillRectangle(&bar, 14.0f, g_navY, 3.0f, 28.0f); }
    RectF st(14, WH - 78, 176, 64); panel(st, 12, C(16, 16, 16), C(34, 34, 34));
    icon(0xE701, RectF(st.X + 12, st.Y + 8, 30, 26), 17, cW()); text(g_online ? L"Онлайн" : L"Офлайн", RectF(st.X + 48, st.Y + 8, 120, 26), 14, cW()); text(L"v" + W(g_ownVer), RectF(st.X + 14, st.Y + 34, 140, 22), 13, cM());
    SolidBrush sep(C(28, 28, 28)); g.FillRectangle(&sep, 200.0f, 90.0f, 1.0f, (float)(WH - 110));
    static int lastPage = -1; if (lastPage != g_page) { if (lastPage != -1) g_pageT = 0; lastPage = g_page; }
    if (g_pageT < 1.0f) { g_pageT = std::min(1.0f, g_pageT + (1.0f - g_pageT) * 0.2f + 0.02f); g_animating = true; }
    switch (g_page) { case P_HOME: drawHome(); break; case P_BUILDS: drawBuilds(); break; case P_FRIENDS: drawFriends(); break; case P_MODS: drawCatalog(); break; case P_VERS: drawVers(); break;
        case P_PROFILE: drawProfile(); break; case P_SET: drawSettings(); break; default: drawAbout(); }
    if (g_pageT < 1.0f) { SolidBrush ov(C(10, 10, 10, (int)((1.0f - g_pageT) * 255))); g.FillRectangle(&ov, 200.0f, 80.0f, (float)WW - 200.0f, (float)WH - 80.0f); }
    edTick(); drawEditor();
    if (g_needLogin) drawLogin(); else drawWelcome();
    drawPopup();
    Pen bp(C(40, 40, 40), 1); g.ResetTransform(); g.DrawRectangle(&bp, 0, 0, pw - 1, ph - 1);
    composeFrame(hdc, pw, ph);
}

// ============================================================ account actions (UI thread)
static void authOffline() {
    str n = U(fNick);
    if (n.size() < 3 || n.size() > 16) { setAuthMsg(L"Ник должен быть от 3 до 16 символов."); return; }
    g_acc = Acc{ str("offline"), n, offline_uuid(n), str() };
    g_nick = n; g_needLogin = false; focus = 0; saveCfg(); setAuthMsg(L""); startWelcome();
}
static void logout() {
    g_msCancel = true; g_acc = Acc{}; g_needLogin = true;
    DeleteFileW(W(g_root + "/profile/ms.dat").c_str()); DeleteFileW(W(g_root + "/profile/ely.dat").c_str()); saveCfg(); setAuthMsg(L"");
}
// ============================================================ actions
static str pickFile(const wchar_t* filter, bool save, const wchar_t* defName, std::vector<str>* multi) {
    wchar_t buf[8192] = {}; if (defName) wcsncpy(buf, defName, 255);
    OPENFILENAMEW o{}; o.lStructSize = sizeof(o); o.hwndOwner = g_hwnd; o.lpstrFile = buf; o.nMaxFile = 8192; o.lpstrFilter = filter;
    o.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | (multi ? OFN_ALLOWMULTISELECT : 0)));
    if (save) o.lpstrDefExt = L"zip";
    if (!(save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o))) return "";
    wstr first = buf; const wchar_t* nx = buf + first.size() + 1;
    if (multi && *nx) { str dir = fwd(U(first)); while (*nx) { wstr f = nx; multi->push_back(dir + "/" + U(f)); nx += f.size() + 1; } return ""; }
    if (multi) multi->push_back(fwd(U(first))); return fwd(U(first));
}
static str sanitize(wstr w) {
    str s = U(w); str r; for (char c : s) { if (strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32) continue; r += c; }
    while (!r.empty() && (r.back() == ' ' || r.back() == '.')) r.pop_back(); while (!r.empty() && r[0] == ' ') r.erase(0, 1); return r;
}
static void createBuild() {
    str n = sanitize(fName);
    if (n.empty()) { g_formMsg = L"Введи название сборки."; return; }
    if (findBuild(n)) { g_formMsg = L"Сборка с таким названием уже есть."; return; }
    if (nbVer.empty()) { g_formMsg = L"Выбери версию."; return; }
    const char* lo[3] = { "vanilla", "fabric", "wify" };
    writekv(g_root + "/builds/" + n + "/build.ini", { {"name", n}, {"version", nbVer}, {"loader", lo[nbLoader]}, {"ram", std::to_string(nbRam)} });
    mkdirs(g_root + "/builds/" + n + "/minecraft/mods"); loadBuilds(); g_selBuild = n; g_selVer = nbVer; fName.clear(); focus = 0; saveCfg();
    g_formMsg = L"Сборка «" + W(n) + L"» создана и выбрана. Жми «Запустить» на главной."; poke();
}
static void loadProfileImages() {
    delete imgSkin; imgSkin = nullptr; delete imgBannerCustom; imgBannerCustom = nullptr;
    str sk = g_root + "/profile/skin.png";
    if (exists(sk)) { Bitmap* b = new Bitmap(W(sk).c_str()); if (b->GetLastStatus() == Ok) imgSkin = b; else delete b; }
    if (!g_bannerImg.empty() && exists(g_root + "/profile/" + g_bannerImg)) {
        Bitmap* b = new Bitmap(W(g_root + "/profile/" + g_bannerImg).c_str());
        if (b->GetLastStatus() == Ok) imgBannerCustom = b; else delete b;
    }
}
static void skinFromEly() {
    if (g_acc.type != "ely" || g_acc.name.empty()) { g_profMsg = L"Сначала войди в аккаунт Ely.by."; return; }
    str name = g_acc.name;
    g_profMsg = L"Загружаю скин с Ely.by…";
    std::thread([name] {
        mkdirs(g_root + "/profile");
        str tmp = g_root + "/profile/skin_ely.tmp";
        bool ok = http_retry("https://skinsystem.ely.by/skins/" + urlenc(name) + ".png", nullptr, tmp);
        if (ok) { Bitmap test(W(tmp).c_str()); ok = test.GetLastStatus() == Ok; }
        if (ok) { CopyFileW(W(tmp).c_str(), W(g_root + "/profile/skin.png").c_str(), FALSE); g_skinReload = true; }
        DeleteFileW(W(tmp).c_str());
        setst(ok ? L"Скин с Ely.by загружен." : L"Не удалось загрузить скин с Ely.by. Проверь интернет или загрузи скин вручную.", 0.0f);
    }).detach();
}
static void setSkin(const str& src) {
    bool ok = false;
    { Bitmap b(W(src).c_str()); int w = (int)b.GetWidth(), h = (int)b.GetHeight();
      ok = b.GetLastStatus() == Ok && w >= 64 && w % 64 == 0 && (h == w || h * 2 == w); }
    if (!ok) { g_profMsg = L"Скин должен быть PNG 64×64 или 64×32."; return; }
    delete imgSkin; imgSkin = nullptr;                 // release the file before overwriting it
    mkdirs(g_root + "/profile");
    CopyFileW(W(src).c_str(), W(g_root + "/profile/skin.png").c_str(), FALSE);
    loadProfileImages(); g_profMsg = L"Скин сохранён.";
}
static void setBanner(const str& src) {
    { Bitmap b(W(src).c_str()); if (b.GetLastStatus() != Ok) { g_profMsg = L"Не удалось открыть картинку."; return; } }
    size_t dot = src.find_last_of('.'), sl = src.find_last_of('/');
    str ext = (dot != str::npos && (sl == str::npos || dot > sl)) ? src.substr(dot) : ".png";
    delete imgBannerCustom; imgBannerCustom = nullptr;
    mkdirs(g_root + "/profile");
    str name = "banner" + ext;
    CopyFileW(W(src).c_str(), W(g_root + "/profile/" + name).c_str(), FALSE);
    g_bannerImg = name; g_banner = 4; saveCfg(); loadProfileImages(); g_profMsg = L"Баннер обновлён.";
}
// ============================================================ background music
static str musicFile() { return g_root + "/profile/music.mp3"; }
static void musicStop() {
    if (!g_musicPlaying) return;
    mciSendStringW(L"stop wifymusic", nullptr, 0, nullptr);
    mciSendStringW(L"close wifymusic", nullptr, 0, nullptr);
    g_musicPlaying = false;
}
static void musicStart() {
    musicStop();
    if (!g_musicOn || g_musicName.empty()) return;
    if (!exists(musicFile())) { g_musicMsg = L"Файл музыки не найден, загрузи MP3 заново"; return; }
    wstr open = L"open \"" + W(musicFile()) + L"\" type mpegvideo alias wifymusic";
    if (mciSendStringW(open.c_str(), nullptr, 0, nullptr) != 0) { mciSendStringW(L"close wifymusic", nullptr, 0, nullptr); g_musicMsg = L"Не удалось открыть MP3"; return; }
    if (mciSendStringW(L"play wifymusic repeat", nullptr, 0, nullptr) != 0) { mciSendStringW(L"close wifymusic", nullptr, 0, nullptr); g_musicMsg = L"Не удалось запустить музыку"; return; }
    g_musicPlaying = true; g_musicMsg.clear();
}
static void setMusic(const str& src) {
    musicStop();
    mkdirs(g_root + "/profile");
    if (!CopyFileW(W(src).c_str(), W(musicFile()).c_str(), FALSE)) { g_musicMsg = L"Не удалось скопировать файл"; return; }
    size_t sl = src.find_last_of('/');
    g_musicName = sl == str::npos ? src : src.substr(sl + 1);
    g_musicOn = true; saveCfg(); musicStart();
    if (g_musicPlaying) g_musicMsg = L"Музыка включена: " + W(g_musicName);
}

static void catSearchNow() {
    g_cscroll = 0; str q = U(fSearch);
    Build* sb = findBuild(g_selBuild); str ver = sb ? sb->ver : g_selVer;
    std::thread([q, ver] { catSearch(q, ver); }).detach();
}
static int clearCache() {                                  // removes cached mod icons; they are downloaded again when needed
    int n = 0; str dir = g_root + "/cache/mods";
    for (auto& f : listdir(dir, false)) if (DeleteFileW(W(dir + "/" + f).c_str())) n++;
    for (auto& kv : g_icons) delete kv.second;
    g_icons.clear();
    return n;
}
// Checks the mods of the build being edited: broken jars and the missing Fabric API.
static bool looksLikeZip(const str& path) {
    FILE* f = _wfopen(W(path).c_str(), L"rb"); if (!f) return false;
    unsigned char h[4] = {}; size_t n = fread(h, 1, 4, f); fclose(f);
    return n == 4 && h[0] == 'P' && h[1] == 'K';
}
static void edCheck() {
    Build* eb = findBuild(g_edBuild); if (!eb) return;
    str dir = modsDirOf(eb->name); int jars = 0, bad = 0; bool api = false;
    for (auto& f : listdir(dir, false)) {
        str base = ends(f, ".disabled") ? f.substr(0, f.size() - 9) : f;
        if (base.find("fabric-api") == 0) api = true;
        if (!ends(base, ".jar")) continue;
        jars++;
        if (!looksLikeZip(dir + "/" + f)) bad++;
    }
    str msg = std::to_string(jars) + " модов. ";
    if (bad) msg += std::to_string(bad) + " повреждено: удали их в списке модов. ";
    if (eb->loader != "vanilla" && !api) msg += "Нет Fabric API, моды не запустятся. ";
    if (!bad && (api || eb->loader == "vanilla")) msg += "Всё в порядке.";
    g_edMsg = W(msg);
}
static void edLog() {
    Build* eb = findBuild(g_edBuild); if (!eb) return;
    str p = g_root + "/builds/" + eb->name + "/minecraft/logs/latest.log";
    if (!exists(p)) { g_edMsg = L"Лога нет: игра в этой сборке ещё не запускалась."; return; }
    openPath(p);
}
static void edToggle(int idx) {
    if (idx < 0 || idx >= (int)g_edFiles.size()) return;
    EdFile f = g_edFiles[idx]; str dir = edFolder();
    str from = dir + "/" + f.file, to = f.on ? dir + "/" + f.base + ".disabled" : dir + "/" + f.base;
    if (!MoveFileW(W(from).c_str(), W(to).c_str())) g_edMsg = L"Не удалось переименовать файл (он занят игрой или уже существует).";
    else g_edMsg = f.on ? L"Выключен: " + W(f.base) : L"Включён: " + W(f.base);
    g_edFilesDirty = true;
}
static void edDelete(int idx) {
    if (idx < 0 || idx >= (int)g_edFiles.size()) return;
    EdFile f = g_edFiles[idx];
    if (MessageBoxW(g_hwnd, (L"Удалить «" + W(f.base) + L"» навсегда?").c_str(), L"Wi-Fy Launcher", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    str dir = edFolder();
    DeleteFileW(W(dir + "/" + f.file).c_str());
    if (g_edTab == 1) catForget(dir, f.base);
    g_edMsg = L"Удалено: " + W(f.base); g_edFilesDirty = true;
}
static void edAdd() {
    if (!findBuild(g_edBuild)) return;
    std::vector<str> files;
    const wchar_t* filt = g_edTab == 1 ? L"Моды (*.jar)\0*.jar\0\0" : L"Ресурс-паки (*.zip)\0*.zip\0\0";
    pickFile(filt, false, nullptr, &files);
    if (files.empty()) return;
    str dir = edFolder(); mkdirs(dir); int n = 0;
    for (auto& f : files) { size_t i = f.find_last_of('/'); if (CopyFileW(W(f).c_str(), W(dir + "/" + f.substr(i + 1)).c_str(), FALSE)) n++; }
    g_edMsg = n ? L"Добавлено файлов: " + std::to_wstring(n) : wstr(L"Не удалось добавить файлы");
    g_edFilesDirty = true;
}
static void edSetIcon(const str& src) {
    Build* eb = findBuild(g_edBuild); if (!eb) return;
    { Bitmap test(W(src).c_str()); if (test.GetLastStatus() != Ok) { g_edMsg = L"Не удалось открыть картинку."; return; } }
    str name = eb->name, dst = g_root + "/builds/" + name + "/icon.png";
    if (!CopyFileW(W(src).c_str(), W(dst).c_str(), FALSE)) { g_edMsg = L"Не удалось скопировать картинку."; return; }
    auto it = g_buildIcons.find(name); if (it != g_buildIcons.end()) { delete it->second; g_buildIcons.erase(it); }
    g_edMsg = L"Иконка обновлена.";
}
static void edClearIcon() {
    if (!findBuild(g_edBuild)) return;
    DeleteFileW(W(g_root + "/builds/" + g_edBuild + "/icon.png").c_str());
    auto it = g_buildIcons.find(g_edBuild); if (it != g_buildIcons.end()) { delete it->second; g_buildIcons.erase(it); }
    g_edMsg = L"Иконка сброшена.";
}
static void edRename() {
    Build* eb = findBuild(g_edBuild); if (!eb) return;
    str oldName = eb->name, nn = sanitize(fEdName);
    if (nn.empty()) { g_edMsg = L"Введи название."; return; }
    if (nn == oldName) { g_edMsg = L"Это уже название этой сборки."; return; }
    if (findBuild(nn)) { g_edMsg = L"Сборка с таким названием уже есть."; return; }
    Build b = *eb;
    if (!MoveFileW(W(g_root + "/builds/" + oldName).c_str(), W(g_root + "/builds/" + nn).c_str())) {
        g_edMsg = L"Не получилось переименовать папку. Закрой игру и окна проводника с этой папкой."; return;
    }
    b.name = nn; writeBuildIni(b);
    auto it = g_buildIcons.find(oldName); if (it != g_buildIcons.end()) { delete it->second; g_buildIcons.erase(it); }
    if (g_selBuild == oldName) g_selBuild = nn;
    g_edBuild = nn; fEdName = W(nn); loadBuilds(); saveCfg();
    g_edMsg = L"Сборка переименована."; g_edFilesDirty = true;
}
static void act(int id, int arg, RectF r) {
    switch (id) {
    case H_NAV: g_page = arg; focus = 0; pop.open = false; saveCfg();
        if (arg == P_MODS && !g_catLoaded) { g_catLoaded = true; catSearchNow(); }
        break;
    case H_MIN: ShowWindow(g_hwnd, SW_MINIMIZE); break;
    case H_CLOSE: PostMessageW(g_hwnd, WM_CLOSE, 0, 0); break;
    case H_REFRESH: checkLauncherUpdate(); std::thread([] { setst(L"Проверяю обновления…"); load_manifest(true); setst(g_online ? L"Список версий обновлён" : L"Нет соединения с серверами Mojang"); }).detach(); break;
    case H_MANAGE: g_page = P_BUILDS; break;
    case H_NEWBUILD: g_page = P_BUILDS; focus = 2; break;
    case H_LAUNCH: startLaunch(); break;
    case H_DD_VER: if (!g_busy) openPopup(1, r); break;
    case H_DD_BUILD: if (!g_busy) openPopup(2, r); break;
    case H_NB_VER: openPopup(3, r); break;
    case H_POP: {
        if (arg < 0 || arg >= (int)pop.vals.size()) break; str v = pop.vals[arg];
        if (pop.kind == 1) { g_selVer = v; g_selBuild.clear(); } else if (pop.kind == 2) { g_selBuild = v; if (Build* b = findBuild(v)) g_selVer = b->ver; }
        else if (pop.kind == 4) { if (Build* eb = findBuild(g_edBuild)) { Build b = *eb; b.ver = v; writeBuildIni(b); loadBuilds(); if (g_selBuild == b.name) g_selVer = v; } }
        else nbVer = v;
        pop.open = false; saveCfg(); break; }
    case H_BUILD_SEL: if (arg < (int)g_builds.size()) { g_selBuild = g_builds[arg].name; g_selVer = g_builds[arg].ver; saveCfg(); } break;
    case H_FIELD: focus = arg; caretOn = true; break;
    case H_RAM: {
        int* v = (arg < 2) ? &g_ram : &nbRam; *v += (arg % 2 ? 512 : -512); *v = std::max(1024, std::min(*v, 32768)); saveCfg(); break; }
    case H_LOADER: nbLoader = arg; break;
    case H_CREATE: createBuild(); break;
    case H_B_LAUNCH: if (arg < (int)g_builds.size()) { g_selBuild = g_builds[arg].name; g_selVer = g_builds[arg].ver; g_page = P_HOME; startLaunch(); } break;
    case H_B_FOLDER: if (arg < (int)g_builds.size()) { mkdirs(g_root + "/builds/" + g_builds[arg].name + "/minecraft/mods"); openPath(g_root + "/builds/" + g_builds[arg].name + "/minecraft"); } break;
    case H_B_MOD: if (arg < (int)g_builds.size()) {
        std::vector<str> files; pickFile(L"Моды (*.jar)\0*.jar\0\0", false, nullptr, &files); str md = g_root + "/builds/" + g_builds[arg].name + "/minecraft/mods"; mkdirs(md);
        for (auto& f : files) { size_t i = f.find_last_of('/'); CopyFileW(W(f).c_str(), W(md + "/" + f.substr(i + 1)).c_str(), FALSE); }
        if (!files.empty()) g_formMsg = L"Добавлено модов: " + std::to_wstring(files.size()); } break;
    case H_B_ZIP: if (arg < (int)g_builds.size()) {
        Build b = g_builds[arg]; str out = pickFile(L"ZIP (*.zip)\0*.zip\0\0", true, W(b.name + ".zip").c_str(), nullptr); if (out.empty()) break;
        str bd = g_root + "/builds/" + b.name; mkdirs(bd + "/minecraft/mods"); mkdirs(bd + "/minecraft/config");
        int rc = runHidden(L"tar.exe -a -c -f " + quoteW(out) + L" -C " + quoteW(bd) + L" build.ini minecraft/mods minecraft/config", "");
        g_formMsg = rc == 0 ? L"Сборка упакована: " + W(out) : L"Не удалось создать ZIP (нужен Windows 10+ с tar.exe)."; } break;
    case H_B_DEL: if (arg < (int)g_builds.size()) {
        Build b = g_builds[arg]; if (MessageBoxW(g_hwnd, (L"Удалить сборку «" + W(b.name) + L"» вместе с миром и модами?").c_str(), L"Wi-Fy Launcher", MB_YESNO | MB_ICONWARNING) != IDYES) break;
        wstr p = W(g_root + "/builds/" + b.name); for (auto& c : p) if (c == L'/') c = L'\\'; p.push_back(0);
        SHFILEOPSTRUCTW fo{}; fo.wFunc = FO_DELETE; fo.pFrom = p.c_str(); fo.fFlags = FOF_NOCONFIRMATION | FOF_SILENT; SHFileOperationW(&fo);
        if (g_selBuild == b.name) g_selBuild.clear(); loadBuilds(); saveCfg(); } break;
    case H_VER_ROW: if (arg < (int)g_verIds.size()) { g_selVer = g_verIds[arg]; g_selBuild.clear(); saveCfg(); g_page = P_HOME; } break;
    case H_SNAP: g_snap = !g_snap; g_vscroll = 0; saveCfg(); break;
    case H_JAVA_PICK: { str p = pickFile(L"javaw.exe\0javaw.exe\0java.exe\0java.exe\0\0", false, nullptr, nullptr); if (!p.empty()) { g_java = p; fJava = W(p); saveCfg(); } break; }
    case H_JAVA_AUTO: g_java.clear(); fJava.clear(); saveCfg(); break;
    case H_OPEN_DATA: mkdirs(g_root); openPath(g_root); break;
    case H_OPEN_CLIENT: mkdirs(g_exe + "/client-mods"); openPath(g_exe + "/client-mods"); break;
    case H_SKIN_PICK: { str p = pickFile(L"PNG (*.png)\0*.png\0\0", false, nullptr, nullptr); if (!p.empty()) setSkin(p); break; }
    case H_SKIN_CLEAR: delete imgSkin; imgSkin = nullptr; DeleteFileW(W(g_root + "/profile/skin.png").c_str()); g_profMsg = L"Скин убран."; break;
    case H_BANNER_SET: g_banner = arg; saveCfg(); break;
    case H_BANNER_PICK: { str p = pickFile(L"Изображения (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0\0", false, nullptr, nullptr); if (!p.empty()) setBanner(p); break; }
    case H_RAM_SET: g_ram = arg; saveCfg(); break;
    case H_CAT_SEARCH: catSearchNow(); focus = 0; break;
    case H_CAT_INSTALL: {
        Build* sb = findBuild(g_selBuild);
        if (!sb || sb->loader == "vanilla") { setCat(L"Выбери сборку с Fabric или Wi-Fy Client: моды ставятся только туда."); break; }
        Build b = *sb; refreshCatRec();
        str pid; wstr title;
        { std::lock_guard<std::mutex> l(g_mx); if (arg < 0 || arg >= (int)g_cat.size()) break; pid = g_cat[arg].pid; title = g_cat[arg].title; }
        if (g_catRec.count(pid)) { catRemove(b, pid); setCat(L"Удалён: " + title); }
        else {
            setCat(L"Устанавливаю «" + title + L"»…");
            std::thread([b, pid, title] {
                std::set<str> seen; wstr err;
                bool ok = catInstallTree(b, pid, 0, seen, err);
                setCat(ok ? L"Установлено: «" + title + L"» (вместе с зависимостями)" : L"Не удалось: " + err);
            }).detach();
        }
        break; }
    case H_B_EDIT:
        if (arg >= 0 && arg < (int)g_builds.size()) {
            g_edBuild = g_builds[arg].name; g_edTab = 0; fEdName = W(g_edBuild); g_edMsg.clear();
            mkdirs(g_root + "/builds/" + g_edBuild + "/minecraft/mods"); mkdirs(g_root + "/builds/" + g_edBuild + "/minecraft/resourcepacks");
            g_edFilesDirty = true; g_edScroll = 0; g_edTarget = 1; focus = 0;
        }
        break;
    case H_ED_CLOSE: g_edTarget = 0; focus = 0; break;
    case H_ED_TAB: g_edTab = arg; g_edScroll = 0; g_edFilesDirty = true; g_edMsg.clear(); focus = 0; break;
    case H_ED_RENAME: edRename(); break;
    case H_ED_VER: openPopup(4, r); break;
    case H_ED_RAM: {
        Build* eb = findBuild(g_edBuild);
        if (eb) { Build b = *eb; b.ram = std::max(1024, std::min(b.ram + (arg % 2 ? 512 : -512), 32768)); writeBuildIni(b); loadBuilds(); }
        break; }
    case H_ED_ICON: { str p = pickFile(L"Изображения (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0\0", false, nullptr, nullptr); if (!p.empty()) edSetIcon(p); break; }
    case H_ED_ICON_CLEAR: edClearIcon(); break;
    case H_ED_TOGGLE: edToggle(arg); break;
    case H_ED_DEL: edDelete(arg); break;
    case H_ED_ADD: edAdd(); break;
    case H_ED_CHECK: edCheck(); break;
    case H_ED_LOG: edLog(); break;
    case H_FR_LOGIN:
    case H_FR_REGISTER: {
        str nick = trimSp(U(fFrNick)), pass = U(fFrPass), server = trimSp(U(fFrServer));
        fFrPass.clear();
        if (server.empty()) { std::lock_guard<std::mutex> l(g_frMx); server = g_frServer; }
        if (server.empty()) { frMsg(L"Сервер друзей ещё не настроен. Обновись до версии с адресом сервера."); break; }
        while (!server.empty() && server.back() == '/') server.pop_back();   // "http://host:3000/" -> no "//login"
        if (nick.empty() || pass.empty()) { frMsg(L"Введи ник и пароль."); break; }
        bool reg = id == H_FR_REGISTER;
        std::thread([reg, server, nick, pass] { frAuth(reg, server, nick, pass); }).detach();
        break; }
    case H_FR_ADD: {
        str n = trimSp(U(fFrAdd)); fFrAdd.clear();
        if (n.empty()) { frMsg(L"Введи ник друга."); break; }
        wstr ok = L"Запрос отправлен «" + W(n) + L"»";
        std::thread([n, ok] { frAction("/request", "{\"friend\":\"" + jsonEsc(n) + "\"}", ok); }).detach();
        break; }
    case H_FR_REMOVE: {
        str n;
        { std::lock_guard<std::mutex> l(g_frMx); if (arg >= 0 && arg < (int)g_frList.size()) n = g_frList[arg].nick; }
        if (n.empty()) break;
        wstr ok = L"Удалён из друзей: " + W(n);
        std::thread([n, ok] { frAction("/remove", "{\"friend\":\"" + jsonEsc(n) + "\"}", ok); }).detach();
        break; }
    case H_FR_ACCEPT:
    case H_FR_DECLINE:
    case H_FR_CANCEL: {
        str n;
        { std::lock_guard<std::mutex> l(g_frMx); if (arg >= 0 && arg < (int)g_frList.size()) n = g_frList[arg].nick; }
        if (n.empty()) break;
        str path = id == H_FR_ACCEPT ? "/accept" : id == H_FR_DECLINE ? "/decline" : "/cancel";
        wstr ok = id == H_FR_ACCEPT ? L"Теперь вы друзья: " + W(n) : L"Готово";
        std::thread([path, n, ok] { frAction(path, "{\"friend\":\"" + jsonEsc(n) + "\"}", ok); }).detach();
        break; }
    case H_FR_JOIN: frJoin(arg); break;
    case H_FR_SAVE_ADDR: {
        { std::lock_guard<std::mutex> l(g_frMx); g_frJoinAddr = trimSp(U(fFrAddr)); }
        frSaveCfg(); frMsg(L"Адрес сохранён. Друзья увидят его, пока ты в сети.");
        break; }
    case H_FR_LOGOUT: frLogout(); break;
    case H_SKIN_ELY: skinFromEly(); break;
    case H_UPDATE: startUpdate(); break;
    case H_CLEAR_CACHE: { int n = clearCache(); setst(L"Кэш очищен: удалено файлов " + std::to_wstring(n), 0); break; }
    case H_ED_OPENDIR: { str d = edFolder(); mkdirs(d); openPath(d); break; }
    case H_AUTH_ELY: {
        if (g_elyBusy) break;                                         // a login is already running
        str l = U(fElyLogin), p = U(fElyPass); fElyPass.clear();     // the password is not kept in the UI
        if (l.empty() || p.empty()) { setAuthMsg(L"Введи логин и пароль Ely.by."); break; }
        if (g_elyClient.empty()) { g_elyClient = newClientToken(); saveCfg(); }
        g_elyBusy = true; setAuthMsg(L"Вхожу в Ely.by…");
        std::thread([l, p] { elyLoginThread(l, p); }).detach();
        break; }
    case H_AUTH_REG: openPath("https://account.ely.by/register"); break;
    case H_THEME: applyTheme(arg); saveCfg(); break;
    case H_AUTH_OFFLINE: authOffline(); break;
    case H_AUTH_MS: if (!g_msBusy) { g_msBusy = true; g_msCancel = false; setAuthMsg(L"Открываю страницу входа…"); std::thread(msLoginThread).detach(); } break;
    case H_AUTH_CANCEL: g_msCancel = true; break;
    case H_ACC_LOGOUT: logout(); break;
    case H_MUSIC_PICK: { str p = pickFile(L"MP3 (*.mp3)\0*.mp3\0\0", false, nullptr, nullptr); if (!p.empty()) setMusic(p); break; }
    case H_MUSIC_TOGGLE:
        if (!g_musicOn && g_musicName.empty()) { g_musicMsg = L"Сначала выбери MP3-файл"; break; }
        g_musicOn = !g_musicOn; saveCfg();
        if (g_musicOn) musicStart(); else { musicStop(); g_musicMsg.clear(); }
        break;
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void onClick() {
    if (g_welcomeAt) { g_welcomeAt = 0; InvalidateRect(g_hwnd, nullptr, FALSE); return; }   // any click skips the welcome
    if (g_needLogin) {                                    // login screen: only its own controls respond
        focus = 0;
        for (int i = (int)hits.size() - 1; i >= 0; i--) {
            int id = hits[i].id;
            bool allowed = id == H_AUTH_OFFLINE || id == H_AUTH_MS || id == H_AUTH_CANCEL || id == H_AUTH_ELY || id == H_AUTH_REG || id == H_FIELD || id == H_MIN || id == H_CLOSE;
            if (allowed && hits[i].r.Contains(mx, my)) { act(id, hits[i].arg, hits[i].r); return; }
        }
        if (my < 70 && mx < WW - 110) { ReleaseCapture(); SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0); }
        InvalidateRect(g_hwnd, nullptr, FALSE); return;
    }
    if (pop.open) {
        for (int i = (int)hits.size() - 1; i >= 0; i--) if (hits[i].id == H_POP && hits[i].r.Contains(mx, my)) { act(H_POP, hits[i].arg, hits[i].r); return; }
        pop.open = false; InvalidateRect(g_hwnd, nullptr, FALSE); return;
    }
    if (g_edT > 0.001f) {                                                    // build editor is open
        if (std::fabs((float)g_edTarget - g_edT) > 0.002f) return;           // ignore clicks while it animates
        for (int i = (int)hits.size() - 1; i >= (int)g_edHitStart; i--)
            if (hits[i].r.Contains(mx, my)) { int id = hits[i].id; if (id != H_FIELD) focus = 0; act(id, hits[i].arg, hits[i].r); return; }
        if (g_edTarget && !RectF(ED_X, ED_Y, ED_W, ED_H).Contains(mx, my)) act(H_ED_CLOSE, 0, RectF());   // click on the veil
        focus = 0; InvalidateRect(g_hwnd, nullptr, FALSE); return;
    }
    for (int i = (int)hits.size() - 1; i >= 0; i--) if (hits[i].r.Contains(mx, my)) { int id = hits[i].id; if (id != H_FIELD) { if (focus) { g_nick = U(fNick); saveCfg(); } focus = 0; } act(id, hits[i].arg, hits[i].r); return; }
    focus = 0; if (my < 70 && mx < WW - 110) { ReleaseCapture(); SendMessageW(g_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0); }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void onChar(wchar_t c) {
    if (c == 13 && focus == 6) { focus = 7; caretOn = true; InvalidateRect(g_hwnd, nullptr, FALSE); return; }
    if (c == 27 && g_edTarget) { g_edTarget = 0; focus = 0; InvalidateRect(g_hwnd, nullptr, FALSE); return; }
    if (!focus) return; wstr* f = focus == 1 ? &fNick : focus == 2 ? &fName : focus == 4 ? &fSearch : focus == 5 ? &fEdName : focus == 6 ? &fElyLogin : focus == 7 ? &fElyPass : focus == 10 ? &fFrNick : focus == 11 ? &fFrPass : focus == 12 ? &fFrAdd : focus == 13 ? &fFrAddr : focus == 14 ? &fFrServer : &fJava;
    if (c == 8) { if (!f->empty()) f->pop_back(); }
    else if (c == 13) { if (focus == 2) createBuild(); if (focus == 1 && g_needLogin) authOffline(); if (focus == 7 && g_needLogin) act(H_AUTH_ELY, 0, RectF()); if (focus == 4) act(H_CAT_SEARCH, 0, RectF()); if (focus == 5) edRename(); if (focus == 11) act(H_FR_LOGIN, 0, RectF()); if (focus == 12) act(H_FR_ADD, 0, RectF()); focus = 0; }
    else if (c == 22) {
        if (OpenClipboard(g_hwnd)) { HANDLE h = GetClipboardData(CF_UNICODETEXT); if (h) { const wchar_t* t = (const wchar_t*)GlobalLock(h); if (t) { for (const wchar_t* p = t; *p; p++) if (*p >= 32) { if (focus == 1 && !(iswalnum(*p) || *p == L'_')) continue; if (focus == 1 && f->size() >= 16) break; f->push_back(*p); } GlobalUnlock(h); } } CloseClipboard(); }
    }
    else if (c >= 32 && c != 127) {
        if (focus == 1 && (!(c < 128 && (isalnum(c) || c == '_')) || f->size() >= 16)) return;
        if ((focus == 2 || focus == 5) && (wcschr(L"<>:\"/\\|?*", c) || f->size() >= 28)) return; if (focus == 4 && f->size() >= 80) return; if (focus == 10 && f->size() >= 16) return; if (focus == 12 && f->size() >= 16) return; if ((focus == 13 || focus == 14) && f->size() >= 120) return; f->push_back(c);
    }
    if (focus == 1) g_nick = U(fNick); if (focus == 3) g_java = U(fJava);
    caretOn = true; InvalidateRect(g_hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paintAll(dc); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_APP: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_TIMER:
        if (wp == 2) { if (g_animating) InvalidateRect(h, nullptr, FALSE); return 0; }   // animation frames
        caretOn = !caretOn; if (focus || g_busy) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEMOVE: {
        mx = GET_X_LPARAM(lp) / S; my = GET_Y_LPARAM(lp) / S;
        long long key = -1;                                  // topmost hit under the cursor (the last one drawn)
        for (auto& x : hits) if (x.r.Contains(mx, my)) key = (long long)x.id * 100003 + x.arg;
        g_hoverHit = key != -1;
        if (key != g_hoverKey) { g_hoverKey = key; InvalidateRect(h, nullptr, FALSE); }   // no repaint on every move
        return 0; }
    case WM_LBUTTONDOWN: mx = GET_X_LPARAM(lp) / S; my = GET_Y_LPARAM(lp) / S; onClick(); return 0;
    case WM_MOUSEWHEEL: {
        int d = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        if (pop.open) pop.scroll -= d; else if (g_edTarget && g_edTab > 0) g_edScroll -= d; else if (g_page == P_VERS) g_vscroll -= d * 3; else if (g_page == P_BUILDS) g_bscroll -= d; else if (g_page == P_MODS) g_cscroll -= d;
        InvalidateRect(h, nullptr, FALSE); return 0; }
    case WM_CHAR: onChar((wchar_t)wp); return 0;
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursor(nullptr, g_hoverHit ? IDC_HAND : IDC_ARROW)); return TRUE; } break;
    case WM_DESTROY: musicStop(); saveCfg(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE, LPSTR, int) {
    SetProcessDPIAware(); CoInitialize(nullptr);
    GdiplusStartupInput gsi; ULONG_PTR tok; GdiplusStartup(&tok, &gsi, nullptr);
    wchar_t buf[MAX_PATH]; GetModuleFileNameW(nullptr, buf, MAX_PATH); g_exe = parent(fwd(U(buf)));
    SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buf); g_appdata = fwd(U(buf)); g_root = g_appdata + "/WiFyLauncher"; mkdirs(g_root);
    loadCfg(); loadBuilds(); loadProfileImages(); checkLauncherUpdate(); frLoadCfg(); frStartPoll(); fNick = W(g_nick); fJava = W(g_java); nbVer = g_selVer;
    imgLogo = new Bitmap(W(g_exe + "/assets/logo.png").c_str()); imgIcon = new Bitmap(W(g_exe + "/assets/icon.png").c_str()); imgWord = new Bitmap(W(g_exe + "/assets/wordmark.png").c_str()); imgAvatar = new Bitmap(W(g_exe + "/assets/avatar.png").c_str());
    g_ses = WinHttpOpen(L"WiFyLauncher/1.0 (Windows)", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    WinHttpSetTimeouts(g_ses, 10000, 10000, 30000, 60000);
    HDC sdc = GetDC(nullptr); S = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0f; ReleaseDC(nullptr, sdc);
    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"WiFyLauncherWnd"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); wc.hIconSm = wc.hIcon; RegisterClassExW(&wc);
    int pw = (int)(WW * S), ph = (int)(WH * S), sx = (GetSystemMetrics(SM_CXSCREEN) - pw) / 2, sy = (GetSystemMetrics(SM_CYSCREEN) - ph) / 2;
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Wi-Fy Launcher", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, sx, std::max(0, sy), pw, ph, nullptr, nullptr, hi, nullptr);
    SetWindowRgn(g_hwnd, CreateRoundRectRgn(0, 0, pw + 1, ph + 1, (int)(18 * S), (int)(18 * S)), TRUE);
    SetTimer(g_hwnd, 1, 530, nullptr); SetTimer(g_hwnd, 2, 16, nullptr); ShowWindow(g_hwnd, SW_SHOW);
    if (!g_needLogin) startWelcome();
    if (g_musicOn) musicStart();
    std::thread([] { load_manifest(true); setst(g_online ? L"Готов к запуску" : L"Нет интернета — доступны скачанные версии"); }).detach();
    MSG msg; while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
