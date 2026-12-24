// injector/main.cpp - sodium_lite.exe : l'injecteur de Sodium Lite (copie de celui de Sodium ; la DLL ne marche que sur VERSIONS)
//   Tout Sodium (menu, modules, HUD) est dans sodium_<version>.dll, injectée dans Minecraft ; le menu s'ouvre dans le
//   jeu avec la touche choisie (L par défaut). Cette fenêtre sert seulement à :
//     * choisir la version de Minecraft (dossiers du lanceur OderSo) et la lancer ;
//     * se mettre à jour depuis GitHub, avec la DLL (MetsAJour) ;
//     * installer la version de Minecraft choisie si elle n'est pas là (version.cpp : paquet officiel de Microsoft, mondes sauvegardés avant) ;
//     * un seul bouton : lance Minecraft puis y injecte la DLL de sa version dès qu'il est prêt.
//   Réglages : %APPDATA%\Sodium\injector.ini
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00 // Windows 10 : sinon certains MinGW ne déclarent pas SetProcessDpiAwarenessContext
#endif
#include <windows.h>
#include <winhttp.h>
#include <windowsx.h>
#include <aclapi.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include "../src/flatjson.h"
#include "gdk.h"
#include "version.h"
#include <bcrypt.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace
{
// ---------------------------------------------------------------- versions prises en charge (une DLL chacune)
const wchar_t *const VERSIONS[] = {L"1.26.51"}; // Sodium Lite : 1.26.51 seulement
constexpr int NVER = (int)(sizeof VERSIONS / sizeof VERSIONS[0]);

// version de CET injecteur : à augmenter à chaque publication, la même que le tag GitHub (« v0.9 » -> "0.9").
// Un tag plus grand en ligne = l'injecteur propose de se remplacer.
#define INJECTEUR_VERSION "0.9"

std::wstring g_choix = VERSIONS[NVER - 1]; // version de Minecraft choisie (par défaut : la dernière prise en charge)
bool Supportee(const std::wstring &v)
{
    for (const wchar_t *x : VERSIONS)
        if (v == x)
            return true;
    return false;
}
std::atomic<bool> g_want{false}; // bouton cliqué : injecter dès que le jeu est prêt
bool g_close = false; // fermer l'injecteur après l'injection
bool g_en = true;      // langue : anglais par défaut (bouton EN / FR en haut)
const char *Tr(const char *fr, const char *en) { return g_en ? en : fr; }
const wchar_t *TrW(const wchar_t *fr, const wchar_t *en) { return g_en ? en : fr; }

std::string U8(const std::wstring &w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring Folder()
{
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p;
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

// dépôt GitHub « pseudo/nom » et nom exact du fichier .dll publié dans les releases
#define SODIUM_REPO L"zvqf/Sodium-lite"
const wchar_t *DLL_URL = L"https://github.com/" SODIUM_REPO L"/releases/latest/download/SodiumLite.dll";
const wchar_t *EXE_URL = L"https://github.com/" SODIUM_REPO L"/releases/latest/download/SodiumInjector.exe";
const wchar_t *API_URL = L"https://api.github.com/repos/" SODIUM_REPO L"/releases/latest"; // donne le tag de la dernière version

// progression du téléchargement de la DLL (octets reçus / total ; -1 = pas de téléchargement en cours)
std::atomic<long long> g_dlDone{0}, g_dlTotal{0};
std::atomic<bool> g_dlActive{false};

// télécharge url -> dest (fichier). false = échec. Suit les redirections (GitHub renvoie vers le CDN).
bool Download(const std::wstring &url, const std::wstring &dest)
{
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host, uc.dwHostNameLength = 255, uc.lpszUrlPath = path, uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
        return false;
    bool ok = false;
    if (HINTERNET s = WinHttpOpen(L"SodiumLite", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0))
    {
        WinHttpSetTimeouts(s, 8000, 8000, 15000, 30000);
        if (HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0))
        {
            if (HINTERNET r = WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                 uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
                WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof redir);
                if (WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr))
                {
                    DWORD code = 0, len = sizeof code;
                    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, nullptr);
                    long long total = 0; // taille annoncée (Content-Length), pour la progression
                    DWORD tl = sizeof(DWORD) * 2;
                    wchar_t cl[32] = {};
                    tl = sizeof cl;
                    if (WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, cl, &tl, nullptr))
                        total = _wtoi64(cl);
                    g_dlTotal = total, g_dlDone = 0;
                    const std::wstring tmp = dest + L".part";
                    HANDLE f = code >= 200 && code < 300
                                   ? CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)
                                   : INVALID_HANDLE_VALUE;
                    if (f != INVALID_HANDLE_VALUE)
                    {
                        char buf[16384];
                        DWORD n = 0, w = 0;
                        ok = true;
                        while (WinHttpReadData(r, buf, sizeof buf, &n) && n)
                        {
                            if (!WriteFile(f, buf, n, &w, nullptr) || w != n)
                            {
                                ok = false;
                                break;
                            }
                            g_dlDone += n;
                        }
                        const DWORD sz = GetFileSize(f, nullptr);
                        CloseHandle(f);
                        ok = ok && sz > 10000 && MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING); // DLL d'au moins 10 Ko
                        if (!ok)
                            DeleteFileW(tmp.c_str());
                    }
                }
                WinHttpCloseHandle(r);
            }
            WinHttpCloseHandle(c);
        }
        WinHttpCloseHandle(s);
    }
    return ok;
}

// corps d'une page (texte) via GET ; GitHub exige un User-Agent. Vide = échec.
std::string HttpGet(const std::wstring &url)
{
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host, uc.dwHostNameLength = 255, uc.lpszUrlPath = path, uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
        return {};
    std::string out;
    if (HINTERNET s = WinHttpOpen(L"SodiumLite", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0))
    {
        WinHttpSetTimeouts(s, 6000, 6000, 10000, 15000);
        if (HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0))
        {
            if (HINTERNET r = WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                 uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0))
            {
                DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
                WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof redir);
                const wchar_t *hdr = L"User-Agent: SodiumLite\r\nAccept: application/vnd.github+json\r\n";
                if (WinHttpSendRequest(r, hdr, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr))
                {
                    char buf[8192];
                    DWORD n = 0;
                    while (out.size() < (1u << 20) && WinHttpReadData(r, buf, sizeof buf, &n) && n)
                        out.append(buf, n);
                }
                WinHttpCloseHandle(r);
            }
            WinHttpCloseHandle(c);
        }
        WinHttpCloseHandle(s);
    }
    return out;
}

// valeur texte de « "cle": "..." » à partir de `de` (et avant `fin`)
std::string JTexte(const std::string &j, const char *cle, size_t de = 0, size_t fin = std::string::npos)
{
    const size_t k = j.find(std::string("\"") + cle + "\"", de);
    if (k == std::string::npos || k >= fin)
        return {};
    const size_t p = j.find_first_not_of(" \t\r\n", k + strlen(cle) + 2);
    if (p == std::string::npos || j[p] != ':')
        return {};
    const size_t a = j.find_first_not_of(" \t\r\n", p + 1), b = a == std::string::npos ? a : j.find('"', a + 1);
    return b == std::string::npos || j[a] != '"' ? std::string() : j.substr(a + 1, b - a - 1);
}
// dernière publication sur GitHub : son tag (« v1.1 ») et l'empreinte de SodiumInjector.exe. Vides = inconnu (hors ligne, pas trouvé).
struct Publication
{
    std::string tag, sha; // sha256 en hexadécimal (64 lettres)
};
Publication LitPublication(const std::string &j)
{
    Publication p;
    p.tag = JTexte(j, "tag_name");
    for (size_t k = j.find("\"name\""); k != std::string::npos; k = j.find("\"name\"", k + 6))
        if (JTexte(j, "name", k) == "SodiumInjector.exe")
        {
            const std::string d = JTexte(j, "digest", k, j.find("\"name\"", k + 6));
            if (d.size() == 71 && d.compare(0, 7, "sha256:") == 0)
                p.sha = d.substr(7);
        }
    return p;
}
Publication Derniere() { return LitPublication(HttpGet(API_URL)); }
std::string LatestTag() { return Derniere().tag; }
// « v0.10 » est plus récent que « v0.9 »
bool PlusRecent(const std::string &a, const std::string &b)
{
    size_t i = 0, j = 0;
    auto nombre = [](const std::string &s, size_t &p) {
        while (p < s.size() && !isdigit((unsigned char)s[p]))
            ++p;
        long n = 0;
        while (p < s.size() && isdigit((unsigned char)s[p]))
            n = std::min(n * 10 + (s[p++] - '0'), 100000000L);
        return n;
    };
    for (int k = 0; k < 4; ++k)
        if (const long x = nombre(a, i), y = nombre(b, j); x != y)
            return x > y;
    return false;
}
// empreinte d'un fichier (vide = illisible)
std::string Sha256(const std::wstring &f)
{
    std::string r;
    HANDLE h = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return r;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hh = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(alg, &hh, nullptr, 0, nullptr, 0, 0) == 0)
    {
        std::vector<UCHAR> b(1 << 16);
        DWORD n = 0;
        BOOL lu;
        bool ok = true;
        while ((lu = ReadFile(h, b.data(), (DWORD)b.size(), &n, nullptr)) && n)
            ok = ok && BCryptHashData(hh, b.data(), n, 0) == 0;
        UCHAR d[32];
        if (lu && ok && BCryptFinishHash(hh, d, 32, 0) == 0)
            for (const UCHAR c : d)
            {
                char t[3];
                snprintf(t, sizeof t, "%02x", c);
                r += t;
            }
    }
    if (hh)
        BCryptDestroyHash(hh);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    return r;
}

