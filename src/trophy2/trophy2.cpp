// ps5fwdgen - Native PS5 Trophy2 (TROPHY.UCP + TRPTITLE.DAT + native toasts).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
//
// TROPHY.UCP / TRPTITLE.DAT binary layout and InteractiveToastTrophy payload
// adapted from RecompTrophy (github.com/cptlamarca/RecompTrophy, GPL-3.0),
// building on Trophy Manager (kauansilvalopes) and KIK-Trophy (kiikeep).

#include "trophy2/trophy2.hpp"

#include "fwd/image.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__PROSPERO__) || defined(__ORBIS__)
extern "C"
{
    int sceKernelLoadStartModule(const char *path, std::size_t args, const void *argp,
                                 std::uint32_t flags, const void *opt, int *res);
    int sceKernelDlsym(int handle, const char *symbol, void **addr);
    int sceUserServiceGetInitialUser(std::int32_t *user_id);
}
#endif

namespace trophy2
{

namespace
{

constexpr std::size_t kTrpHead = 0x40;
constexpr std::size_t kTrpChunk = 0x400;
constexpr std::size_t kTrpStride = 0x420;
constexpr std::size_t kTrpMax = 256u * 1024u;
constexpr std::int64_t kEpochOffsetSec = 62135596800LL; // 0001-01-01 -> 1970-01-01

inline std::uint32_t be32(const unsigned char *p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t be64(const unsigned char *p)
{
    return (static_cast<std::uint64_t>(be32(p)) << 32) | static_cast<std::uint64_t>(be32(p + 4));
}

inline void put32(unsigned char *p, std::uint32_t v)
{
    p[0] = static_cast<unsigned char>(v >> 24);
    p[1] = static_cast<unsigned char>(v >> 16);
    p[2] = static_cast<unsigned char>(v >> 8);
    p[3] = static_cast<unsigned char>(v);
}

inline void put64(unsigned char *p, std::uint64_t v)
{
    put32(p, static_cast<std::uint32_t>(v >> 32));
    put32(p + 4, static_cast<std::uint32_t>(v));
}

inline std::uint32_t ror32(std::uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

inline std::uint32_t rol32(std::uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

std::string json_escape(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text)
    {
        if (c == '"' || c == '\\')
        {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        }
        else if (c < 0x20)
        {
            out.push_back(' ');
        }
        else
        {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::vector<unsigned char> to_opaque_png(const std::vector<unsigned char> &png, int out_side)
{
    if (png.empty())
        return {};
    int w = 0;
    int h = 0;
    std::vector<unsigned char> rgba;
    if (!fwd::decode_image(png.data(), png.size(), w, h, rgba) || w <= 0 || h <= 0)
        return {};
    // Composite over opaque black so PS5 Trophy2 always receives opaque icons.
    const std::size_t pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    for (std::size_t i = 0; i < pixels; ++i)
    {
        unsigned char *p = &rgba[i * 4];
        const unsigned int a = p[3];
        if (a < 255)
        {
            p[0] = static_cast<unsigned char>((p[0] * a) / 255);
            p[1] = static_cast<unsigned char>((p[1] * a) / 255);
            p[2] = static_cast<unsigned char>((p[2] * a) / 255);
            p[3] = 255;
        }
    }
    return fwd::make_icon_png_rgba_sized(rgba.data(), w, h, out_side);
}

std::vector<unsigned char> fallback_solid_icon_png()
{
    constexpr int kSide = 64;
    std::vector<unsigned char> rgba(static_cast<std::size_t>(kSide) * kSide * 4u, 255);
    for (std::size_t i = 0; i < static_cast<std::size_t>(kSide) * kSide; ++i)
    {
        rgba[i * 4 + 0] = 32;
        rgba[i * 4 + 1] = 44;
        rgba[i * 4 + 2] = 72;
        rgba[i * 4 + 3] = 255;
    }
    return fwd::make_icon_png_rgba(rgba.data(), kSide, kSide);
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

bool write_file_atomic(const std::string &path, const unsigned char *data, std::size_t size,
                       mode_t mode)
{
    const std::string tmp = path + ".tmp";
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
    if (f == nullptr)
        return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    ok = std::fclose(f) == 0 && ok;
    if (ok)
    {
        (void)::chmod(tmp.c_str(), mode);
        ok = ::rename(tmp.c_str(), path.c_str()) == 0;
    }
    if (!ok)
        (void)::unlink(tmp.c_str());
    return ok;
}

void ensure_dir_chain(const std::string &path, mode_t mode)
{
    std::string cur;
    std::size_t pos = 0;
    while (pos < path.size())
    {
        const std::size_t slash = path.find('/', pos);
        if (slash == std::string::npos)
        {
            cur = path;
            pos = path.size();
        }
        else
        {
            cur = path.substr(0, slash);
            pos = slash + 1;
        }
        if (!cur.empty())
            (void)::mkdir(cur.c_str(), mode);
    }
    (void)::chmod(path.c_str(), mode);
}

bool dir_record(const unsigned char *s, std::size_t size, std::uint32_t type,
                std::uint32_t &rec_size, std::uint32_t &count, std::size_t &offset)
{
    if (size < 0x190 || std::memcmp(s + 0x40, "T2TD", 4) != 0)
        return false;
    const std::uint32_t n = be32(s + 0x48);
    for (std::uint32_t i = 0; i < n && i < 16; ++i)
    {
        const unsigned char *e = s + 0x70 + static_cast<std::size_t>(i) * 0x20;
        if (be32(e) == type)
        {
            rec_size = be32(e + 4);
            count = be32(e + 12);
            offset = 0x40 + static_cast<std::size_t>(be64(e + 16));
            return true;
        }
    }
    return false;
}

std::size_t find_record(const unsigned char *s, std::size_t size, std::uint32_t type,
                        std::uint32_t rec_size, std::size_t from)
{
    for (std::size_t o = from != 0 ? from : 0x190; o + 0x10 <= size; o += 16)
    {
        if (be32(s + o) == type && be32(s + o + 4) == rec_size)
            return o;
    }
    return 0;
}

void put_mask(unsigned char *p, const std::vector<std::uint8_t> &ids)
{
    std::memset(p, 0, 16);
    for (std::uint8_t id : ids)
    {
        if (id < 128)
            p[id / 8] |= static_cast<unsigned char>(1u << (id % 8));
    }
}

bool is_earned_in_stream(const unsigned char *s, std::size_t size, std::uint32_t id)
{
    for (std::size_t at = find_record(s, size, 0x800, 0x50, 0); at != 0;
         at = find_record(s, size, 0x800, 0x50, at + 0x60))
    {
        if (at + 0x60 <= size && be32(s + at + 0x10) == id)
            return be32(s + at + 0x14) == 0x11;
    }
    return false;
}

bool unlock_in_stream(unsigned char *s, std::size_t size, std::uint32_t id, std::uint64_t when_us)
{
    const std::size_t h = find_record(s, size, 0x2, 0x60, 0);
    const std::size_t r6 = find_record(s, size, 0x600, 0x1f0, 0);
    const std::size_t r7 = find_record(s, size, 0x700, 0xb0, 0);
    if (h == 0 || r6 == 0 || r7 == 0 || id >= 128)
        return false;
    std::size_t o = 0;
    for (std::size_t at = find_record(s, size, 0x800, 0x50, 0); at != 0;
         at = find_record(s, size, 0x800, 0x50, at + 0x60))
    {
        if (at + 0x60 <= size && be32(s + at + 0x10) == id)
        {
            o = at;
            break;
        }
    }
    if (o == 0 || o + 0x60 > size || be32(s + o + 0x14) == 0x11)
        return false;
    static const unsigned char kTrailer[16] = {0x55, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 1};
    put32(s + o + 0x14, 0x11);
    put32(s + o + 0x18, 0x2000);
    put64(s + o + 0x20, when_us);
    put64(s + o + 0x30, when_us);
    std::memcpy(s + o + 0x40, kTrailer, 16);

    const std::size_t bitmaps[3] = {r6 + 0x80, r6 + 0x180, r7 + 0x40};
    for (std::size_t bm : bitmaps)
        s[bm + id / 8] |= static_cast<unsigned char>(1u << (id % 8));

    std::uint64_t last = be64(s + r6 + 0x40);
    if (when_us > last)
        last = when_us;
    const std::size_t lasts[3] = {r6 + 0x40, r6 + 0x70, r7 + 0x20};
    for (std::size_t lo : lasts)
        put64(s + lo, last);

    if (when_us > be64(s + h + 0x20))
    {
        put64(s + h + 0x20, when_us);
        put64(s + h + 0x28, 0);
    }
    put64(s + h + 0x18, be64(s + h + 0x18) + 2);
    put64(s + r6 + 0x10, be64(s + r6 + 0x10) + 1);
    return true;
}

bool same_trophy_ids(const unsigned char *s, std::size_t size, const TrophySet &set)
{
    unsigned char want[128] = {};
    unsigned char have[128] = {};
    int n_want = 0;
    int n_have = 0;
    for (const TrophyDef &t : set.trophies)
    {
        if (t.id < 128 && want[t.id] == 0)
        {
            want[t.id] = 1;
            ++n_want;
        }
    }
    for (std::size_t at = find_record(s, size, 0x800, 0x50, 0); at != 0;
         at = find_record(s, size, 0x800, 0x50, at + 0x60))
    {
        const std::uint32_t tid = be32(s + at + 0x10);
        if (tid < 128 && have[tid] == 0)
        {
            have[tid] = 1;
            ++n_have;
        }
    }
    return n_want == n_have && std::memcmp(want, have, sizeof(want)) == 0;
}

bool find_template_trptitle(const std::string &data_root, const std::string &skip_set,
                            std::vector<unsigned char> &out_raw)
{
    DIR *dir = ::opendir(data_root.c_str());
    if (dir == nullptr)
        return false;
    bool found = false;
    while (const dirent *entry = ::readdir(dir))
    {
        if (std::strncmp(entry->d_name, "NPWR", 4) != 0 || skip_set == entry->d_name)
            continue;
        const std::string candidate = data_root + "/" + entry->d_name + "/TRPTITLE.DAT";
        std::vector<unsigned char> raw;
        std::vector<unsigned char> stream;
        if (read_file_bytes(candidate, raw) && read_trptitle_stream(raw, stream))
        {
            out_raw = std::move(raw);
            found = true;
            break;
        }
    }
    ::closedir(dir);
    return found;
}

} // namespace

std::string set_id_for_ra_game(std::uint32_t ra_game_id)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "NPWR%05u_00", 80000u + (ra_game_id % 10000u));
    return buf;
}

void sha1(const unsigned char *data, std::size_t size, unsigned char out[20])
{
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    auto block = [&](const unsigned char *p) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = be32(p + i * 4);
        for (int i = 16; i < 80; ++i)
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i)
        {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20)
            {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            }
            else if (i < 40)
            {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            }
            else if (i < 60)
            {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            }
            else
            {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t t = rol32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol32(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    };

    std::size_t at = 0;
    for (; at + 64 <= size; at += 64)
        block(data + at);
    unsigned char tail[128] = {};
    const std::size_t rest = size - at;
    if (rest > 0)
        std::memcpy(tail, data + at, rest);
    tail[rest] = 0x80;
    const std::size_t tail_size = (rest + 9 <= 64) ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8u;
    for (int i = 0; i < 8; ++i)
        tail[tail_size - 1 - static_cast<std::size_t>(i)] =
            static_cast<unsigned char>(bits >> (i * 8));
    for (std::size_t o = 0; o < tail_size; o += 64)
        block(tail + o);
    for (int i = 0; i < 5; ++i)
        put32(out + i * 4, h[i]);
}

void sha256(const unsigned char *data, std::size_t size, unsigned char out[32])
{
    static constexpr std::uint32_t kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
        0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
        0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
        0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
        0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
        0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
        0xc67178f2u};

    std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    auto block = [&](const unsigned char *p) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = be32(p + i * 4);
        for (int i = 16; i < 64; ++i)
        {
            const std::uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], k = h[7];
        for (int i = 0; i < 64; ++i)
        {
            const std::uint32_t t1 = k + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) +
                                     ((e & f) ^ (~e & g)) + kK[i] + w[i];
            const std::uint32_t t2 =
                (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            k = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += k;
    };

    std::size_t at = 0;
    for (; at + 64 <= size; at += 64)
        block(data + at);
    unsigned char tail[128] = {};
    const std::size_t rest = size - at;
    if (rest > 0)
        std::memcpy(tail, data + at, rest);
    tail[rest] = 0x80;
    const std::size_t tail_size = (rest + 9 <= 64) ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(size) * 8u;
    for (int i = 0; i < 8; ++i)
        tail[tail_size - 1 - static_cast<std::size_t>(i)] =
            static_cast<unsigned char>(bits >> (i * 8));
    for (std::size_t o = 0; o < tail_size; o += 64)
        block(tail + o);
    for (int i = 0; i < 8; ++i)
        put32(out + i * 4, h[i]);
}

bool build_ucp(const TrophySet &set, std::vector<unsigned char> &out_ucp,
               unsigned char out_sha1[20], std::string &error)
{
    if (set.np_comm_id.size() < 9 || set.trophies.empty() || set.trophies.size() > 128)
    {
        error = "invalid trophy set (must have 1..128 trophies and valid NPWR id)";
        return false;
    }

    struct Entry
    {
        std::string name;
        std::vector<unsigned char> data;
    };
    std::vector<Entry> files;
    files.reserve(set.trophies.size() + 3);

    std::vector<unsigned char> title_icon = to_opaque_png(set.title_icon_png, 512);
    if (title_icon.empty())
        title_icon = fallback_solid_icon_png();
    std::vector<unsigned char> fallback_badge = to_opaque_png(set.title_icon_png, 240);
    if (fallback_badge.empty())
        fallback_badge = fallback_solid_icon_png();
    files.push_back({"icon0_en-US.png", std::move(title_icon)});

    static constexpr char kGradeLetters[5] = {'?', 'P', 'G', 'S', 'B'};
    std::string conf;
    std::string meta;
    conf.reserve(set.trophies.size() * 220u + 256u);
    meta.reserve(set.trophies.size() * 140u + 256u);

    conf += "{\"schemaVersion\":\"1.00\",\"trophyDefinitionRevision\":1,\"platform\":[\"PS5\"],"
            "\"trophyNpCommId\":\"" +
            json_escape(set.np_comm_id) + "\",\"udsNpCommId\":\"" + json_escape(set.np_comm_id) +
            "\",\"trophySetVersion\":\"01.00\",\"defaultLanguage\":\"en-US\","
            "\"languages\":[\"en-US\"],\"trophies\":[";

    meta += "{\"schemaVersion\":\"0.90\",\"trophyDefinitionRevision\":1,"
            "\"trophySetVersion\":\"01.00\",\"trophyNpCommId\":\"" +
            json_escape(set.np_comm_id) + "\",\"metadata\":{\"titleMetadata\":{\"name\":\"" +
            json_escape(set.title_name) + "\"},\"trophyMetadata\":[";

    for (std::size_t i = 0; i < set.trophies.size(); ++i)
    {
        const TrophyDef &t = set.trophies[i];
        char tid[8];
        std::snprintf(tid, sizeof(tid), "%04u", t.id);

        std::vector<unsigned char> pic = to_opaque_png(t.icon_png, 240);
        files.push_back(
            {std::string("trop") + tid + ".png", pic.empty() ? fallback_badge : std::move(pic)});

        const auto gidx = static_cast<unsigned>(t.grade);
        const char gch = (gidx >= 1 && gidx <= 4) ? kGradeLetters[gidx] : 'B';

        if (i > 0)
        {
            conf.push_back(',');
            meta.push_back(',');
        }
        conf += "{\"id\":\"";
        conf += tid;
        conf += "\",\"hidden\":";
        conf += (t.hidden ? "true" : "false");
        conf += ",\"grade\":\"";
        conf.push_back(gch);
        conf += "\",\"hasReward\":false";
        if (t.grade != Grade::platinum)
        {
            conf += ",\"platinumTrophyId\":\"0000\",\"unlockCondition\":{\"udsStatId\":\"";
            conf += std::to_string(t.id);
            conf += "\",\"comparator\":\"ge\",\"targetValue\":\"1\",\"progressive\":false,"
                    "\"locations\":[{\"unlockType\":\"client\",\"platform\":[\"PS5\"]}]}";
        }
        conf.push_back('}');

        meta += "{\"id\":\"";
        meta += tid;
        meta += "\",\"name\":\"";
        meta += json_escape(t.name);
        meta += "\",\"detail\":\"";
        meta += json_escape(t.detail);
        meta += "\"}";
    }
    conf += "]}";
    meta += "]}}";

    files.push_back({"tropconf.json", std::vector<unsigned char>(conf.begin(), conf.end())});
    files.push_back({"tropmeta_en-US.json", std::vector<unsigned char>(meta.begin(), meta.end())});

    const std::size_t table_end = 0x60u + files.size() * 0x40u;
    std::size_t pos = (table_end + 0xFu) & ~std::size_t(0xFu);
    std::vector<std::size_t> offsets;
    offsets.reserve(files.size());
    for (const Entry &f : files)
    {
        offsets.push_back(pos);
        pos = (pos + f.data.size() + 0x10u) & ~std::size_t(0xFu);
    }

    out_ucp.assign(pos, 0);
    for (std::size_t i = 0; i < files.size(); ++i)
    {
        unsigned char *e = &out_ucp[0x60u + i * 0x40u];
        const std::size_t nlen = std::min<std::size_t>(files[i].name.size(), 31);
        std::memcpy(e, files[i].name.data(), nlen);
        put64(e + 32, offsets[i]);
        put64(e + 40, files[i].data.size());
        if (!files[i].data.empty())
            std::memcpy(&out_ucp[offsets[i]], files[i].data.data(), files[i].data.size());
        files[i].data.clear();
        files[i].data.shrink_to_fit();
    }
    put32(&out_ucp[0], 0xB228C60Au);
    put32(&out_ucp[4], 1u);
    put64(&out_ucp[8], out_ucp.size());
    put32(&out_ucp[0x10], static_cast<std::uint32_t>(files.size()));
    put32(&out_ucp[0x14], 0x40u);
    sha1(out_ucp.data(), out_ucp.size(), out_sha1);
    std::memcpy(&out_ucp[0x1C], out_sha1, 20);
    return true;
}

bool read_trptitle_stream(const std::vector<unsigned char> &raw,
                          std::vector<unsigned char> &out_stream)
{
    if (raw.size() < kTrpHead || (raw.size() - kTrpHead) % kTrpStride != 0 ||
        std::memcmp(raw.data(), "T2PD", 4) != 0)
        return false;
    const std::size_t blocks = (raw.size() - kTrpHead) / kTrpStride;
    out_stream.resize(kTrpHead + blocks * kTrpChunk);
    std::memcpy(out_stream.data(), raw.data(), kTrpHead);
    for (std::size_t b = 0; b < blocks; ++b)
    {
        const unsigned char *src = raw.data() + kTrpHead + b * kTrpStride;
        const unsigned char *stored_hash = src + kTrpChunk;
        bool any = false;
        for (std::size_t i = 0; i < kTrpChunk && !any; ++i)
            any = src[i] != 0;
        unsigned char expected[32] = {};
        if (any)
            sha256(src, kTrpChunk, expected);
        if (std::memcmp(stored_hash, expected, 32) != 0)
            return false;
        std::memcpy(out_stream.data() + kTrpHead + b * kTrpChunk, src, kTrpChunk);
    }
    return true;
}

bool write_trptitle_from_stream(const std::vector<unsigned char> &stream,
                                std::vector<unsigned char> &out_raw)
{
    if (stream.size() < kTrpHead || (stream.size() - kTrpHead) % kTrpChunk != 0)
        return false;
    const std::size_t blocks = (stream.size() - kTrpHead) / kTrpChunk;
    out_raw.resize(kTrpHead + blocks * kTrpStride);
    std::memcpy(out_raw.data(), stream.data(), kTrpHead);
    for (std::size_t b = 0; b < blocks; ++b)
    {
        const unsigned char *src = stream.data() + kTrpHead + b * kTrpChunk;
        unsigned char *dst = out_raw.data() + kTrpHead + b * kTrpStride;
        std::memcpy(dst, src, kTrpChunk);
        bool any = false;
        for (std::size_t i = 0; i < kTrpChunk && !any; ++i)
            any = src[i] != 0;
        if (any)
            sha256(src, kTrpChunk, dst + kTrpChunk);
        else
            std::memset(dst + kTrpChunk, 0, 32);
    }
    return true;
}

bool build_trptitle_from_template(const std::vector<unsigned char> &template_raw,
                                  const TrophySet &set, const unsigned char ucp_sha1[20],
                                  std::vector<unsigned char> &out_trptitle, std::string &error)
{
    if (set.trophies.empty() || set.trophies.size() > 128)
    {
        error = "invalid trophy count (must be 1..128)";
        return false;
    }
    std::vector<unsigned char> t;
    if (!read_trptitle_stream(template_raw, t))
    {
        error = "invalid template TRPTITLE.DAT";
        return false;
    }

    static constexpr std::uint32_t kOrder[9] = {0x1,   0x2,   0x100, 0x300, 0x400,
                                                0x500, 0x600, 0x700, 0x800};
    std::uint32_t sizes[9] = {};
    std::uint32_t counts[9] = {};
    std::size_t offsets[9] = {};
    for (int i = 0; i < 9; ++i)
    {
        if (!dir_record(t.data(), t.size(), kOrder[i], sizes[i], counts[i], offsets[i]) ||
            counts[i] == 0 ||
            offsets[i] + static_cast<std::size_t>(sizes[i] + 0x10u) * counts[i] > t.size())
        {
            error = "template TRPTITLE.DAT missing required section";
            return false;
        }
    }
    if (sizes[5] != 0xc0 || sizes[6] != 0x1f0 || sizes[7] != 0xb0 || sizes[8] != 0x50 ||
        sizes[3] != 0x480 || sizes[4] != 0x90 || sizes[2] != 0x40)
    {
        error = "unsupported template TRPTITLE.DAT record sizes";
        return false;
    }

    std::size_t plat_rec = 0;
    std::size_t other_rec = 0;
    for (std::uint32_t k = 0; k < counts[5]; ++k)
    {
        const std::size_t r = offsets[5] + static_cast<std::size_t>(k) * 0xd0u;
        if (be32(t.data() + r + 0x14) == 1)
        {
            if (plat_rec == 0)
                plat_rec = r;
        }
        else if (other_rec == 0)
        {
            other_rec = r;
        }
    }
    if (other_rec == 0)
    {
        error = "template TRPTITLE.DAT has no non-platinum trophy record";
        return false;
    }

    const std::uint32_t n = static_cast<std::uint32_t>(set.trophies.size());
    std::size_t pos = 0x190;
    std::size_t at[9] = {};
    std::uint32_t layout_counts[9] = {};
    for (int i = 0; i < 9; ++i)
    {
        layout_counts[i] = (i == 5 || i == 8) ? n : 1u;
        at[i] = pos;
        pos += static_cast<std::size_t>(sizes[i] + 0x10u) * layout_counts[i];
    }
    const std::size_t blocks = (pos - kTrpHead + kTrpChunk - 1) / kTrpChunk;
    const std::size_t total_size = kTrpHead + blocks * kTrpChunk;
    if (total_size > kTrpMax)
    {
        error = "generated TRPTITLE.DAT exceeds maximum size";
        return false;
    }

    std::vector<unsigned char> s(total_size, 0);
    std::memcpy(s.data(), t.data(), 0x190);
    put32(s.data() + 0x48, 9u);
    std::memset(s.data() + 0x70, 0, 0x190 - 0x70);
    for (int i = 0; i < 9; ++i)
    {
        unsigned char *e = s.data() + 0x70 + static_cast<std::size_t>(i) * 0x20u;
        put32(e, kOrder[i]);
        put32(e + 4, sizes[i]);
        put32(e + 8, 1u);
        put32(e + 12, layout_counts[i]);
        put64(e + 16, at[i] - kTrpHead);
    }

    for (int i = 0; i < 5; ++i)
        std::memcpy(s.data() + at[i], t.data() + offsets[i], sizes[i] + 0x10u);

    // 0x100: embedded TROPHY.UCP SHA-1
    std::memcpy(s.data() + at[2] + 0x10, ucp_sha1, 20);

    // 0x300: NPWR id + existence/hidden/grade bitmasks
    unsigned char *r3 = s.data() + at[3];
    const std::size_t id_len = std::min<std::size_t>(set.np_comm_id.size(), 15);
    std::memset(r3 + 0x10, 0, 16);
    std::memcpy(r3 + 0x10, set.np_comm_id.data(), id_len);
    std::memset(r3 + 0xc0, 0, 16);
    std::memcpy(r3 + 0xc0, set.np_comm_id.data(), id_len);
    put32(r3 + 0xe8, 1u);

    std::vector<std::uint8_t> all_ids;
    std::vector<std::uint8_t> secret_ids;
    std::vector<std::uint8_t> non_plat_ids;
    all_ids.reserve(n);
    for (const TrophyDef &td : set.trophies)
    {
        if (td.id >= 128)
            continue;
        const auto id8 = static_cast<std::uint8_t>(td.id);
        all_ids.push_back(id8);
        if (td.hidden)
            secret_ids.push_back(id8);
        if (td.grade != Grade::platinum)
            non_plat_ids.push_back(id8);
    }
    put_mask(r3 + 0x100, all_ids);
    put_mask(r3 + 0x180, secret_ids);
    for (int g = 1; g <= 4; ++g)
    {
        std::vector<std::uint8_t> of_grade;
        for (const TrophyDef &td : set.trophies)
            if (td.id < 128 && static_cast<int>(td.grade) == g)
                of_grade.push_back(static_cast<std::uint8_t>(td.id));
        put_mask(r3 + 0x200 + static_cast<std::size_t>(g - 1) * 0x80u, of_grade);
    }

    // 0x400: group 0 mask
    put_mask(s.data() + at[4] + 0x20, all_ids);

    // 0x500: N trophy definitions
    for (std::size_t i = 0; i < set.trophies.size(); ++i)
    {
        const TrophyDef &td = set.trophies[i];
        unsigned char *r = s.data() + at[5] + i * 0xd0u;
        const std::size_t src = (td.grade == Grade::platinum && plat_rec != 0) ? plat_rec : other_rec;
        std::memcpy(r, t.data() + src, 0xd0u);
        put32(r + 0x10, td.id);
        put32(r + 0x14, static_cast<std::uint32_t>(td.grade));
        put32(r + 0x18, td.hidden ? 1u : 0u);
        if (td.grade == Grade::platinum)
            put_mask(r + 0x50, non_plat_ids);
    }

    // 0x600 & 0x700: progress summaries (zeroed earned bitmaps & timestamps)
    std::memcpy(s.data() + at[6], t.data() + offsets[6], 0x200u);
    std::memcpy(s.data() + at[7], t.data() + offsets[7], 0xc0u);
    unsigned char *r6 = s.data() + at[6];
    unsigned char *r7 = s.data() + at[7];
    std::memset(r6 + 0x80, 0, 16);
    std::memset(r6 + 0x180, 0, 16);
    std::memset(r7 + 0x40, 0, 16);
    std::memset(r6 + 0x40, 0, 8);
    std::memset(r6 + 0x70, 0, 8);
    std::memset(r7 + 0x20, 0, 8);

    // 0x800: N trophy state records
    for (std::size_t i = 0; i < set.trophies.size(); ++i)
    {
        unsigned char *r = s.data() + at[8] + i * 0x60u;
        put32(r, 0x800u);
        put32(r + 4, 0x50u);
        put32(r + 0x10, set.trophies[i].id);
    }

    put32(s.data() + 0x24, static_cast<std::uint32_t>(blocks));
    if (!write_trptitle_from_stream(s, out_trptitle))
    {
        error = "failed to pack TRPTITLE.DAT blocks";
        return false;
    }
    return true;
}

bool apply_unlocks(std::vector<unsigned char> &trptitle_raw, const TrophySet &set,
                   const unsigned char ucp_sha1[20], const std::vector<UnlockEntry> &unlocks,
                   std::vector<std::uint32_t> &out_newly_unlocked, std::string &error)
{
    out_newly_unlocked.clear();
    std::vector<unsigned char> s;
    if (!read_trptitle_stream(trptitle_raw, s))
    {
        error = "invalid TRPTITLE.DAT";
        return false;
    }

    bool changed = false;
    std::uint32_t rsize = 0;
    std::uint32_t rcount = 0;
    std::size_t roff = 0;
    if (dir_record(s.data(), s.size(), 0x100, rsize, rcount, roff) && roff + 0x24 <= s.size() &&
        std::memcmp(s.data() + roff + 0x10, ucp_sha1, 20) != 0)
    {
        std::memcpy(s.data() + roff + 0x10, ucp_sha1, 20);
        changed = true;
    }

    const std::int64_t now_sec = static_cast<std::int64_t>(std::time(nullptr));
    std::int64_t latest_sec = now_sec;
    for (const UnlockEntry &u : unlocks)
    {
        if (u.trophy_id >= 128)
            continue;
        const std::int64_t ts = u.unix_time > 0 ? u.unix_time : now_sec;
        if (ts > latest_sec)
            latest_sec = ts;
        const std::uint64_t when_us =
            static_cast<std::uint64_t>(ts + kEpochOffsetSec) * 1000000ULL;
        if (unlock_in_stream(s.data(), s.size(), u.trophy_id, when_us))
        {
            out_newly_unlocked.push_back(u.trophy_id);
            changed = true;
        }
    }

    // Auto-unlock Platinum (0) if present and every non-platinum trophy is earned.
    bool has_platinum = false;
    bool all_non_plat = true;
    int non_plat_count = 0;
    for (const TrophyDef &t : set.trophies)
    {
        if (t.grade == Grade::platinum && t.id == 0)
        {
            has_platinum = true;
        }
        else
        {
            ++non_plat_count;
            if (!is_earned_in_stream(s.data(), s.size(), t.id))
                all_non_plat = false;
        }
    }
    if (has_platinum && non_plat_count > 0 && all_non_plat &&
        !is_earned_in_stream(s.data(), s.size(), 0))
    {
        const std::uint64_t when_us =
            static_cast<std::uint64_t>(latest_sec + kEpochOffsetSec) * 1000000ULL;
        if (unlock_in_stream(s.data(), s.size(), 0, when_us))
        {
            out_newly_unlocked.push_back(0);
            changed = true;
        }
    }

    if (changed)
    {
        if (!write_trptitle_from_stream(s, trptitle_raw))
        {
            error = "failed to re-hash TRPTITLE.DAT";
            return false;
        }
    }
    return true;
}

int count_unlocked(const std::vector<unsigned char> &trptitle_raw)
{
    std::vector<unsigned char> s;
    if (!read_trptitle_stream(trptitle_raw, s))
        return -1;
    int count = 0;
    for (std::size_t at = find_record(s.data(), s.size(), 0x800, 0x50, 0); at != 0;
         at = find_record(s.data(), s.size(), 0x800, 0x50, at + 0x60))
    {
        if (at + 0x60 <= s.size() && be32(s.data() + at + 0x14) == 0x11)
            ++count;
    }
    return count;
}

bool compute_progress(const TrophySet &set, const std::vector<unsigned char> &trptitle_raw,
                      ProgressSummary &out)
{
    out = {};
    std::vector<unsigned char> s;
    if (!read_trptitle_stream(trptitle_raw, s))
        return false;
    static constexpr int kWeights[4] = {0, 90, 30, 15}; // Platinum excluded from 0..100%
    int earned_pts = 0;
    int total_pts = 0;
    for (const TrophyDef &t : set.trophies)
    {
        const int idx = static_cast<int>(t.grade) - 1;
        if (idx < 0 || idx > 3)
            continue;
        ++out.defined[idx];
        total_pts += kWeights[idx];
        if (is_earned_in_stream(s.data(), s.size(), t.id))
        {
            ++out.earned[idx];
            earned_pts += kWeights[idx];
        }
    }
    out.progress_percent = total_pts > 0 ? (earned_pts * 100) / total_pts : 0;
    return true;
}

bool read_progress(const std::vector<unsigned char> &trptitle_raw, ProgressSummary &out)
{
    out = {};
    std::vector<unsigned char> s;
    if (!read_trptitle_stream(trptitle_raw, s))
        return false;
    std::uint32_t rsize = 0;
    std::uint32_t rcount = 0;
    std::size_t roff = 0;
    if (!dir_record(s.data(), s.size(), 0x500, rsize, rcount, roff) || rcount == 0 || rcount > 128)
        return false;
    const std::size_t stride = static_cast<std::size_t>(rsize) + 0x10u;
    if (roff + stride * rcount > s.size())
        return false;
    static constexpr int kWeights[4] = {0, 90, 30, 15};
    int earned_pts = 0;
    int total_pts = 0;
    for (std::uint32_t k = 0; k < rcount; ++k)
    {
        const unsigned char *r = s.data() + roff + static_cast<std::size_t>(k) * stride;
        const std::uint32_t id = be32(r + 0x10);
        const int idx = static_cast<int>(be32(r + 0x14)) - 1;
        if (idx < 0 || idx > 3 || id >= 128)
            continue;
        ++out.defined[idx];
        total_pts += kWeights[idx];
        if (is_earned_in_stream(s.data(), s.size(), id))
        {
            ++out.earned[idx];
            earned_pts += kWeights[idx];
        }
    }
    out.progress_percent = total_pts > 0 ? (earned_pts * 100) / total_pts : 0;
    return true;
}

std::string detect_ps5_user_hex(const std::string &root_prefix)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    if (root_prefix.empty())
    {
        std::int32_t uid = 0;
        if (sceUserServiceGetInitialUser(&uid) == 0 && uid != 0)
        {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "%08x", static_cast<unsigned>(uid));
            return hex;
        }
    }
#endif
    const std::string home = root_prefix + "/user/home";
    DIR *dir = ::opendir(home.c_str());
    if (dir == nullptr)
        return {};
    std::string fallback;
    std::string best;
    while (const dirent *entry = ::readdir(dir))
    {
        if (entry->d_name[0] == '.')
            continue;
        const std::string name = entry->d_name;
        if (fallback.empty())
            fallback = name;
        std::vector<unsigned char> tmpl;
        if (find_template_trptitle(home + "/" + name + "/trophy2/nobackup/data", "", tmpl))
        {
            best = name;
            break;
        }
    }
    ::closedir(dir);
    return !best.empty() ? best : fallback;
}

void notify_trophy_unlocked(const std::string &set_id, const std::string &game_name,
                            const TrophyDef &trophy, int progress_percent,
                            const int unlocked_by_grade[5])
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    using NotifyFn = int (*)(int user_id, bool is_logged, const char *payload);
    static NotifyFn fn = nullptr;
    static bool resolved = false;
    if (!resolved)
    {
        resolved = true;
        int handle = sceKernelLoadStartModule("/system/common/lib/libSceNotification.sprx", 0,
                                              nullptr, 0, nullptr, nullptr);
        void *sym = nullptr;
        if (handle >= 0 && sceKernelDlsym(handle, "sceNotificationSend", &sym) == 0 &&
            sym != nullptr)
        {
            fn = reinterpret_cast<NotifyFn>(sym);
        }
    }
    if (fn == nullptr)
        return;

