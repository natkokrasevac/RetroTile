// ps5fwdgen - PS5-ECAM (PlayTendoh) multi-system game library (Switch, Wii U, 3DS, DS).
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace fwd
{

inline constexpr char kEcamDataRoot[] = "/data/ps5cemu";

// Clean display title derived from a ROM path/filename (no disk reads).
std::string ecam_game_title(std::string_view path);

// Reads PS5-ECAM's <data_root>/library.json (switch, wiiu, 3ds, ds) and
// attaches cached boxart from <data_root>/covers/boxart/<system>/<gameId>.*
std::vector<LibraryGame> read_ecam_library(const std::string &data_root = kEcamDataRoot);

} // namespace fwd
