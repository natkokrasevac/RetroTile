// ps5fwdgen - Crux2's PS2 game library (PCSX2.ini folders and cached covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/crux2_library.hpp"

#include "fwd/ps2_library.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <dirent.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fwd
{

namespace
{

std::string trim(std::string_view s)
{
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return std::string(s.substr(a, b - a));
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (char &c : out)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string basename_of(std::string_view path)
{
    const std::size_t slash = path.find_last_of('/');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::string dirname_of(std::string_view path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
}

std::string extension_of(std::string_view name)
{
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0)
        return {};
    return lower(name.substr(dot + 1));
}

std::string stem_of(std::string_view name)
{
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0)
        return std::string(name);
    return std::string(name.substr(0, dot));
}

bool is_file(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool is_dir(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_ps2_ext(std::string_view ext)
{
    return ext == "chd" || ext == "iso" || ext == "bin" || ext == "cso" || ext == "zso" ||
           ext == "gz" || ext == "elf";
}

std::vector<std::string> configured_folders(const std::string &install_root)
{
    std::vector<std::string> folders;
    auto push_unique = [&](const std::string &dir)
    {
        if (dir.empty())
            return;
        for (const std::string &existing : folders)
            if (existing == dir)
                return;
        folders.push_back(dir);
    };

    if (std::FILE *in = std::fopen((install_root + "/inis/PCSX2.ini").c_str(), "r"))
    {
        char buf[1024];
        bool in_gamelist = false;
        while (std::fgets(buf, sizeof(buf), in))
        {
            const std::string line = trim(buf);
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            if (line.front() == '[' && line.back() == ']')
            {
                in_gamelist = (line == "[GameList]");
                continue;
            }
            if (!in_gamelist)
                continue;
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = trim(std::string_view(line).substr(0, eq));
            if (key == "RecursivePaths" || key == "Paths")
                push_unique(trim(std::string_view(line).substr(eq + 1)));
        }
        std::fclose(in);
    }

    push_unique(install_root + "/games");
    return folders;
}

// Reuse PS5SX2's serial cache if present on disk so Crux2 covers (<SERIAL>.png)
// match automatically even without parsing Crux2's binary gamelist.cache.
std::unordered_map<std::string, std::string> load_known_serials()
{
    std::unordered_map<std::string, std::string> path_to_serial;
    for (const char *cache_file :
         {"/data/PCSX2/chd-serials.txt", "/data/PCSX2/usb-games.txt"})
    {
        std::FILE *in = std::fopen(cache_file, "r");
        if (!in)
            continue;
        char buf[2048];
        while (std::fgets(buf, sizeof(buf), in))
        {
            std::string line = trim(buf);
            if (line.empty() || line[0] == '#')
                continue;
            const std::size_t sep = line.find('\t');
            const std::size_t pipe = line.find('|');
            const std::size_t pos = sep != std::string::npos ? sep : pipe;
            if (pos == std::string::npos)
                continue;
            const std::string a = trim(std::string_view(line).substr(0, pos));
            const std::string rest = trim(std::string_view(line).substr(pos + 1));
            const std::size_t next = rest.find_first_of("\t|");
            const std::string b =
                trim(next == std::string::npos ? std::string_view(rest)
                                               : std::string_view(rest).substr(0, next));
            if (!a.empty() && !b.empty())
            {
                if (a.front() == '/')
                    path_to_serial[a] = b;
                else if (b.front() == '/')
                    path_to_serial[b] = a;
            }
        }
        std::fclose(in);
    }
    return path_to_serial;
}

std::string find_cover(const std::string &covers_dir, const std::string &serial,
                       const std::string &rom_path)
{
    if (!serial.empty())
    {
        for (const std::string &dir : {covers_dir, std::string("/data/PCSX2/covers")})
        {
            for (const char *ext : {".png", ".jpg", ".jpeg"})
            {
                const std::string candidate = dir + "/" + serial + ext;
                if (is_file(candidate))
                    return candidate;
            }
        }
    }
    const std::string dir = dirname_of(rom_path);
    const std::string s = stem_of(basename_of(rom_path));
    if (!dir.empty() && !s.empty())
    {
        for (const char *ext : {".png", ".jpg", ".jpeg"})
        {
            const std::string candidate = dir + "/" + s + ext;
            if (is_file(candidate))
                return candidate;
        }
    }
    return {};
}

void scan_dir(const std::string &folder, int depth, const std::string &covers_dir,
              const std::unordered_map<std::string, std::string> &serials,
              std::unordered_set<std::string> &seen, std::vector<LibraryGame> &out)
{
    if (depth > 2)
        return;
    DIR *dir = ::opendir(folder.c_str());
    if (!dir)
        return;
    std::vector<std::string> names;
    while (const dirent *ent = ::readdir(dir))
        if (ent->d_name[0] != '.')
            names.emplace_back(ent->d_name);
    ::closedir(dir);
    std::sort(names.begin(), names.end());

    for (const std::string &name : names)
    {
        const std::string full = folder + "/" + name;
        if (is_dir(full))
        {
            scan_dir(full, depth + 1, covers_dir, serials, seen, out);
            continue;
        }
        const std::string ext = extension_of(name);
        if (!is_ps2_ext(ext) || seen.count(full))
            continue;
        seen.insert(full);
        LibraryGame game;
        game.name = ps2_game_title(full);
        game.path = full;
        game.kind = upper(ext);
        const auto it = serials.find(full);
        const std::string serial = it != serials.end() ? it->second : std::string();
        game.cover = find_cover(covers_dir, serial, full);
        out.push_back(std::move(game));
    }
}

} // namespace

std::vector<LibraryGame> read_crux2_library(const std::string &install_root)
{
    std::vector<LibraryGame> out;
    std::unordered_set<std::string> seen;
    const std::string covers_dir = install_root + "/covers";
    const auto serials = load_known_serials();

    for (const std::string &folder : configured_folders(install_root))
        scan_dir(folder, 0, covers_dir, serials, seen, out);

    std::sort(out.begin(), out.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              { return lower(a.name) < lower(b.name); });
    return out;
}

} // namespace fwd
