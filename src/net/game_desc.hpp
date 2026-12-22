// RetroTile - Fetch short storefront game descriptions (Steam Store -> Wikipedia fallback).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace net
{

// Fetches a short 1-2 sentence game blurb (no API key needed):
//   1. Steam Store API short_description (for games with a PC/remaster release)
//   2. Wikipedia REST summary extract (for console exclusives)
// Returns empty string on failure. Blocking; worker thread only.
std::string fetch_game_description(const std::string &game_title);

} // namespace net
