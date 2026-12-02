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
