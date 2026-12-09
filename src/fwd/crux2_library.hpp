// ps5fwdgen - Crux2's PS2 game library (PCSX2.ini folders and cached covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <vector>

namespace fwd
{

constexpr const char *kCrux2Root = "/data/homebrew/PPSA99249";

// Scans Crux2's configured [GameList] RecursivePaths from inis/PCSX2.ini
// (falling back to <install_root>/games) and attaches cached covers from
// <install_root>/covers/ (plus PS5SX2's serial maps if available).
std::vector<LibraryGame> read_crux2_library(const std::string &install_root = kCrux2Root);

} // namespace fwd
