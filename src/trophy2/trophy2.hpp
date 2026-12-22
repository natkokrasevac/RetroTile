// ps5fwdgen - Native PS5 Trophy2 (TROPHY.UCP + TRPTITLE.DAT + native toasts).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
//
// TROPHY.UCP / TRPTITLE.DAT binary layout and InteractiveToastTrophy payload
// adapted from RecompTrophy (github.com/cptlamarca/RecompTrophy, GPL-3.0),
// building on Trophy Manager (kauansilvalopes) and KIK-Trophy (kiikeep).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace trophy2
{

enum class Grade : std::uint8_t
{
    platinum = 1,
    gold = 2,
    silver = 3,
    bronze = 4,
};

struct TrophyDef
{
    std::uint32_t id = 0; // 0 = platinum, 1..127 = achievements
    Grade grade = Grade::bronze;
    bool hidden = false;
    std::string name;
    std::string detail;
    std::vector<unsigned char> icon_png; // raw PNG/JPG bytes (scaled to 512x512 opaque PNG)
};

struct TrophySet
{
    std::string np_comm_id; // e.g. "NPWR80001_00"
    std::string title_name;
    std::vector<unsigned char> title_icon_png;
    std::vector<TrophyDef> trophies; // max 128 entries (IDs 0..127)
};

struct UnlockEntry
{
    std::uint32_t trophy_id = 0;
    std::int64_t unix_time = 0; // UTC unix seconds (0 = current time)
};

// Deterministic, collision-free NPWR id in NPWR80000_00..NPWR89999_00
// (outside retail 00000..60000 and RecompTrophy's 90000..99990).
std::string set_id_for_ra_game(std::uint32_t ra_game_id);

// Plain SHA-1 and SHA-256 helpers (exposed for unit tests and UCP/TRPTITLE checks).
void sha1(const unsigned char *data, std::size_t size, unsigned char out[20]);
void sha256(const unsigned char *data, std::size_t size, unsigned char out[32]);

// Build a valid PS5 TROPHY.UCP archive (big-endian, 16-byte aligned, SHA-1 at 0x1C..0x2F).
bool build_ucp(const TrophySet &set, std::vector<unsigned char> &out_ucp,
               unsigned char out_sha1[20], std::string &error);

// Read a TRPTITLE.DAT (T2PD 0x40 header + 0x420 blocks of 0x400 data + 0x20 SHA-256),
// verifying per-block hashes and returning the contiguous T2TD stream without hashes.
bool read_trptitle_stream(const std::vector<unsigned char> &raw,
                          std::vector<unsigned char> &out_stream);

// Pack a contiguous T2TD stream back into a valid TRPTITLE.DAT with per-block SHA-256s.
bool write_trptitle_from_stream(const std::vector<unsigned char> &stream,
                                std::vector<unsigned char> &out_raw);

// Synthesize a fresh TRPTITLE.DAT for `set` by cloning the account/layout fields from
// any existing PS5 game's TRPTITLE.DAT (`template_raw`) on the same user profile.
bool build_trptitle_from_template(const std::vector<unsigned char> &template_raw,
                                  const TrophySet &set, const unsigned char ucp_sha1[20],
                                  std::vector<unsigned char> &out_trptitle, std::string &error);

// Apply unlocks (and auto-unlock Platinum 0 when all non-platinum trophies are earned)
// to an existing TRPTITLE.DAT, also updating its 0x100 UCP SHA-1 if needed.
// `out_newly_unlocked` receives trophy IDs that transitioned from locked -> unlocked.
bool apply_unlocks(std::vector<unsigned char> &trptitle_raw, const TrophySet &set,
                   const unsigned char ucp_sha1[20], const std::vector<UnlockEntry> &unlocks,
                   std::vector<std::uint32_t> &out_newly_unlocked, std::string &error);

struct ProgressSummary
{
    int progress_percent = 0;  // 0..100 (PS5 weights: G=90, S=30, B=15)
    int earned[4] = {};        // [platinum, gold, silver, bronze]
    int defined[4] = {};       // [platinum, gold, silver, bronze]
};

// Count currently unlocked trophies in a TRPTITLE.DAT (returns -1 on invalid file).
int count_unlocked(const std::vector<unsigned char> &trptitle_raw);

// Compute per-grade defined/earned counts and PS5 progress percentage.
bool compute_progress(const TrophySet &set, const std::vector<unsigned char> &trptitle_raw,
                      ProgressSummary &out);

// Same, but reads trophy grades straight from the TRPTITLE.DAT's own 0x500 definition
// records, so no TrophySet (or cached JSON counts) is needed.
bool read_progress(const std::vector<unsigned char> &trptitle_raw, ProgressSummary &out);

// Detect the active PS5 user's hex folder name under `<root_prefix>/user/home`
// (e.g. "1b6b0d98"), preferring sceUserServiceGetInitialUser on PS5 and falling back
// to the first user directory containing a template TRPTITLE.DAT.
std::string detect_ps5_user_hex(const std::string &root_prefix = {});

// Install TROPHY.UCP into `<root>/user/trophy2/nobackup/conf/<SET>/TROPHY.UCP`,
// create/update `<root>/user/home/<USER>/trophy2/nobackup/data/<SET>/TRPTITLE.DAT`,
// and optionally pop native PS5 trophy toast notifications for newly unlocked trophies.
bool install_and_sync(const TrophySet &set, const std::vector<UnlockEntry> &unlocks,
                      const std::string &user_hex, bool send_toasts,
                      std::vector<std::uint32_t> &out_newly_unlocked, int &out_total_unlocked,
                      std::string &error, const std::string &root_prefix = {});

// Trigger a native PS5 trophy toast notification via sceNotificationSend (no-op on host).
void notify_trophy_unlocked(const std::string &set_id, const std::string &game_name,
                            const TrophyDef &trophy, int progress_percent,
                            const int unlocked_by_grade[5]);

// Remove a synthetic Forwarder Manager trophy set (NPWR8xxxx_00 only) from both
// /user/trophy2/nobackup/conf/<SET> and /user/home/<USER>/trophy2/nobackup/data/<SET>.
// Refuses non-NPWR8 IDs as a safety guard against touching retail or RecompTrophy sets.
bool remove_trophy_set(const std::string &np_comm_id, const std::string &user_hex,
                       std::string &error, const std::string &root_prefix = {});

// Back up all Forwarder Manager trophy sets (NPWR8xxxx_00 only) + trophy-cards.json
// into `backup_dir` (e.g. "/data/forwarder-manager/trophy-backups").
bool backup_retro_trophies(const std::string &backup_dir, const std::string &user_hex,
                           int &out_sets, std::string &error,
                           const std::string &root_prefix = {});

// Restore all backed-up Forwarder Manager trophy sets (NPWR8xxxx_00 only) + trophy-cards.json
// from `backup_dir` back into /user/trophy2/nobackup/conf & /user/home/<USER>/trophy2/nobackup/data.
bool restore_retro_trophies(const std::string &backup_dir, const std::string &user_hex,
                            int &out_sets, std::string &error,
                            const std::string &root_prefix = {});

} // namespace trophy2