std::wstring Known(REFKNOWNFOLDERID id)
{
    wchar_t *d = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &d)))
        r = d;
    CoTaskMemFree(d);
    return r;
}

// ---------------------------------------------------------------- injector.json : TOUT au même endroit
//   %APPDATA%\SodiumLite\injector.json : version de la DLL installée, version de Minecraft choisie, chemin de l'injecteur
//   (lu par l'auto destruct de la DLL), chemin de la DLL, dossier des données, réglages de l'injecteur.
//   Remplace version.txt, injector_path.txt et %APPDATA%\Sodium\injector_lite.ini (repris une fois puis supprimés).
bool Exists(const std::wstring &p); // plus bas

std::wstring InfoDir()
{
    const std::wstring d = Known(FOLDERID_RoamingAppData) + L"\\SodiumLite";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
std::wstring InfoPath() { return InfoDir() + L"\\injector.json"; }
std::mutex g_infoMx;
std::string g_dllVersion; // tag GitHub de la DLL installée (« ? » si inconnu)

std::wstring SelfPath()
{
    wchar_t me[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, me, MAX_PATH);
    return me;
}

void Save()
{
    std::lock_guard<std::mutex> lk(g_infoMx);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char now[32];
    snprintf(now, sizeof now, "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    flatjson::Writer w;
    w.Str("dll_version", g_dllVersion);
    w.Str("injector_version", INJECTEUR_VERSION);
    w.Str("minecraft_version", U8(g_choix));
    w.Str("injector_path", U8(SelfPath()));
    w.Str("dll_path", U8(Exists(Folder() + L"sodium_lite.dll") ? Folder() + L"sodium_lite.dll" : InfoDir() + L"\\sodium_lite.dll"));
    w.Str("data_dir", U8(InfoDir()));
    w.Str("log_path", U8(InfoDir() + L"\\lite.log"));
    w.Bool("close_after_inject", g_close);
    w.Bool("english", g_en);
    w.Str("updated", now);
    flatjson::WriteAll(InfoPath(), w.Done());
}

void Choisit(const std::wstring &v)
{
    {
        std::lock_guard<std::mutex> lk(g_infoMx);
        g_choix = v;
    }
    Save();
}

void Load()
{
    flatjson::Map m = flatjson::Load(InfoPath());
    const std::wstring oldIni = Known(FOLDERID_RoamingAppData) + L"\\Sodium\\injector_lite.ini", oldVer = InfoDir() + L"\\version.txt";
    if (m.empty() && Exists(oldIni))
    { // ancienne installation : réglages repris de l'ini
        wchar_t v[32] = L"";
        GetPrivateProfileStringW(L"injector", L"version", L"", v, 32, oldIni.c_str());
        m["minecraft_version"] = U8(v);
        m["close_after_inject"] = GetPrivateProfileIntW(L"injector", L"close", 0, oldIni.c_str()) ? "1" : "0";
        m["english"] = GetPrivateProfileIntW(L"injector", L"english", 1, oldIni.c_str()) ? "1" : "0";
    }
    if (!m.count("dll_version") && Exists(oldVer))
    { // ancienne version installée (version.txt)
        std::string v;
        flatjson::ReadAll(oldVer, v);
        while (!v.empty() && (v.back() == '\n' || v.back() == '\r' || v.back() == ' '))
            v.pop_back();
        m["dll_version"] = v;
    }
    if (const std::string v = m["minecraft_version"]; !v.empty() && v.size() < 16 && v.find_first_not_of("0123456789.") == std::string::npos)
        g_choix.assign(v.begin(), v.end());
    if (m.count("close_after_inject"))
        g_close = m["close_after_inject"] == "1";
    if (m.count("english"))
        g_en = m["english"] != "0";
    {
        std::lock_guard<std::mutex> lk(g_infoMx);
        g_dllVersion = m["dll_version"];
    }
    Save(); // injector.json à jour (chemin de l'injecteur compris), puis les anciens fichiers s'en vont
    DeleteFileW(oldIni.c_str());
    DeleteFileW(oldVer.c_str());
    DeleteFileW((InfoDir() + L"\\injector_path.txt").c_str());
}

// ---------------------------------------------------------------- version d'un exe
std::wstring VersionOf(const std::wstring &path)
{
    DWORD h = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &h);
    if (!size)
        return {};
    std::vector<BYTE> data(size);
    VS_FIXEDFILEINFO *fi = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()) || !VerQueryValueW(data.data(), L"\\", (void **)&fi, &len) || !fi ||
        !HIWORD(fi->dwFileVersionMS))
        return {};
    return std::to_wstring(HIWORD(fi->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(fi->dwFileVersionMS)) + L"." +
           std::to_wstring(HIWORD(fi->dwFileVersionLS));
}

bool Exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Version du jeu lancé : d'abord le dossier OderSo (...\OderSo\Versions\<version>\...) si c'est une version connue,
// sinon la version écrite dans l'exe. OderSo range par dossier, mais la version du fichier peut différer.
std::wstring VersionFromPath(const std::wstring &path)
{
    std::wstring low = path;
    for (wchar_t &c : low)
        c = (wchar_t)towlower(c);
    const size_t v = low.find(L"\\versions\\");
    if (v != std::wstring::npos)
    {
        const size_t a = v + 10, b = path.find(L'\\', a);
        if (b != std::wstring::npos)
        {
            const std::wstring folder = path.substr(a, b - a);
            for (int i = 0; i < NVER; ++i)
                if (folder == VERSIONS[i])
                    return folder;
        }
    }
    return VersionOf(path);
}

// Faut-il BLOQUER ? Seulement si le jeu est CLAIREMENT sur une autre version. Avec Flarial / le Store / un repack, la
// version du fichier peut être bizarre (« 1.26.5101 »...) alors que le jeu EST sur la bonne : on ne bloque pas dans ce
// cas (la DLL de Lite vérifie elle-même la vraie version et s'arrête sinon, voir lite.log).
bool DifferentVersion(const std::wstring &ver, const std::wstring &want)
{
    if (ver.empty())
        return false; // illisible : on ne bloque pas
    if (ver == want || ver.rfind(want, 0) == 0)
        return false; // égale, ou commence pareil (« 1.26.5101 » ressemble à « 1.26.51 »)
    int a = 0, b = 0, c = 0;
    if (swscanf(ver.c_str(), L"%d.%d.%d", &a, &b, &c) < 3)
        return false; // format inattendu : on ne bloque pas
    // un petit build (< 500) qui diffère = une vraie autre version (1.26.60...) -> on bloque. Un gros numéro = interne.
    return c < 500;
}

// Minecraft.Windows.exe de cette version dans le lanceur OderSo (%LOCALAPPDATA%\OderSo\Versions\<dossier>)
std::wstring ExeFor(const std::wstring &ver)
{
    const std::wstring root = Known(FOLDERID_LocalAppData) + L"\\OderSo\\Versions";
    const std::wstring direct = root + L"\\" + ver + L"\\Minecraft.Windows.exe";
    if (Exists(direct))
        return direct;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    std::wstring found;
    if (h == INVALID_HANDLE_VALUE)
        return {};
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.')
            continue;
        const std::wstring exe = root + L"\\" + fd.cFileName + L"\\Minecraft.Windows.exe";
        if (VersionOf(exe) == ver)
            found = exe;
    } while (found.empty() && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

// ---------------------------------------------------------------- le jeu
struct Game
{
    DWORD pid = 0;
    std::wstring ver;
};

BOOL CALLBACK HasWin(HWND h, LPARAM lp)
{
    auto *g = (std::pair<DWORD, bool> *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    RECT r;
    if (pid == g->first && IsWindowVisible(h) && GetClientRect(h, &r) && r.right >= 200 && r.bottom >= 200)
        g->second = true;
    return !g->second;
}

// Minecraft lancé (processus Minecraft.Windows.exe avec une vraie fenêtre)
Game FindGame()
{
    Game g;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return g;
    PROCESSENTRY32W e{sizeof(e)};
    for (BOOL ok = Process32FirstW(snap, &e); ok && !g.pid; ok = Process32NextW(snap, &e))
    {
        if (_wcsicmp(e.szExeFile, L"Minecraft.Windows.exe"))
            continue;
        std::pair<DWORD, bool> w{e.th32ProcessID, false};
        EnumWindows(HasWin, (LPARAM)&w);
        if (!w.second)
            continue;
        g.pid = e.th32ProcessID;
        if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g.pid))
        {
            wchar_t path[MAX_PATH * 2];
            DWORD n = MAX_PATH * 2;
            if (QueryFullProcessImageNameW(p, 0, path, &n))
                g.ver = VersionFromPath(path);
            CloseHandle(p);
        }
    }
    CloseHandle(snap);
    return g;
}

