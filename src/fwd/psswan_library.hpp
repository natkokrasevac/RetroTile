// ps5fwdgen - PSSwanStation (Press5elect, PPSA99248) PS1 game library.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <vector>

namespace fwd
{

inline constexpr char kPsSwanTitleId[] = "PPSA99248";
inline constexpr char kPsSwanDataRoot[] = "/data/psswanstation";

// Scans PSSwanStation's configured game folders (folders.cfg) plus its default
// PS1 folders on /data, USB and M.2 drives, and attaches cached covers.
std::vector<LibraryGame> read_psswan_library(const std::string &data_root = kPsSwanDataRoot);

} // namespace fwd
