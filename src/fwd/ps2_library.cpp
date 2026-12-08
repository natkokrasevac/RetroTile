// ps5fwdgen - PS5SX2's PS2 game library (folders, cached titles and covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/ps2_library.hpp"

#include "fwd/rom_name.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unordered_map>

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

std::string rom_kind(const std::string &name)
{
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= name.size())
        return {};
    const std::string ext = lower(name.substr(dot + 1));
    if (ext != "chd" && ext != "iso" && ext != "bin" && ext != "cso" && ext != "zso" && ext != "gz")
        return {};
    return upper(ext);
}

std::string stem_of(const std::string &filename)
{
    const std::size_t dot = filename.find_last_of('.');
    return dot == std::string::npos ? filename : filename.substr(0, dot);
}

struct Ps2Config
{
    std::vector<std::string> folders;
    bool scan_subfolders = false;
};

Ps2Config read_config(const std::string &data_root)
{
    Ps2Config cfg;
    std::string text;
    if (read_text(data_root + "/gs.ini", text))
    {
        std::size_t pos = 0;
        while (pos < text.size())
        {
            const std::size_t end = text.find('\n', pos);
            std::string line =
                text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            constexpr const char *kFolders = "PS5SX2/GameFolders=";
            constexpr const char *kSub = "PS5SX2/ScanSubfolders=";
            if (line.rfind(kFolders, 0) == 0)
            {
                std::string value = line.substr(std::strlen(kFolders));
                std::size_t fp = 0;
                while (fp < value.size())
                {
                    const std::size_t comma = value.find(',', fp);
                    std::string folder = value.substr(
                        fp, comma == std::string::npos ? std::string::npos : comma - fp);
                    while (!folder.empty() && folder.back() == '/')
                        folder.pop_back();
                    if (!folder.empty())
                        cfg.folders.push_back(std::move(folder));
                    if (comma == std::string::npos)
                        break;
                    fp = comma + 1;
                }
            }
            else if (line.rfind(kSub, 0) == 0)
            {
                const std::string value = lower(line.substr(std::strlen(kSub)));
                cfg.scan_subfolders = (value == "true" || value == "1" || value == "yes");
            }
            if (end == std::string::npos)
                break;
            pos = end + 1;
        }
    }
    if (cfg.folders.empty())
        cfg.folders.push_back(data_root + "/games");
    return cfg;
}

void scan_folder(const std::string &folder, bool recursive, int depth,
                 std::vector<std::string> &out)
{
    if (depth > 4)
        return;
    DIR *dir = ::opendir(folder.c_str());
    if (dir == nullptr)
        return;
    struct dirent *entry = nullptr;
    while ((entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        const std::string path = folder + "/" + name;
        if (is_dir(path))
        {
            if (recursive)
                scan_folder(path, true, depth + 1, out);
            continue;
        }
        if (is_file(path) && !rom_kind(name).empty())
            out.push_back(path);
    }
    ::closedir(dir);
}

std::string find_cover(const std::string &data_root, const std::string &serial)
{
    if (serial.empty())
        return {};
    for (const char *ext : {".jpg", ".png", ".jpeg"})
    {
        const std::string candidate = data_root + "/covers/" + serial + ext;
        if (is_file(candidate))
            return candidate;
    }
    return {};
}

} // namespace

std::string ps2_game_title(std::string_view path)
{
    std::string title = name_from_rom(path, 120);
    // Strip trailing "(Region)" / "[Tag]" metadata blocks.
    for (;;)
    {
        while (!title.empty() && title.back() == ' ')
            title.pop_back();
        if (title.empty())
            break;
        const char close = title.back();
        const char open = close == ')' ? '(' : (close == ']' ? '[' : '\0');
        if (open == '\0')
            break;
        const std::size_t pos = title.find_last_of(open);
        if (pos == std::string::npos || pos == 0)
            break;
        title.resize(pos);
    }
    while (!title.empty() && title.back() == ' ')
        title.pop_back();
    return title.empty() ? name_from_rom(path, 60) : title;
}

std::vector<LibraryGame> read_ps2_library(const std::string &data_root)
{
    const Ps2Config cfg = read_config(data_root);

    // Map full path -> serial from chd-serials.txt
    std::unordered_map<std::string, std::string> path_serial;
    std::string text;
    if (read_text(data_root + "/chd-serials.txt", text))
    {
        std::size_t pos = 0;
        while (pos < text.size())
        {
            const std::size_t end = text.find('\n', pos);
            std::string line =
                text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            while (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::size_t first_tab = line.find('\t');
            const std::size_t last_tab = line.find_last_of('\t');
            if (first_tab != std::string::npos && last_tab != std::string::npos &&
                last_tab > first_tab && last_tab + 1 < line.size())
                path_serial[line.substr(0, first_tab)] = line.substr(last_tab + 1);
            if (end == std::string::npos)
                break;
            pos = end + 1;
        }
    }

    // Map stem -> {serial, clean_title} from usb-games.txt
    std::unordered_map<std::string, std::string> stem_title;
    std::unordered_map<std::string, std::string> stem_serial;
    if (read_text(data_root + "/usb-games.txt", text))
    {
        std::size_t pos = 0;
        while (pos < text.size())
        {
            const std::size_t end = text.find('\n', pos);
            std::string line =
                text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            while (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty() && line[0] != '#')
            {
                const std::size_t t1 = line.find('\t');
                const std::size_t t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
                if (t1 != std::string::npos && t2 != std::string::npos)
                {
                    const std::string serial = line.substr(0, t1);
                    const std::string stem = line.substr(t1 + 1, t2 - t1 - 1);
                    const std::string title = line.substr(t2 + 1);
                    if (!stem.empty())
                    {
                        if (!title.empty())
                            stem_title[stem] = title;
                        if (!serial.empty())
                            stem_serial[stem] = serial;
                    }
                }
            }
            if (end == std::string::npos)
                break;
            pos = end + 1;
        }
    }

    std::vector<std::string> files;
    for (const std::string &folder : cfg.folders)
        scan_folder(folder, cfg.scan_subfolders, 0, files);

    std::vector<LibraryGame> games;
    games.reserve(files.size());
    for (const std::string &path : files)
    {
        const std::size_t slash = path.find_last_of('/');
        const std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
        const std::string stem = stem_of(base);

        std::string serial;
        if (const auto it = path_serial.find(path); it != path_serial.end())
            serial = it->second;
        else if (const auto it2 = stem_serial.find(stem); it2 != stem_serial.end())
            serial = it2->second;

        LibraryGame game;
        game.path = path;
        game.location = path;
        game.kind = rom_kind(base);
        if (const auto it = stem_title.find(stem); it != stem_title.end())
            game.name = it->second;
        else
            game.name = ps2_game_title(base);
        game.cover = find_cover(data_root, serial);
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
