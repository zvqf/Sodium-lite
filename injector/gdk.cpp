// injector/gdk.cpp - liste des versions officielles + téléchargement des paquets (voir gdk.h)
#include "gdk.h"
#include <windows.h>
#include <winhttp.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4 // (Windows 8.1+ ; absent de vieux en-têtes MinGW)
#endif

namespace gdk
{
namespace
{
const wchar_t *LIST_URL = L"https://raw.githubusercontent.com/MinecraftBedrockArchiver/GdkLinks/master/urls.min.json";

std::mutex g_mx;
std::vector<Build> g_builds;
std::atomic<int> g_state{0};
std::atomic<bool> g_started{false};
std::atomic<bool> g_en{false}; // messages en anglais ?
const char *T(const char *fr, const char *en) { return g_en ? en : fr; }

std::wstring Wide(const std::string &s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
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
std::wstring SodiumLocal()
{
    const std::wstring d = Known(FOLDERID_LocalAppData) + L"\\SodiumLite";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

// lien accepté : seulement le réseau de Microsoft (assetsN.xboxlive.com), et un nom de paquet Minecraft « propre »
bool GoodUrl(const std::wstring &u, std::wstring &file)
{
    size_t p = u.find(L"://");
    if (p == std::wstring::npos || (u.compare(0, p, L"http") != 0 && u.compare(0, p, L"https") != 0))
        return false;
    const size_t h0 = p + 3, h1 = u.find(L'/', h0);
    if (h1 == std::wstring::npos)
        return false;
    const std::wstring host = u.substr(h0, h1 - h0);
    if (host.size() < 20 || host.compare(0, 6, L"assets") != 0 || host.compare(host.size() - 13, 13, L".xboxlive.com") != 0)
        return false;
    for (size_t i = 6; i < host.size() - 13; ++i)
        if (host[i] < L'0' || host[i] > L'9')
            return false;
    file = u.substr(u.find_last_of(L'/') + 1);
    if (file.rfind(L"Microsoft.MinecraftUWP_", 0) != 0 || file.size() < 30 || file.compare(file.size() - 7, 7, L".msixvc") != 0)
        return false;
    for (wchar_t c : file)
        if (!iswalnum(c) && c != L'.' && c != L'_' && c != L'-')
            return false;
    return true;
}
// « 1.26.63.1 » -> « 1.26.63 »
std::wstring Short(const std::wstring &v4)
{
    int a = 0, b = 0, c = 0;
    if (swscanf(v4.c_str(), L"%d.%d.%d", &a, &b, &c) != 3)
        return v4;
    if (c >= 1000) // (au cas où la liste passerait au format « 1.26.6301 »)
        c /= 100;
    return std::to_wstring(a) + L"." + std::to_wstring(b) + L"." + std::to_wstring(c);
}
// comparaison nombre par nombre (« 1.26.9.1 » < « 1.26.10.1 »)
bool Less(const std::wstring &x, const std::wstring &y)
{
    int a[4] = {}, b[4] = {};
    swscanf(x.c_str(), L"%d.%d.%d.%d", &a[0], &a[1], &a[2], &a[3]);
    swscanf(y.c_str(), L"%d.%d.%d.%d", &b[0], &b[1], &b[2], &b[3]);
    return std::lexicographical_compare(a, a + 4, b, b + 4);
}

// lit {"release": {"1.26.63.1": ["http://...", "http://..."], ...}, "preview": {...}} (seulement « release »)
bool Parse(const std::string &js, std::vector<Build> &out)
{
    out.clear();
    size_t i = js.find("\"release\"");
    if (i == std::string::npos || (i = js.find('{', i)) == std::string::npos)
        return false;
    auto str = [&](size_t &k, std::string &s) -> bool { // chaîne entre guillemets à partir de k (k sur le « " »)
        s.clear();
        for (++k; k < js.size() && js[k] != '"'; ++k)
        {
            if (js[k] == '\\' && k + 1 < js.size())
                ++k;
            s += js[k];
        }
        return k < js.size() && (++k, true);
    };
    size_t k = i + 1;
    while (k < js.size())
    {
        while (k < js.size() && (js[k] == ' ' || js[k] == '\n' || js[k] == '\r' || js[k] == '\t' || js[k] == ','))
            ++k;
        if (k >= js.size() || js[k] == '}')
            break; // fin de « release »
        std::string key;
        if (js[k] != '"' || !str(k, key))
            return false;
        k = js.find('[', k);
        if (k == std::string::npos)
            return false;
        Build b;
        b.ver4 = Wide(key), b.ver = Short(b.ver4);
        for (++k; k < js.size() && js[k] != ']';)
        {
            if (js[k] == '"')
            {
                std::string u;
                if (!str(k, u))
                    return false;
                std::wstring file;
                const std::wstring wu = Wide(u);
                if (GoodUrl(wu, file) && (b.file.empty() || b.file == file))
                    b.file = file, b.urls.push_back(wu);
            }
            else
                ++k;
        }
        ++k; // après « ] »
        if (!b.urls.empty())
            out.push_back(b);
    }
    std::sort(out.begin(), out.end(), [](const Build &a, const Build &b) { return Less(b.ver4, a.ver4); });
    return !out.empty();
}

// liens à essayer, dans l'ordre : d'abord en HTTPS (chiffré) si le serveur l'accepte, puis tels quels (HTTP).
// (Le paquet est de toute façon signé par Microsoft : Windows refuse de l'installer s'il a été modifié.)
std::vector<std::wstring> Urls(const Build &b)
{
    std::vector<std::wstring> v;
    for (const std::wstring &u : b.urls)
        if (u.rfind(L"http://", 0) == 0)
            v.push_back(L"https://" + u.substr(7));
    v.insert(v.end(), b.urls.begin(), b.urls.end());
    return v;
}

// une requête WinHTTP ouverte (session, connexion, requête), fermée toute seule
struct Http
{
    HINTERNET s = nullptr, c = nullptr, r = nullptr;
    ~Http()
    {
        if (r) WinHttpCloseHandle(r);
        if (c) WinHttpCloseHandle(c);
        if (s) WinHttpCloseHandle(s);
    }
    // envoie la requête ; renvoie le code HTTP (0 = erreur réseau)
    DWORD Open(const std::wstring &url, const wchar_t *verb, const std::wstring &headers = L"")
    {
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof uc;
        wchar_t host[256] = L"", path[2048] = L"";
        uc.lpszHostName = host, uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path, uc.dwUrlPathLength = 2048;
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc))
            return 0;
        s = WinHttpOpen(L"Sodium", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s) // (Windows trop ancien pour le proxy automatique)
            s = WinHttpOpen(L"Sodium", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s)
            return 0;
        WinHttpSetTimeouts(s, 15000, 15000, 30000, 60000);
        c = WinHttpConnect(s, host, uc.nPort, 0);
        if (!c)
            return 0;
        r = WinHttpOpenRequest(c, verb, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                               uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        if (!r || !WinHttpSendRequest(r, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(r, nullptr))
            return 0;
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        return code;
    }
    long long Length() // Content-Length (-1 = absent)
    {
        wchar_t b[32] = L"";
        DWORD sz = sizeof b;
        if (!WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, b, &sz, WINHTTP_NO_HEADER_INDEX))
            return -1;
        return _wtoi64(b);
    }
};

bool Get(const std::wstring &url, std::string &body, size_t maxBytes)
{
    Http h;
    if (h.Open(url, L"GET") != 200)
        return false;
    body.clear();
    char buf[16384];
    DWORD n = 0;
    while (WinHttpReadData(h.r, buf, sizeof buf, &n) && n)
    {
        body.append(buf, n);
        if (body.size() > maxBytes)
            return false;
    }
    return !body.empty();
}

std::string ReadAll(const std::wstring &path)
{
    std::string s;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return s;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    if (sz.QuadPart > 0 && sz.QuadPart < (8 << 20))
    {
        s.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ReadFile(f, &s[0], (DWORD)s.size(), &got, nullptr);
        s.resize(got);
    }
    CloseHandle(f);
    return s;
}
void WriteAll(const std::wstring &path, const std::string &s)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD w = 0;
    WriteFile(f, s.data(), (DWORD)s.size(), &w, nullptr);
    CloseHandle(f);
}
void Publish(std::vector<Build> &v)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_builds.swap(v);
    g_state = 1;
}
} // namespace

