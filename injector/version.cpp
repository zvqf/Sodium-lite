// injector/version.cpp - avoir Minecraft 1.26.51 sans autre lanceur (repris de Sodium Legit Experimental v2 : officiel.cpp, jeu.cpp)
//   Télécharge le paquet officiel (gdk.cpp), sauvegarde les mondes, puis laisse Windows installer. Tout se passe dans un fil.
//   * Paquet : %LOCALAPPDATA%\SodiumLite\Packages (gardé : réinstaller ne retélécharge rien).
//   * Sauvegardes : %LOCALAPPDATA%\SodiumLite\Sauvegardes\<date>. Jamais effacées (l'auto destruct n'efface que %APPDATA%\SodiumLite).
//   * Si la sauvegarde rate, on s'arrête AVANT de toucher au Minecraft installé.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "version.h"
#include "gdk.h"
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace version
{
std::atomic<int> g_job{RIEN}, g_jobPermille{0};
std::atomic<long long> g_jobSpeed{0};
std::atomic<bool> g_fini{false};
namespace
{
const wchar_t *FAMILLE = L"Microsoft.MinecraftUWP_8wekyb3d8bbwe";
std::atomic<unsigned long long> g_jobDone{0}, g_jobTotal{0};
std::atomic<bool> g_jobCancel{false}, g_en{true};
std::mutex g_mx;
std::string g_erreur;

const char *Tr(const char *fr, const char *en) { return g_en ? en : fr; }
void Rate(const std::string &s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_erreur = s;
}
std::string U8(const std::wstring &w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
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
bool Exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::wstring DossierSauvegardes()
{
    const std::wstring d = Known(FOLDERID_LocalAppData) + L"\\SodiumLite";
    CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\Sauvegardes";
}
void DeleteTree(const std::wstring &dir)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            const std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..")
                continue;
            const std::wstring p = dir + L"\\" + n;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                DeleteTree(p);
            else
            {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
bool RunHidden(const std::wstring &cmd, std::string &out)
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end());
    cl.push_back(0);
    const BOOL started = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!started)
    {
        CloseHandle(rd);
        out = "powershell.exe ?";
        return false;
    }
    std::string raw;
    char buf[1024];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n)
        raw.append(buf, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 180000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    const int wn = MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), nullptr, 0); // console : page de code OEM
    std::wstring w((size_t)std::max(0, wn), L'\0');
    if (wn > 0)
        MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), &w[0], wn);
    out = U8(w);
    return code == 0;
}

// « \\?\ » : les packs ont parfois des chemins de plus de 260 lettres
std::wstring Long(const std::wstring &p) { return L"\\\\?\\" + p; }

struct Fichier
{
    std::wstring rel; // « \Users\123\... »
    unsigned long long taille = 0, date = 0;
    bool dossier = false;
};
// tout ce qu'il y a sous root ; false = un dossier n'a pas pu être lu (une sauvegarde ne doit rien oublier en silence)
bool Liste(const std::wstring &root, const std::wstring &rel, std::vector<Fichier> &out)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + rel + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    bool ok = true;
    do
    {
        const std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..")
            continue;
        Fichier f;
        f.rel = rel + L"\\" + n;
        f.dossier = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (f.dossier && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue; // lien vers ailleurs : pas suivi
        f.taille = f.dossier ? 0 : ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        f.date = f.dossier ? 0 : ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        out.push_back(f);
        if (f.dossier)
            ok = Liste(root, f.rel, out) && ok;
    } while (ok && FindNextFileW(h, &fd));
    if (ok && GetLastError() != ERROR_NO_MORE_FILES)
        ok = false;
    FindClose(h);
    return ok;
}
std::string LitPetit(const std::wstring &p)
{
    char b[64] = "";
    DWORD n = 0;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return {};
    ReadFile(f, b, 63, &n, nullptr);
    CloseHandle(f);
    return std::string(b, n);
}
DWORD CALLBACK Avance(LARGE_INTEGER, LARGE_INTEGER fait, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID avant)
{
    const unsigned long long total = g_jobTotal;
    g_jobPermille = (int)(1000.0 * (double)(*(unsigned long long *)avant + (unsigned long long)fait.QuadPart) / (double)std::max(1ull, total));
    return g_jobCancel ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}
