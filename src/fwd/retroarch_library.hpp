// ps5fwdgen - RetroArch's game library (JSON .lpl playlists and covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/library_game.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace fwd
{

constexpr const char *kRetroArchRoot = "/data/homebrew/PPSA99169";

struct RetroArchCore
{
    std::string name;       // friendly display name from .info (or filename stem)
    std::string path;       // "/app0/cores/<name>_libretro.so"
    std::string extensions; // pipe-separated lowercase extensions (e.g. "chd|iso|bin")
};

// Clean display title derived from a RetroArch playlist label or ROM path.
std::string retroarch_game_title(std::string_view label_or_path);

// Lists installed libretro cores from <install_root>/cores/*_libretro.so with
// display names and supported extensions parsed from their sibling .info files.
std::vector<RetroArchCore> read_retroarch_cores(const std::string &install_root = kRetroArchRoot);

// Friendly display name for a --core argument (e.g. "/app0/cores/ps5sx2_libretro.so").
std::string retroarch_core_display_name(std::string_view core_arg,
                                        const std::string &install_root = kRetroArchRoot);

// Reads RetroArch's JSON playlists in <install_root>/playlists/*.lpl (skipping
// missing files and duplicate .bin tracks when a .cue exists) and attaches any
// matching boxart thumbnail or sidecar image.
std::vector<LibraryGame> read_retroarch_library(const std::string &install_root = kRetroArchRoot);

} // namespace fwd
