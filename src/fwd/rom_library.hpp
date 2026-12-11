// ps5fwdgen - Generic ROM library scanner for standalone PS5 emulators.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/forwarder.hpp"
#include "fwd/library_game.hpp"

#include <string>
#include <vector>

namespace fwd
{

// True when library is handled by the generic ROM scanner below.
bool is_generic_rom_library(GameLibrary library);

// Supported ROM file extensions (lowercase, with leading dot) for a generic
// ROM library, also used by the file-picker fallback.
std::vector<std::string> rom_library_extensions(GameLibrary library);

// Scans the emulator's known internal, USB, and extended storage ROM folders
// and returns every matching game sorted alphabetically by display title.
std::vector<LibraryGame> read_rom_library(GameLibrary library);

// Readable title derived from a ROM file path (stem without extension).
std::string rom_library_title(const std::string &path);

} // namespace fwd
