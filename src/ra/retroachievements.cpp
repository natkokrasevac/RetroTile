// ps5fwdgen - RetroAchievements client, credential auto-import, and PS5 Trophy2 sync.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ra/retroachievements.hpp"

#include "core/json.hpp"
#include "net/http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

namespace ra
{

namespace
{

constexpr const char *kBadgeCacheDir = "/data/retrotile/ra-badges";
constexpr const char *kListCacheDir = "/data/retrotile/ra-cache";
constexpr std::uint32_t kRaWarningAchievementId = 101000001u;

std::string lower_copy(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_copy(const std::string &s)
{
    std::size_t a = 0;
    while (a < s.size() &&
           (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' || s[a] == '"'))
        ++a;
    std::size_t b = s.size();
    while (b > a &&
           (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n' ||
            s[b - 1] == '"'))
        --b;
    return s.substr(a, b - a);
}

std::string ext_of(const std::string &path)
{
    const std::size_t slash = path.find_last_of('/');
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return {};
    return lower_copy(path.substr(dot + 1));
}

std::string normalize_title(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    bool in_paren = false;
    for (unsigned char c : s)
    {
        if (c == '(' || c == '[')
        {
            in_paren = true;
            continue;
        }
        if (c == ')' || c == ']')
        {
            in_paren = false;
            continue;
        }
        if (in_paren)
            continue;
        if (std::isalnum(c))
            out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string url_encode(const std::string &s)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s)
    {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out.push_back(static_cast<char>(c));
        }
        else
        {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

bool read_file_text(const std::string &path, std::string &out)
{
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return false;
    out.clear();
    char buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, n);
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

bool read_file_bytes(const std::string &path, std::vector<unsigned char> &out)
{
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return false;
    out.clear();
    unsigned char buf[65536];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.insert(out.end(), buf, buf + n);
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok && !out.empty();
}

bool write_file_bytes(const std::string &path, const unsigned char *data, std::size_t size)
{
    const std::string tmp = path + ".tmp";
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
    if (f == nullptr)
        return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    ok = std::fclose(f) == 0 && ok;
    if (ok)
        ok = ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok)
        (void)::unlink(tmp.c_str());
    return ok;
}

void ensure_dir(const std::string &path)
{
    std::size_t pos = 0;
    while (pos < path.size())
    {
        const std::size_t slash = path.find('/', pos);
        const std::string sub = (slash == std::string::npos) ? path : path.substr(0, slash);
        if (!sub.empty())
            (void)::mkdir(sub.c_str(), 0777);
        if (slash == std::string::npos)
            break;
        pos = slash + 1;
    }
}

bool parse_ini_kv(const std::string &path, const char *user_key, const char *token_key,
                  std::string &out_user, std::string &out_token)
{
    std::string text;
    if (!read_file_text(path, text))
        return false;
    std::string u;
    std::string t;
    const std::string uk = lower_copy(user_key);
    const std::string tk = lower_copy(token_key);
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const std::size_t end = text.find('\n', pos);
        const std::string line =
            text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos)
        {
            const std::string k = lower_copy(trim_copy(line.substr(0, eq)));
            const std::string v = trim_copy(line.substr(eq + 1));
            if (k == uk && !v.empty())
                u = v;
            else if (k == tk && !v.empty())
                t = v;
        }
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    if (u.empty() || t.empty())
        return false;
    out_user = std::move(u);
    out_token = std::move(t);
    return true;
}

// Scan PS5SX2 logs for "Identified game: <ID> \"<Title>\"" matching the forwarder's title.
std::uint32_t find_game_id_in_ps5sx2_logs(const std::string &display_name,
                                          const std::string &data_root)
{
    const std::string target_norm = normalize_title(display_name);
    if (target_norm.empty())
        return 0;
    const std::string log_dir = data_root + "/PCSX2/logs";
    DIR *dir = ::opendir(log_dir.c_str());
    if (dir == nullptr)
        return 0;
    std::uint32_t found = 0;
    while (found == 0)
    {
        const dirent *entry = ::readdir(dir);
        if (entry == nullptr)
            break;
        if (std::strncmp(entry->d_name, "emulog", 6) != 0)
            continue;
        std::string text;
        if (!read_file_text(log_dir + "/" + entry->d_name, text))
            continue;
        std::size_t pos = 0;
        while ((pos = text.find("Identified game: ", pos)) != std::string::npos)
        {
            pos += 17;
            char *endp = nullptr;
            const unsigned long gid = std::strtoul(text.c_str() + pos, &endp, 10);
            if (gid > 0 && endp != nullptr)
            {
                const std::size_t q1 = text.find('"', static_cast<std::size_t>(endp - text.c_str()));
                const std::size_t q2 = (q1 != std::string::npos) ? text.find('"', q1 + 1)
                                                                 : std::string::npos;
                if (q1 != std::string::npos && q2 != std::string::npos)
                {
                    const std::string title = text.substr(q1 + 1, q2 - q1 - 1);
                    if (normalize_title(title) == target_norm)
                    {
                        found = static_cast<std::uint32_t>(gid);
                        break;
                    }
                }
            }
        }
    }
    ::closedir(dir);
    return found;
}

std::uint32_t lookup_game_id_by_md5(const std::string &md5)
{
    if (md5.size() != 32)
        return 0;
    const net::Response resp =
        net::get("https://retroachievements.org/dorequest.php?r=gameid&m=" + md5);
    if (resp.status != 200 || resp.body.empty())
        return 0;
    json::Value root;
    const std::string text(resp.body.begin(), resp.body.end());
    if (!json::parse(text, root) || !root.is_object())
        return 0;
    if (const json::Value *gid = root.find("GameID"))
    {
        if (gid->is_number() && gid->as_number() > 0)
            return static_cast<std::uint32_t>(gid->as_number());
    }
    return 0;
}

bool is_variant_title(const std::string &title)
{
    if (title.find('~') != std::string::npos)
        return true; // ~Hack~, ~Prototype~, ~Demo~, ~Unlicensed~, ~Homebrew~
    if (title.find("[Subset") != std::string::npos || title.find("[subset") != std::string::npos)
        return true;
    return false;
}

std::vector<std::string> split_words(const std::string &norm)
{
    std::vector<std::string> words;
    std::size_t i = 0;
    while (i < norm.size())
    {
        while (i < norm.size() && norm[i] == ' ')
            ++i;
        std::size_t j = i;
        while (j < norm.size() && norm[j] != ' ')
            ++j;
        if (j > i)
        {
            const std::string w = norm.substr(i, j - i);
            if (w != "the" && w != "a" && w != "an" && w != "of" && w != "and")
                words.push_back(w);
        }
        i = j;
    }
    return words;
}

std::uint32_t lookup_game_id_by_title(int console_id, const std::string &display_name,
                                      const std::string &api_key,
                                      std::vector<GameCandidate> &out_candidates)
{
    out_candidates.clear();
    if (console_id <= 0 || api_key.empty())
        return 0;

    ensure_dir(kListCacheDir);
    const std::string cache_path =
        std::string(kListCacheDir) + "/console_" + std::to_string(console_id) + ".json";
    std::string text;
    if (!read_file_text(cache_path, text) || text.empty())
    {
        const std::string url =
            "https://retroachievements.org/API/API_GetGameList.php?y=" + url_encode(api_key) +
            "&i=" + std::to_string(console_id) + "&f=1";
        const net::Response resp = net::get(url, {}, 30000);
        if (resp.status != 200 || resp.body.empty())
            return 0;
        text.assign(resp.body.begin(), resp.body.end());
        (void)write_file_bytes(cache_path, resp.body.data(), resp.body.size());
    }

    return match_title_in_game_list(text, display_name, out_candidates);
}

std::vector<unsigned char> fetch_cached_image(const std::string &cache_name, const std::string &url)
{
    ensure_dir(kBadgeCacheDir);
    const std::string path = std::string(kBadgeCacheDir) + "/" + cache_name;
    std::vector<unsigned char> data;
    if (read_file_bytes(path, data))
        return data;
    const net::Response resp = net::get(url, {}, 15000);
    if (resp.status == 200 && !resp.body.empty())
    {
        (void)write_file_bytes(path, resp.body.data(), resp.body.size());
        return resp.body;
    }
    return {};
}

struct RawAchievement
{
    std::uint32_t ra_id = 0;
    int display_order = 0;
    int points = 0;
    std::string title;
    std::string description;
    std::string badge_name;
    std::string type;
    std::int64_t earned_unix = 0; // 0 = locked
};

bool fetch_game_via_web_api(std::uint32_t game_id, const Credentials &creds, bool hardcore_only,
                            std::string &out_title, std::string &out_image_icon,
                            std::vector<RawAchievement> &out_achs, std::string &error)
{
    const std::string url =
        "https://retroachievements.org/API/API_GetGameInfoAndUserProgress.php?y=" +
        url_encode(creds.api_key) + "&u=" + url_encode(creds.username) +
        "&g=" + std::to_string(game_id);
    const net::Response resp = net::get(url, {}, 25000);
    if (resp.status != 200 || resp.body.empty())
    {
        error = resp.error.empty() ? ("RA Web API HTTP " + std::to_string(resp.status)) : resp.error;
        return false;
    }
    json::Value root;
    const std::string text(resp.body.begin(), resp.body.end());
    if (!json::parse(text, root) || !root.is_object())
    {
        error = "invalid JSON from RA Web API";
        return false;
    }
    if (const json::Value *t = root.find("Title"); t && t->is_string())
        out_title = t->as_string();
    if (const json::Value *img = root.find("ImageIcon"); img && img->is_string())
        out_image_icon = img->as_string();

    const json::Value *achs = root.find("Achievements");
    if (achs == nullptr || !achs->is_object())
    {
        error = "game has no published RetroAchievements";
        return false;
    }
    out_achs.clear();
    for (const auto &[key, val] : achs->members())
    {
        (void)key;
        if (!val.is_object())
            continue;
        const json::Value *idv = val.find("ID");
        if (idv == nullptr || !idv->is_number())
            continue;
        const auto rid = static_cast<std::uint32_t>(idv->as_number());
        if (rid == kRaWarningAchievementId)
            continue;
        RawAchievement a;
        a.ra_id = rid;
        if (const json::Value *v = val.find("DisplayOrder"); v && v->is_number())
            a.display_order = static_cast<int>(v->as_number());
        if (const json::Value *v = val.find("Points"); v && v->is_number())
            a.points = static_cast<int>(v->as_number());
        if (const json::Value *v = val.find("Title"); v && v->is_string())
            a.title = v->as_string();
        if (const json::Value *v = val.find("Description"); v && v->is_string())
            a.description = v->as_string();
        if (const json::Value *v = val.find("BadgeName"); v && v->is_string())
            a.badge_name = v->as_string();
        if (const json::Value *v = val.find("type"); v && v->is_string())
            a.type = v->as_string();

        std::string earned_str;
        if (const json::Value *v = val.find("DateEarnedHardcore");
            v && v->is_string() && !v->as_string().empty())
            earned_str = v->as_string();
        else if (!hardcore_only)
        {
            if (const json::Value *v = val.find("DateEarned");
                v && v->is_string() && !v->as_string().empty())
                earned_str = v->as_string();
        }
        if (!earned_str.empty())
            a.earned_unix = parse_ra_timestamp(earned_str);
        out_achs.push_back(std::move(a));
    }
    return !out_achs.empty();
}

bool fetch_game_via_token(std::uint32_t game_id, const Credentials &creds, bool hardcore_only,
                          std::string &out_title, std::string &out_image_icon,
                          std::vector<RawAchievement> &out_achs, std::string &error)
{
    const std::string patch_url = "https://retroachievements.org/dorequest.php?r=patch&u=" +
                                  url_encode(creds.username) + "&t=" + url_encode(creds.token) +
                                  "&g=" + std::to_string(game_id);
    const net::Response patch_resp = net::get(patch_url, {}, 25000);
    if (patch_resp.status != 200 || patch_resp.body.empty())
    {
        error = patch_resp.error.empty()
                    ? ("RA patch HTTP " + std::to_string(patch_resp.status))
                    : patch_resp.error;
        return false;
    }
    json::Value root;
    const std::string text(patch_resp.body.begin(), patch_resp.body.end());
    if (!json::parse(text, root) || !root.is_object())
    {
        error = "invalid JSON from RA patch endpoint";
        return false;
    }
    const json::Value *pd = root.find("PatchData");
    if (pd == nullptr || !pd->is_object())
    {
        error = "RA login rejected or game not found";
        return false;
    }
    if (const json::Value *t = pd->find("Title"); t && t->is_string())
        out_title = t->as_string();
    if (const json::Value *img = pd->find("ImageIcon"); img && img->is_string())
        out_image_icon = img->as_string();

    // Fetch unlocked IDs
    std::unordered_map<std::uint32_t, bool> unlocked_map;
    const std::string unlocks_url =
        "https://retroachievements.org/dorequest.php?r=unlocks&u=" + url_encode(creds.username) +
        "&t=" + url_encode(creds.token) + "&g=" + std::to_string(game_id) +
        "&h=" + (hardcore_only ? "1" : "0");
    const net::Response u_resp = net::get(unlocks_url, {}, 20000);
    if (u_resp.status == 200 && !u_resp.body.empty())
    {
        json::Value uroot;
        const std::string utext(u_resp.body.begin(), u_resp.body.end());
        if (json::parse(utext, uroot) && uroot.is_object())
        {
            if (const json::Value *arr = uroot.find("UserUnlocks"); arr && arr->is_array())
            {
                for (const json::Value &v : arr->items())
                    if (v.is_number())
                        unlocked_map[static_cast<std::uint32_t>(v.as_number())] = true;
            }
        }
    }

    const json::Value *achs = pd->find("Achievements");
    if (achs == nullptr || !achs->is_array())
    {
        error = "game has no published RetroAchievements";
        return false;
    }
    const std::int64_t now_sec = static_cast<std::int64_t>(std::time(nullptr));
    out_achs.clear();
    for (const json::Value &val : achs->items())
    {
        if (!val.is_object())
            continue;
        const json::Value *flags = val.find("Flags");
        if (flags == nullptr || !flags->is_number() || static_cast<int>(flags->as_number()) != 3)
            continue;
        const json::Value *idv = val.find("ID");
        if (idv == nullptr || !idv->is_number())
            continue;
        const auto rid = static_cast<std::uint32_t>(idv->as_number());
        if (rid == kRaWarningAchievementId)
            continue;

        RawAchievement a;
        a.ra_id = rid;
        if (const json::Value *v = val.find("DisplayOrder"); v && v->is_number())
            a.display_order = static_cast<int>(v->as_number());
        if (const json::Value *v = val.find("Points"); v && v->is_number())
            a.points = static_cast<int>(v->as_number());
        if (const json::Value *v = val.find("Title"); v && v->is_string())
            a.title = v->as_string();
        if (const json::Value *v = val.find("Description"); v && v->is_string())
            a.description = v->as_string();
        if (const json::Value *v = val.find("BadgeName"); v && v->is_string())
            a.badge_name = v->as_string();
        if (const json::Value *v = val.find("Type"); v && v->is_string())
            a.type = v->as_string();
        if (unlocked_map.count(rid) > 0)
            a.earned_unix = now_sec;
        out_achs.push_back(std::move(a));
    }
    if (out_achs.empty())
    {
        error = "game has no official RetroAchievements";
        return false;
    }
    return true;
}

} // namespace

bool supports_retroachievements(const std::string &target_title_id)
{
    static constexpr const char *kSupported[] = {
        "PPSA99169", // RetroArch
        "PPSA99203", // PS5SX2
        "PPSA99249", // Crux2
        "PPSA99764", // Porpoise (GameCube)
        "PPSA99248", // PSSwanStation
        "PPSA98510", // SwanStationPS5
        "PPSA99247", // PSFlyCast
        "PPSA99922", // Snes9x PS5
        "PPSA99921", // Genesis Plus GX PS5
        "PPSA99924", // FBNeo PS5
        "PPSA99925", // Beetle PCE PS5
        "PPSA99927", // Stella PS5
    };
    for (const char *id : kSupported)
        if (target_title_id == id)
            return true;
    return false;
}

int console_id_for_target(const std::string &target_title_id, const std::string &rom_path)
{
    const std::string ext = ext_of(rom_path);
    if (target_title_id == "PPSA99203" || target_title_id == "PPSA99249")
        return 21; // PS2
    if (target_title_id == "PPSA99248" || target_title_id == "PPSA98510")
        return 12; // PS1
    if (target_title_id == "PPSA99764")
        return (ext == "wbfs" || ext == "wad") ? 0 : 16; // GameCube (RA has no Wii sets)
    if (target_title_id == "PPSA99247")
        return 40; // Dreamcast
    if (target_title_id == "PPSA99922")
        return 3; // SNES
    if (target_title_id == "PPSA99921")
    {
        if (ext == "sms")
            return 11; // Master System
        if (ext == "gg")
            return 15; // Game Gear
        if (ext == "chd" || ext == "cue" || ext == "iso")
            return 9; // Sega CD
        return 1;     // Mega Drive / Genesis
    }
    if (target_title_id == "PPSA99924")
        return 27; // Arcade
    if (target_title_id == "PPSA99925")
        return (ext == "chd" || ext == "cue" || ext == "ccd") ? 76 : 8; // PCE-CD / PCE
    if (target_title_id == "PPSA99927")
    {
        if (ext == "a78")
            return 51;
        if (ext == "a52")
            return 50;
        if (ext == "lnx")
            return 13;
        return 25; // Atari 2600
    }
    if (target_title_id == "PPSA99169") // RetroArch: infer from extension
    {
        if (ext == "nes" || ext == "fds")
            return 7;
        if (ext == "sfc" || ext == "smc")
            return 3;
        if (ext == "z64" || ext == "n64" || ext == "v64")
            return 2;
        if (ext == "gb")
            return 4;
        if (ext == "gbc")
            return 6;
        if (ext == "gba")
            return 5;
        if (ext == "nds")
            return 18;
        if (ext == "md" || ext == "gen" || ext == "smd")
            return 1;
        if (ext == "sms")
            return 11;
        if (ext == "gg")
            return 15;
        if (ext == "pce")
            return 8;
        if (ext == "a26")
            return 25;
        if (ext == "pbp")
            return 12;
        if (ext == "cso")
            return 41; // PSP
    }
    return 0;
}

trophy2::Grade grade_for_achievement(int points, const std::string &type)
{
    if (type == "win_condition" || points >= 50)
        return trophy2::Grade::gold;
    if (points >= 25)
        return trophy2::Grade::silver;
    return trophy2::Grade::bronze;
}

std::int64_t parse_ra_timestamp(const std::string &ts)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(ts.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6 || y < 1970)
        return 0;
    // Civil date -> days since 1970-01-01 (Howard Hinnant's algorithm, pure UTC).
    const int yr = y - (mo <= 2 ? 1 : 0);
    const int era = (yr >= 0 ? yr : yr - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(yr - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(mo + (mo > 2 ? -3 : 9)) + 2u) / 5u +
                         static_cast<unsigned>(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const std::int64_t days =
        static_cast<std::int64_t>(era) * 146097LL + static_cast<std::int64_t>(doe) - 719468LL;
    return days * 86400LL + static_cast<std::int64_t>(h) * 3600LL +
           static_cast<std::int64_t>(mi) * 60LL + static_cast<std::int64_t>(s);
}

std::string md5_hex(const unsigned char *data, std::size_t size)
{
    static constexpr std::uint32_t kS[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
        14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    static constexpr std::uint32_t kK[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u,
        0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u,
        0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du,
        0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
        0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
        0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u,
        0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu,
        0xeb86d391u};

    std::uint32_t a0 = 0x67452301u;
    std::uint32_t b0 = 0xefcdab89u;
    std::uint32_t c0 = 0x98badcfeu;
    std::uint32_t d0 = 0x10325476u;

    auto process = [&](const unsigned char *p) {
        std::uint32_t m[16];
        for (int i = 0; i < 16; ++i)
        {
            m[i] = static_cast<std::uint32_t>(p[i * 4]) |
                   (static_cast<std::uint32_t>(p[i * 4 + 1]) << 8) |
                   (static_cast<std::uint32_t>(p[i * 4 + 2]) << 16) |
                   (static_cast<std::uint32_t>(p[i * 4 + 3]) << 24);
        }
        std::uint32_t a = a0, b = b0, c = c0, d = d0;
        for (int i = 0; i < 64; ++i)
        {
            std::uint32_t f = 0;
            int g = 0;
            if (i < 16)
            {
                f = (b & c) | (~b & d);
                g = i;
            }
            else if (i < 32)
            {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            }
            else if (i < 48)
            {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            }
            else
            {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            f += a + kK[i] + m[g];
            a = d;
            d = c;
            c = b;
            b += (f << kS[i]) | (f >> (32 - kS[i]));
        }
        a0 += a;
        b0 += b;
        c0 += c;
        d0 += d;
    };

    std::size_t at = 0;
    for (; at + 64 <= size; at += 64)
        process(data + at);
    unsigned char tail[128] = {};
    const std::size_t rest = size - at;
    if (rest > 0)
        std::memcpy(tail, data + at, rest);
    tail[rest] = 0x80;
    const std::size_t tail_size = (rest + 9 <= 64) ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8u;
    for (int i = 0; i < 8; ++i)
        tail[tail_size - 8 + static_cast<std::size_t>(i)] =
            static_cast<unsigned char>(bits >> (i * 8));
    for (std::size_t o = 0; o < tail_size; o += 64)
        process(tail + o);

    const std::uint32_t words[4] = {a0, b0, c0, d0};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (int w = 0; w < 4; ++w)
    {
        for (int b = 0; b < 4; ++b)
        {
            const unsigned char byte = static_cast<unsigned char>(words[w] >> (b * 8));
            out[static_cast<std::size_t>(w * 8 + b * 2)] = kHex[byte >> 4];
            out[static_cast<std::size_t>(w * 8 + b * 2 + 1)] = kHex[byte & 0xF];
        }
    }
    return out;
}

std::string hash_cartridge_rom(const std::string &rom_path, int console_id)
{
    // Only hash reasonably sized cartridge ROMs (<= 64 MB).
    struct stat st;
    if (::stat(rom_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 64 * 1024 * 1024)
        return {};
    std::vector<unsigned char> data;
    if (!read_file_bytes(rom_path, data))
        return {};

    std::size_t offset = 0;
    if (console_id == 7 && data.size() > 16 && std::memcmp(data.data(), "NES\x1A", 4) == 0)
        offset = 16; // strip iNES header
    else if (console_id == 3 && data.size() > 512 && (data.size() % 1024u) == 512u)
        offset = 512; // strip SNES copier header
    else if (console_id == 8 && data.size() > 512 && (data.size() % 1024u) == 512u)
        offset = 512; // strip PCE copier header
    else if (console_id == 11 && data.size() > 512 && (data.size() % 1024u) == 512u)
        offset = 512; // strip SMS copier header

    return md5_hex(data.data() + offset, data.size() - offset);
}

Credentials detect_emulator_credentials(const std::string &data_root)
{
    Credentials creds;
    struct Candidate
    {
        const char *rel_path;
        const char *user_key;
        const char *token_key;
        const char *source;
    };
    static constexpr Candidate kCandidates[] = {
        {"/PCSX2/achievements-secrets.ini", "Username", "Token", "PS5SX2"},
        {"/Crux2/achievements-secrets.ini", "Username", "Token", "Crux2"},
        {"/PSSwanStation/settings.ini", "Username", "Token", "PSSwanStation"},
        {"/SwanStationPS5/settings.ini", "Username", "Token", "SwanStationPS5"},
        {"/retroarch/retroarch.cfg", "cheevos_username", "cheevos_token", "RetroArch"},
    };
    for (const Candidate &c : kCandidates)
    {
        if (parse_ini_kv(data_root + c.rel_path, c.user_key, c.token_key, creds.username,
                         creds.token))
        {
            creds.source = c.source;
            return creds;
        }
    }
    return creds;
}

Credentials resolve_credentials(const fwd::Settings &settings, const std::string &data_root)
{
    Credentials creds = detect_emulator_credentials(data_root);
    // Primary: standalone ps5-retro-trophies settings (/data/ps5-retro-trophies/settings.ini)
    auto trim_ws = [](const std::string &s) -> std::string {
        std::size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])) != 0)
            ++a;
        std::size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])) != 0)
            --b;
        return s.substr(a, b - a);
    };
    std::string rt_text;
    if (read_file_text(data_root + "/ps5-retro-trophies/settings.ini", rt_text))
    {
        std::size_t pos = 0;
        while (pos < rt_text.size())
        {
            const std::size_t nl = rt_text.find('\n', pos);
            const std::string line =
                trim_ws(rt_text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
            pos = nl == std::string::npos ? rt_text.size() : nl + 1;
            if (line.empty() || line[0] == '#' || line[0] == ';')
                continue;
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = trim_ws(line.substr(0, eq));
            const std::string v = trim_ws(line.substr(eq + 1));
            if (k == "ra_username" && !v.empty())
            {
                if (v != creds.username)
                    creds.token.clear();
                creds.username = v;
                creds.source = "ps5-retro-trophies";
            }
            else if (k == "ra_api_key" && !v.empty())
            {
                creds.api_key = v;
                if (creds.source.empty())
                    creds.source = "ps5-retro-trophies";
            }
        }
    }
    // Legacy fallback: RetroTile settings.txt
    if (creds.username.empty() && !settings.ra_username.empty())
    {
        creds.username = settings.ra_username;
        creds.source = "Settings";
    }
    if (creds.api_key.empty() && !settings.ra_api_key.empty())
    {
        creds.api_key = settings.ra_api_key;
        if (creds.source.empty())
            creds.source = "Settings";
    }
    return creds;
}

namespace
{
// Overwrite the cached counts with the live ones from the PS5's own TRPTITLE.DAT,
// the file the console itself reads/writes when trophies unlock.
void apply_live_progress(TileTrophyState &out)
{
    if (out.np_comm_id.empty())
        return;
    const std::string uid = trophy2::detect_ps5_user_hex();
    if (uid.empty())
        return;
    std::vector<unsigned char> raw;
    if (!read_file_bytes("/user/home/" + uid + "/trophy2/nobackup/data/" + out.np_comm_id +
                             "/TRPTITLE.DAT",
                         raw))
        return;
    trophy2::ProgressSummary ps;
    if (!trophy2::read_progress(raw, ps))
        return;
    int earned = 0, defined = 0;
    for (int i = 0; i < 4; ++i)
    {
        out.earned[i] = ps.earned[i];
        out.defined[i] = ps.defined[i];
        earned += ps.earned[i];
        defined += ps.defined[i];
    }
    out.unlocked_count = earned;
    out.trophy_count = defined;
    out.progress = ps.progress_percent;
}
} // namespace

bool load_tile_state(const std::string &tile_dir, TileTrophyState &out)
{
    std::string text;
    if (read_file_text(tile_dir + "/ra-trophies.json", text))
    {
        json::Value root;
        if (json::parse(text, root) && root.is_object())
        {
            if (const json::Value *v = root.find("ra_game_id"); v && v->is_number())
                out.ra_game_id = static_cast<std::uint32_t>(v->as_number());
            if (const json::Value *v = root.find("np_comm_id"); v && v->is_string())
                out.np_comm_id = v->as_string();
            if (const json::Value *v = root.find("game_title"); v && v->is_string())
                out.game_title = v->as_string();
            if (const json::Value *v = root.find("trophy_count"); v && v->is_number())
                out.trophy_count = static_cast<int>(v->as_number());
            if (const json::Value *v = root.find("unlocked_count"); v && v->is_number())
                out.unlocked_count = static_cast<int>(v->as_number());
            if (const json::Value *v = root.find("progress"); v && v->is_number())
                out.progress = static_cast<int>(v->as_number());
            if (const json::Value *arr = root.find("earned"); arr && arr->is_array() && arr->size() >= 4)
                for (int i = 0; i < 4; ++i)
                    out.earned[i] = static_cast<int>(arr->at(static_cast<std::size_t>(i)).as_number());
            if (const json::Value *arr = root.find("defined"); arr && arr->is_array() && arr->size() >= 4)
                for (int i = 0; i < 4; ++i)
                    out.defined[i] = static_cast<int>(arr->at(static_cast<std::size_t>(i)).as_number());
            out.ach_ids.clear();
            if (const json::Value *arr = root.find("ach_ids"); arr && arr->is_array())
            {
                for (const json::Value &item : arr->items())
                    if (item.is_number())
                        out.ach_ids.push_back(static_cast<std::uint32_t>(item.as_number()));
            }
            if (const json::Value *v = root.find("last_sync_unix"); v && v->is_number())
                out.last_sync_unix = static_cast<std::int64_t>(v->as_number());
            if (out.ra_game_id > 0 && !out.np_comm_id.empty())
            {
                apply_live_progress(out);
                return true;
            }
        }
    }

    // Fallback: check ps5-retro-trophies' central trophies.json for sets generated or
    // assigned externally (e.g. via ps5-retro-trophies Web Dashboard).
    const std::size_t slash = tile_dir.find_last_of('/');
    const std::string tid = (slash == std::string::npos) ? tile_dir : tile_dir.substr(slash + 1);
    if (tid.size() == 9)
    {
        std::string idx_text;
        if (read_file_text("/user/data/ps5-retro-trophies/trophies.json", idx_text) ||
            read_file_text("/data/ps5-retro-trophies/trophies.json", idx_text))
        {
            json::Value idx;
            if (json::parse(idx_text, idx) && idx.is_object())
            {
                const json::Value *entry = idx.find(tid);
                if (entry && entry->is_object())
                {
                    out = {};
                    if (const json::Value *v = entry->find("ra_game_id"); v && v->is_number())
                        out.ra_game_id = static_cast<std::uint32_t>(v->as_number());
                    if (const json::Value *v = entry->find("np_comm_id"); v && v->is_string())
                        out.np_comm_id = v->as_string();
                    if (const json::Value *v = entry->find("game_title"); v && v->is_string())
                        out.game_title = v->as_string();
                    if (const json::Value *v = entry->find("progress"); v && v->is_number())
                        out.progress = static_cast<int>(v->as_number());
                    int earned_sum = 0, defined_sum = 0;
                    if (const json::Value *arr = entry->find("earned"); arr && arr->is_array() && arr->size() >= 4)
                    {
                        for (int i = 0; i < 4; ++i)
                        {
                            out.earned[i] = static_cast<int>(arr->at(static_cast<std::size_t>(i)).as_number());
                            earned_sum += out.earned[i];
                        }
                    }
                    if (const json::Value *arr = entry->find("defined"); arr && arr->is_array() && arr->size() >= 4)
                    {
                        for (int i = 0; i < 4; ++i)
                        {
                            out.defined[i] = static_cast<int>(arr->at(static_cast<std::size_t>(i)).as_number());
                            defined_sum += out.defined[i];
                        }
                    }
                    out.unlocked_count = earned_sum;
                    out.trophy_count = defined_sum;
                    apply_live_progress(out);
                    if (out.trophy_count > 0 || !out.np_comm_id.empty())
                        return true;
                }
            }
        }
    }
    return false;
}

namespace
{

void update_trophy_cards_index(const std::string &title_id, const TileTrophyState *state)
{
    if (title_id.empty())
        return;
    auto update_one = [&](const char *dir, const char *path) {
        ensure_dir(dir);
        json::Value root = json::Value::object();
        std::string text;
        if (read_file_text(path, text))
        {
            json::Value parsed;
            if (json::parse(text, parsed) && parsed.is_object())
                root = std::move(parsed);
        }
        json::Value rebuilt = json::Value::object();
        for (const auto &[k, v] : root.members())
        {
            if (k == title_id)
                continue;
            // Drop any stale previous Title ID that pointed to the same NPWR8 set.
            if (state != nullptr && v.is_object())
            {
                if (const json::Value *np = v.find("np_comm_id");
                    np && np->is_string() && np->as_string() == state->np_comm_id)
                    continue;
            }
            rebuilt.set(k, v);
        }
        if (state != nullptr)
        {
            json::Value entry = json::Value::object();
            entry.set("ra_game_id", json::Value(static_cast<double>(state->ra_game_id)));
            entry.set("np_comm_id", json::Value(state->np_comm_id));
            entry.set("title", json::Value(state->game_title));
            entry.set("game_title", json::Value(state->game_title));
            entry.set("progress", json::Value(state->progress));
            json::Value earned_arr = json::Value::array();
            json::Value defined_arr = json::Value::array();
            for (int i = 0; i < 4; ++i)
            {
                earned_arr.push(json::Value(state->earned[i]));
                defined_arr.push(json::Value(state->defined[i]));
            }
            entry.set("earned", std::move(earned_arr));
            entry.set("defined", std::move(defined_arr));
            rebuilt.set(title_id, std::move(entry));
        }
        const std::string dumped = rebuilt.dump(2) + "\n";
        (void)write_file_bytes(path, reinterpret_cast<const unsigned char *>(dumped.data()),
                               dumped.size());
    };
    update_one("/data/ps5-retro-trophies", "/data/ps5-retro-trophies/trophies.json");
}

std::string basename_of_path(const std::string &path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace

bool save_tile_state(const std::string &tile_dir, const TileTrophyState &state)
{
    json::Value obj = json::Value::object();
    obj.set("ra_game_id", json::Value(static_cast<double>(state.ra_game_id)));
    obj.set("np_comm_id", json::Value(state.np_comm_id));
    obj.set("game_title", json::Value(state.game_title));
    obj.set("trophy_count", json::Value(static_cast<double>(state.trophy_count)));
    obj.set("unlocked_count", json::Value(static_cast<double>(state.unlocked_count)));
    obj.set("progress", json::Value(state.progress));
    json::Value earned_arr = json::Value::array();
    json::Value defined_arr = json::Value::array();
    for (int i = 0; i < 4; ++i)
    {
        earned_arr.push(json::Value(state.earned[i]));
        defined_arr.push(json::Value(state.defined[i]));
    }
    obj.set("earned", std::move(earned_arr));
    obj.set("defined", std::move(defined_arr));
    json::Value ach_arr = json::Value::array();
    for (std::uint32_t id : state.ach_ids)
        ach_arr.push(json::Value(static_cast<double>(id)));
    obj.set("ach_ids", std::move(ach_arr));
    obj.set("last_sync_unix", json::Value(static_cast<double>(state.last_sync_unix)));
    const std::string dumped = obj.dump(2) + "\n";
    const bool ok = write_file_bytes(tile_dir + "/ra-trophies.json",
                                     reinterpret_cast<const unsigned char *>(dumped.data()),
                                     dumped.size());
    if (ok)
        update_trophy_cards_index(basename_of_path(tile_dir), &state);
    return ok;
}

bool try_attach_existing_trophy_set(const fwd::Forwarder &forwarder,
                                    const std::string &forwarders_root,
                                    std::string &out_np_comm_id)
{
    out_np_comm_id.clear();
    if (forwarder.title_id.size() != 9 || forwarder.display_name.empty())
        return false;
    const std::string want = normalize_title(forwarder.display_name);
    if (want.empty())
        return false;

    auto scan_index = [&](const char *path, TileTrophyState &found) -> bool {
        std::string text;
        json::Value root;
        if (!read_file_text(path, text) || !json::parse(text, root) || !root.is_object())
            return false;
        for (const auto &[tid, v] : root.members())
        {
            (void)tid;
            if (!v.is_object())
                continue;
            const std::string np(v.get("np_comm_id").as_string());
            if (np.size() < 12 || np.rfind("NPWR8", 0) != 0)
                continue;
            std::string title(v.get("title").as_string());
            if (title.empty())
                title = std::string(v.get("game_title").as_string());
            if (normalize_title(title) != want)
                continue;
            struct stat st = {};
            const std::string ucp = "/user/trophy2/nobackup/conf/" + np + "/TROPHY.UCP";
            if (::stat(ucp.c_str(), &st) != 0)
                continue;
            found.np_comm_id = np;
            found.game_title = title.empty() ? forwarder.display_name : title;
            found.ra_game_id = static_cast<std::uint32_t>(
                std::max<double>(0.0, v.get("ra_game_id").as_number(0.0)));
            found.progress = static_cast<int>(v.get("progress").as_number(0.0));
            return true;
        }
        return false;
    };

    TileTrophyState st;
    if (!scan_index("/data/ps5-retro-trophies/trophies.json", st) &&
        !scan_index("/data/forwarder-manager/trophy-cards.json", st))
        return false;

    const std::string tile_dir = forwarders_root + "/" + forwarder.title_id;
    (void)save_tile_state(tile_dir, st);
    out_np_comm_id = st.np_comm_id;
    return true;
}

std::uint32_t match_title_in_game_list(const std::string &list_json,
                                       const std::string &display_name,
                                       std::vector<GameCandidate> &out_candidates)
{
    out_candidates.clear();
    const std::string want = normalize_title(display_name);
    if (want.empty())
        return 0;

    json::Value arr;
    if (!json::parse(list_json, arr) || !arr.is_array())
        return 0;

    const std::vector<std::string> want_words = split_words(want);

    struct Scored
    {
        GameCandidate cand;
        bool variant = false;
        int score = 0;
        std::size_t len_diff = 0;
    };
    std::vector<Scored> scored;

    for (const json::Value &item : arr.items())
    {
        if (!item.is_object())
            continue;
        const json::Value *idv = item.find("ID");
        const json::Value *tv = item.find("Title");
        if (idv == nullptr || tv == nullptr || !idv->is_number() || !tv->is_string())
            continue;
        const auto id = static_cast<std::uint32_t>(idv->as_number());
        if (id == 0)
            continue;
        const std::string title(tv->as_string());
        const bool variant = is_variant_title(title);
        const std::string norm = normalize_title(title);
        if (norm.empty())
            continue;

        if (!variant && norm == want)
            return id;

        int num_ach = 0;
        if (const json::Value *nv = item.find("NumAchievements"); nv && nv->is_number())
            num_ach = static_cast<int>(nv->as_number());

        int score = 0;
        if (norm == want)
        {
            score = 100; // exact match on a variant
        }
        else if (norm.size() >= 3 &&
                 (norm.find(want) != std::string::npos || want.find(norm) != std::string::npos))
        {
            score = 60;
        }
        else if (!want_words.empty())
        {
            const std::vector<std::string> cwords = split_words(norm);
            int hits = 0;
            for (const std::string &w : want_words)
            {
                if (w.size() < 2)
                    continue;
                if (std::find(cwords.begin(), cwords.end(), w) != cwords.end())
                    ++hits;
            }
            const int need = want_words.size() >= 2 ? 2 : 1;
            if (hits >= need && hits * 2 >= static_cast<int>(want_words.size()))
                score = 20 + hits * 10;
        }

        if (score > 0)
        {
            const std::size_t diff =
                norm.size() > want.size() ? (norm.size() - want.size()) : (want.size() - norm.size());
            scored.push_back({{id, title, num_ach}, variant, score, diff});
        }
    }

    std::sort(scored.begin(), scored.end(), [](const Scored &a, const Scored &b) {
        if (a.variant != b.variant)
            return !a.variant;
        if (a.score != b.score)
            return a.score > b.score;
        if (a.len_diff != b.len_diff)
            return a.len_diff < b.len_diff;
        return a.cand.num_achievements > b.cand.num_achievements;
    });

    const std::size_t limit = std::min<std::size_t>(scored.size(), 25);
    out_candidates.reserve(limit);
    for (std::size_t i = 0; i < limit; ++i)
        out_candidates.push_back(std::move(scored[i].cand));
    return 0;
}

bool remove_forwarder_trophies(const std::string &tile_dir, std::string &out_removed_set_id,
                               std::string &error)
{
    out_removed_set_id.clear();
    TileTrophyState st;
    if (!load_tile_state(tile_dir, st))
    {
        error = "no PS5 trophy set is installed for this forwarder";
        return false;
    }
    if (!trophy2::remove_trophy_set(st.np_comm_id, {}, error))
        return false;
    (void)::unlink((tile_dir + "/ra-trophies.json").c_str());
    update_trophy_cards_index(basename_of_path(tile_dir), nullptr);
    out_removed_set_id = st.np_comm_id;
    return true;
}

SyncResult sync_forwarder_trophies(const fwd::Forwarder &forwarder,
                                   const std::string &forwarders_root,
                                   const fwd::Settings &settings, std::uint32_t explicit_game_id,
                                   const ProgressCallback &on_progress)
{
    SyncResult res;
    auto report = [&](const std::string &msg) {
        if (on_progress)
            on_progress(msg);
    };

    if (!supports_retroachievements(forwarder.target))
    {
        res.error = "This emulator does not support RetroAchievements.";
        return res;
    }

    const Credentials creds = resolve_credentials(settings);
    if (!creds.usable())
    {
        res.error = "No RetroAchievements login found. Sign in via an emulator (PS5SX2 / RetroArch "
                    "/ PSSwanStation) or set RA Username & API Key in Settings.";
        return res;
    }

    const std::string tile_dir = forwarders_root + "/" + forwarder.title_id;
    TileTrophyState prev;
    const bool had_prev = load_tile_state(tile_dir, prev);

    std::uint32_t game_id = explicit_game_id;
    if (game_id == 0 && had_prev)
        game_id = prev.ra_game_id;

    const int console_id = console_id_for_target(forwarder.target, forwarder.rom);
    if (game_id == 0)
    {
        report("Identifying game on RetroAchievements...");
        if (forwarder.target == "PPSA99203")
            game_id = find_game_id_in_ps5sx2_logs(forwarder.display_name, "/data");
        if (game_id == 0 && !forwarder.rom.empty() && console_id > 0)
        {
            const std::string md5 = hash_cartridge_rom(forwarder.rom, console_id);
            if (!md5.empty())
                game_id = lookup_game_id_by_md5(md5);
        }
        if (game_id == 0 && console_id > 0 && !creds.api_key.empty())
            game_id = lookup_game_id_by_title(console_id, forwarder.display_name, creds.api_key,
                                              res.candidates);
    }

    if (game_id == 0)
    {
        res.needs_game_id = true;
        res.error = res.candidates.empty()
                        ? "Could not auto-match RA Game ID. Enter it manually or boot the game once."
                        : "Multiple possible RetroAchievements matches found.";
        return res;
    }

    report("Fetching achievements from RetroAchievements...");
    std::string game_title;
    std::string image_icon;
    std::vector<RawAchievement> raw_achs;
    bool fetched = false;
    if (!creds.api_key.empty())
    {
        fetched = fetch_game_via_web_api(game_id, creds, settings.ra_hardcore_only, game_title,
                                         image_icon, raw_achs, res.error);
    }
    if (!fetched && !creds.token.empty())
    {
        res.error.clear();
        fetched = fetch_game_via_token(game_id, creds, settings.ra_hardcore_only, game_title,
                                       image_icon, raw_achs, res.error);
    }
    if (!fetched)
        return res;

    std::sort(raw_achs.begin(), raw_achs.end(), [](const RawAchievement &a, const RawAchievement &b) {
        if (a.display_order != b.display_order)
            return a.display_order < b.display_order;
        return a.ra_id < b.ra_id;
    });
    if (raw_achs.size() > 127)
        raw_achs.resize(127);

    const std::string set_id = trophy2::set_id_for_ra_game(game_id);
    if (game_title.empty())
        game_title = forwarder.display_name;

    trophy2::TrophySet set;
    set.np_comm_id = set_id;
    set.title_name = game_title;

    // Prefer the forwarder's own icon0.png for the trophy set icon, falling back to RA's icon.
    if (!read_file_bytes(tile_dir + "/sce_sys/icon0.png", set.title_icon_png) &&
        !image_icon.empty())
    {
        const std::string icon_url =
            (image_icon.front() == '/') ? ("https://media.retroachievements.org" + image_icon)
                                        : image_icon;
        set.title_icon_png =
            fetch_cached_image("game_" + std::to_string(game_id) + ".png", icon_url);
    }

    trophy2::TrophyDef plat;
    plat.id = 0;
    plat.grade = trophy2::Grade::platinum;
    plat.hidden = false;
    plat.name = game_title;
    plat.detail = "Unlock all trophies";
    plat.icon_png = set.title_icon_png;
    set.trophies.push_back(std::move(plat));

    std::vector<trophy2::UnlockEntry> unlocks;
    for (std::size_t i = 0; i < raw_achs.size(); ++i)
    {
        const RawAchievement &a = raw_achs[i];
        if ((i % 8) == 0)
        {
            report("Downloading trophy badges (" + std::to_string(i + 1) + "/" +
                   std::to_string(raw_achs.size()) + ")...");
        }
        trophy2::TrophyDef td;
        td.id = static_cast<std::uint32_t>(i + 1);
        td.grade = grade_for_achievement(a.points, a.type);
        td.hidden = false;
        td.name = a.title;
        td.detail = a.description;
        if (!a.badge_name.empty())
        {
            td.icon_png = fetch_cached_image(
                "badge_" + a.badge_name + ".png",
                "https://media.retroachievements.org/Badge/" + a.badge_name + ".png");
        }
        set.trophies.push_back(std::move(td));
        if (a.earned_unix > 0)
            unlocks.push_back({static_cast<std::uint32_t>(i + 1), a.earned_unix});
    }

    report("Installing PS5 Trophy2 set (" + set_id + ")...");
    std::vector<std::uint32_t> newly_unlocked;
    int total_unlocked = 0;
    const bool send_toasts = settings.ra_native_toasts && had_prev; // avoid toast storm on first import
    if (!trophy2::install_and_sync(set, unlocks, {}, send_toasts, newly_unlocked, total_unlocked,
                                   res.error))
        return res;

    TileTrophyState st;
    st.ra_game_id = game_id;
    st.np_comm_id = set_id;
    st.game_title = game_title;
    st.trophy_count = static_cast<int>(set.trophies.size());
    st.unlocked_count = total_unlocked;
    st.ach_ids.reserve(raw_achs.size());
    for (const RawAchievement &a : raw_achs)
        st.ach_ids.push_back(a.ra_id);
    st.last_sync_unix = static_cast<std::int64_t>(std::time(nullptr));
    {
        const std::string uid = trophy2::detect_ps5_user_hex();
        std::vector<unsigned char> trp_raw;
        trophy2::ProgressSummary ps;
        if (!uid.empty() &&
            read_file_bytes("/user/home/" + uid + "/trophy2/nobackup/data/" + set_id +
                                "/TRPTITLE.DAT",
                            trp_raw) &&
            trophy2::compute_progress(set, trp_raw, ps))
        {
            st.progress = ps.progress_percent;
            for (int i = 0; i < 4; ++i)
            {
                st.earned[i] = ps.earned[i];
                st.defined[i] = ps.defined[i];
            }
        }
    }
    (void)save_tile_state(tile_dir, st);

    res.ok = true;
    res.ra_game_id = game_id;
    res.np_comm_id = set_id;
    res.game_title = game_title;
    res.trophy_count = st.trophy_count;
    res.unlocked_count = total_unlocked;
    res.newly_unlocked = static_cast<int>(newly_unlocked.size());
    return res;
}

BatchSyncResult sync_all_forwarders(const std::string &forwarders_root,
                                    const fwd::Settings &settings,
                                    const ProgressCallback &on_progress)
{
    BatchSyncResult out;
    auto report = [&](const std::string &msg) {
        if (on_progress)
            on_progress(msg);
    };

    const Credentials creds = resolve_credentials(settings);
    if (!creds.usable())
    {
        out.error = "No RetroAchievements login found. Sign in via an emulator or set RA Username & "
                    "API Key in Settings.";
        return out;
    }

    struct Entry
    {
        std::string title_id;
        TileTrophyState state;
    };
    std::vector<Entry> entries;
    if (DIR *d = ::opendir(forwarders_root.c_str()))
    {
        while (const dirent *ent = ::readdir(d))
        {
            if (ent->d_name[0] == '.')
                continue;
            const std::string tid(ent->d_name);
            TileTrophyState st;
            if (load_tile_state(forwarders_root + "/" + tid, st))
                entries.push_back({tid, std::move(st)});
        }
        ::closedir(d);
    }

    if (entries.empty())
    {
        out.error = "No synced forwarder trophy sets found.";
        return out;
    }

    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        const Entry &e = entries[i];
        report("Syncing " + std::to_string(i + 1) + "/" + std::to_string(entries.size()) + ": " +
               e.state.game_title + "...");
        fwd::Forwarder f;
        f.title_id = e.title_id;
        f.display_name = e.state.game_title;
        f.target = "PPSA99203"; // already has ra_game_id; target just passes RA-eligible check
        const SyncResult sr =
            sync_forwarder_trophies(f, forwarders_root, settings, e.state.ra_game_id);
        if (sr.ok)
        {
            ++out.synced_games;
            out.newly_unlocked += sr.newly_unlocked;
        }
        else
        {
            ++out.failed_games;
            if (out.error.empty())
                out.error = e.state.game_title + ": " + sr.error;
        }
    }

    out.ok = out.synced_games > 0;
    return out;
}

} // namespace ra
