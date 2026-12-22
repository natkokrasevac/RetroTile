// ps5fwdgen - PS5-ECAM (PlayTendoh) multi-system game library (Switch, Wii U, 3DS, DS).
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/ecam_library.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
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

std::string join(const std::string &root, const std::string &name)
{
    if (root.empty())
        return name;
    return root + (root.back() == '/' ? "" : "/") + name;
}

bool is_regular_file(const std::string &path)
{
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string read_text(const std::string &path, std::size_t limit)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        return {};
    std::string text(limit + 1, '\0');
    const std::size_t got = std::fread(text.data(), 1, text.size(), file);
    const bool ok = std::ferror(file) == 0 && got <= limit;
    std::fclose(file);
    text.resize(ok ? got : 0);
    return text;
}

std::string trim(std::string_view view)
{
    while (!view.empty() && std::isspace(static_cast<unsigned char>(view.front())))
        view.remove_prefix(1);
    while (!view.empty() && std::isspace(static_cast<unsigned char>(view.back())))
        view.remove_suffix(1);
    return std::string(view);
}

std::string find_cover(const std::string &data_root, const char *system_key,
                       std::string_view game_id, std::string_view title_id)
{
    static constexpr const char *kExts[] = {".tga", ".png", ".jpg", ".jpeg"};
    const std::string boxart_dir = join(join(join(data_root, "covers"), "boxart"), system_key);
    const std::string flat_dir = join(data_root, "covers");

    const auto probe = [&](const std::string &dir, std::string_view id) -> std::string
    {
        if (id.empty())
            return {};
        for (const char *ext : kExts)
        {
            const std::string candidate = join(dir, std::string(id) + ext);
            if (is_regular_file(candidate))
                return candidate;
        }
        return {};
    };

    if (std::string found = probe(boxart_dir, game_id); !found.empty())
        return found;
    if (std::string found = probe(boxart_dir, title_id); !found.empty())
        return found;
    if (std::string found = probe(flat_dir, game_id); !found.empty())
        return found;
    return probe(flat_dir, title_id);
}

} // namespace

std::string ecam_game_title(std::string_view path)
{
    const std::size_t slash = path.find_last_of("/\\");
    std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);

    const std::size_t dot = name.find_last_of('.');
    if (dot != std::string_view::npos && dot > 0)
        name = name.substr(0, dot);

    // Strip trailing (...) and [...] dump tags.
    while (!name.empty())
    {
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
            name.remove_suffix(1);
        if (name.empty())
            break;
        const char close = name.back();
        const char open = close == ']' ? '[' : (close == ')' ? '(' : '\0');
        if (open == '\0')
            break;
        const std::size_t pos = name.find_last_of(open);
        if (pos == std::string_view::npos || pos == 0)
            break;
        name = name.substr(0, pos);
    }

    std::string cleaned = trim(name);
    return cleaned.empty() ? std::string(path) : cleaned;
}

std::vector<LibraryGame> read_ecam_library(const std::string &data_root)
{
    std::vector<LibraryGame> out;
    const std::string text = read_text(join(data_root, "library.json"), 4u * 1024u * 1024u);
    if (text.empty())
        return out;

    json::Value root;
    if (!json::parse(text, root) || !root.is_object())
        return out;

    struct SystemSpec
    {
        const char *key;
        const char *label;
    };
    static constexpr SystemSpec kSystems[] = {
        {"switch", "Switch"},
        {"wiiu", "Wii U"},
        {"3ds", "3DS"},
        {"ds", "DS"},
    };

    std::unordered_set<std::string> seen;
    for (const SystemSpec &sys : kSystems)
    {
        const json::Value *arr = root.find(sys.key);
        if (arr == nullptr || !arr->is_array())
            continue;
        for (const json::Value &entry : arr->items())
        {
            if (!entry.is_object())
                continue;
            const std::string_view path_sv = entry.get("path").as_string();
            if (path_sv.empty())
                continue;
            const std::string path(path_sv);
            if (!seen.insert(path).second)
                continue;

            LibraryGame game;
            game.path = path;
            game.location = path;

            const std::string_view name_sv = entry.get("name").as_string();
            game.name = !name_sv.empty() ? std::string(name_sv) : ecam_game_title(path);

            const std::string_view fmt_sv = entry.get("format").as_string();
            game.kind = fmt_sv.empty() ? std::string(sys.label)
                                       : (std::string(sys.label) + " / " + std::string(fmt_sv));

            game.cover = find_cover(data_root, sys.key, entry.get("gameId").as_string(),
                                    entry.get("titleId").as_string());
            out.push_back(std::move(game));
        }
    }

    std::sort(out.begin(), out.end(),
              [](const LibraryGame &a, const LibraryGame &b)
              {
                  const std::string la = lower(a.name);
                  const std::string lb = lower(b.name);
                  if (la != lb)
                      return la < lb;
                  return a.path < b.path;
              });
    return out;
}

} // namespace fwd
