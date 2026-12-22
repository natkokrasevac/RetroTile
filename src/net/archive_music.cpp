// ps5fwdgen - Search and download game soundtrack MP3s from Internet Archive (archive.org).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/archive_music.hpp"

#include "core/json.hpp"
#include "net/http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace archive
{

namespace
{

std::string url_encode_query(const std::string &s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s)
    {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else if (c == ' ')
            out.push_back('+');
        else
        {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string url_encode_path(const std::string &s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s)
    {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~' || c == '/')
            out.push_back(static_cast<char>(c));
        else
        {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string to_lower(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool ends_with_ci(const std::string &s, const char *suffix)
{
    const std::string low = to_lower(s);
    const std::string suf = to_lower(suffix);
    return low.size() >= suf.size() && low.compare(low.size() - suf.size(), suf.size(), suf) == 0;
}

std::string clean_track_name(const std::string &filename)
{
    std::string s = filename;
    const std::size_t slash = s.find_last_of('/');
    if (slash != std::string::npos)
        s = s.substr(slash + 1);
    if (ends_with_ci(s, ".mp3"))
        s.resize(s.size() - 4);
    return s;
}

long parse_length_seconds(const json::Value &v)
{
    if (v.is_number())
        return static_cast<long>(v.as_number());
    if (!v.is_string())
        return 0;
    const std::string s(v.as_string());
    if (s.find(':') != std::string::npos)
        return yt::parse_clock(s);
    return static_cast<long>(std::strtod(s.c_str(), nullptr));
}

int theme_priority(const std::string &title)
{
    const std::string low = to_lower(title);
    if (low.find("title") != std::string::npos)
        return 100;
    if (low.find("main theme") != std::string::npos)
        return 95;
    if (low.find("opening") != std::string::npos)
        return 90;
    if (low.find("menu") != std::string::npos)
        return 85;
    if (low.find("theme") != std::string::npos)
        return 80;
    if (low.find("intro") != std::string::npos)
        return 75;
    return 0;
}

} // namespace

yt::Result search(const std::string &query, std::vector<yt::Video> &out)
{
    out.clear();
    if (query.empty())
        return {true, {}, {}};

    // Search audio items whose title matches the game name, sorted by popularity.
    const std::string q = "title:(" + query + ") AND mediatype:audio";
    const std::string url = "https://archive.org/advancedsearch.php?q=" + url_encode_query(q) +
                            "&fl%5B%5D=identifier,title&sort%5B%5D=downloads+desc&rows=5&output=json";
    const net::Response resp = net::get(url, {}, 15000);
    if (resp.status != 200 || resp.body.empty())
    {
        const std::string why =
            resp.status == 0 ? (resp.error.empty() ? "network error" : resp.error)
                             : ("HTTP " + std::to_string(resp.status));
        return {false, "Archive.org search failed (" + why + ")", {}};
    }

    json::Value root;
    const std::string text(resp.body.begin(), resp.body.end());
    if (!json::parse(text, root) || !root.is_object())
        return {false, "unexpected answer from Archive.org", {}};

    const json::Value &docs = root.get("response").get("docs");
    if (!docs.is_array() || docs.size() == 0)
        return {true, {}, {}};

    struct ScoredTrack
    {
        int score = 0;
        int album_rank = 0;
        int track_idx = 0;
        yt::Video video;
    };
    std::vector<ScoredTrack> tracks;

    const std::size_t max_albums = std::min<std::size_t>(docs.size(), 3u);
    for (std::size_t a = 0; a < max_albums && tracks.size() < 32; ++a)
    {
        const json::Value &doc = docs.at(a);
        const std::string ident(doc.get("identifier").as_string());
        std::string album_title(doc.get("title").as_string());
        if (ident.empty())
            continue;
        if (album_title.empty())
            album_title = ident;

        const std::string meta_url = "https://archive.org/metadata/" + ident + "/files";
        const net::Response mresp = net::get(meta_url, {}, 15000);
        if (mresp.status != 200 || mresp.body.empty())
            continue;

        json::Value mroot;
        const std::string mtext(mresp.body.begin(), mresp.body.end());
        if (!json::parse(mtext, mroot) || !mroot.is_object())
            continue;
        const json::Value &files = mroot.get("result");
        if (!files.is_array())
            continue;

        const std::string cover = "https://archive.org/services/img/" + ident;
        int idx = 0;
        for (const json::Value &f : files.items())
        {
            if (!f.is_object())
                continue;
            const std::string name(f.get("name").as_string());
            if (name.empty() || !ends_with_ci(name, ".mp3"))
                continue;
            long secs = parse_length_seconds(f.get("length"));
            if ((secs > 0 && secs < 15) || secs > yt::kMaxSeconds)
                continue;
            if (secs <= 0)
                secs = 90;

            std::string title(f.get("title").as_string());
            if (title.empty())
                title = clean_track_name(name);

            yt::Video v;
            v.id = "ia:https://archive.org/download/" + ident + "/" + url_encode_path(name);
            v.title = title;
            v.author = album_title;
            v.seconds = secs;
            v.thumbs.push_back(cover);

            tracks.push_back({theme_priority(title), static_cast<int>(a), idx++, std::move(v)});
            if (idx >= 16)
                break;
        }
    }

    std::sort(tracks.begin(), tracks.end(), [](const ScoredTrack &x, const ScoredTrack &y) {
        if (x.album_rank != y.album_rank)
            return x.album_rank < y.album_rank;
        if (x.score != y.score)
            return x.score > y.score;
        return x.track_idx < y.track_idx;
    });

    for (auto &t : tracks)
        out.push_back(std::move(t.video));
    return {true, {}, {}};
}

yt::Result download_mp3(const std::string &mp3_url, std::size_t max_bytes,
                        std::vector<unsigned char> &out_mp3, std::string &out_filename,
                        const yt::Progress &progress, const std::atomic<bool> *cancel)
{
    out_mp3.clear();
    if (mp3_url.empty())
        return {false, "missing MP3 URL", {}};

    constexpr std::size_t kChunk = 256 * 1024;
    if (progress)
        progress(0, max_bytes);

    std::size_t offset = 0;
    while (offset < max_bytes)
    {
        if (cancel != nullptr && cancel->load())
            return {false, "cancelled", {}};
        const std::size_t want = std::min(kChunk, max_bytes - offset);
        net::Response resp;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (cancel != nullptr && cancel->load())
                return {false, "cancelled", {}};
            resp = net::get_range(mp3_url, offset, want, 30000, 12000, cancel);
            if ((resp.status == 206 || (resp.status == 200 && offset == 0)) && !resp.body.empty())
                break;
            if (resp.status == 416)
                break;
        }
        if (cancel != nullptr && cancel->load())
            return {false, "cancelled", {}};
        if (resp.status == 416)
            break; // reached end of file cleanly
        if ((resp.status != 206 && !(resp.status == 200 && offset == 0)) || resp.body.empty())
        {
            if (!out_mp3.empty() && out_mp3.size() >= 64 * 1024)
                break; // already have enough MP3 data for playback & AT9 conversion
            const std::string why =
                resp.status == 0 ? (resp.error.empty() ? "network error" : resp.error)
                                 : ("HTTP " + std::to_string(resp.status));
            return {false, "Archive.org download failed (" + why + ")", {}};
        }
        out_mp3.insert(out_mp3.end(), resp.body.begin(), resp.body.end());
        offset += resp.body.size();
        if (progress)
            progress(std::min(offset, max_bytes), max_bytes);
        if (resp.body.size() < want || resp.status == 200)
            break;
    }

    if (out_mp3.empty())
        return {false, "Archive.org returned empty MP3", {}};
    if (progress)
        progress(max_bytes, max_bytes);
    out_filename = "archive_track.mp3";
    return {true, {}, {}};
}

} // namespace archive