// Lite est-il dans le jeu ? On regarde la liste des DLL chargées par Minecraft : une « sodium_lite*.dll » = injecté.
// (Avant : un verrou nommé créé par la DLL, mais sur certains PC il n'est pas visible depuis l'injecteur -> le bouton
// revenait à « Injecter » alors que Lite tournait. La liste des modules marche sur tous les Windows 10 / 11.)
bool Injected(DWORD pid)
{
    wchar_t name[64]; // 1) le verrou, s'il est visible (rapide)
    swprintf(name, 64, L"Local\\SodiumLiteDll.%lu", pid);
    if (HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, name))
    {
        CloseHandle(m);
        return true;
    }
    // 2) les modules du jeu (la copie chargée s'appelle sodium_lite_<nombre>.dll, dans _run)
    HANDLE snap = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 5 && snap == INVALID_HANDLE_VALUE; ++i) // ERROR_BAD_LENGTH : le jeu charge une DLL, on réessaie
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    bool found = false;
    MODULEENTRY32W me{sizeof(me)};
    for (BOOL ok = Module32FirstW(snap, &me); ok && !found; ok = Module32NextW(snap, &me))
        found = _wcsnicmp(me.szModule, L"sodium_lite", 11) == 0;
    CloseHandle(snap);
    return found;
}
std::atomic<bool> g_injected{false}; // résultat de Injected(), mis à jour par Watch() (pas à chaque image : c'est lent)

// lecture + exécution pour « ALL APPLICATION PACKAGES » (sinon une appli du Store ne peut pas charger la DLL)
void GrantAppPackages(const std::wstring &file)
{
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &sid))
        return;
    PACL oldAcl = nullptr, newAcl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(file.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &oldAcl, nullptr, &sd) == ERROR_SUCCESS)
    {
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = (LPWSTR)sid;
        if (SetEntriesInAclW(1, &ea, oldAcl, &newAcl) == ERROR_SUCCESS)
            SetNamedSecurityInfoW((LPWSTR)file.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr);
    }
    if (newAcl)
        LocalFree(newAcl);
    if (sd)
        LocalFree(sd);
    LocalFree(sid);
}

// ---------------------------------------------------------------- état (fil d'injection -> fenêtre)
std::mutex g_mx;
std::wstring g_status;
bool g_statusOk = false;
std::atomic<bool> g_busy{false};

// ---- mise à jour (GitHub)
std::mutex g_upMx;
std::string g_newTag;                 // dernière version en ligne (vide = pas vérifié / hors ligne)
std::string g_haveTag;                // version installée (fichier version.txt)
bool g_dllAJour = true, g_exeAJour = true; // ce que la mise à jour doit remplacer
std::string g_exeSha;                 // empreinte du SodiumInjector.exe en ligne
std::atomic<bool> g_relance{false};   // le nouvel injecteur est en place : la fenêtre le démarre et se ferme
bool g_updateReady = false;           // une version plus récente est dispo et l'utilisateur ne l'a pas encore installée
std::atomic<bool> g_updating{false};  // téléchargement de la mise à jour en cours
std::atomic<bool> g_checking{false};  // vérification en cours
std::wstring g_upMsg;                 // message passager (« À jour », « DLL téléchargée »...)
ULONGLONG g_upMsgAt = 0;

std::wstring CacheDir()
{ // même dossier que la config de la DLL (%APPDATA%\SodiumLite)
    const std::wstring d = Known(FOLDERID_RoamingAppData) + L"\\SodiumLite";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
std::wstring CacheDll() { return CacheDir() + L"\\sodium_lite.dll"; }
bool DllPresent() { return Exists(CacheDll()) || Exists(Folder() + L"sodium_lite.dll"); }

// version de la DLL installée : dans injector.json (clé « dll_version »)
std::string ReadVer()
{
    std::lock_guard<std::mutex> lk(g_infoMx);
    return g_dllVersion;
}
void WriteVer(const std::string &v)
{
    {
        std::lock_guard<std::mutex> lk(g_infoMx);
        g_dllVersion = v;
    }
    Save();
}

void SetUpMsg(const std::wstring &m)
{
    std::lock_guard<std::mutex> lk(g_upMx);
    g_upMsg = m, g_upMsgAt = GetTickCount64();
}

// bouton « Copier les logs » : les dernières lignes de %APPDATA%\SodiumLite\lite.log (dernière injection) dans le
// presse-papiers, précédées de injector.json (versions, chemins) : il suffit de coller le tout pour demander de l'aide
void CopyLogs()
{
    std::string log, info;
    flatjson::ReadAll(InfoDir() + L"\\lite.log", log);
    flatjson::ReadAll(InfoPath(), info);
    if (log.empty())
        return SetUpMsg(TrW(L"Pas encore de logs (injecte d'abord)", L"No logs yet (inject first)"));
    size_t from = 0, lines = 0; // 300 dernières lignes au plus
    for (size_t i = log.size(); i-- > 0;)
        if (log[i] == '\n' && ++lines > 300)
        {
            from = i + 1;
            break;
        }
    const std::string text = "injector.json :\r\n" + info + "\r\nlite.log :\r\n" + log.substr(from);
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), w.data(), (int)w.size());
    bool ok = false;
    if (OpenClipboard(nullptr))
    {
        EmptyClipboard();
        if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t)))
        {
            memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(g);
            ok = SetClipboardData(CF_UNICODETEXT, g) != nullptr;
            if (!ok)
                GlobalFree(g);
        }
        CloseClipboard();
    }
    SetUpMsg(ok ? TrW(L"Logs copiés : colle-les où tu veux (Ctrl+V)", L"Logs copied: paste them anywhere (Ctrl+V)")
                : TrW(L"Copie impossible", L"Could not copy"));
}

// fil à part : télécharge la DLL si elle manque, lit la version en ligne et propose la mise à jour si différente.
// manual = lancé par le bouton (affiche un message même quand tout va bien).
void CheckUpdate(bool manual = false)
{
    if (g_checking.exchange(true))
        return;
    std::thread([manual] {
        // DLL absente (cache ET à côté de l'exe) : on la télécharge
        if (!Exists(CacheDll()) && !Exists(Folder() + L"sodium_lite.dll"))
        {
            if (manual)
                SetUpMsg(TrW(L"Téléchargement de la DLL...", L"Downloading the DLL..."));
            if (Download(DLL_URL, CacheDll()))
            {
                const std::string t = LatestTag();
                WriteVer(t.empty() ? std::string("?") : t);
                if (manual)
                    SetUpMsg(TrW(L"DLL téléchargée", L"DLL downloaded"));
            }
            else if (manual)
                SetUpMsg(TrW(L"Téléchargement impossible (connexion ? dépôt ?)", L"Download failed (connection? repo?)"));
        }
        const Publication pub = Derniere();
        const std::string online = pub.tag;
        if (online.empty())
        {
            if (manual)
                SetUpMsg(TrW(L"Impossible de vérifier (connexion ? dépôt ?)", L"Could not check (connection? repo?)"));
            g_checking = false;
            return;
        }
        const std::string have = ReadVer();
        bool newer;
        {
            std::lock_guard<std::mutex> lk(g_upMx);
            g_newTag = online, g_haveTag = have;
            g_dllAJour = !Exists(CacheDll()) || have == online;
            // l'injecteur : seulement si la version en ligne est plus grande, et que ce n'est pas déjà ce fichier
            g_exeSha = pub.sha;
            g_exeAJour = pub.sha.empty() || !PlusRecent(online, INJECTEUR_VERSION) || Sha256(SelfPath()) == pub.sha;
            newer = !g_dllAJour || !g_exeAJour;
            g_updateReady = newer;
        }
        if (manual && !newer)
            SetUpMsg(std::wstring(TrW(L"À jour", L"Up to date")) + L" (" + std::wstring(online.begin(), online.end()) + L")");
        g_checking = false;
    }).detach();
}
// remplace cet exe par celui de GitHub. Un exe ouvert ne peut pas être effacé mais peut être renommé : il devient « .old », effacé au
// prochain démarrage. Rien ne change si le fichier reçu n'a pas l'empreinte annoncée par GitHub.
bool RemplaceExe(const std::wstring &moi, const std::wstring &nouveau, const std::string &sha)
{
    const std::wstring vieux = moi + L".old";
    if (sha.empty() || Sha256(nouveau) != sha)
        return DeleteFileW(nouveau.c_str()), false;
    DeleteFileW(vieux.c_str());
    if (!MoveFileExW(moi.c_str(), vieux.c_str(), MOVEFILE_REPLACE_EXISTING))
        return DeleteFileW(nouveau.c_str()), false;
    if (MoveFileExW(nouveau.c_str(), moi.c_str(), 0))
        return true;
    MoveFileExW(vieux.c_str(), moi.c_str(), 0); // on remet l'ancien
    DeleteFileW(nouveau.c_str());
    return false;
}
// bouton « Installer » du bandeau : la DLL, puis l'injecteur
void MetsAJour()
{
    if (g_updating.exchange(true))
        return;
    std::thread([] {
        std::string tag, sha;
        bool dll, exe;
        {
            std::lock_guard<std::mutex> lk(g_upMx);
            tag = g_newTag, sha = g_exeSha, dll = !g_dllAJour, exe = !g_exeAJour;
        }
        if (dll && Download(DLL_URL, CacheDll()))
            WriteVer(tag), dll = false;
        bool relance = false;
        if (exe && !dll)
        {
            const std::wstring moi = SelfPath(), nouveau = moi + L".new";
            if (Download(EXE_URL, nouveau) && RemplaceExe(moi, nouveau, sha))
                exe = false, relance = true;
        }
        {
            std::lock_guard<std::mutex> lk(g_upMx);
            g_haveTag = tag, g_dllAJour = !dll, g_exeAJour = !exe, g_updateReady = dll || exe;
        }
        if (dll || exe)
            SetUpMsg(TrW(L"Mise à jour impossible (connexion ? dossier protégé ?)", L"Update failed (connection? protected folder?)"));
        else
            SetUpMsg(TrW(L"Mise à jour installée", L"Update installed"));
        g_updating = false;
        g_relance = relance;
    }).detach();
}
std::atomic<bool> g_doneOnce{false};
Game g_game;
ULONGLONG g_gameSeen = 0, g_lastTry = 0, g_wantT = 0;

