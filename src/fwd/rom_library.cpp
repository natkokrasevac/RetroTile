// ps5fwdgen - Generic ROM library scanner for standalone PS5 emulators.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/rom_library.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <dirent.h>
#include <set>
#include <sys/stat.h>

namespace fwd
{

namespace
{

constexpr int kMaxDepth = 5;

std::string to_lower(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string to_upper(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool is_dir(const std::string &path)
{
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_file(const std::string &path)
{
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string file_ext_lower(const std::string &name)
{
    const std::size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0)
        return {};
    return to_lower(name.substr(dot));
}

std::string file_stem(const std::string &path)
{
    const std::size_t slash = path.find_last_of('/');
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::size_t dot = base.rfind('.');
    if (dot != std::string::npos && dot > 0)
        base.resize(dot);
    return base;
}

std::string trim_copy(std::string s)
{
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

// Parse game = <dir> and cover = <dir> entries from PSFlyCast's folders.cfg.
void append_flycast_folders_cfg(const std::string &cfg_path, std::vector<std::string> &roots,
                                std::vector<std::string> &cover_roots)
{
    std::FILE *fp = std::fopen(cfg_path.c_str(), "rb");
    if (!fp)
        return;
    char line[1024];
    while (std::fgets(line, sizeof(line), fp) != nullptr)
    {
        const std::string s = trim_copy(line);
        if (s.empty() || s[0] == '#')
            continue;
        const std::size_t eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = to_lower(trim_copy(s.substr(0, eq)));
        std::string dir = trim_copy(s.substr(eq + 1));
        while (dir.size() > 1 && dir.back() == '/')
            dir.pop_back();
        if (dir.empty() || dir[0] != '/' || !is_dir(dir))
            continue;
        if (key == "game" || key == "games")
            roots.push_back(std::move(dir));
        else if (key == "cover" || key == "covers")
            cover_roots.push_back(std::move(dir));
    }
    std::fclose(fp);
}

// Parse Dreamcast.ContentPath entries from PSFlyCast's emu.cfg (semicolon-separated).
void append_flycast_cfg_dirs(const std::string &cfg_path, std::vector<std::string> &roots)
{
    std::FILE *fp = std::fopen(cfg_path.c_str(), "rb");
    if (!fp)
        return;
    char line[1024];
    while (std::fgets(line, sizeof(line), fp) != nullptr)
    {
        std::string s = trim_copy(line);
        constexpr const char *kKey = "Dreamcast.ContentPath";
        if (s.rfind(kKey, 0) != 0)
            continue;
        const std::size_t eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        std::string rhs = trim_copy(s.substr(eq + 1));
        std::size_t pos = 0;
        while (pos < rhs.size())
        {
            const std::size_t sep = rhs.find(';', pos);
            std::string dir = trim_copy(
                rhs.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos));
            while (dir.size() > 1 && dir.back() == '/')
                dir.pop_back();
            if (!dir.empty() && dir[0] == '/' && is_dir(dir))
                roots.push_back(std::move(dir));
            if (sep == std::string::npos)
                break;
            pos = sep + 1;
        }
    }
    std::fclose(fp);
}

// Collect case-insensitive matching top-level subfolders on /mnt/usb0..7 and /mnt/ext0..1.
void append_usb_named_dirs(const std::vector<const char *> &names, std::vector<std::string> &roots)
{
    std::vector<std::string> drives;
    for (int i = 0; i < 8; ++i)
        drives.push_back("/mnt/usb" + std::to_string(i));
    drives.push_back("/mnt/ext0");
    drives.push_back("/mnt/ext1");

    for (const std::string &drive : drives)
    {
        DIR *dir = ::opendir(drive.c_str());
        if (!dir)
            continue;
        struct dirent *entry = nullptr;
        while ((entry = ::readdir(dir)) != nullptr)
        {
            const std::string dname = entry->d_name;
            if (dname.empty() || dname[0] == '.')
                continue;
            const std::string lower = to_lower(dname);
            bool match = false;
            for (const char *want : names)
            {
                if (lower == want)
                {
                    match = true;
                    break;
                }
            }
            if (!match)
                continue;
            const std::string full = drive + "/" + dname;
            if (is_dir(full))
                roots.push_back(full);
        }
        ::closedir(dir);
    }
}

void append_usb_rel_dirs(const std::vector<const char *> &rel_paths,
                         std::vector<std::string> &roots)
{
    std::vector<std::string> drives;
    for (int i = 0; i < 8; ++i)
        drives.push_back("/mnt/usb" + std::to_string(i));
    drives.push_back("/mnt/ext0");
    drives.push_back("/mnt/ext1");

    for (const std::string &drive : drives)
    {
        if (!is_dir(drive))
            continue;
        for (const char *rel : rel_paths)
        {
            const std::string full = drive + "/" + rel;
            if (is_dir(full))
                roots.push_back(full);
        }
    }
}

// Parse usb_folder=<name> from YmirStation / CycleStation / TurboStation's .ini
// and add <drive>/<name> and <drive>/<name>/games across USB and extended drives.
void append_station_usb_dirs(const std::string &ini_path, const std::string &legacy_ini_path,
                             const char *default_folder, std::vector<std::string> &roots)
{
    std::string folder = default_folder != nullptr ? default_folder : "";
    std::FILE *fp = std::fopen(ini_path.c_str(), "rb");
    if (!fp && !legacy_ini_path.empty())
        fp = std::fopen(legacy_ini_path.c_str(), "rb");
    if (fp)
    {
        char line[512];
        while (std::fgets(line, sizeof(line), fp) != nullptr)
        {
            const std::string s = trim_copy(line);
            constexpr const char *kKey = "usb_folder=";
            if (s.rfind(kKey, 0) == 0)
            {
                std::string val = trim_copy(s.substr(11));
                while (!val.empty() && val.front() == '/')
                    val.erase(val.begin());
                while (!val.empty() && val.back() == '/')
                    val.pop_back();
                folder = std::move(val);
                break;
            }
        }
        std::fclose(fp);
    }
    if (folder.empty())
        return;
    const std::string with_games = folder + "/games";
    append_usb_rel_dirs({folder.c_str(), with_games.c_str()}, roots);
}

std::string find_cover(const std::string &rom_path, const std::string &stem,
                       const std::vector<std::string> &cover_roots)
{
    // Check beside the ROM first (e.g. <stem>.png / <stem>.jpg).
    const std::size_t slash = rom_path.find_last_of('/');
    if (slash != std::string::npos)
    {
        const std::string dir = rom_path.substr(0, slash);
        for (const char *ext : {".png", ".jpg", ".jpeg"})
        {
            const std::string beside = dir + "/" + stem + ext;
            if (is_file(beside))
                return beside;
        }
    }
    for (const std::string &root : cover_roots)
    {
        for (const char *ext : {".png", ".jpg", ".jpeg"})
        {
            const std::string candidate = root + "/" + stem + ext;
            if (is_file(candidate))
                return candidate;
        }
    }
    return {};
}

void scan_dir(const std::string &dir_path, const std::set<std::string> &exts,
              bool skip_bin_with_cue, const std::vector<std::string> &cover_roots, int depth,
              std::set<std::string> &seen, std::vector<LibraryGame> &out)
{
    if (depth > kMaxDepth)
        return;
    DIR *dir = ::opendir(dir_path.c_str());
    if (!dir)
        return;

    std::vector<std::string> files;
    std::vector<std::string> subdirs;
    bool has_cue = false;

    struct dirent *entry = nullptr;
    while ((entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        const std::string full = dir_path + "/" + name;
        if (is_dir(full))
        {
            subdirs.push_back(full);
            continue;
        }
        if (!is_file(full))
            continue;
        const std::string ext = file_ext_lower(name);
        if (ext == ".cue" || ext == ".m3u" || ext == ".gdi")
            has_cue = true;
        if (exts.count(ext) != 0)
            files.push_back(full);
    }
    ::closedir(dir);

    for (const std::string &full : files)
    {
        const std::string ext = file_ext_lower(full);
        if (skip_bin_with_cue && has_cue && ext == ".bin")
            continue;
        if (!seen.insert(full).second)
            continue;
        const std::string stem = file_stem(full);
        LibraryGame game;
        game.name = rom_library_title(full);
        game.path = full;
        game.location = full;
        game.kind = ext.size() > 1 ? to_upper(ext.substr(1)) : std::string{};
        game.cover = find_cover(full, stem, cover_roots);
        out.push_back(std::move(game));
    }

    for (const std::string &sub : subdirs)
        scan_dir(sub, exts, skip_bin_with_cue, cover_roots, depth + 1, seen, out);
}

} // namespace

bool is_generic_rom_library(GameLibrary library)
{
    switch (library)
    {
    case GameLibrary::flycast:
    case GameLibrary::ymirstation:
    case GameLibrary::cyclestation:
    case GameLibrary::turbostation:
    case GameLibrary::megastation:
    case GameLibrary::redstation:
    case GameLibrary::snes9x:
    case GameLibrary::genplus:
    case GameLibrary::fbneo:
    case GameLibrary::beetlepce:
    case GameLibrary::stella:
    case GameLibrary::mariachii:
        return true;
    default:
        return false;
    }
}

std::vector<std::string> rom_library_extensions(GameLibrary library)
{
    switch (library)
    {
    case GameLibrary::flycast:
        return {".chd", ".cdi", ".gdi", ".cue", ".m3u", ".lst", ".zip", ".7z", ".dat", ".elf"};
    case GameLibrary::ymirstation:
        return {".chd", ".cue", ".iso", ".m3u", ".ccd", ".mds"};
    case GameLibrary::cyclestation:
        return {".sfc", ".smc", ".zip"};
    case GameLibrary::turbostation:
        return {".pce", ".sgx", ".chd", ".cue", ".m3u", ".zip"};
    case GameLibrary::megastation:
        return {".md", ".bin", ".gen", ".smd", ".32x", ".chd", ".cue", ".iso", ".m3u", ".zip"};
    case GameLibrary::redstation:
        return {".vb", ".vboy", ".zip"};
    case GameLibrary::snes9x:
        return {".sfc", ".smc", ".swc", ".fig", ".bs", ".st", ".zip", ".7z", ".gz"};
    case GameLibrary::genplus:
        return {".md",  ".gen", ".smd", ".bin", ".sms", ".gg",
                ".sg",  ".chd", ".cue", ".iso", ".zip", ".7z"};
    case GameLibrary::fbneo:
        return {".zip", ".7z"};
    case GameLibrary::beetlepce:
        return {".pce", ".sgx", ".chd", ".cue", ".ccd", ".m3u", ".zip", ".7z"};
    case GameLibrary::stella:
        return {".a26", ".a52", ".a78", ".lnx", ".lyx", ".o", ".bin", ".rom", ".zip", ".7z"};
    case GameLibrary::mariachii:
        return {".nup", ".nro"};
    default:
        return {};
    }
}

std::string rom_library_title(const std::string &path)
{
    std::string name = file_stem(path);
    for (char &c : name)
        if (c == '_')
            c = ' ';
    return trim_copy(name);
}

std::vector<LibraryGame> read_rom_library(GameLibrary library)
{
    if (!is_generic_rom_library(library))
        return {};

    std::vector<std::string> roots;
    std::vector<std::string> cover_roots;
    bool skip_bin_with_cue = false;

    switch (library)
    {
    case GameLibrary::flycast:
        roots.push_back("/data/homebrew/PPSA99247/games");
        append_flycast_folders_cfg("/data/homebrew/PPSA99247/folders.cfg", roots, cover_roots);
        append_flycast_cfg_dirs("/data/homebrew/PPSA99247/emu.cfg", roots);
        append_usb_named_dirs({"flycast", "dreamcast", "dc", "naomi", "atomiswave", "arcade"},
                              roots);
        cover_roots.push_back("/data/homebrew/PPSA99247/covers");
        skip_bin_with_cue = true;
        break;
    case GameLibrary::ymirstation:
        roots.push_back("/data/YmirStation/games");
        roots.push_back("/data/YmirPS5/games");
        append_station_usb_dirs("/data/YmirStation/YmirStation.ini",
                                "/data/YmirStation/SwanStationPS5.ini", "saturn", roots);
        append_usb_rel_dirs({"YmirStation/games", "YmirPS5/games", "YmirStation", "YmirPS5"},
                            roots);
        cover_roots.push_back("/data/YmirStation/covers");
        skip_bin_with_cue = true;
        break;
    case GameLibrary::cyclestation:
        roots.push_back("/data/CycleStation/games");
        append_station_usb_dirs("/data/CycleStation/CycleStation.ini",
                                "/data/CycleStation/SwanStationPS5.ini", "snes", roots);
        append_usb_rel_dirs({"CycleStation/games", "CycleStation"}, roots);
        cover_roots.push_back("/data/CycleStation/covers");
        break;
    case GameLibrary::turbostation:
        roots.push_back("/data/TurboStation/games");
        append_station_usb_dirs("/data/TurboStation/TurboStation.ini",
                                "/data/TurboStation/SwanStationPS5.ini", "pce", roots);
        append_usb_rel_dirs({"TurboStation/games", "TurboStation"}, roots);
        cover_roots.push_back("/data/TurboStation/covers");
        skip_bin_with_cue = true;
        break;
    case GameLibrary::megastation:
        roots.push_back("/data/MegaStation/games");
        append_station_usb_dirs("/data/MegaStation/MegaStation.ini",
                                "/data/MegaStation/SwanStationPS5.ini", "md", roots);
        append_usb_rel_dirs({"MegaStation/games", "MegaStation"}, roots);
        cover_roots.push_back("/data/MegaStation/covers");
        skip_bin_with_cue = true;
        break;
    case GameLibrary::redstation:
        roots.push_back("/data/RedStation/games");
        append_station_usb_dirs("/data/RedStation/RedStation.ini",
                                "/data/RedStation/SwanStationPS5.ini", "vb", roots);
        append_usb_rel_dirs({"RedStation/games", "RedStation"}, roots);
        cover_roots.push_back("/data/RedStation/covers");
        break;
    case GameLibrary::snes9x:
        roots.push_back("/data/snes9x/roms");
        append_usb_rel_dirs({"snes9x/roms"}, roots);
        cover_roots.push_back("/data/snes9x/covers");
        break;
    case GameLibrary::genplus:
        roots.push_back("/data/genplus/roms");
        append_usb_rel_dirs({"genplus/roms"}, roots);
        cover_roots = {"/data/genplus/covers/MegaDrive",    "/data/genplus/covers/SegaCD",
                       "/data/genplus/covers/MasterSystem", "/data/genplus/covers/GameGear",
                       "/data/genplus/covers/SG1000",       "/data/genplus/covers"};
        skip_bin_with_cue = true;
        break;
    case GameLibrary::fbneo:
        roots.push_back("/data/fbneo/roms");
        append_usb_rel_dirs({"fbneo/roms"}, roots);
        cover_roots = {"/data/fbneo/covers/FBNeo", "/data/fbneo/covers"};
        break;
    case GameLibrary::beetlepce:
        roots.push_back("/data/pce/roms");
        append_usb_rel_dirs({"pce/roms"}, roots);
        cover_roots = {"/data/pce/covers/PCEngine", "/data/pce/covers/SuperGrafx",
                       "/data/pce/covers/PCEngineCD", "/data/pce/covers"};
        skip_bin_with_cue = true;
        break;
    case GameLibrary::stella:
        roots.push_back("/data/stella/roms");
        append_usb_rel_dirs({"stella/roms"}, roots);
        cover_roots = {"/data/stella/covers/Atari2600", "/data/stella/covers/Atari5200",
                       "/data/stella/covers/Atari7800", "/data/stella/covers/AtariLynx",
                       "/data/stella/covers"};
        break;
    case GameLibrary::mariachii:
        roots.push_back("/data/mariachii/roms");
        append_usb_rel_dirs({"mariachii/roms"}, roots);
        cover_roots.push_back("/data/mariachii/covers");
        break;
    default:
        return {};
    }

    const std::vector<std::string> ext_list = rom_library_extensions(library);
    const std::set<std::string> exts(ext_list.begin(), ext_list.end());
    std::set<std::string> seen;
    std::vector<LibraryGame> games;

    for (const std::string &root : roots)
    {
        if (is_dir(root))
            scan_dir(root, exts, skip_bin_with_cue, cover_roots, 0, seen, games);
    }

    std::sort(games.begin(), games.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              {
                  const std::string la = to_lower(a.name);
                  const std::string lb = to_lower(b.name);
                  return la != lb ? la < lb : a.path < b.path;
              });
    return games;
}

} // namespace fwd
