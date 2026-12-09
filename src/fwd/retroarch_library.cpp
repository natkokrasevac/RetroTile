// ps5fwdgen - RetroArch's game library (JSON .lpl playlists and covers).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/retroarch_library.hpp"

#include "core/json.hpp"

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

bool read_file_text(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file)
        return false;
    out.clear();
    char buf[8192];
    std::size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), file)) > 0)
        out.append(buf, got);
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

std::string find_cover(const std::string &install_root, const std::string &db_name,
                       const std::string &label, const std::string &rom_path)
{
    if (!db_name.empty() && !label.empty())
    {
        const std::string db_stem = stem_of(db_name);
        for (const std::string &base :
             {install_root + "/thumbnails", install_root + "/assets/thumbnails"})
        {
            const std::string candidate = base + "/" + db_stem + "/Named_Boxarts/" + label + ".png";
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

std::string unquote(std::string_view s)
{
    std::string t = trim(s);
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"')
        return t.substr(1, t.size() - 2);
    return t;
}

void parse_core_info(const std::string &info_path, std::string &display_name,
                     std::string &extensions)
{
    std::FILE *file = std::fopen(info_path.c_str(), "r");
    if (!file)
        return;
    char buf[1024];
    std::string corename;
    while (std::fgets(buf, sizeof(buf), file))
    {
        const std::string line = trim(buf);
        if (line.empty() || line[0] == '#')
            continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = lower(trim(std::string_view(line).substr(0, eq)));
        const std::string val = unquote(std::string_view(line).substr(eq + 1));
        if (key == "display_name" && !val.empty())
            display_name = val;
        else if (key == "corename" && !val.empty())
            corename = val;
        else if (key == "supported_extensions" && !val.empty())
            extensions = lower(val);
    }
    std::fclose(file);
    if (display_name.empty())
        display_name = corename;
}

} // namespace

std::vector<RetroArchCore> read_retroarch_cores(const std::string &install_root)
{
    std::vector<RetroArchCore> out;
    const std::string cores_dir = install_root + "/cores";
    DIR *dir = ::opendir(cores_dir.c_str());
    if (!dir)
        return out;

    while (const dirent *ent = ::readdir(dir))
    {
        const std::string name = ent->d_name;
        if (name.empty() || name[0] == '.' || extension_of(name) != "so")
            continue;
        RetroArchCore core;
        core.path = "/app0/cores/" + name;
        const std::string stem = stem_of(name);
        parse_core_info(cores_dir + "/" + stem + ".info", core.name, core.extensions);
        if (core.name.empty())
            core.name = stem;
        out.push_back(std::move(core));
    }
    ::closedir(dir);

    std::sort(out.begin(), out.end(),
              [](const RetroArchCore &a, const RetroArchCore &b)
              { return lower(a.name) < lower(b.name); });
    return out;
}

std::string retroarch_core_display_name(std::string_view core_arg, const std::string &install_root)
{
    if (core_arg.empty())
        return {};
    const std::string base = basename_of(core_arg);
    const std::string stem = stem_of(base);
    std::string display;
    std::string exts;
    parse_core_info(install_root + "/cores/" + stem + ".info", display, exts);
    if (!display.empty())
        return display;
    const std::string suffix = "_libretro";
    if (stem.size() > suffix.size() &&
        stem.compare(stem.size() - suffix.size(), suffix.size(), suffix) == 0)
        return stem.substr(0, stem.size() - suffix.size());
    return stem;
}

std::string retroarch_game_title(std::string_view label_or_path)
{
    std::string raw = label_or_path.find('/') != std::string_view::npos
                          ? stem_of(basename_of(label_or_path))
                          : std::string(label_or_path);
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
    return raw.empty() ? basename_of(label_or_path) : raw;
}

std::vector<LibraryGame> read_retroarch_library(const std::string &install_root)
{
    std::vector<LibraryGame> out;
    const std::string playlists_dir = install_root + "/playlists";
    DIR *dir = ::opendir(playlists_dir.c_str());
    if (!dir)
        return out;

    std::vector<std::string> files;
    while (const dirent *ent = ::readdir(dir))
    {
        if (ent->d_name[0] == '.')
            continue;
        const std::string name = ent->d_name;
        if (extension_of(name) == "lpl")
            files.push_back(playlists_dir + "/" + name);
    }
    ::closedir(dir);
    std::sort(files.begin(), files.end());

    struct RawItem
    {
        std::string path;
        std::string label;
        std::string core_name;
        std::string db_name;
    };
    std::vector<RawItem> items;
    std::unordered_set<std::string> cue_dirs;
    std::unordered_set<std::string> seen;

    for (const std::string &file : files)
    {
        std::string text;
        if (!read_file_text(file, text))
            continue;
        json::Value root;
        if (!json::parse(text, root) || !root.is_object())
            continue;
        const json::Value *arr = root.find("items");
        if (!arr || !arr->is_array())
            continue;
        for (const json::Value &entry : arr->items())
        {
            if (!entry.is_object())
                continue;
            const json::Value *p = entry.find("path");
            if (!p || !p->is_string())
                continue;
            const std::string path(p->as_string());
            if (path.empty() || seen.count(path) || !is_file(path))
                continue;
            seen.insert(path);
            if (extension_of(basename_of(path)) == "cue")
                cue_dirs.insert(dirname_of(path));

            RawItem item;
            item.path = path;
            if (const json::Value *l = entry.find("label"); l && l->is_string())
                item.label = std::string(l->as_string());
            if (const json::Value *cn = entry.find("core_name"); cn && cn->is_string())
                item.core_name = std::string(cn->as_string());
            if (const json::Value *db = entry.find("db_name"); db && db->is_string())
                item.db_name = std::string(db->as_string());
            items.push_back(std::move(item));
        }
    }

    for (const RawItem &item : items)
    {
        const std::string ext = extension_of(basename_of(item.path));
        if (ext == "bin" && cue_dirs.count(dirname_of(item.path)))
            continue;

        LibraryGame game;
        game.name = retroarch_game_title(!item.label.empty() ? std::string_view(item.label)
                                                             : std::string_view(item.path));
        game.path = item.path;
        if (!item.core_name.empty() && item.core_name != "DETECT")
            game.kind = item.core_name;
        else
            game.kind = upper(ext);
        game.cover = find_cover(install_root, item.db_name, item.label, item.path);
        out.push_back(std::move(game));
    }

    std::sort(out.begin(), out.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              { return lower(a.name) < lower(b.name); });
    return out;
}

} // namespace fwd
