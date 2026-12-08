// ps5fwdgen - PS5SX2's PS2 game library (folders, cached titles and covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace fwd
{

constexpr const char *kPs2DataRoot = "/data/PCSX2";

// Clean display title derived from a PS2 disc image filename (strips region/tag
// suffixes like "(Europe) (EnFrDeEsIt)").
std::string ps2_game_title(std::string_view path);

// Scans PS5SX2's configured GameFolders (from gs.ini, falling back to
// <data_root>/games), resolves clean titles and serials from usb-games.txt and
// chd-serials.txt, and attaches cached covers from <data_root>/covers/<serial>.jpg.
std::vector<LibraryGame> read_ps2_library(const std::string &data_root = kPs2DataRoot);

} // namespace fwd