// touche du menu choisie dans Sodium Lite (config.json ; L par défaut)
std::wstring ToucheMenu()
{
    const int vk = atoi(flatjson::Load(InfoDir() + L"\\config.json")["menu_key"].c_str());
    if (vk <= 0 || vk > 255)
        return L"L";
    UINT sc = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || (vk >= VK_LEFT && vk <= VK_DOWN))
        sc |= 0x100;
    wchar_t n[64] = L"";
    return GetKeyNameTextW((LONG)(sc << 16), n, 64) > 0 ? std::wstring(n) : std::wstring(L"L");
}

void SetStatus(const std::wstring &s, bool ok)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_status = s;
    g_statusOk = ok;
}

void Inject(Game game)
{
    // pas de vérification de version : la DLL cherche elle-même les fonctions du jeu et se retire si la version
    // n'est pas prise en charge (message dans le jeu)
    // la DLL est à côté de l'exe si tu l'y as mise ; sinon elle est téléchargée depuis GitHub dans %LOCALAPPDATA%\SodiumLite
    std::wstring dll = Folder() + L"sodium_lite.dll";
    if (!Exists(dll))
    {
        dll = CacheDll();
        if (!Exists(dll))
        {
            SetStatus(TrW(L"Téléchargement de la DLL depuis GitHub...", L"Downloading the DLL from GitHub..."), true);
            if (!Download(DLL_URL, dll))
                return SetStatus(TrW(L"Téléchargement de la DLL impossible (connexion ? dépôt ?)", L"Could not download the DLL (connection? repo?)"), false);
            std::string tag;
            {
                std::lock_guard<std::mutex> lk(g_upMx);
                tag = g_newTag;
            }
            WriteVer(tag.empty() ? std::string("?") : tag); // version installée (pour les mises à jour)
        }
    }
    { // le jeu charge une COPIE (dossier _run) : sodium_<version>.dll n'est jamais bloquée par le jeu, on peut la
      // remplacer pendant que Minecraft tourne, et chaque lancement prend la dernière version
        const std::wstring run = CacheDir() + L"\\_run\\"; // dans %APPDATA%\SodiumLite, plus à côté de l'exe
        CreateDirectoryW(run.c_str(), nullptr);
        GrantAppPackages(run);
        WIN32_FIND_DATAW fd; // anciennes copies : effacées si plus utilisées (une copie chargée par un jeu ouvert reste)
        HANDLE fh = FindFirstFileW((run + L"*.dll").c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE)
        {
            do
                DeleteFileW((run + fd.cFileName).c_str());
            while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
        const std::wstring name = dll.substr(dll.find_last_of(L"\\/") + 1);
        const std::wstring copy = run + name.substr(0, name.size() - 4) + L"_" + std::to_wstring(GetTickCount64()) + L".dll";
        if (CopyFileW(dll.c_str(), copy.c_str(), FALSE))
            dll = copy;
    }
    GrantAppPackages(dll);
    HANDLE h = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE,
                           game.pid);
    if (!h)
        return SetStatus(TrW(L"Impossible d'ouvrir Minecraft (erreur ", L"Could not open Minecraft (error ") + std::to_wstring(GetLastError()) + L")", false);
    const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void *remote = VirtualAllocEx(h, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = false;
    if (remote && WriteProcessMemory(h, remote, dll.c_str(), bytes, nullptr))
    {
        auto load = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
        if (HANDLE t = CreateRemoteThread(h, nullptr, 0, load, remote, 0, nullptr))
        {
            WaitForSingleObject(t, 15000);
            DWORD code = 0;
            GetExitCodeThread(t, &code);
            CloseHandle(t);
            ok = code != 0;
        }
    }
    if (remote)
        VirtualFreeEx(h, remote, 0, MEM_RELEASE);
    CloseHandle(h);
    if (!ok)
        return SetStatus(TrW(L"Échec de l'injection (antivirus ?)", L"Injection failed (antivirus?)"), false);
    g_injected = true; // LoadLibrary a réussi : la DLL est dans le jeu
    SetStatus(TrW(L"Injectée ! Touche pour ouvrir le menu dans le jeu : ", L"Injected! Key to open the menu in game: ") + ToucheMenu(), true);
    g_doneOnce = true;
}

void StartInject(const Game &g)
{
    if (g_busy.exchange(true))
        return;
    SetStatus(TrW(L"Injection...", L"Injecting..."), true);
    std::thread([g] {
        Inject(g);
        g_busy = false;
    }).detach();
}

// ---- version switcher (version.cpp) : la bonne version est-elle là ? relu toutes les 2 s
version::Paquet g_paquet;
bool g_dispo = true;          // la version choisie est prête à être lancée
ULONGLONG g_confirme = 0;     // 1er clic sur « Installer » (0 = pas encore)
void RegardeVersion(bool vite = false)
{
    static ULONGLONG next = 0;
    if (!vite && GetTickCount64() < next)
        return;
    next = GetTickCount64() + 2000;
    g_paquet = version::Actuel();
    g_dispo = g_paquet.ver == g_choix || !ExeFor(g_choix).empty();
}
// toutes les versions : celles de Microsoft, plus les prises en charge et l'installée (sans Internet) ; la plus récente d'abord
std::vector<std::wstring> Versions()
{
    std::vector<std::wstring> l;
    auto met = [&](const std::wstring &v) {
        if (!v.empty() && std::find(l.begin(), l.end(), v) == l.end())
            l.push_back(v);
    };
    for (const gdk::Build &b : gdk::Builds())
        met(b.ver);
    for (const wchar_t *v : VERSIONS)
        met(v);
    met(g_paquet.ver), met(g_choix);
    std::sort(l.begin(), l.end(), [](const std::wstring &a, const std::wstring &b) { return PlusRecent(U8(a), U8(b)); });
    return l;
}

void Launch()
{
    std::wstring ver;
    {
        std::lock_guard<std::mutex> lk(g_infoMx);
        ver = g_choix;
    }
    const std::wstring exe = ExeFor(ver);
    if (!exe.empty())
    {
        const std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));
        ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    }
    else if (g_paquet.officiel && g_paquet.ver == ver && !g_paquet.exe.empty())
        version::Lancer(g_paquet.exe);
    else
        ShellExecuteW(nullptr, L"open", L"minecraft:", nullptr, nullptr, SW_SHOWNORMAL);
    SetStatus(TrW(L"Lancement de Minecraft ", L"Launching Minecraft ") + ver + L"...", true);
}