std::wstring PackagesDir() { return SodiumLocal() + L"\\Packages"; }
void SetEnglish(bool en) { g_en = en; }

void Start()
{
    if (g_started.exchange(true))
        return;
    std::thread([] {
        const std::wstring cache = SodiumLocal() + L"\\gdk_versions.json"; // dernière liste reçue (marche hors ligne)
        std::vector<Build> v;
        if (Parse(ReadAll(cache), v))
            Publish(v);
        std::string js;
        if (Get(LIST_URL, js, 4u << 20) && Parse(js, v))
        {
            WriteAll(cache, js);
            Publish(v);
        }
        else if (g_state != 1)
            g_state = 2;
    }).detach();
}
int State() { return g_state; }
std::vector<Build> Builds()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_builds;
}
bool Find(const std::wstring &ver, Build &out)
{
    std::lock_guard<std::mutex> lk(g_mx);
    for (const Build &b : g_builds) // (triées : la plus récente d'abord)
        if (b.ver == ver)
            return out = b, true;
    return false;
}

long long QuerySize(const Build &b)
{
    for (const std::wstring &u : Urls(b))
    {
        Http h;
        if (h.Open(u, L"HEAD") == 200)
        {
            const long long n = h.Length();
            if (n > 0)
                return n;
        }
    }
    return -1;
}