void Travail(int job) { g_jobPermille = 0, g_jobDone = 0, g_jobTotal = 0, g_jobSpeed = 0, g_job = job; }
bool Annule() { return g_jobCancel; }

// texte entre apostrophes pour PowerShell (une apostrophe s'écrit '')
std::wstring PsQuote(const std::wstring &s)
{
    std::wstring q = L"'";
    for (wchar_t c : s)
        q += c, q += c == L'\'' ? L"'" : L"";
    return q + L"'";
}
// script PowerShell passé en base64 (-EncodedCommand, UTF-16) : pas de souci de guillemets ni d'accents dans les chemins
bool RunPs(const std::wstring &script, std::string &out)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *p = (const unsigned char *)script.data();
    const size_t n = script.size() * sizeof(wchar_t);
    std::wstring enc;
    for (size_t i = 0; i < n; i += 3)
    {
        const unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0u) | (i + 2 < n ? (unsigned)p[i + 2] : 0u);
        enc += (wchar_t)B64[v >> 18 & 63];
        enc += (wchar_t)B64[v >> 12 & 63];
        enc += i + 1 < n ? (wchar_t)B64[v >> 6 & 63] : L'=';
        enc += i + 2 < n ? (wchar_t)B64[v & 63] : L'=';
    }
    return RunHidden(L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -OutputFormat Text -EncodedCommand " + enc, out);
}
// la ligne « ERR: ... » d'un script, raccourcie
std::string PsErreur(const std::string &out)
{
    const size_t e = out.find("ERR: ");
    std::string m = e != std::string::npos ? out.substr(e + 5) : std::string();
    m = m.substr(0, m.find_first_of("\r\n"));
    if (m.size() > 170)
    {
        size_t c = 167;
        while (c && ((unsigned char)m[c] & 0xC0) == 0x80)
            --c; // pas au milieu d'une lettre accentuée
        m = m.substr(0, c) + "...";
    }
    return m.empty() ? "?" : m;
}

