// ps5fwdgen - PSSwanStation (Press5elect, PPSA99248) PS1 game library.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/psswan_library.hpp"

#include "fwd/psx_library.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unordered_set>

namespace fwd
{

namespace
{

std::string lower(std::string text)
{
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string upper(std::string text)
{
    for (char &c : text)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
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

bool read_text(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        return false;
    out.clear();
    char buf[4096];
    std::size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), file)) > 0)
        out.append(buf, got);
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

std::string trim_slash(std::string path)
{
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    return path;
}

int ext_priority(const std::string &ext)
{
    if (ext == "m3u")
        return 1;
    if (ext == "pbp")
        return 2;
    if (ext == "chd")
        return 3;
    if (ext == "cue" || ext == "ccd")
        return 4;
    if (ext == "iso" || ext == "img" || ext == "mdf")
        return 5;
    if (ext == "bin")
        return 6;
    return 0;
}

std::string ext_of(const std::string &name)
{
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= name.size())
        return {};
    return lower(name.substr(dot + 1));
}

std::string stem_of(const std::string &name)
{
    const std::size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

void add_unique(std::vector<std::string> &list, std::unordered_set<std::string> &seen,
                std::string path)
{
    path = trim_slash(std::move(path));
    if (path.empty() || !seen.insert(path).second)
        return;
    list.push_back(std::move(path));
}

void read_folders_cfg(const std::string &cfg_path, std::vector<std::string> &folders,
                      std::unordered_set<std::string> &seen)
{
    std::string text;
    if (!read_text(cfg_path, text))
        return;
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const std::size_t end = text.find('\n', pos);
        std::string line =
            text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        constexpr const char *kKey = "game_folder=";
        if (line.rfind(kKey, 0) == 0)
            add_unique(folders, seen, line.substr(std::strlen(kKey)));
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
}

void scan_dir(const std::string &folder, int depth, std::vector<std::string> &files)
{
    if (depth > 4)
        return;
    DIR *dir = ::opendir(folder.c_str());
    if (dir == nullptr)
        return;
    bool has_sheet = false;
    std::vector<std::string> entries;
    struct dirent *entry = nullptr;
    while ((entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        const std::string ext = ext_of(name);
        if (ext == "m3u" || ext == "cue" || ext == "ccd")
            has_sheet = true;
        entries.push_back(name);
    }
    ::closedir(dir);

    for (const std::string &name : entries)
    {
        const std::string path = folder + "/" + name;
        if (is_dir(path))
        {
            scan_dir(path, depth + 1, files);
            continue;
        }
        if (!is_file(path))
            continue;
        const std::string ext = ext_of(name);
        const int prio = ext_priority(ext);
        if (prio == 0)
            continue;
        // Skip raw .bin tracks when a .cue/.ccd/.m3u sheet is present in the same folder.
        if (ext == "bin" && has_sheet)
            continue;
        files.push_back(path);
    }
}

std::string find_cover(const std::vector<std::string> &cover_dirs, const std::string &game_path,
                       const std::string &stem, const std::string &title)
{
    // Check beside the disc image first.
    const std::size_t slash = game_path.find_last_of('/');
    if (slash != std::string::npos)
    {
        const std::string parent = game_path.substr(0, slash);
        for (const char *name : {"cover.png", "cover.jpg"})
        {
            const std::string cand = parent + "/" + name;
            if (is_file(cand))
                return cand;
        }
    }
    for (const std::string &dir : cover_dirs)
    {
        for (const std::string &base : {stem, title})
        {
            if (base.empty())
                continue;
            for (const char *ext : {".png", ".jpg", ".jpeg"})
            {
                const std::string cand = dir + "/" + base + ext;
                if (is_file(cand))
                    return cand;
            }
        }
    }
    return {};
}

} // namespace

std::vector<LibraryGame> read_psswan_library(const std::string &data_root)
{
    std::string app_root;
    if (read_text(std::string("/user/app/") + kPsSwanTitleId + "/mount.lnk", app_root))
    {
        while (!app_root.empty() &&
               (app_root.back() == '\n' || app_root.back() == '\r' || app_root.back() == ' '))
            app_root.pop_back();
    }
    if (app_root.empty())
        app_root = std::string("/data/homebrew/") + kPsSwanTitleId;
    std::vector<std::string> folders;
    std::unordered_set<std::string> seen_folders;

    read_folders_cfg(data_root + "/folders.cfg", folders, seen_folders);
    read_folders_cfg(app_root + "/folders.cfg", folders, seen_folders);

    add_unique(folders, seen_folders, data_root + "/games");
    add_unique(folders, seen_folders, app_root + "/games");
    for (const char *drive : {"/mnt/usb0", "/mnt/usb1", "/mnt/ext0", "/mnt/ext1"})
    {
        for (const char *sub :
             {"/psx", "/ps1", "/playstation", "/roms/psx", "/roms/ps1", "/roms/playstation"})
        {
            const std::string cand = std::string(drive) + sub;
            if (is_dir(cand))
                add_unique(folders, seen_folders, cand);
        }
    }

    std::vector<std::string> cover_dirs;
    if (is_dir(data_root + "/covers"))
        cover_dirs.push_back(data_root + "/covers");
    if (is_dir(app_root + "/covers"))
        cover_dirs.push_back(app_root + "/covers");

    std::vector<std::string> files;
    for (const std::string &folder : folders)
        if (is_dir(folder))
            scan_dir(folder, 0, files);

    std::unordered_set<std::string> seen_files;
    std::vector<LibraryGame> games;
    for (const std::string &path : files)
    {
        if (!seen_files.insert(path).second)
            continue;
        const std::size_t slash = path.find_last_of('/');
        const std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
        const std::string stem = stem_of(base);
        const std::string title = psx_game_title(base);

        LibraryGame game;
        game.path = path;
        game.location = path;
        game.name = title;
        game.kind = upper(ext_of(base));
        game.cover = find_cover(cover_dirs, path, stem, title);
        games.push_back(std::move(game));
    }

    std::sort(games.begin(), games.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              {
                  const std::string la = lower(a.name);
                  const std::string lb = lower(b.name);
                  if (la != lb)
                      return la < lb;
                  return a.path < b.path;
              });
    return games;
}

} // namespace fwd
