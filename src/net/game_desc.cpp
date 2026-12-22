// RetroTile - Fetch short storefront game descriptions (Steam Store -> Wikipedia fallback).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/game_desc.hpp"

#include "core/json.hpp"
#include "net/http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

namespace net
{

namespace
{

std::string url_encode(const std::string &s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s)
    {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else if (c == ' ')
            out += "%20";
        else
        {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string as_text(const std::vector<unsigned char> &b)
{
    return std::string(reinterpret_cast<const char *>(b.data()), b.size());
}

std::string clean_blurb(const std::string &raw, std::size_t max_chars = 180)
{
    // Strip HTML tags and collapse whitespace.
    std::string s;
    s.reserve(raw.size());
    bool in_tag = false;
    bool prev_space = true;
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        const char c = raw[i];
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        if (c == '&')
        {
            if (raw.compare(i, 5, "&amp;") == 0) { s.push_back('&'); i += 4; prev_space = false; continue; }
            if (raw.compare(i, 6, "&quot;") == 0) { s.push_back('"'); i += 5; prev_space = false; continue; }
            if (raw.compare(i, 5, "&#39;") == 0) { s.push_back('\''); i += 4; prev_space = false; continue; }
            if (raw.compare(i, 6, "&nbsp;") == 0) { if (!prev_space) { s.push_back(' '); prev_space = true; } i += 5; continue; }
        }
        if (std::isspace(static_cast<unsigned char>(c)) != 0)
        {
            if (!prev_space)
            {
                s.push_back(' ');
                prev_space = true;
            }
        }
        else
        {
            s.push_back(c);
            prev_space = false;
        }
    }
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    if (s.size() <= max_chars)
        return s;

    // Prefer ending cleanly at a sentence boundary within max_chars.
    const std::size_t dot = s.rfind(". ", max_chars);
    if (dot != std::string::npos && dot >= 48)
        return s.substr(0, dot + 1);
    const std::size_t sp = s.rfind(' ', max_chars - 3);
    if (sp != std::string::npos && sp >= 40)
        return s.substr(0, sp) + "...";
    return s.substr(0, max_chars - 3) + "...";
}

std::string normalize_cmp(const std::string &raw)
{
    std::string out;
    for (unsigned char c : raw)
        if (std::isalnum(c) != 0)
            out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string try_steam(const std::string &title)
{
    const Response sr = get("https://store.steampowered.com/api/storesearch/?term=" +
                                url_encode(title) + "&l=english&cc=US",
                            {}, 10000);
    if (sr.status != 200 || sr.body.empty())
        return {};
    json::Value root;
    if (!json::parse(as_text(sr.body), root) || !root.is_object())
        return {};
    const json::Value *items = root.find("items");
    if (items == nullptr || !items->is_array() || items->size() == 0)
        return {};

    const std::string want = normalize_cmp(title);
    long best_id = 0;
    for (std::size_t i = 0; i < items->size() && i < 6; ++i)
    {
        const json::Value &it = items->at(i);
        const std::string name(it.get("name").as_string());
        const std::string norm = normalize_cmp(name);
        if (norm == want || norm.find(want) != std::string::npos ||
            want.find(norm) != std::string::npos)
        {
            best_id = static_cast<long>(it.get("id").as_int(0));
            break;
        }
    }
    if (best_id <= 0)
        return {};

    const std::string id_str = std::to_string(best_id);
    const Response dr = get("https://store.steampowered.com/api/appdetails?appids=" + id_str +
                                "&l=english",
                            {}, 10000);
    if (dr.status != 200 || dr.body.empty())
        return {};
    json::Value droot;
    if (!json::parse(as_text(dr.body), droot) || !droot.is_object())
        return {};
    const json::Value *entry = droot.find(id_str);
    if (entry == nullptr || !entry->is_object())
        return {};
    const json::Value *data = entry->find("data");
    if (data == nullptr || !data->is_object())
        return {};
    const std::string desc(data->get("short_description").as_string());
    return clean_blurb(desc, 180);
}

std::string try_wikipedia(const std::string &title)
{
    const Response sr = get("https://en.wikipedia.org/w/api.php?action=query&list=search&srsearch=" +
                                url_encode(title + " video game") + "&srlimit=1&format=json",
                            {}, 10000);
    if (sr.status != 200 || sr.body.empty())
        return {};
    json::Value root;
    if (!json::parse(as_text(sr.body), root) || !root.is_object())
        return {};
    const json::Value *q = root.find("query");
    const json::Value *arr = q ? q->find("search") : nullptr;
    if (arr == nullptr || !arr->is_array() || arr->size() == 0)
        return {};
    const std::string page(arr->at(0).get("title").as_string());
    if (page.empty())
        return {};

    std::string slug = page;
    for (char &c : slug)
        if (c == ' ')
            c = '_';
    const Response pr =
        get("https://en.wikipedia.org/api/rest_v1/page/summary/" + url_encode(slug), {}, 10000);
    if (pr.status != 200 || pr.body.empty())
        return {};
    json::Value proot;
    if (!json::parse(as_text(pr.body), proot) || !proot.is_object())
        return {};
    const std::string extract(proot.get("extract").as_string());
    return clean_blurb(extract, 180);
}

} // namespace

std::string fetch_game_description(const std::string &game_title)
{
    if (game_title.empty())
        return {};
    std::string desc = try_steam(game_title);
    if (!desc.empty())
        return desc;
    return try_wikipedia(game_title);
}

} // namespace net