// donne le paquet à Windows : il vérifie la signature de Microsoft et la licence. Une copie « activée » est d'abord
// désenregistrée en gardant ses données (ses fichiers restent sur le disque), et remise si l'installation rate.
bool Installe(const std::wstring &pkg)
{
    const std::wstring ps = L"$ProgressPreference = 'SilentlyContinue'\n"
                            L"$back = $null\n"
                            L"try {\n"
                            L"  $old = Get-AppxPackage -Name Microsoft.MinecraftUWP | Select-Object -First 1\n"
                            L"  if ($old -and $old.IsDevelopmentMode) {\n"
                            L"    $back = Join-Path $old.InstallLocation 'AppxManifest.xml'\n"
                            L"    Remove-AppxPackage -Package $old.PackageFullName -PreserveApplicationData -ErrorAction Stop\n"
                            L"  }\n"
                            L"  Add-AppxPackage -Path " + PsQuote(pkg) + L" -ForceUpdateFromAnyVersion -ErrorAction Stop\n"
                            L"  'OK'\n"
                            L"} catch {\n"
                            L"  $msg = $_.Exception.Message -replace '\\s+', ' '\n"
                            L"  if ($back -and (Test-Path -LiteralPath $back)) { try { Add-AppxPackage -Register -Path $back -ForceUpdateFromAnyVersion -ErrorAction Stop } catch {} }\n"
                            L"  'ERR: ' + $msg\n"
                            L"  exit 1\n"
                            L"}\n";
    std::string out;
    const bool ok = RunPs(ps, out);
    if (!ok)
        Rate(std::string(Tr("Installation impossible : ", "Could not install: ")) + PsErreur(out));
    return ok;
}
bool JeuOuvert()
{
    bool la = false;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE)
        return true; // on ne sait pas : prudence
    PROCESSENTRY32W e{sizeof(e)};
    for (BOOL ok = Process32FirstW(s, &e); ok && !la; ok = Process32NextW(s, &e))
        la = _wcsicmp(e.szExeFile, L"Minecraft.Windows.exe") == 0;
    CloseHandle(s);
    return la;
}
// copie les dossiers (source, nom) dans <racine>\<date>. Rien n'a changé depuis la dernière sauvegarde : on la garde.
// false = pas de sauvegarde complète (why = la raison) ; ce qui était commencé est effacé
bool CopieSauvegarde(const std::vector<std::pair<std::wstring, std::wstring>> &sources, const std::wstring &racine, std::string &why)
{
    std::vector<std::pair<size_t, Fichier>> tout; // (numéro de la source, fichier)
    unsigned long long total = 0, h = 1469598103934665603ull; // empreinte (FNV) : noms, tailles et dates
    auto mele = [&h](const void *p, size_t n) {
        for (size_t i = 0; i < n; ++i)
            h = (h ^ ((const unsigned char *)p)[i]) * 1099511628211ull;
    };
    for (size_t s = 0; s < sources.size(); ++s)
    {
        if (!Exists(Long(sources[s].first)))
            continue;
        std::vector<Fichier> l;
        if (!Liste(Long(sources[s].first), L"", l))
        {
            why = Tr("un dossier de Minecraft n'a pas pu être lu", "a Minecraft folder could not be read");
            return false;
        }
        std::sort(l.begin(), l.end(), [](const Fichier &a, const Fichier &b) { return a.rel < b.rel; }); // (un dossier passe avant ce qu'il contient)
        for (const Fichier &f : l)
        {
            total += f.taille;
            mele(&s, sizeof s), mele(f.rel.data(), f.rel.size() * sizeof(wchar_t)), mele(&f.taille, sizeof f.taille), mele(&f.date, sizeof f.date);
            tout.push_back({s, f});
        }
    }
    if (tout.empty())
        return true; // pas de mondes sur ce PC
    char empreinte[32];
    snprintf(empreinte, sizeof empreinte, "%016llx", h);

    CreateDirectoryW(racine.c_str(), nullptr);
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW((racine + L"\\*").c_str(), &fd);
    if (fh != INVALID_HANDLE_VALUE)
    {
        bool deja = false;
        do
            deja = fd.cFileName[0] != L'.' && LitPetit(racine + L"\\" + fd.cFileName + L"\\empreinte.txt") == empreinte;
        while (!deja && FindNextFileW(fh, &fd));
        FindClose(fh);
        if (deja)
            return true; // la même sauvegarde existe déjà
    }
    ULARGE_INTEGER libre{};
    if (GetDiskFreeSpaceExW(racine.c_str(), &libre, nullptr, nullptr) && libre.QuadPart < total + (300ull << 20))
    {
        why = Tr("pas assez de place sur le disque", "not enough disk space");
        return false;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t nom[64];
    swprintf(nom, 64, L"%04d-%02d-%02d %02dh%02dm%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const std::wstring fini = racine + L"\\" + nom, tmp = fini + L".encours";
    g_jobTotal = total;
    unsigned long long fait = 0;
    bool ok = CreateDirectoryW(tmp.c_str(), nullptr) != 0;
    for (size_t s = 0; ok && s < sources.size(); ++s)
        ok = CreateDirectoryW((tmp + L"\\" + sources[s].second).c_str(), nullptr) != 0;
    for (size_t i = 0; ok && i < tout.size(); ++i)
    {
        const auto &src = sources[tout[i].first];
        const Fichier &f = tout[i].second;
        const std::wstring vers = Long(tmp + L"\\" + src.second + f.rel);
        if (Annule())
            ok = false;
        else if (f.dossier)
            ok = CreateDirectoryW(vers.c_str(), nullptr) != 0;
        else
            ok = CopyFileExW(Long(src.first + f.rel).c_str(), vers.c_str(), Avance, &fait, nullptr, 0) != 0, fait += f.taille;
    }
    if (ok)
    { // l'empreinte en dernier : une sauvegarde sans elle n'est pas complète
        HANDLE e = CreateFileW((tmp + L"\\empreinte.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n = 0;
        ok = e != INVALID_HANDLE_VALUE && WriteFile(e, empreinte, 16, &n, nullptr) && n == 16;
        if (e != INVALID_HANDLE_VALUE)
            CloseHandle(e);
    }
    ok = ok && MoveFileW(tmp.c_str(), fini.c_str());
    if (!ok)
    {
        why = Annule() ? Tr("annulée", "cancelled") : Tr("un fichier n'a pas pu être copié", "a file could not be copied");
        DeleteTree(Long(tmp));
    }
    return ok;
}
// les mondes, packs et réglages de Minecraft : nouveau format (GDK) et ancien (UWP)
bool SauveMondes(std::string &why)
{
    return CopieSauvegarde({{Known(FOLDERID_RoamingAppData) + L"\\Minecraft Bedrock", L"Minecraft Bedrock"},
                            {Known(FOLDERID_LocalAppData) + L"\\Packages\\" + FAMILLE + L"\\LocalState\\games\\com.mojang", L"com.mojang (UWP)"}},
                           DossierSauvegardes(), why);
}
// « Gaming Services » de Microsoft est obligatoire pour ces paquets ; true aussi si on n'a pas pu vérifier
bool GamingServices()
{
    std::string out;
    RunPs(L"try { if (Get-AppxPackage -Name Microsoft.GamingServices -ErrorAction Stop) { 'OK' } else { 'ABSENT' } } catch { 'ERR: ?' }\n", out);
    return out.find("ABSENT") == std::string::npos;
}


// Minecraft.Windows.exe démarré « dans » son paquet (outil de Windows) : le lanceur de Microsoft peut refuser une ancienne version
std::wstring ScriptLance(const std::wstring &exe)
{
    return L"$ProgressPreference = 'SilentlyContinue'\n"
           L"try {\n"
           L"  Invoke-CommandInDesktopPackage -PackageFamilyName '" + std::wstring(FAMILLE) + L"' -AppId 'Game' -Command " + PsQuote(exe) + L" -ErrorAction Stop\n"
           L"  'OK'\n"
           L"} catch { 'ERR: ' + ($_.Exception.Message -replace '\\s+', ' '); exit 1 }\n";
}

void Fait(const gdk::Build &b)
{
    if (!GamingServices()) // vérifié avant de télécharger 2 Go pour rien
        return Rate(Tr("Installe d'abord « Gaming Services » (Microsoft Store)", "First install \"Gaming Services\" (Microsoft Store)"));
    std::wstring pkg = gdk::PackagesDir() + L"\\" + b.file;
    if (const std::wstring l = Known(FOLDERID_LocalAppData) + L"\\Sodium Legit\\Packages\\" + b.file; !Exists(pkg) && Exists(l))
        pkg = l; // déjà téléchargé par le launcher de Sodium Legit
    std::string why;
    if (!Exists(pkg))
    {
        ULONGLONG t0 = 0;
        unsigned long long d0 = 0;
        const bool ok = gdk::Download(
            b, pkg,
            [&](unsigned long long done, unsigned long long total) {
                g_jobDone = done, g_jobTotal = total;
                if (total)
                    g_jobPermille = (int)(1000.0 * (double)done / (double)total);
                const ULONGLONG now = GetTickCount64();
                if (!t0)
                    t0 = now, d0 = done; // (une reprise commence au milieu)
                else if (now - t0 >= 1000)
                {
                    const double v = (double)(done - d0) * 1000.0 / (double)(now - t0);
                    const long long avant = g_jobSpeed;
                    g_jobSpeed = (long long)(avant ? 0.7 * (double)avant + 0.3 * v : v);
                    t0 = now, d0 = done;
                }
                return !g_jobCancel;
            },
            why);
        if (!ok)
            return Rate(std::string(Tr("Téléchargement : ", "Download: ")) + why);
    }
    const char *ferme = Tr("Téléchargée. Ferme Minecraft puis réessaie", "Downloaded. Close Minecraft, then try again");
    if (JeuOuvert())
        return Rate(ferme);
    Travail(SAUVEGARDE);
    if (!SauveMondes(why))
        return Rate(std::string(Tr("Sauvegarde des mondes : ", "World backup: ")) + why + Tr(" (rien n'a changé)", " (nothing changed)"));
    if (JeuOuvert()) // (ouvert pendant la sauvegarde)
        return Rate(ferme);
    Travail(INSTALLE);
    if (Installe(pkg))
        g_fini = true;
}
} // namespace

void Start() { gdk::Start(); }
void SetEnglish(bool en) { g_en = en, gdk::SetEnglish(en); }
std::string Erreur()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_erreur;
}
void Oublie() { Rate(""); }
void Cancel() { g_jobCancel = true; }

Paquet Actuel()
{
    Paquet r;
    UINT32 n = 0, len = 0;
    if (FindPackagesByPackageFamily(FAMILLE, PACKAGE_FILTER_HEAD, &n, nullptr, &len, nullptr, nullptr) != ERROR_INSUFFICIENT_BUFFER || !n)
        return r;
    std::vector<PWSTR> noms(n);
    std::vector<wchar_t> buf(len);
    if (FindPackagesByPackageFamily(FAMILLE, PACKAGE_FILTER_HEAD, &n, noms.data(), &len, buf.data(), nullptr) != ERROR_SUCCESS || !n)
        return r;
    int a = 0, b = 0, c = 0; // « Microsoft.MinecraftUWP_1.26.5101.0_x64__... » : 5101 = 51, révision 1
    if (const wchar_t *u = wcschr(noms[0], L'_'); u && swscanf(u + 1, L"%d.%d.%d", &a, &b, &c) == 3)
        r.ver = std::to_wstring(a) + L"." + std::to_wstring(b) + L"." + std::to_wstring(c >= 1000 ? c / 100 : c);
    wchar_t p[1024] = {};
    UINT32 pn = 1024;
    if (GetPackagePathByFullName(noms[0], &pn, p) == ERROR_SUCCESS)
        r.exe = std::wstring(p) + L"\\Minecraft.Windows.exe";
    r.officiel = r.exe.find(L"\\WindowsApps\\") != std::wstring::npos || r.exe.find(L"\\XboxGames\\") != std::wstring::npos;
    return r;
}
bool Installer(const std::wstring &ver)
{
    int libre = RIEN;
    if (!g_job.compare_exchange_strong(libre, TELECHARGE))
        return false;
    g_jobCancel = false, g_fini = false;
    Rate(""), Travail(TELECHARGE);
    std::thread([ver] {
        gdk::Build b;
        for (int i = 0; i < 100 && gdk::State() == 0; ++i) // la liste arrive d'Internet
            Sleep(100);
        if (gdk::Find(ver, b))
            Fait(b);
        else
            Rate(Tr("Liste des versions introuvable (Internet ?)", "Version list not available (Internet?)"));
        g_job = RIEN;
    }).detach();
    return true;
}
void Lancer(const std::wstring &exe)
{
    std::thread([exe] {
        std::string out;
        if (!RunPs(ScriptLance(exe), out)) // raté : on laisse Microsoft essayer
            ShellExecuteW(nullptr, L"open", L"minecraft:", nullptr, nullptr, SW_SHOWNORMAL);
    }).detach();
}
} // namespace version