// toutes les demi-secondes : le jeu est-il là ? après le clic, injection 4 s après son apparition
void Watch()
{
    static ULONGLONG next = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < next)
        return;
    next = now + 500;
    const Game g = FindGame();
    if (g.pid != g_game.pid)
        g_gameSeen = g.pid ? now : 0;
    g_game = g;
    if (!g.pid)
    {
        g_injected = false;
        if (g_want && now - g_wantT > 120000)
        { // le jeu ne s'est pas lancé en 2 min : on n'attend plus
            g_want = false;
            SetStatus(TrW(L"Minecraft ne s'est pas lancé", L"Minecraft did not start"), false);
            return;
        }
        if (!g_busy && !g_want)
            SetStatus(TrW(L"En attente de Minecraft...", L"Waiting for Minecraft..."), false);
        return;
    }
    g_injected = Injected(g.pid);
    if (g_injected)
    {
        g_want = false;
        if (!g_busy)
            SetStatus(TrW(L"Sodium est dans le jeu, touche du menu : ", L"Sodium is in the game, menu key: ") + ToucheMenu(), true);
        return;
    }
    if (g.ver != g_choix && Supportee(g.ver)) // le jeu lancé est une autre version prise en charge : on la choisit toute seule
        Choisit(g.ver);
    bool waiting;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        waiting = g_status.empty() || g_status == L"En attente de Minecraft..." || g_status == L"Waiting for Minecraft..." ||
                  g_status.find(L" : choisis cette version") != std::wstring::npos || g_status.find(L": select that version") != std::wstring::npos;
    }
    if (waiting && !g_want && !g_busy) // (un message d'erreur reste affiché)
        SetStatus(TrW(L"Minecraft est lancé : clique sur « Injecter Sodium »", L"Minecraft is running: click « Inject Sodium »"), false);
    if (g_want && !g_busy && now - g_gameSeen > 4000 && now - g_lastTry > 20000)
    {
        g_lastTry = now;
        g_want = false; // un essai par clic (en cas d'échec, le bouton redevient cliquable)
        StartInject(g);
    }
}

// ---------------------------------------------------------------- fenêtre (DirectX 11 + ImGui)
ID3D11Device *g_dev = nullptr;
ID3D11DeviceContext *g_ctx = nullptr;
IDXGISwapChain *g_swap = nullptr;
ID3D11RenderTargetView *g_rtv = nullptr;
const int WW = 500, WH = 486;

void MakeRT()
{
    ID3D11Texture2D *b = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&b))) && b)
    {
        g_dev->CreateRenderTargetView(b, nullptr, &g_rtv);
        b->Release();
    }
}

bool MakeDevice(HWND h)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = h;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, lv, 2, D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, lv, 2, D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr))
        return false;
    MakeRT();
    return true;
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(h, m, wp, lp))
        return 1;
    switch (m)
    {
    case WM_NCHITTEST:
    { // glisser la fenêtre par le haut (hors des boutons EN / FR, réduire et fermer, en haut à droite)
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &p);
        if (p.y < 80 && p.x < WW - 150)
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_CLOSE:
        if (version::g_job == version::SAUVEGARDE || version::g_job == version::INSTALLE)
            return 0; // pas au milieu d'une installation
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

ImU32 Col(int r, int g, int b, int a = 255) { return IM_COL32(r, g, b, a); }

// ---------------------------------------------------------------- couleurs du thème choisi dans Sodium (settings.json)
std::vector<ImU32> g_stops = {IM_COL32(232, 44, 64, 255), IM_COL32(250, 196, 44, 255)};
ImFont *F_BIG = nullptr, *F_BOLD = nullptr, *F_REG = nullptr, *F_SMALL = nullptr;

void LoadTheme()
{ // "theme_colors": "000046 2828FF " (COLORREF en hexadécimal : 0xBBGGRR)
    FILE *f = _wfopen((Known(FOLDERID_RoamingAppData) + L"\\Sodium\\settings.json").c_str(), L"rb");
    if (!f)
        return;
    std::string txt;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
        txt.append(buf, n);
    fclose(f);
    const size_t k = txt.find("\"theme_colors\"");
    if (k == std::string::npos)
        return;
    const size_t q0 = txt.find('"', txt.find(':', k)), q1 = q0 == std::string::npos ? q0 : txt.find('"', q0 + 1);
    if (q1 == std::string::npos)
        return;
    std::vector<ImU32> st;
    const std::string v = txt.substr(q0 + 1, q1 - q0 - 1);
    for (size_t i = 0; i + 6 <= v.size();)
    {
        if (v[i] == ' ')
        {
            ++i;
            continue;
        }
        const unsigned long c = strtoul(v.substr(i, 6).c_str(), nullptr, 16);
        st.push_back(IM_COL32(c & 255, (c >> 8) & 255, (c >> 16) & 255, 255));
        i += 6;
    }
    if (st.size() >= 2)
        g_stops = st;
}

ImU32 StopAt(float t, int a = 255)
{
    t = std::max(0.f, std::min(1.f, t));
    const float f = t * (float)(g_stops.size() - 1);
    const int i = std::min((int)g_stops.size() - 2, (int)f);
    const float k = f - (float)i;
    const ImVec4 c0 = ImGui::ColorConvertU32ToFloat4(g_stops[(size_t)i]), c1 = ImGui::ColorConvertU32ToFloat4(g_stops[(size_t)i + 1]);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x + (c1.x - c0.x) * k, c0.y + (c1.y - c0.y) * k, c0.z + (c1.z - c0.z) * k, a / 255.f));
}

// dégradé du thème sur ce qui vient d'être dessiné (de x0 à x1), toutes ses couleurs
void Shade(ImDrawList *dl, int v0, float x0, float x1)
{
    for (int i = v0; i < dl->VtxBuffer.Size; ++i)
    {
        ImDrawVert &v = dl->VtxBuffer[i];
        const ImU32 c = StopAt((v.pos.x - x0) / std::max(1.f, x1 - x0));
        v.col = (c & 0x00FFFFFFu) | (v.col & 0xFF000000u);
    }
}

void GradStroke(ImDrawList *dl, ImVec2 a, ImVec2 b, float r, float th, int alpha = 255)
{
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32(255, 255, 255, alpha), r, 0, th);
    Shade(dl, v0, a.x, b.x);
}

// animations : une valeur par identifiant, qui rejoint sa cible doucement
float Anim(ImGuiID id, float target, float speed = 12.f)
{
    ImGuiStorage *st = ImGui::GetStateStorage();
    float v = st->GetFloat(id, target);
    v += (target - v) * std::min(1.f, ImGui::GetIO().DeltaTime * speed);
    st->SetFloat(id, v);
    return v;
}

void TextAt(ImDrawList *dl, ImFont *f, ImVec2 p, ImU32 c, const char *t, float size = 0.f)
{
    dl->AddText(f, size > 0.f ? size : f->FontSize, p, c, t);
}
ImVec2 TextSize(ImFont *f, const char *t) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0.f, t); }

bool Button(const char *id, const char *label, ImVec2 p, ImVec2 size, bool primary, bool enabled = true)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(p);
    const bool click = ImGui::InvisibleButton(id, size) && enabled;
    const bool hov = ImGui::IsItemHovered() && enabled;
    const float h = Anim(ImGui::GetItemID(), hov ? 1.f : 0.f), down = ImGui::IsItemActive() && enabled ? 1.f : 0.f;
    const ImVec2 q(p.x + size.x, p.y + size.y);
    const float r = size.y * 0.5f;
    if (primary && enabled)
    {
        for (int k = 4; k >= 1; --k) // lueur
        {
            const int v0 = dl->VtxBuffer.Size;
            dl->AddRectFilled(ImVec2(p.x - k * 3, p.y - k * 3 + 4), ImVec2(q.x + k * 3, q.y + k * 3 + 4), IM_COL32(255, 255, 255, (int)((10 + 14 * h) / k)), r + k * 3);
            Shade(dl, v0, p.x, q.x);
        }
        const int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(ImVec2(p.x, p.y + down), ImVec2(q.x, q.y + down), IM_COL32(255, 255, 255, (int)(215 + 40 * h)), r);
        Shade(dl, v0, p.x, q.x);
        dl->AddRectFilled(ImVec2(p.x + 2, p.y + 2 + down), ImVec2(q.x - 2, p.y + size.y * 0.45f + down), IM_COL32(255, 255, 255, (int)(26 + 20 * h)), r - 2,
                          ImDrawFlags_RoundCornersTop); // reflet
    }
    else
    {
        dl->AddRectFilled(p, q, IM_COL32(255, 255, 255, (int)(10 + 14 * h)), r);
        GradStroke(dl, p, q, r, 1.2f, enabled ? (int)(140 + 100 * h) : 60);
    }
    const ImVec2 ts = TextSize(F_BOLD, label);
    TextAt(dl, F_BOLD, ImVec2((p.x + q.x - ts.x) * 0.5f, (p.y + q.y - ts.y) * 0.5f + down), primary && enabled ? Col(16, 10, 12) : enabled ? Col(236, 236, 244) : Col(110, 110, 125), label);
    return click;
}

