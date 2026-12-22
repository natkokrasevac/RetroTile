// ps5fwdgen - Reading, writing and listing forwarders under /data/homebrew.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "fwd/forwarder.hpp"

#include <string>
#include <vector>

namespace fwd
{

// The art to write with a forwarder. Empty vectors mean "leave what is on
// disk" when editing, or "none" when creating.
struct Assets
{
    std::vector<unsigned char> icon_png;  // 512x512 PNG
    std::vector<unsigned char> pic0_dds;  // 3840x2160 BC7 DDS (selected bg)
    std::vector<unsigned char> pic1_dds;  // 3840x2160 BC7 DDS (launch bg)
    std::vector<unsigned char> music_at9; // snd0.at9
    std::vector<unsigned char> logo_png;  // transparent Home Screen logo PNG
    bool remove_backgrounds = false;      // explicitly clear pic0.dds + pic1.dds
    bool remove_music = false;            // explicitly clear snd0.at9
    bool remove_logo = false;             // explicitly clear an existing logo.png
};

struct WriteResult
{
    bool ok = false;
    std::string error;
};

// Lists every forwarder directory under root (a subfolder with forwarder.json
// next to eboot.bin). Missing or unreadable root yields an empty list.
std::vector<Forwarder> scan_forwarders(const std::string &root);

// Reads one forwarder folder. ok is false when forwarder.json is missing.
bool load_forwarder(const std::string &dir, Forwarder &out);

// Writes forwarder.title_id under root: the shared eboot.bin and libc.prx
// copied from template_root, forwarder.json, sce_sys/param.json, and whatever
// art is supplied. Icon is required when the folder does not already have one.
// Writes to a temporary sibling and renames into place so a scan never sees a
// half-written tile.
//
// When direct_template_root is non-empty and the target emulator lives under
// root (or /data/homebrew), writes the direct LoadExec stub from
// direct_template_root, hardlinks the target's eboot.bin as emulator.bin along
// with its runtime files, and inherits its attribute*/kernel param.json fields
// so the emulator runs under the tile's own Title ID (native PS5 play time).
WriteResult write_forwarder(const std::string &root, const std::string &template_root,
                            const Forwarder &forwarder, const Assets &assets,
                            const std::string &direct_template_root = {});

// Removes a forwarder folder and everything in it.
bool remove_forwarder(const std::string &root, const std::string &title_id);

// Unregisters a PS5 title via sceAppInstUtilAppUnInstall (leaves /data/homebrew/<id> intact so
// ShadowMountPlus immediately reinstalls it with updated art/music).
void uninstall_ps5_title(const std::string &title_id);

// Schedules a clean SceShellUI reload once RetroTile exits (via tile-daemon)
// so edited icons, backgrounds, logos, and snd0.at9 music refresh on the PS5 Home Screen.
void request_shellui_reload();

// Syncs <root>/<title_id>/logo.png to /user/appmeta/<title_id>/logo.png and updates
// tbl_conceptmetadata.logoImageInfo in /system_data/priv/mms/app.db (PS5 only).
void sync_tile_logo(const std::string &root, const std::string &title_id);
void sync_all_tile_logos(const std::string &root);

// Gives every forwarder under root the forwarder program in template_root
// (eboot.bin), so tiles made with an older one, or with the website's, can
// start the launcher themselves. Only folders with a forwarder.json whose
// eboot.bin is a forwarder program are touched. Returns how many changed.
int upgrade_forwarders(const std::string &root, const std::string &template_root,
                       const std::string &direct_template_root = {});

} // namespace fwd
