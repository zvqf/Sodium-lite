// injector/gdk.h - télécharger une version de Minecraft (Bedrock, Windows) depuis les serveurs de Microsoft
//   * La liste des versions vient de GdkLinks (github.com/MinecraftBedrockArchiver/GdkLinks, licence MIT) : pour chaque
//     version, les liens du paquet OFFICIEL (.msixvc) sur le réseau de Microsoft (assets1 / assets2.xboxlive.com).
//   * Sodium télécharge ce paquet tel quel (chiffré, signé par Microsoft) ; c'est Windows qui l'installe ensuite
//     (Add-AppxPackage, voir version.cpp) avec la licence du compte Microsoft : il faut posséder Minecraft.
//   * Rien n'est déchiffré ni recopié hors du paquet par Sodium.
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace gdk
{
struct Build
{
    std::wstring ver4;              // version dans la liste : « 1.26.63.1 »
    std::wstring ver;               // version courte (comme les dossiers de versions) : « 1.26.63 »
    std::wstring file;              // nom du paquet : « Microsoft.MinecraftUWP_1.26.6301.0_x64__8wekyb3d8bbwe.msixvc »
    std::vector<std::wstring> urls; // liens (serveurs de Microsoft seulement)
};

void SetEnglish(bool en);                            // langue des messages d'erreur (Paramètres > Langue)
void Start();                                        // lit la liste (copie sur le disque, puis Internet) ; une fois
int State();                                         // 0 = en cours, 1 = prête, 2 = pas de liste (pas de réseau ?)
std::vector<Build> Builds();                         // versions « release », la plus récente d'abord
bool Find(const std::wstring &ver, Build &out);      // la dernière build de « 1.26.63 »
std::wstring PackagesDir();                          // %LOCALAPPDATA%\SodiumLite\Packages (paquets téléchargés)
long long QuerySize(const Build &b);                 // taille du paquet en octets (-1 = inconnue) ; bloquant

// Téléchargement bloquant (à lancer dans un fil) vers dest ; reprend un « dest.part » laissé par un essai précédent.
// progress(octets reçus, total) est appelé régulièrement ; s'il renvoie false, on s'arrête (le .part reste : on pourra
// reprendre). false = raté ou annulé, why = la raison (UTF-8).
bool Download(const Build &b, const std::wstring &dest, const std::function<bool(unsigned long long, unsigned long long)> &progress,
              std::string &why);
} // namespace gdk