bool Switch(const char *id, const char *label, const char *sub, bool *v, ImVec2 p, float w)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(p);
    const float h = 44.f;
    const bool click = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (click)
        *v = !*v;
    const bool hov = ImGui::IsItemHovered();
    const float t = Anim(ImGui::GetItemID(), *v ? 1.f : 0.f, 16.f), hv = Anim(ImGui::GetItemID() + 1, hov ? 1.f : 0.f);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, (int)(8 + 8 * hv)), 12.f);
    TextAt(dl, F_REG, ImVec2(p.x + 14, p.y + 5), Col(236, 236, 244), label);
    TextAt(dl, F_SMALL, ImVec2(p.x + 14, p.y + 24), Col(130, 130, 148), sub);
    const float sw = 42, sh = 22;
    const ImVec2 s0(p.x + w - sw - 14, p.y + (h - sh) * 0.5f), s1(s0.x + sw, s0.y + sh);
    dl->AddRectFilled(s0, s1, IM_COL32(255, 255, 255, 30), sh * 0.5f);
    if (t > 0.01f)
    {
        const int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(s0, s1, IM_COL32(255, 255, 255, (int)(255 * t)), sh * 0.5f);
        Shade(dl, v0, s0.x, s1.x);
    }
    dl->AddCircleFilled(ImVec2(s0.x + sh * 0.5f + (sw - sh) * t, s0.y + sh * 0.5f), sh * 0.5f - 3.f, IM_COL32(250, 250, 255, 255), 24);
    return click;
}

