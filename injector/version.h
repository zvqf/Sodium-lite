#pragma once
// injector/version.h - version switcher de Sodium Lite : installer et lancer Minecraft 1.26.51 (paquet officiel de Microsoft)
#include <atomic>
#include <string>

namespace version
{
enum { RIEN, TELECHARGE, SAUVEGARDE, INSTALLE };
extern std::atomic<int> g_job, g_jobPermille; // travail en cours, avancement sur 1000
extern std::atomic<long long> g_jobSpeed;     // octets par seconde
extern std::atomic<bool> g_fini;              // vient d'être installée (remis à faux par la fenêtre)

struct Paquet
{
    std::wstring ver, exe; // vide = Minecraft pas installé dans Windows
    bool officiel = false; // vient de Microsoft (sinon : une copie enregistrée par un autre lanceur)
};
void Start();                             // lit la liste des versions (dans un fil)
void SetEnglish(bool en);
Paquet Actuel();                          // le Minecraft installé dans Windows
bool Installer(const std::wstring &ver);  // télécharge, sauvegarde les mondes, installe ; false = déjà en cours
void Cancel();                            // arrête le téléchargement (il reprendra au même endroit) ou la sauvegarde
std::string Erreur();                     // dernière erreur (vide = aucune)
void Oublie();                            // efface l'erreur
void Lancer(const std::wstring &exe);     // ouvre le jeu officiel directement
} // namespace version
