#pragma once
#include <string>
#include <vector>

struct InstalledGame { std::wstring name, exe, path, source; };
std::vector<InstalledGame> ScanInstalledGames();   // Steam, Epic, GOG; run on demand (Games page), never in the background
void PolicyTick();                                 // once a second: game detection, profiles, auto-record, pauses