void Frame(HWND hwnd)
{
    const float W = (float)WW, H = (float)WH, time = (float)ImGui::GetTime();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(W, H));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##inj", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float R = 18.f;

    // ---- fond : sombre, avec deux halos aux couleurs du thème qui dérivent lentement
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), Col(11, 11, 16), R);
    dl->PushClipRect(ImVec2(0, 0), ImVec2(W, H), true);
    for (int b = 0; b < 2; ++b)
    {
        const float cx = W * (b ? 0.85f : 0.12f) + std::sin(time * 0.35f + b * 2.f) * 40.f, cy = H * (b ? 0.95f : 0.08f) + std::cos(time * 0.3f + b) * 25.f;
        for (int k = 40; k >= 1; --k) // beaucoup de cercles très légers : halo doux, sans anneaux
            dl->AddCircleFilled(ImVec2(cx, cy), 5.5f * k, StopAt(b ? 1.f : 0.f, 3), 64);
    }
    dl->PopClipRect();
    GradStroke(dl, ImVec2(1.5f, 1.5f), ImVec2(W - 1.5f, H - 1.5f), R - 1.5f, 1.8f, 230); // un peu à l'intérieur : jamais coupé par la forme

    // ---- en-tête
    {
        const int v0 = dl->VtxBuffer.Size;
        TextAt(dl, F_BIG, ImVec2(28, 22), IM_COL32_WHITE, "SODIUM");
        const ImVec2 bs = TextSize(F_BIG, "SODIUM");
        Shade(dl, v0, 28, 28 + bs.x);
        TextAt(dl, F_SMALL, ImVec2(34 + bs.x, 22 + bs.y - 20), Col(150, 150, 168), "lite"); // « lite » en petit à côté
        TextAt(dl, F_SMALL, ImVec2(30, 22 + bs.y), Col(130, 130, 148), Tr("INJECTEUR", "INJECTOR"));
        // langue : pilule EN / FR à gauche des boutons
        {
            const ImVec2 l0(W - 30 - 34 - 14 - 58, 34 - 14), l1(l0.x + 46, 34 + 14);
            ImGui::SetCursorScreenPos(l0);
            if (ImGui::InvisibleButton("##lang", ImVec2(l1.x - l0.x, l1.y - l0.y)))
            {
                g_en = !g_en;
                Save();
                SetStatus(L"", false); // l'état est réécrit dans la nouvelle langue
                version::SetEnglish(g_en), version::Oublie();
            }
            const float hv = Anim(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.f : 0.f);
            dl->AddRectFilled(l0, l1, IM_COL32(255, 255, 255, (int)(12 + 14 * hv)), 14);
            GradStroke(dl, l0, l1, 14, 1.2f, (int)(120 + 100 * hv));
            const char *lt = g_en ? "EN" : "FR";
            const ImVec2 ts = TextSize(F_BOLD, lt);
            TextAt(dl, F_BOLD, ImVec2((l0.x + l1.x - ts.x) * 0.5f, (l0.y + l1.y - ts.y) * 0.5f), Col(236, 236, 244), lt);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Tr("Langue : Français (clic = English)", "Language: English (click = Français)"));
        }
        // fermer / réduire
        const char *ids[2] = {"##min", "##close"};
        for (int i = 0; i < 2; ++i)
        {
            const ImVec2 c(W - 30 - i * 0.f - (1 - i) * 34.f, 34);
            ImGui::SetCursorScreenPos(ImVec2(c.x - 14, c.y - 14));
            if (ImGui::InvisibleButton(ids[i], ImVec2(28, 28)))
            {
                if (i)
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                else
                    ShowWindow(hwnd, SW_MINIMIZE);
            }
            const float hv = Anim(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.f : 0.f);
            dl->AddCircleFilled(c, 14, IM_COL32(255, 255, 255, (int)(18 * hv)), 24);
            const ImU32 xc = i && hv > 0.5f ? Col(255, 95, 95) : Col(150, 150, 165);
            if (i)
            {
                dl->AddLine(ImVec2(c.x - 5, c.y - 5), ImVec2(c.x + 5, c.y + 5), xc, 1.6f);
                dl->AddLine(ImVec2(c.x + 5, c.y - 5), ImVec2(c.x - 5, c.y + 5), xc, 1.6f);
            }
            else
                dl->AddLine(ImVec2(c.x - 5, c.y), ImVec2(c.x + 5, c.y), xc, 1.6f);
        }
    }

    // ---- version : celle choisie ; un clic ouvre la liste de toutes les versions
    float y = 92;
    TextAt(dl, F_SMALL, ImVec2(28, y), Col(130, 130, 148), Tr("VERSION DE MINECRAFT", "MINECRAFT VERSION"));
    y += 22;
    static bool ouverte = false; // la liste
    static double ouverteA = 0;
    const float listeY = y + 44;
    const bool libre = !version::g_job && !g_want && !g_busy;
    // « Supported » en vert, « Not supported yet » en gris, aligné à droite
    auto etiquette = [](ImDrawList *d, const std::wstring &v, float droite, float cy) {
        const bool o = Supportee(v);
        const char *t = o ? Tr("Supportée", "Supported") : Tr("Pas encore supportée", "Not supported yet");
        const ImVec2 ts = TextSize(F_SMALL, t);
        const ImVec2 p(droite - ts.x - 18, cy - 11), q(droite, cy + 11);
        d->AddRectFilled(p, q, o ? Col(70, 215, 125, 34) : IM_COL32(255, 255, 255, 14), 11);
        TextAt(d, F_SMALL, ImVec2(p.x + 9, cy - ts.y * 0.5f), o ? Col(110, 230, 155) : Col(150, 150, 168), t);
        return p.x;
    };
    {
        const ImVec2 p(28, y), q(W - 28, y + 38);
        const float cy = y + 19;
        ImGui::SetCursorScreenPos(p);
        if (ImGui::InvisibleButton("##ver", ImVec2(q.x - p.x, 38)) && libre)
            ouverte = !ouverte, ouverteA = ImGui::GetTime();
        const float hv = Anim(ImGui::GetItemID(), ImGui::IsItemHovered() && libre ? 1.f : 0.f), o = Anim(ImGui::GetItemID() + 1, ouverte ? 1.f : 0.f, 16.f);
        int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(p, q, IM_COL32(255, 255, 255, (int)(40 + 14 * hv)), 12);
        Shade(dl, v0, p.x, q.x);
        GradStroke(dl, p, q, 12, 1.4f);
        const std::string n = U8(g_choix);
        v0 = dl->VtxBuffer.Size;
        TextAt(dl, F_BOLD, ImVec2(p.x + 16, cy - TextSize(F_BOLD, n.c_str()).y * 0.5f), IM_COL32_WHITE, n.c_str());
        Shade(dl, v0, p.x, q.x);
        etiquette(dl, g_choix, q.x - 38, cy);
        const ImVec2 c(q.x - 20, cy); // flèche : se retourne quand la liste est ouverte
        const float s1 = 3.f * (1.f - 2.f * o);
        const ImVec2 fl[3] = {ImVec2(c.x - 5, c.y - s1), ImVec2(c.x, c.y + s1), ImVec2(c.x + 5, c.y - s1)};
        dl->AddPolyline(fl, 3, libre ? Col(200, 200, 214) : Col(110, 110, 125), 0, 1.7f);
        y += 52;
    }
    if (!libre)
        ouverte = false;

    // ---- options
    if (Switch("##closeafter", Tr("Fermer après l'injection", "Close after injecting"), Tr("L'injecteur disparaît une fois Sodium dans le jeu", "The injector closes once Sodium is in the game"), &g_close, ImVec2(28, y), W - 56))
        Save();
    y += 60;

    // ---- bandeau de mise à jour : « Nouvelle version vX dispo » + bouton Installer
    {
        bool show;
        std::string tag;
        {
            std::lock_guard<std::mutex> lk(g_upMx);
            show = g_updateReady;
            tag = g_newTag;
        }
        if (show || g_updating)
        {
            const ImVec2 p(28, y), q(W - 28, y + 46);
            dl->AddRectFilled(p, q, Col(70, 150, 255, 28), 12);
            GradStroke(dl, p, q, 12, 1.4f, 180);
            const std::string txt = g_updating ? Tr("Mise à jour en cours...", "Updating...")
                                               : U8(TrW(L"Nouvelle version ", L"New version ")) + tag + U8(TrW(L" disponible", L" available"));
            TextAt(dl, F_BOLD, ImVec2(p.x + 16, (p.y + q.y) * 0.5f - 8), Col(236, 236, 244), txt.c_str());
            if (!g_updating)
            {
                const float bw = 110.f;
                if (Button("##upd", Tr("Installer", "Install"), ImVec2(q.x - bw - 10, p.y + 8), ImVec2(bw, 30), true, libre))
                    MetsAJour();
            }
            y += 56;
        }
    }

    // ---- état
    std::wstring st;
    bool ok;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        st = g_status;
        ok = g_statusOk;
    }
    const int job = version::g_job;
    const bool manque = !g_game.pid && !g_dispo; // la version choisie n'est pas installée
    const bool supportee = Supportee(g_choix);
    std::string s8 = U8(st);
    if (job)
    {
        ok = true;
        char b[96];
        if (job == version::TELECHARGE)
            snprintf(b, sizeof b, Tr("Serveurs de Microsoft : %.1f Mo/s", "Microsoft servers: %.1f MB/s"), (double)version::g_jobSpeed / 1048576.0), s8 = b;
        else
            s8 = job == version::SAUVEGARDE ? Tr("Copie de tes mondes avant de changer de version", "Copying your worlds before switching version")
                                            : Tr("Windows installe Minecraft, ne l'ouvre pas", "Windows is installing Minecraft, do not open it");
    }
    else if (const std::string e = version::Erreur(); !e.empty() && !g_game.pid)
        ok = false, s8 = e;
    else if (manque)
        ok = false, s8 = g_paquet.ver.empty() ? std::string(Tr("Pas installé : environ 2 Go à télécharger", "Not installed: about 2 GB to download"))
                                              : U8(g_paquet.ver) + Tr(" est installée : elle sera remplacée, mondes sauvegardés", " is installed: it will be replaced, worlds backed up");
    else if (!supportee && !g_game.pid && !g_want)
        ok = false, s8 = Tr("Sodium ne marche pas encore sur cette version : le jeu se lance sans", "Sodium does not work on this version yet: the game opens without it");
    {
        const ImVec2 p(28, y), q(W - 28, y + 52);
        dl->AddRectFilled(p, q, IM_COL32(255, 255, 255, 9), 14);
        dl->AddRect(p, q, IM_COL32(255, 255, 255, 18), 14);
        const ImVec2 dot(p.x + 22, (p.y + q.y) * 0.5f);
        const float pulse = 0.5f + 0.5f * std::sin(time * 4.f);
        const ImU32 dc = ok ? Col(70, 215, 125) : g_game.pid ? StopAt(0.5f) : Col(150, 150, 165);
        dl->AddCircleFilled(dot, 5.f + 6.f * pulse, (dc & 0x00FFFFFFu) | ((ImU32)(60 * (1.f - pulse)) << 24), 24);
        dl->AddCircleFilled(dot, 5.f, dc, 24);
        std::string top = g_game.pid ? "Minecraft " + U8(g_game.ver.empty() ? L"?" : g_game.ver) : std::string(Tr("Minecraft fermé", "Minecraft closed"));
        TextAt(dl, F_BOLD, ImVec2(p.x + 42, p.y + 8), Col(236, 236, 244), top.c_str());
        dl->PushClipRect(p, ImVec2(q.x - 10, q.y), true);
        TextAt(dl, F_SMALL, ImVec2(p.x + 42, p.y + 28), Col(150, 150, 168), s8.c_str());
        dl->PopClipRect();
        y += 66;
    }

    // ---- un seul bouton : lance Minecraft (si besoin) puis injecte dès qu'il est prêt
    {
        const bool injected = g_game.pid && g_injected;
        const bool wrong = false; // (plus de blocage par version : la DLL décide elle-même)
        // libellé du bouton pendant le téléchargement : « Téléchargement 42 % »
        static char dlLabel[48];
        if (g_dlActive)
        {
            const long long tot = g_dlTotal.load(), done = g_dlDone.load();
            const int pct = tot > 0 ? (int)(done * 100 / tot) : 0;
            snprintf(dlLabel, sizeof dlLabel, "%s %d %%", Tr("Téléchargement", "Downloading"), pct);
        }
        static char jobLabel[64];
        if (job == version::TELECHARGE)
            snprintf(jobLabel, sizeof jobLabel, Tr("Téléchargement %d %%  (clic = arrêter)", "Downloading %d %%  (click = stop)"), version::g_jobPermille / 10);
        else if (job)
            snprintf(jobLabel, sizeof jobLabel, "%s", job == version::SAUVEGARDE ? Tr("Sauvegarde des mondes...", "Backing up worlds...") : Tr("Installation...", "Installing..."));
        else
            snprintf(jobLabel, sizeof jobLabel, g_confirme ? Tr("Confirmer : installer %s", "Confirm: install %s") : Tr("Installer Minecraft %s", "Install Minecraft %s"), U8(g_choix).c_str());
        if (g_confirme && GetTickCount64() - g_confirme > 8000)
            g_confirme = 0;
        const char *label = job ? jobLabel : injected ? Tr("Sodium est dans le jeu", "Sodium is in the game")
                            : wrong ? Tr("Mauvaise version choisie", "Wrong version selected")
                            : g_dlActive ? dlLabel
                            : g_busy ? Tr("Injection...", "Injecting...")
                            : g_want ? (g_game.pid ? Tr("Minecraft démarre...", "Minecraft is starting...") : Tr("Lancement de Minecraft...", "Launching Minecraft..."))
                            : g_game.pid ? Tr("Injecter Sodium", "Inject Sodium")
                            : manque ? jobLabel
                                         : Tr("Lancer Minecraft", "Launch Minecraft");
        const bool canClick = job ? job == version::TELECHARGE : !injected && !wrong && !g_busy && !g_want && !g_dlActive;
        const bool clic = Button("##go", label, ImVec2(28, y), ImVec2(W - 56, 48), !injected && !wrong, canClick);
        const bool suite = version::g_fini.exchange(false); // vient d'être installée : on la lance
        if (suite)
            RegardeVersion(true);
        if (clic && job)
            version::Cancel();
        else if (clic && manque && !g_want && !g_busy)
        { // deux clics : ça remplace le Minecraft installé
            if (!g_confirme)
                g_confirme = GetTickCount64();
            else
                g_confirme = 0, version::SetEnglish(g_en), version::Installer(g_choix);
        }
        else if (clic || (suite && g_dispo && !g_game.pid && !g_want && !g_dlActive))
        {
            version::Oublie();
            const bool sans = !supportee && !g_game.pid; // version pas prise en charge : on ouvre juste le jeu
            auto go = [] { // DLL prête : on lance / injecte
                if (!g_game.pid)
                {
                    g_gameSeen = 0;
                    Launch();
                }
                else
                    g_gameSeen = std::min<ULONGLONG>(g_gameSeen, GetTickCount64() - 3500); // déjà lancé : quasi tout de suite
                g_lastTry = 0;
                g_wantT = GetTickCount64();
                g_want = true;
            };
            // la DLL doit être là AVANT de lancer Minecraft : si elle manque, on la télécharge ; échec = erreur, pas de lancement
            if (sans)
                Launch();
            else if (DllPresent())
                go();
            else if (!g_dlActive.exchange(true))
                std::thread([go] {
                    SetStatus(TrW(L"Téléchargement de la DLL depuis GitHub...", L"Downloading the DLL from GitHub..."), true);
                    if (Download(DLL_URL, CacheDll()))
                    {
                        const std::string t = LatestTag();
                        WriteVer(t.empty() ? std::string("?") : t);
                        g_dlActive = false;
                        go(); // DLL en place : on lance Minecraft
                    }
                    else
                    {
                        g_dlActive = false;
                        SetStatus(TrW(L"DLL introuvable : Minecraft non lancé (connexion ? dépôt ?)",
                                      L"DLL not found: Minecraft not launched (connection? repo?)"),
                                  false);
                    }
                }).detach();
        }
    }
    y += 60;
    { // ---- bouton « Rechercher des mises à jour » (sous le bouton principal) + petit message passager
        std::wstring msg;
        {
            std::lock_guard<std::mutex> lk(g_upMx);
            if (!g_upMsg.empty() && GetTickCount64() - g_upMsgAt < 5000)
                msg = g_upMsg;
        }
        const bool busy = g_checking || g_updating;
        const float bw1 = (W - 56 - 10) * 0.62f, bw2 = W - 56 - 10 - bw1; // « mises à jour » | « copier les logs »
        if (Button("##check", busy ? Tr("Vérification...", "Checking...") : Tr("Rechercher des mises à jour", "Check for updates"),
                   ImVec2(28, y), ImVec2(bw1, 34), false, !busy))
            CheckUpdate(true);
        if (Button("##logs", Tr("Copier les logs", "Copy logs"), ImVec2(28 + bw1 + 10, y), ImVec2(bw2, 34), false, true))
            CopyLogs();
        y += 40;
        static std::string touche;
        static ULONGLONG toucheA = 0;
        if (touche.empty() || GetTickCount64() - toucheA > 3000)
            touche = U8(ToucheMenu()), toucheA = GetTickCount64();
        const std::string aide = std::string(Tr("Touche du menu de Sodium dans le jeu : ", "Sodium menu key in game: ")) + touche;
        const char *hint = aide.c_str();
        if (!msg.empty())
        {
            const std::string m = U8(msg);
            TextAt(dl, F_SMALL, ImVec2((W - TextSize(F_SMALL, m.c_str()).x) * 0.5f, y), Col(150, 150, 168), m.c_str());
        }
        else
        {
            const ImVec2 ts = TextSize(F_SMALL, hint);
            TextAt(dl, F_SMALL, ImVec2((W - ts.x) * 0.5f, y), Col(105, 105, 122), hint);
        }
    }
    ImGui::End();

    // ---- liste des versions, par-dessus le reste
    const float k = Anim(ImHashStr("##liste"), ouverte ? 1.f : 0.f, 18.f);
    if (!ouverte)
        return;
    static std::vector<std::wstring> liste;
    static double lue = -1, lueA = 0;
    if (lue != ouverteA || ImGui::GetTime() - lueA > 1.0)
        liste = Versions(), lue = ouverteA, lueA = ImGui::GetTime();
    const float haut = std::min(H - 20.f - listeY, 12.f + 40.f * (float)liste.size());
    const ImVec2 a(28, listeY), b(W - 28, listeY + haut);
    ImGui::SetNextWindowPos(a), ImGui::SetNextWindowSize(ImVec2(b.x - a.x, haut));
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 6)), ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8.f), ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, 0);
    ImGui::Begin("##liste", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList *l = ImGui::GetWindowDrawList();
    l->PushClipRect(a, b);
    l->AddRectFilled(a, b, Col(20, 20, 28, (int)(255 * std::min(1.f, 0.6f + k))), 12);
    GradStroke(l, ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), 11, 1.2f, 150);
    l->PopClipRect();
    const float w = ImGui::GetContentRegionAvail().x;
    for (const std::wstring &v : liste)
    {
        const std::string n = U8(v);
        const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + w, p.y + 40);
        const bool clic = ImGui::InvisibleButton(n.c_str(), ImVec2(w, 40));
        const bool sel = v == g_choix;
        const float hv = Anim(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.f : 0.f);
        if (!ImGui::IsRectVisible(p, q))
            continue;
        l->AddRectFilled(ImVec2(p.x, p.y + 1), ImVec2(q.x, q.y - 1), IM_COL32(255, 255, 255, (int)((sel ? 20 : 0) + 16 * hv)), 9);
        const float cy = p.y + 20;
        const int v0 = l->VtxBuffer.Size;
        const ImVec2 ts = TextSize(F_BOLD, n.c_str());
        TextAt(l, F_BOLD, ImVec2(p.x + 12, cy - ts.y * 0.5f), sel ? IM_COL32_WHITE : Supportee(v) ? Col(236, 236, 244) : Col(170, 170, 185), n.c_str());
        if (sel)
            Shade(l, v0, a.x, b.x);
        if (v == g_paquet.ver)
            TextAt(l, F_SMALL, ImVec2(p.x + 22 + ts.x, cy - 7), Col(130, 130, 148), Tr("installée", "installed"));
        etiquette(l, v, q.x - 10, cy);
        if (clic)
        {
            g_confirme = 0, version::Oublie();
            Choisit(v), RegardeVersion(true);
            ouverte = false;
        }
    }
    if ((ImGui::IsMouseClicked(0) && !ImGui::IsMouseHoveringRect(ImVec2(28, listeY - 46), b, false)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        ouverte = false;
    ImGui::End();
    ImGui::PopStyleColor(), ImGui::PopStyleVar(3);
}
} // namespace

