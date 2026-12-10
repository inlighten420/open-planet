// Geodrive Godot client - AGPL-3.0 (see LICENSE)

#pragma once

#include <string>

/** The memory this game itself uses (bytes; 0 where it can't be told) */
double ProcessMemoryBytes();

/** This game's share of the whole processor since the last call (percent, 0-100; read every half second or so) */
double ProcessCpuPercent();

/** Which build of the game's library this is: its file's size and when it was written (empty where it can't be told).
 *  Work kept between loads that depends on the code (the road surfaces) carries it, so a new build never reads an old one's */
std::string LibraryBuildMark();

/** What the internet connection costs, as Windows tells it (NLM_CONNECTION_COST flags): 1 unrestricted (uncapped as far
 *  as Windows knows), 2 fixed (a data plan), 4 pay per use, plus 0x10000 over the plan's limit, 0x20000 congested,
 *  0x40000 roaming, 0x80000 near the limit. 0: can't be told (no connection, or not Windows). Mobile data, a phone's
 *  hotspot and any network the player set as metered come back fixed or pay per use */
int InternetCostFlags();