    static constexpr const char *kGradeIcons[5] = {"", "trophy_grade1_platinum",
                                                   "trophy_grade2_gold", "trophy_grade3_silver",
                                                   "trophy_grade4_bronze"};
    const unsigned g = static_cast<unsigned>(trophy.grade);
    const char *grade_icon = (g >= 1 && g <= 4) ? kGradeIcons[g] : kGradeIcons[4];
    const char *sound =
        (trophy.grade == Grade::platinum) ? "psfx_platinum_trophy_toast" : "psfx_trophy_toast";

    const std::time_t now = std::time(nullptr);
    char created[40] = {};
    std::tm utc = {};
    ::gmtime_r(&now, &utc);
    std::strftime(created, sizeof(created), "%Y-%m-%dT%H:%M:%S.000Z", &utc);

    char icon[128];
    char set_icon[128];
    std::snprintf(icon, sizeof(icon), "trp2://localfile/%s/trophies/%u/icon", set_id.c_str(),
                  trophy.id);
    std::snprintf(set_icon, sizeof(set_icon), "trp2://localfile/%s/icon", set_id.c_str());

    const std::string safe_name = json_escape(trophy.name);
    const std::string safe_game = json_escape(game_name);

    std::string payload;
    payload.reserve(1024);
    payload += "{\"rawData\":{\"bundleName\":\"local:Trophy\",\"channelType\":\"Trophies\","
               "\"isImmediate\":true,\"priority\":1,\"soundEffect\":\"";
    payload += sound;
    payload += "\",\"toastOverwriteType\":\"No\",\"useCaseId\":\"NUC55\","
               "\"platformViews\":{\"previewDisabled\":{\"viewData\":{\"icon\":{\"parameters\":{"
               "\"icon\":\"trophies\"},\"type\":\"Predefined\"},\"message\":{\"body\":\"Trophy "
               "earned!\"}}}},\"viewData\":{\"icon\":{\"parameters\":{\"url\":\"";
    payload += icon;
    payload += "\"},\"type\":\"Url\"},\"message\":{\"body\":\"\xEF\xA3\xA1 ";
    payload += safe_name;
    payload += "\"},\"parameters\":{\"game\":{\"progressText\":\"";
    payload += std::to_string(progress_percent);
    payload += "%\",\"trophySetIcon\":\"";
    payload += set_icon;
    payload += "\",\"trophySetName\":\"";
    payload += safe_game;
    payload += "\",\"unlockedBronze\":";
    payload += std::to_string(unlocked_by_grade[4]);
    payload += ",\"unlockedGold\":";
    payload += std::to_string(unlocked_by_grade[2]);
    payload += ",\"unlockedPlatinum\":";
    payload += std::to_string(unlocked_by_grade[1]);
    payload += ",\"unlockedSilver\":";
    payload += std::to_string(unlocked_by_grade[3]);
    payload += "},\"label\":{\"earned\":\"Earned\",\"progress\":\"Total trophy progress\"},"
               "\"secondaryText\":\"";
    payload += safe_game;
    payload += "\",\"trophy\":{\"gradeIcon\":\"";
    payload += grade_icon;
    payload += "\",\"name\":\"";
    payload += safe_name;
    payload += "\",\"uri\":\"";
    payload += icon;
    payload += "\"},\"useCaseId\":\"NUC55\"},\"subMessage\":{\"body\":\"Trophy earned!\"}},"
               "\"viewTemplateType\":\"InteractiveToastTrophy\"},\"createdDateTime\":\"";
    payload += created;
    payload += "\",\"localNotificationId\":\"";
    payload += std::to_string(static_cast<long>(now));
    payload += std::to_string(trophy.id);
    payload += "\"}";
    (void)fn(0xFE, true, payload.c_str());
#else
    (void)set_id;
    (void)game_name;
    (void)trophy;
    (void)progress_percent;
    (void)unlocked_by_grade;
#endif
}

bool install_and_sync(const TrophySet &set, const std::vector<UnlockEntry> &unlocks,
                      const std::string &user_hex, bool send_toasts,
                      std::vector<std::uint32_t> &out_newly_unlocked, int &out_total_unlocked,
                      std::string &error, const std::string &root_prefix)
{
    out_newly_unlocked.clear();
    out_total_unlocked = 0;

    std::string uid = user_hex.empty() ? detect_ps5_user_hex(root_prefix) : user_hex;
    if (uid.empty())
    {
        error = "no PS5 user profile found under /user/home";
        return false;
    }

    std::vector<unsigned char> ucp;
    unsigned char ucp_sha1[20] = {};
    if (!build_ucp(set, ucp, ucp_sha1, error))
        return false;

    const std::string conf_dir = root_prefix + "/user/trophy2/nobackup/conf/" + set.np_comm_id;
    const std::string conf_path = conf_dir + "/TROPHY.UCP";
    ensure_dir_chain(conf_dir, 0770);

    bool need_ucp_write = true;
    {
        std::FILE *existing = std::fopen(conf_path.c_str(), "rb");
        if (existing != nullptr)
        {
            unsigned char head[0x30] = {};
            if (std::fread(head, 1, sizeof(head), existing) == sizeof(head) &&
                std::memcmp(head + 0x1C, ucp_sha1, 20) == 0)
                need_ucp_write = false;
            std::fclose(existing);
        }
    }
    if (need_ucp_write && !write_file_atomic(conf_path, ucp.data(), ucp.size(), 0770))
    {
        error = std::string("failed to write TROPHY.UCP: ") + std::strerror(errno);
        return false;
    }

    const std::string data_root = root_prefix + "/user/home/" + uid + "/trophy2/nobackup/data";
    const std::string data_dir = data_root + "/" + set.np_comm_id;
    const std::string trp_path = data_dir + "/TRPTITLE.DAT";
    ensure_dir_chain(data_dir, 0770);

    std::vector<unsigned char> trp_raw;
    bool have_existing = false;
    if (read_file_bytes(trp_path, trp_raw))
    {
        std::vector<unsigned char> stream;
        if (read_trptitle_stream(trp_raw, stream))
        {
            if (same_trophy_ids(stream.data(), stream.size(), set))
            {
                have_existing = true;
            }
            else
            {
                // Trophy list changed: keep backup beside it and rebuild.
                (void)::rename(trp_path.c_str(), (trp_path + ".old").c_str());
                trp_raw.clear();
            }
        }
        else
        {
            trp_raw.clear();
        }
    }

    if (!have_existing)
    {
        std::vector<unsigned char> tmpl;
        if (!find_template_trptitle(data_root, set.np_comm_id, tmpl))
        {
            error = "no existing PS5 trophy template found (boot any PS5 game with trophies once)";
            return false;
        }
        if (!build_trptitle_from_template(tmpl, set, ucp_sha1, trp_raw, error))
            return false;
    }

    if (!apply_unlocks(trp_raw, set, ucp_sha1, unlocks, out_newly_unlocked, error))
        return false;

    if (!write_file_atomic(trp_path, trp_raw.data(), trp_raw.size(), 0770))
    {
        error = std::string("failed to write TRPTITLE.DAT: ") + std::strerror(errno);
        return false;
    }

    out_total_unlocked = count_unlocked(trp_raw);
    if (out_total_unlocked < 0)
        out_total_unlocked = 0;

    if (send_toasts && !out_newly_unlocked.empty())
    {
        std::vector<unsigned char> stream;
        if (read_trptitle_stream(trp_raw, stream))
        {
            static constexpr int kPoints[5] = {0, 300, 90, 30, 15};
            int unlocked_by_grade[5] = {};
            int points = 0;
            int total = 0;
            for (const TrophyDef &t : set.trophies)
            {
                const int g = static_cast<int>(t.grade);
                if (g >= 1 && g <= 4)
                {
                    total += kPoints[g];
                    if (is_earned_in_stream(stream.data(), stream.size(), t.id))
                    {
                        points += kPoints[g];
                        ++unlocked_by_grade[g];
                    }
                }
            }
            const int percent = total > 0 ? (points * 100) / total : 0;
            for (std::uint32_t tid : out_newly_unlocked)
            {
                for (const TrophyDef &t : set.trophies)
                {
                    if (t.id == tid)
                    {
                        notify_trophy_unlocked(set.np_comm_id, set.title_name, t, percent,
                                               unlocked_by_grade);
                        break;
                    }
                }
            }
        }
    }

    return true;
}

bool remove_trophy_set(const std::string &np_comm_id, const std::string &user_hex,
                       std::string &error, const std::string &root_prefix)
{
    // Safety guard: only ever remove Forwarder Manager's synthetic NPWR8xxxx_00 range.
    if (np_comm_id.size() != 12 || np_comm_id.compare(0, 5, "NPWR8") != 0 ||
        np_comm_id.compare(9, 3, "_00") != 0)
    {
        error = "refusing to remove non-RA trophy set: " + np_comm_id;
        return false;
    }

    const std::string uid = user_hex.empty() ? detect_ps5_user_hex(root_prefix) : user_hex;
    const std::string conf_dir = root_prefix + "/user/trophy2/nobackup/conf/" + np_comm_id;
    (void)::unlink((conf_dir + "/TROPHY.UCP").c_str());
    (void)::unlink((conf_dir + "/TROPHY.UCP.tmp").c_str());
    (void)::rmdir(conf_dir.c_str());

    if (!uid.empty())
    {
        const std::string data_dir =
            root_prefix + "/user/home/" + uid + "/trophy2/nobackup/data/" + np_comm_id;
        (void)::unlink((data_dir + "/TRPTITLE.DAT").c_str());
        (void)::unlink((data_dir + "/TRPTITLE.DAT.old").c_str());
        (void)::unlink((data_dir + "/TRPTITLE.DAT.tmp").c_str());
        (void)::rmdir(data_dir.c_str());
    }
    return true;
}

bool backup_retro_trophies(const std::string &backup_dir, const std::string &user_hex,
                           int &out_sets, std::string &error, const std::string &root_prefix)
{
    out_sets = 0;
    const std::string uid = user_hex.empty() ? detect_ps5_user_hex(root_prefix) : user_hex;
    if (uid.empty())
    {
        error = "no PS5 user profile found under /user/home";
        return false;
    }

    const std::string conf_root = root_prefix + "/user/trophy2/nobackup/conf";
    const std::string data_root = root_prefix + "/user/home/" + uid + "/trophy2/nobackup/data";
    ensure_dir_chain(backup_dir + "/conf", 0777);
    ensure_dir_chain(backup_dir + "/data", 0777);

    auto is_npwr8 = [](const char *name) {
        if (std::strlen(name) < 9 || std::strncmp(name, "NPWR8", 5) != 0)
            return false;
        for (int i = 5; i < 9; ++i)
            if (name[i] < '0' || name[i] > '9')
                return false;
        return true;
    };

    std::vector<std::string> ids;
    if (DIR *d = ::opendir(conf_root.c_str()))
    {
        while (const dirent *ent = ::readdir(d))
            if (is_npwr8(ent->d_name))
                ids.emplace_back(ent->d_name);
        ::closedir(d);
    }
    if (DIR *d = ::opendir(data_root.c_str()))
    {
        while (const dirent *ent = ::readdir(d))
            if (is_npwr8(ent->d_name) &&
                std::find(ids.begin(), ids.end(), ent->d_name) == ids.end())
                ids.emplace_back(ent->d_name);
        ::closedir(d);
    }

    for (const std::string &id : ids)
    {
        bool copied_any = false;
        std::vector<unsigned char> buf;
        if (read_file_bytes(conf_root + "/" + id + "/TROPHY.UCP", buf))
        {
            ensure_dir_chain(backup_dir + "/conf/" + id, 0777);
            if (!write_file_atomic(backup_dir + "/conf/" + id + "/TROPHY.UCP", buf.data(),
                                   buf.size(), 0666))
            {
                error = "failed to back up TROPHY.UCP for " + id;
                return false;
            }
            copied_any = true;
        }
        if (read_file_bytes(data_root + "/" + id + "/TRPTITLE.DAT", buf))
        {
            ensure_dir_chain(backup_dir + "/data/" + id, 0777);
            if (!write_file_atomic(backup_dir + "/data/" + id + "/TRPTITLE.DAT", buf.data(),
                                   buf.size(), 0666))
            {
                error = "failed to back up TRPTITLE.DAT for " + id;
                return false;
            }
            copied_any = true;
        }
        if (copied_any)
            ++out_sets;
    }

    std::vector<unsigned char> cards;
    if (read_file_bytes(root_prefix + "/data/ps5-retro-trophies/trophies.json", cards) ||
        read_file_bytes(root_prefix + "/data/forwarder-manager/trophy-cards.json", cards))
    {
        (void)write_file_atomic(backup_dir + "/trophy-cards.json", cards.data(), cards.size(),
                                0666);
    }

    if (out_sets == 0)
    {
        error = "no retro trophy sets (NPWR8xxxx_00) found to back up";
        return false;
    }
    return true;
}

bool restore_retro_trophies(const std::string &backup_dir, const std::string &user_hex,
                            int &out_sets, std::string &error, const std::string &root_prefix)
{
    out_sets = 0;
    const std::string uid = user_hex.empty() ? detect_ps5_user_hex(root_prefix) : user_hex;
    if (uid.empty())
    {
        error = "no PS5 user profile found under /user/home";
        return false;
    }

    const std::string conf_src = backup_dir + "/conf";
    const std::string data_src = backup_dir + "/data";
    const std::string conf_dst = root_prefix + "/user/trophy2/nobackup/conf";
    const std::string data_dst = root_prefix + "/user/home/" + uid + "/trophy2/nobackup/data";

    auto is_npwr8 = [](const char *name) {
        if (std::strlen(name) < 9 || std::strncmp(name, "NPWR8", 5) != 0)
            return false;
        for (int i = 5; i < 9; ++i)
            if (name[i] < '0' || name[i] > '9')
                return false;
        return true;
    };

    std::vector<std::string> ids;
    if (DIR *d = ::opendir(conf_src.c_str()))
    {
        while (const dirent *ent = ::readdir(d))
            if (is_npwr8(ent->d_name))
                ids.emplace_back(ent->d_name);
        ::closedir(d);
    }
    if (DIR *d = ::opendir(data_src.c_str()))
    {
        while (const dirent *ent = ::readdir(d))
            if (is_npwr8(ent->d_name) &&
                std::find(ids.begin(), ids.end(), ent->d_name) == ids.end())
                ids.emplace_back(ent->d_name);
        ::closedir(d);
    }

    for (const std::string &id : ids)
    {
        bool restored_any = false;
        std::vector<unsigned char> buf;
        if (read_file_bytes(conf_src + "/" + id + "/TROPHY.UCP", buf))
        {
            ensure_dir_chain(conf_dst + "/" + id, 0770);
            if (!write_file_atomic(conf_dst + "/" + id + "/TROPHY.UCP", buf.data(), buf.size(),
                                   0770))
            {
                error = "failed to restore TROPHY.UCP for " + id;
                return false;
            }
            restored_any = true;
        }
        if (read_file_bytes(data_src + "/" + id + "/TRPTITLE.DAT", buf))
        {
            ensure_dir_chain(data_dst + "/" + id, 0770);
            if (!write_file_atomic(data_dst + "/" + id + "/TRPTITLE.DAT", buf.data(), buf.size(),
                                   0770))
            {
                error = "failed to restore TRPTITLE.DAT for " + id;
                return false;
            }
            restored_any = true;
        }
        if (restored_any)
            ++out_sets;
    }

    std::vector<unsigned char> cards;
    if (read_file_bytes(backup_dir + "/trophy-cards.json", cards))
    {
        ensure_dir_chain(root_prefix + "/data/ps5-retro-trophies", 0777);
        (void)write_file_atomic(root_prefix + "/data/ps5-retro-trophies/trophies.json",
                                cards.data(), cards.size(), 0666);
    }

    if (out_sets == 0)
    {
        error = "no backed-up trophy sets found in " + backup_dir;
        return false;
    }
    return true;
}

} // namespace trophy2
