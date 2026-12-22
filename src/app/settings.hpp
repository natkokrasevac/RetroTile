// ps5fwdgen - User settings: a small key=value file in the title's storage.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace fwd
{

struct Settings
{
    // Where forwarders are written and listed. ShadowMountPlus scans this.
    std::string forwarders_root = "/data/homebrew";
    // SteamGridDB personal API key (steamgriddb.com/profile/preferences/api).
    std::string steamgriddb_key;
    // Index into the kit's theme list.
    int theme = 0;
    // Circle confirms (Japanese layout).
    bool swap_confirm = false;
    // Play interface sounds.
    bool sounds = true;
    // Fewer animations.
    bool reduced_motion = false;
    // Ask the forwarder site to convert non-AT9 audio (uploads the file).
    bool convert_audio_online = true;
    // Bind-mount the target emulator via nullfs and LoadExec it directly under
    // the tile's own Title ID (native PS5 play time).
    bool direct_launch = true;
    // Stamp a PS1/PS2/Switch/X360/GC corner badge onto new tile icons.
    bool icon_badge = true;
    // RetroAchievements settings (optional: username & token are auto-detected
    // from installed emulators like PS5SX2 / RetroArch / PSSwanStation).
    std::string ra_username;
    std::string ra_api_key;
    bool ra_hardcore_only = false;
    bool ra_native_toasts = true;

    static Settings load(const std::string &path);
    // Empty on success, else why the file could not be written.
    std::string save(const std::string &path) const;
};

} // namespace fwd
