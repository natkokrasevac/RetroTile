// ps5fwdgen - Porpoise's GameCube/Wii game library (disc cache, folders, covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/porpoise_library.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <dirent.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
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

bool is_porpoise_ext(std::string_view ext)
{
    return ext == "rvz" || ext == "wbfs" || ext == "gcz" || ext == "wia" || ext == "gcm" ||
           ext == "ciso" || ext == "iso" || ext == "dol" || ext == "elf" || ext == "m3u";
}

std::string cover_for(const std::string &covers_dir, const std::string &game_id,
                      const std::string &rom_path)
{
    if (!game_id.empty())
    {
        for (const char *ext : {".png", ".jpg", ".jpeg"})
        {
            const std::string candidate = covers_dir + "/" + game_id + ext;
            if (is_file(candidate))
                return candidate;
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

std::vector<std::string> split_tabs(const std::string &line)
{
    std::vector<std::string> cols;
    std::size_t start = 0;
    while (start <= line.size())
    {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos)
        {
            cols.push_back(line.substr(start));
            break;
        }
        cols.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return cols;
}

std::vector<std::string> configured_folders(const std::string &data_root)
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

    push_unique(data_root + "/games");
    push_unique("/data/homebrew/PPSA99764/content");

    std::FILE *in = std::fopen((data_root + "/settings.ini").c_str(), "r");
    if (!in)
        return folders;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), in))
    {
        const std::string cleaned = trim(buf);
        if (cleaned.empty() || cleaned[0] == '#')
            continue;
        const std::size_t eq = cleaned.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = lower(trim(std::string_view(cleaned).substr(0, eq)));
        if (key == "folder" || key == "game_folder" || key == "extra_folder")
            push_unique(trim(std::string_view(cleaned).substr(eq + 1)));
    }
    std::fclose(in);
    return folders;
}

void scan_folder_recursive(const std::string &folder, int depth, const std::string &covers_dir,
                           std::unordered_set<std::string> &seen,
                           const std::unordered_set<std::string> &invalid_paths,
                           std::vector<LibraryGame> &out)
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
            scan_folder_recursive(full, depth + 1, covers_dir, seen, invalid_paths, out);
            continue;
        }
        const std::string ext = extension_of(name);
        if (!is_porpoise_ext(ext))
            continue;
        if (seen.count(full) || invalid_paths.count(full))
            continue;
        seen.insert(full);
        LibraryGame game;
        game.name = porpoise_game_title(full);
        game.path = full;
        game.kind = upper(ext);
        game.cover = cover_for(covers_dir, {}, full);
        out.push_back(std::move(game));
    }
}

} // namespace

std::string porpoise_game_title(std::string_view path)
{
    std::string raw = stem_of(basename_of(path));
    // Strip trailing parenthetical/bracketed region & language tags.
    while (!raw.empty())
    {
        raw = trim(raw);
        if (raw.size() >= 2 && (raw.back() == ')' || raw.back() == ']'))
        {
            const char open = raw.back() == ')' ? '(' : '[';
            const std::size_t pos = raw.find_last_of(open);
            if (pos != std::string::npos && pos > 0)
            {
                raw.erase(pos);
                continue;
            }
        }
        break;
    }
    raw = trim(raw);
    return raw.empty() ? basename_of(path) : raw;
}

std::vector<LibraryGame> read_porpoise_library(const std::string &data_root)
{
    std::vector<LibraryGame> out;
    std::unordered_set<std::string> seen;
    std::unordered_set<std::string> invalid_paths;
    const std::string covers_dir = data_root + "/covers";

    // 1. Read Porpoise's disc-cache.tsv (authoritative scanned GameCube/Wii discs + IDs).
    if (std::FILE *in = std::fopen((data_root + "/disc-cache.tsv").c_str(), "r"))
    {
        char buf[2048];
        while (std::fgets(buf, sizeof(buf), in))
        {
            std::string line(buf);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            const std::vector<std::string> cols = split_tabs(line);
            if (cols.size() < 5)
                continue;
            const std::string &path = cols[0];
            const std::string &invalid = cols[3];
            const std::string &game_id = cols[4];
            if (path.empty())
                continue;
            if (invalid == "1" || game_id.empty())
            {
                invalid_paths.insert(path);
                continue;
            }
            if (!is_file(path) || seen.count(path))
                continue;
            seen.insert(path);

            LibraryGame game;
            game.name = porpoise_game_title(path);
            game.path = path;
            const std::string fmt = cols.size() > 7 ? cols[7] : upper(extension_of(path));
            const std::string sys = cols.size() > 8 ? cols[8] : std::string();
            if (!sys.empty() && !fmt.empty())
                game.kind = sys + " " + fmt;
            else
                game.kind = !sys.empty() ? sys : fmt;
            game.cover = cover_for(covers_dir, game_id, path);
            out.push_back(std::move(game));
        }
        std::fclose(in);
    }

    // 2. Scan configured folders for any newly added games not yet in disc-cache.tsv.
    for (const std::string &folder : configured_folders(data_root))
        scan_folder_recursive(folder, 0, covers_dir, seen, invalid_paths, out);

    std::sort(out.begin(), out.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              { return lower(a.name) < lower(b.name); });
    return out;
}

} // namespace fwd