int WINAPI WinMain(HINSTANCE hi, HINSTANCE, LPSTR, int)
{
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\SodiumLiteInjector");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (HWND w = FindWindowW(L"SodiumLiteInjector", nullptr))
            SetForegroundWindow(w);
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::thread([] { // l'exe d'avant une mise à jour (encore ouvert quelques instants)
        const std::wstring vieux = SelfPath() + L".old";
        for (int i = 0; i < 20 && Exists(vieux) && !DeleteFileW(vieux.c_str()); ++i)
            Sleep(500);
    }).detach();
    Load(); // injector.json (chemin de cet exe compris : l'auto destruct de la DLL le lit)
    version::SetEnglish(g_en), version::Start(); // liste des versions de Minecraft
    CheckUpdate(); // vérifie s'il y a une nouvelle version sur GitHub
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = Proc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.lpszClassName = L"SodiumLiteInjector";
    RegisterClassExW(&wc);
    const int x = (GetSystemMetrics(SM_CXSCREEN) - WW) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - WH) / 2;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Sodium Lite", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, x, y, WW, WH, nullptr, nullptr, hi, nullptr);
    if (!hwnd || !MakeDevice(hwnd))
        return 1;
    // coins : la fenêtre a exactement la forme du rectangle arrondi dessiné (rayon 18) ; Windows 11 n'ajoute ni ses
    // propres coins (rayon 8, qui laissaient voir les angles) ni sa bordure de couleur
    DWORD noRound = 1; // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(hwnd, 33, &noRound, sizeof(noRound));
    COLORREF noBorder = 0xFFFFFFFE; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(hwnd, 34, &noBorder, sizeof(noBorder));
    SetWindowRgn(hwnd, CreateRoundRectRgn(0, 0, WW + 1, WH + 1, 36, 36), FALSE);
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigDebugHighlightIdConflicts = false;
    {
        wchar_t win[MAX_PATH];
        GetWindowsDirectoryW(win, MAX_PATH);
        const std::wstring dir = std::wstring(win) + L"\\Fonts\\";
        static const ImWchar ranges[] = {0x0020, 0x017F, 0x2000, 0x206F, 0};
        auto add = [&](const wchar_t *file, float px) -> ImFont * {
            if (!Exists(dir + file))
                return nullptr;
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            return io.Fonts->AddFontFromFileTTF(U8(dir + file).c_str(), px, &cfg, ranges);
        };
        F_REG = add(L"segoeui.ttf", 16.f);
        F_BOLD = add(L"segoeuib.ttf", 16.f);
        F_SMALL = add(L"segoeui.ttf", 13.f);
        F_BIG = add(L"segoeuib.ttf", 34.f);
        ImFont *def = io.Fonts->AddFontDefault();
        for (ImFont **f : {&F_REG, &F_BOLD, &F_SMALL, &F_BIG})
            if (!*f)
                *f = def;
        io.FontDefault = F_REG;
    }
    LoadTheme();
    ImGuiStyle &st = ImGui::GetStyle();
    st.FrameRounding = 8.f;
    st.PopupRounding = 8.f;
    st.FramePadding = ImVec2(10, 7);
    st.Colors[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.06f);
    st.Colors[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.10f);
    st.Colors[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.14f);
    st.Colors[ImGuiCol_PopupBg] = ImVec4(0.08f, 0.08f, 0.11f, 0.98f);
    st.Colors[ImGuiCol_Header] = ImVec4(0.91f, 0.17f, 0.25f, 0.35f);
    st.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.91f, 0.17f, 0.25f, 0.45f);
    st.Colors[ImGuiCol_CheckMark] = ImVec4(0.98f, 0.77f, 0.17f, 1);
    st.Colors[ImGuiCol_Button] = ImVec4(1, 1, 1, 0.06f);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG m;
    for (;;)
    {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
        {
            if (m.message == WM_QUIT)
                return 0;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Watch();
        RegardeVersion();
        if (g_relance.exchange(false))
        { // le nouvel injecteur est à notre place : on lui laisse la main
            if (single)
                CloseHandle(single), single = nullptr;
            const std::wstring moi = SelfPath();
            STARTUPINFOW si{};
            si.cb = sizeof si;
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(moi.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
            {
                CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
                DestroyWindow(hwnd);
                continue;
            }
        }
        if (g_close && g_doneOnce && !g_busy)
        {
            Sleep(800);
            DestroyWindow(hwnd);
            continue;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        Frame(hwnd);
        ImGui::Render();
        const float clear[4] = {11 / 255.f, 11 / 255.f, 16 / 255.f, 1}; // = couleur du fond
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
        if (GetForegroundWindow() != hwnd)
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE); // en arrière-plan : moins d'images
    }
}
