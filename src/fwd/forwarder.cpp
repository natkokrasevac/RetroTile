// ps5fwdgen - The forwarder model and its on-disk form.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/forwarder.hpp"

#include "psfwd.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fwd
{

std::string target_display_name(const std::string &title_id)
{
    for (const Target &target : known_targets())
        if (title_id == target.title_id && target.title_id[0] != '\0')
            return target.name;
    return title_id.empty() ? std::string("(no target)") : title_id;
}

bool is_stream_target(const std::string &title_id)
{
    for (const Target &target : known_targets())
        if (target.stream && title_id == target.title_id)
            return true;
    return false;
}

bool takes_game_path(const std::string &title_id)
{
    for (const Target &target : known_targets())
        if (target.game_path && title_id == target.title_id)
            return true;
    return false;
}

GameLibrary library_of(const std::string &title_id)
{
    for (const Target &target : known_targets())
        if (title_id == target.title_id && target.title_id[0] != '\0')
            return target.library;
    return GameLibrary::none;
}

std::vector<Target> known_targets()
{
    // The target apps PS5 Forwarder Builder supports (from ps5-forwarder.mph.am):
    static const Target kAll[] = {
        {"PPSA99008", "ProsperoEden", true, true, false, Feature::none, false,
         GameLibrary::eden}, // Nintendo Switch (Eden)
        {"PPSA99016", "ProsperoEden ( Mirror )", true, true, false, Feature::none, false,
         GameLibrary::eden},                    // Nintendo Switch (Eden, mirror title ID)
        {"PPSA99360", "PS5-ECAM", true, true, false, Feature::none, false,
         GameLibrary::ecam}, // Switch / Wii U / 3DS / DS (PS5-ECAM / PlayTendoh)
        {"PPSA99021", "Mariachii", true, false, false, Feature::none, true,
         GameLibrary::mariachii}, // Nintendo Switch 2 (Mariachii)
        {"PPSA99764", "Porpoise", true, true, false, Feature::none, false,
         GameLibrary::porpoise}, // GameCube / Wii (Porpoise / Dolphin)
        {"PPSA99203", "PS5SX2", true, false, false, Feature::none, false,
         GameLibrary::ps2}, // PlayStation 2 (PS5SX2 / PCSX2)
        {"PPSA99249", "Crux2", true, true, false, Feature::none, false,
         GameLibrary::crux2}, // PlayStation 2 (Crux2 / PCSX2)
        {"PPSA99169", "RetroArch", true, true, false, Feature::none, false,
         GameLibrary::retroarch}, // Multi-system (RetroArch)
        {"PPSA50011", "PS5X360", true, false, false, Feature::none, true,
         GameLibrary::x360}, // Xbox 360 (PS5X360)
        {"PPSA83600", "TrinityX360", true, false, false, Feature::none, true,
         GameLibrary::x360}, // Xbox 360 (TrinityX360)
        {"PPSA50360", "PX360", true, false, false, Feature::none, true,
         GameLibrary::x360}, // Xbox 360 (PX360)
        {"PPSA93442", "XPS360", true, false, false, Feature::none, true,
         GameLibrary::x360}, // Xbox 360 (XPS360 / Xenia Edge)
        {"PPSA98510", "SwanStationPS5", true, true, false, Feature::none, false,
         GameLibrary::psx}, // PlayStation (SwanStationPS5)
        {"PPSA99248", "PSSwanStation", true, true, false, Feature::none, false,
         GameLibrary::psswan}, // PlayStation (Press5elect/PSSwanStation)
        {"PPSA99247", "PSFlyCast", true, true, false, Feature::none, false,
         GameLibrary::flycast}, // Dreamcast / NAOMI / Atomiswave (Press5elect)
        {"PPSA98642", "YmirStation", true, true, false, Feature::none, false,
         GameLibrary::ymirstation}, // Sega Saturn (JJBurtenshaw)
        {"PPSA98646", "CycleStation", true, true, false, Feature::none, false,
         GameLibrary::cyclestation}, // SNES / Super Famicom (JJBurtenshaw)
        {"PPSA98643", "TurboStation", true, true, false, Feature::none, false,
         GameLibrary::turbostation}, // PC Engine / TG-16 / CD (JJBurtenshaw)
        {"PPSA98645", "MegaStation", true, true, false, Feature::none, false,
         GameLibrary::megastation}, // Mega Drive / Sega CD / 32X (JJBurtenshaw)
        {"PPSA98647", "RedStation", true, true, false, Feature::none, false,
         GameLibrary::redstation}, // Virtual Boy (JJBurtenshaw)
        {"PPSA99922", "Snes9x PS5", true, false, false, Feature::none, true,
         GameLibrary::snes9x}, // SNES / Super Famicom (MisterTemaki)
        {"PPSA99921", "Genesis Plus GX PS5", true, false, false, Feature::none, true,
         GameLibrary::genplus}, // Mega Drive / Sega CD / SMS / GG (MisterTemaki)
        {"PPSA99924", "FBNeo PS5", true, false, false, Feature::none, true,
         GameLibrary::fbneo}, // Arcade / FinalBurn Neo (MisterTemaki)
        {"PPSA99925", "Beetle PCE PS5", true, false, false, Feature::none, true,
         GameLibrary::beetlepce}, // PC Engine / TG-16 / CD (MisterTemaki)
        {"PPSA99927", "Stella PS5", true, false, false, Feature::none, true,
         GameLibrary::stella}, // Atari 2600 / 5200 / 7800 / Lynx (MisterTemaki)
        {"PPSA00000", "Payload", true, false, false, Feature::payload_target}, // ELF payloads
        {"PPSA99002", "ProsperoLight", false, true, true}, // Moonlight/Sunshine streaming
        {"", "Generic (enter a title ID)", false, false},
    };
    std::vector<Target> targets;
    for (const Target &target : kAll)
        if (enabled(target.feature))
            targets.push_back(target);
    return targets;
}

std::string rom_path_for(const std::string &title_id, const std::string &path)
{
    if (library_of(title_id) == GameLibrary::eden)
    {
        // Use the first roms/ component: a game may itself contain a folder
        // named roms. Match a whole component, never e.g. myroms/.
        const std::size_t roms = path.find("/roms/");
        return roms == std::string::npos ? path : path.substr(roms + 6);
    }
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::vector<Argument> Forwarder::resolved_args() const
{
    std::vector<Argument> args;
    const bool stream = is_stream_target(target);
    if (stream)
    {
        if (!pc.empty())
            args.push_back({"--pc", pc});
        if (!app.empty())
            args.push_back({"--app", app});
    }
    else if (!rom.empty())
        args.push_back(takes_game_path(target) ? Argument{rom, ""} : Argument{"--rom", rom});
    for (const Argument &argument : extra_args)
        args.push_back(argument);
    if (exit_after_game)
        args.push_back({stream ? "--exit-after-stream" : "--exit-after-game", ""});
    return args;
}

std::string new_title_id(const std::string &forwarders_root)
{
    char id[PSFWD_TITLE_ID_SIZE];
    if (!psfwd_new_title_id(forwarders_root.c_str(), id))
        return "PPSA99200";
    return id;
}

bool valid_title_id(const std::string &id)
{
    return psfwd_valid_title_id(id.c_str()) != 0;
}

const char *default_badge_for_target(const std::string &target)
{
    if (target == "PPSA99248" || target == "PPSA98510")
        return "ps1.png";
    if (target == "PPSA99203" || target == "PPSA99249")
        return "ps2.png";
    if (target == "PPSA99008" || target == "PPSA99016")
        return "switch.png";
    if (target == "PPSA99360")
        return "nintendo.png";
    if (target == "PPSA99021")
        return "switch-2.png";
    if (target == "PPSA50011" || target == "PPSA83600" || target == "PPSA50360" ||
        target == "PPSA93442")
        return "x360.png";
    if (target == "PPSA99764")
        return "gc.png";
    if (target == "PPSA99002")
        return "steam.png";
    if (target == "PPSA99247")
        return "dreamcast.png";
    if (target == "PPSA98642")
        return "saturn.png";
    if (target == "PPSA98646" || target == "PPSA99922")
        return "snes.png";
    if (target == "PPSA98643" || target == "PPSA99925")
        return "tg16.png";
    if (target == "PPSA99921" || target == "PPSA98645")
        return "genesis.png";
    if (target == "PPSA98647")
        return "nintendo.png";
    if (target == "PPSA99924")
        return "mame.png";
    if (target == "PPSA99927")
        return "atari-2600.png";
    return nullptr;
}

std::string resolve_badge_file(const std::string &target, const std::string &badge_override)
{
    if (badge_override == "none")
        return {};
    if (!badge_override.empty())
        return badge_override;
    const char *def = default_badge_for_target(target);
    return def != nullptr ? std::string(def) : std::string{};
}

std::vector<std::string> list_platform_badges(const std::string &badges_dir)
{
    std::vector<std::string> out;
    DIR *dir = ::opendir(badges_dir.c_str());
    if (dir == nullptr)
        return out;
    while (const dirent *entry = ::readdir(dir))
    {
        const std::string name = entry->d_name;
        if (name.size() > 4 && name[0] != '.' &&
            name.compare(name.size() - 4, 4, ".png") == 0)
            out.push_back(name);
    }
    ::closedir(dir);
    std::sort(out.begin(), out.end());
    return out;
}

std::string badge_display_name(const std::string &filename)
{
    if (filename.empty())
        return "Auto";
    if (filename == "none")
        return "None";
    std::string stem = filename;
    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".png") == 0)
        stem.resize(stem.size() - 4);
    if (stem == "ps1") return "PS1";
    if (stem == "ps2") return "PS2";
    if (stem == "ps3") return "PS3";
    if (stem == "ps4") return "PS4";
    if (stem == "ps5") return "PS5";
    if (stem == "psone") return "PSone";
    if (stem == "psp") return "PSP";
    if (stem == "psvita") return "PS Vita";
    if (stem == "x360") return "Xbox 360";
    if (stem == "gc") return "GameCube";
    if (stem == "wiiu") return "Wii U";
    if (stem == "nds") return "Nintendo DS";
    if (stem == "3ds") return "Nintendo 3DS";
    if (stem == "n64") return "Nintendo 64";
    if (stem == "nes") return "NES";
    if (stem == "snes") return "SNES";
    if (stem == "gb") return "Game Boy";
    if (stem == "gbc") return "Game Boy Color";
    if (stem == "gba") return "Game Boy Advance";
    if (stem == "tg16") return "TurboGrafx-16 / PCE";
    if (stem == "mame") return "Arcade / MAME";
    if (stem == "pc") return "PC";
    if (stem == "gog") return "GOG";
    if (stem == "ea-play") return "EA Play";
    if (stem == "quest-vr") return "Quest VR";
    if (stem == "sega-cd") return "Sega CD";
    if (stem == "genesis-32x") return "Genesis 32X";
    if (stem == "megadrive-32x") return "Mega Drive 32X";
    if (stem == "saturn-jp") return "Sega Saturn (JP)";
    if (stem == "xbox-series-x") return "Xbox Series X";
    std::string label;
    bool cap = true;
    for (char c : stem)
    {
        if (c == '-' || c == '_')
        {
            label.push_back(' ');
            cap = true;
        }
        else
        {
            label.push_back(cap ? static_cast<char>(std::toupper(static_cast<unsigned char>(c)))
                                : c);
            cap = false;
        }
    }
    return label;
}

} // namespace fwd