bool Download(const Build &b, const std::wstring &dest, const std::function<bool(unsigned long long, unsigned long long)> &progress, std::string &why)
{
    const std::wstring part = dest + L".part";
    CreateDirectoryW(PackagesDir().c_str(), nullptr);
    why = T("réseau", "network");
    for (const std::wstring &u : Urls(b)) // un serveur ne répond pas : on essaie le suivant
    {
        unsigned long long have = 0;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(part.c_str(), GetFileExInfoStandard, &fa))
            have = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        Http h;
        const DWORD code = h.Open(u, L"GET", have ? L"Range: bytes=" + std::to_wstring(have) + L"-" : std::wstring());
        if (code == 416 && have)
        { // « rien après cet octet » : le .part est peut-être déjà complet (coupé juste avant d'être renommé)
            const long long full = QuerySize(b);
            if (full > 0 && (unsigned long long)full == have && MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                why.clear();
                return true;
            }
            DeleteFileW(part.c_str()); // sinon il est abîmé : le lien suivant repart de zéro
            why = T("fichier partiel abîmé : réessaie", "damaged partial file: try again");
            continue;
        }
        if (code != 200 && code != 206)
        {
            why = code ? T("le serveur a répondu ", "the server answered ") + std::to_string(code)
                       : std::string(T("pas de connexion au serveur de Microsoft", "no connection to Microsoft's server"));
            continue;
        }
        if (code == 200)
            have = 0; // le serveur renvoie tout : on recommence le fichier
        const long long len = h.Length();
        const unsigned long long total = len > 0 ? have + (unsigned long long)len : 0;
        ULARGE_INTEGER freeB{};
        if (total && GetDiskFreeSpaceExW(PackagesDir().c_str(), &freeB, nullptr, nullptr) && freeB.QuadPart < (total - have) + (500ull << 20))
        {
            why = T("pas assez de place sur le disque", "not enough disk space");
            return false;
        }
        HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, have ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE)
        {
            why = T("impossible d'écrire dans %LOCALAPPDATA%\\SodiumLite\\Packages", "cannot write to %LOCALAPPDATA%\\SodiumLite\\Packages");
            return false;
        }
        if (have)
            SetFilePointer(f, 0, nullptr, FILE_END);
        std::vector<char> buf(1 << 20);
        unsigned long long done = have;
        bool ok = true, stop = false;
        DWORD n = 0;
        ULONGLONG lastCb = 0;
        while (true)
        {
            if (!WinHttpReadData(h.r, buf.data(), (DWORD)buf.size(), &n))
            {
                ok = false, why = T("connexion coupée (tu pourras reprendre)", "connection lost (you can resume)");
                break;
            }
            if (!n)
                break; // fini
            DWORD w = 0;
            if (!WriteFile(f, buf.data(), n, &w, nullptr) || w != n)
            {
                ok = false, why = T("erreur d'écriture sur le disque", "disk write error");
                break;
            }
            done += n;
            if (GetTickCount64() - lastCb > 100)
            {
                lastCb = GetTickCount64();
                if (!progress(done, total))
                {
                    ok = false, stop = true, why = T("annulé (tu pourras reprendre)", "cancelled (you can resume)");
                    break;
                }
            }
        }
        CloseHandle(f);
        progress(done, total);
        if (ok && total && done != total)
            ok = false, why = T("fichier incomplet (tu pourras reprendre)", "incomplete file (you can resume)");
        if (!ok)
            return false; // (le .part reste pour reprendre)
        (void)stop;
        if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            why = T("impossible de renommer le fichier téléchargé", "could not rename the downloaded file");
            return false;
        }
        why.clear();
        return true;
    }
    return false;
}
} // namespace gdk
