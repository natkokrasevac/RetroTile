// ps5fwdgen - Porpoise's GameCube/Wii game library (disc cache, folders, covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace fwd
{

constexpr const char *kPorpoiseDataRoot = "/data/porpoise";

// Clean display title derived from a GameCube/Wii disc image filename.
std::string porpoise_game_title(std::string_view path);

// Reads Porpoise's disc-cache.tsv (valid GameCube/Wii entries + GameTDB IDs),
// attaches covers from <data_root>/covers/<game_id>.png, and scans configured
// folders from settings.ini plus <data_root>/games for any uncached images.
std::vector<LibraryGame> read_porpoise_library(const std::string &data_root = kPorpoiseDataRoot);

} // namespace fwd
