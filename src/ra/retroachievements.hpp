// ps5fwdgen - RetroAchievements client, credential auto-import, and PS5 Trophy2 sync.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/settings.hpp"
#include "fwd/forwarder.hpp"
#include "trophy2/trophy2.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ra
{

struct Credentials
{
    std::string username;
    std::string token;   // rcheevos session token (from PS5SX2 / RetroArch / PSSwanStation)
    std::string api_key; // optional RA Web API key (from Settings)
    std::string source;  // human-readable origin, e.g. "PS5SX2", "RetroArch", "Settings"

    bool usable() const
    {
        return !username.empty() && (!api_key.empty() || !token.empty());
    }
};

struct TileTrophyState
{
    std::uint32_t ra_game_id = 0;
    std::string np_comm_id;
    std::string game_title;
    int trophy_count = 0;
    int unlocked_count = 0;
    int progress = 0;
    int earned[4] = {};  // [platinum, gold, silver, bronze]
    int defined[4] = {}; // [platinum, gold, silver, bronze]
    std::vector<std::uint32_t> ach_ids; // RA achievement IDs for PS5 trophy IDs 1..N
    std::int64_t last_sync_unix = 0;
};

struct GameCandidate
{
    std::uint32_t ra_game_id = 0;
    std::string title;
    int num_achievements = 0;
};

struct SyncResult
{
    bool ok = false;
    bool needs_game_id = false; // true when ROM/title couldn't be exact-matched
    std::vector<GameCandidate> candidates;
    std::uint32_t ra_game_id = 0;
    std::string np_comm_id;
    std::string game_title;
    int trophy_count = 0;
    int unlocked_count = 0;
    int newly_unlocked = 0;
    std::string error;
};

using ProgressCallback = std::function<void(const std::string &status)>;

// Strict scope: returns true ONLY for the 12 emulators that have built-in
// RetroAchievements support. All other targets are untouched.
bool supports_retroachievements(const std::string &target_title_id);

// RetroAchievements Console ID for a target emulator + ROM path, or 0 if unknown/unsupported.
int console_id_for_target(const std::string &target_title_id, const std::string &rom_path);

// Map RA achievement points + type ("win_condition" / "progression" / "missable") to PS5 Grade.
trophy2::Grade grade_for_achievement(int points, const std::string &type);

// Parse ISO-ish RA timestamp ("YYYY-MM-DD HH:MM:SS") to UTC unix seconds (0 on failure).
std::int64_t parse_ra_timestamp(const std::string &ts);

// Compute lowercase 32-char hex MD5 of a byte buffer (used for cartridge ROM hashing).
std::string md5_hex(const unsigned char *data, std::size_t size);

// Compute RetroAchievements cartridge MD5 for a local ROM file (handles iNES / SNES headers).
// Returns empty string for unsupported disc formats or unreadable files.
std::string hash_cartridge_rom(const std::string &rom_path, int console_id);

// Auto-detect RetroAchievements credentials from installed emulator configs on /data/
// (PS5SX2, Crux2, PSSwanStation, SwanStationPS5, RetroArch).
Credentials detect_emulator_credentials(const std::string &data_root = "/data");

// Combine user Settings with auto-detected emulator credentials.
Credentials resolve_credentials(const fwd::Settings &settings,
                                const std::string &data_root = "/data");

// Read / write per-tile RA trophy sync metadata (`<tile_dir>/ra-trophies.json`).
bool load_tile_state(const std::string &tile_dir, TileTrophyState &out);
bool save_tile_state(const std::string &tile_dir, const TileTrophyState &state);

// Remove the installed PS5 trophy set for a forwarder and clear its `ra-trophies.json`.
bool remove_forwarder_trophies(const std::string &tile_dir, std::string &out_removed_set_id,
                               std::string &error);

// Check if a retro trophy set (NPWR8xxxx_00) already exists for `forwarder.display_name`
// (e.g. from an earlier forwarder that got a different Title ID). If found, reassign it to
// `forwarder.title_id`, write `<tile_dir>/ra-trophies.json`, and return true.
bool try_attach_existing_trophy_set(const fwd::Forwarder &forwarder,
                                    const std::string &forwarders_root,
                                    std::string &out_np_comm_id);

// Match `display_name` against a RetroAchievements console game-list JSON array.
// Returns the exact main-game RA Game ID if one matches uniquely, or 0 and populates
// `out_candidates` with ranked partial/word-overlap matches for user selection.
std::uint32_t match_title_in_game_list(const std::string &list_json,
                                       const std::string &display_name,
                                       std::vector<GameCandidate> &out_candidates);

// Full end-to-end sync for one RA-eligible forwarder:
//   1. Resolves RA Game ID (explicit override -> saved tile state -> emulator logs ->
//      cartridge MD5 lookup -> RA game list title match).
//   2. Fetches achievements + user unlocks (via Web API key or emulator token).
//   3. Downloads/caches badge PNGs, builds TROPHY.UCP & TRPTITLE.DAT, installs them,
//      and optionally fires native PS5 trophy popups for newly unlocked trophies.
//   4. Saves `<tile_dir>/ra-trophies.json`.
// Blocking (uses libcurl); always call from a worker thread.
SyncResult sync_forwarder_trophies(const fwd::Forwarder &forwarder,
                                   const std::string &forwarders_root,
                                   const fwd::Settings &settings,
                                   std::uint32_t explicit_game_id = 0,
                                   const ProgressCallback &on_progress = {});

struct BatchSyncResult
{
    bool ok = false;
    int synced_games = 0;
    int failed_games = 0;
    int newly_unlocked = 0;
    std::string error;
};

// Sync RetroAchievements unlocks for every forwarder under `forwarders_root`
// that already has a `ra-trophies.json` trophy set installed.
BatchSyncResult sync_all_forwarders(const std::string &forwarders_root,
                                    const fwd::Settings &settings,
                                    const ProgressCallback &on_progress = {});

} // namespace ra
