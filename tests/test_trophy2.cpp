// Host unit tests for PS5 Trophy2 (TROPHY.UCP / TRPTITLE.DAT) and RetroAchievements helpers.
#include "net/http.hpp"
#include "ra/retroachievements.hpp"
#include "trophy2/trophy2.hpp"

// Host test stub for net::get (no host libcurl required).
namespace net
{
Response get(const std::string &, const std::string &, long)
{
    return {};
}
} // namespace net

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace
{

std::string hex_of(const unsigned char *p, std::size_t n)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (std::size_t i = 0; i < n; ++i)
    {
        out[i * 2] = kHex[p[i] >> 4];
        out[i * 2 + 1] = kHex[p[i] & 0xF];
    }
    return out;
}

void put32(unsigned char *p, std::uint32_t v)
{
    p[0] = static_cast<unsigned char>(v >> 24);
    p[1] = static_cast<unsigned char>(v >> 16);
    p[2] = static_cast<unsigned char>(v >> 8);
    p[3] = static_cast<unsigned char>(v);
}

void put64(unsigned char *p, std::uint64_t v)
{
    put32(p, static_cast<std::uint32_t>(v >> 32));
    put32(p + 4, static_cast<std::uint32_t>(v));
}

// Build a minimal structurally valid template TRPTITLE.DAT (2 trophies: Platinum + Bronze).
std::vector<unsigned char> make_synthetic_template()
{
    static constexpr std::uint32_t kOrder[9] = {0x1,   0x2,   0x100, 0x300, 0x400,
                                                0x500, 0x600, 0x700, 0x800};
    static constexpr std::uint32_t kSizes[9] = {0x30, 0x60, 0x40, 0x480, 0x90,
                                                0xc0, 0x1f0, 0xb0, 0x50};
    static constexpr std::uint32_t kCounts[9] = {1, 1, 1, 1, 1, 2, 1, 1, 2};

    std::size_t pos = 0x190;
    std::size_t at[9] = {};
    for (int i = 0; i < 9; ++i)
    {
        at[i] = pos;
        pos += static_cast<std::size_t>(kSizes[i] + 0x10u) * kCounts[i];
    }
    const std::size_t blocks = (pos - 0x40 + 0x400 - 1) / 0x400;
    std::vector<unsigned char> s(0x40 + blocks * 0x400, 0);
    std::memcpy(s.data(), "T2PD", 4);
    put32(s.data() + 0x04, 0x00010000u);
    put64(s.data() + 0x08, 0x420u);
    put32(s.data() + 0x24, static_cast<std::uint32_t>(blocks));

    std::memcpy(s.data() + 0x40, "T2TD", 4);
    put32(s.data() + 0x44, 0x00010000u);
    put32(s.data() + 0x48, 9u);

    for (int i = 0; i < 9; ++i)
    {
        unsigned char *e = s.data() + 0x70 + static_cast<std::size_t>(i) * 0x20u;
        put32(e, kOrder[i]);
        put32(e + 4, kSizes[i]);
        put32(e + 8, 1u);
        put32(e + 12, kCounts[i]);
        put64(e + 16, at[i] - 0x40);
        // Record header for each entry
        for (std::uint32_t c = 0; c < kCounts[i]; ++c)
        {
            unsigned char *r = s.data() + at[i] + static_cast<std::size_t>(c) * (kSizes[i] + 0x10u);
            put32(r, kOrder[i]);
            put32(r + 4, kSizes[i]);
        }
    }
    // Mark 0x500[0] as Platinum (grade 1) and 0x500[1] as Bronze (grade 4).
    put32(s.data() + at[5] + 0x10, 0u);
    put32(s.data() + at[5] + 0x14, 1u);
    put32(s.data() + at[5] + 0xd0 + 0x10, 1u);
    put32(s.data() + at[5] + 0xd0 + 0x14, 4u);

    std::vector<unsigned char> raw;
    const bool ok = trophy2::write_trptitle_from_stream(s, raw);
    assert(ok);
    return raw;
}

void test_hashes()
{
    unsigned char h1[20] = {};
    trophy2::sha1(reinterpret_cast<const unsigned char *>("abc"), 3, h1);
    assert(hex_of(h1, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");

    unsigned char h256[32] = {};
    trophy2::sha256(reinterpret_cast<const unsigned char *>("abc"), 3, h256);
    assert(hex_of(h256, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    assert(ra::md5_hex(reinterpret_cast<const unsigned char *>("abc"), 3) ==
           "900150983cd24fb0d6963f7d28e17f72");
}

void test_ra_scope_and_helpers()
{
    // Title matching: exact wins, otherwise ranked candidates (main sets before subsets/hacks)
    {
        const std::string list =
            "["
            "{\"ID\":9001,\"Title\":\"~Hack~ Spyro Extra\",\"NumAchievements\":20},"
            "{\"ID\":9002,\"Title\":\"Spyro the Dragon [Subset - Bonus]\",\"NumAchievements\":15},"
            "{\"ID\":11279,\"Title\":\"Spyro the Dragon\",\"NumAchievements\":90},"
            "{\"ID\":11280,\"Title\":\"Spyro 2: Ripto's Rage!\",\"NumAchievements\":75}"
            "]";
        std::vector<ra::GameCandidate> cands;
        assert(ra::match_title_in_game_list(list, "Spyro the Dragon", cands) == 11279);
        assert(cands.empty());

        assert(ra::match_title_in_game_list(list, "Spyro", cands) == 0);
        assert(cands.size() == 4);
        assert(cands[0].ra_game_id == 11279);
        assert(cands[1].ra_game_id == 11280);
    }

    // All 12 RA-capable emulators supported
    assert(ra::supports_retroachievements("PPSA99169"));
    assert(ra::supports_retroachievements("PPSA99203"));
    assert(ra::supports_retroachievements("PPSA99249"));
    assert(ra::supports_retroachievements("PPSA99764"));
    assert(ra::supports_retroachievements("PPSA99248"));
    assert(ra::supports_retroachievements("PPSA98510"));
    assert(ra::supports_retroachievements("PPSA99247"));
    assert(ra::supports_retroachievements("PPSA99922"));
    assert(ra::supports_retroachievements("PPSA99921"));
    assert(ra::supports_retroachievements("PPSA99924"));
    assert(ra::supports_retroachievements("PPSA99925"));
    assert(ra::supports_retroachievements("PPSA99927"));

    // Non-RA targets strictly excluded
    assert(!ra::supports_retroachievements("PPSA99008")); // ProsperoEden
    assert(!ra::supports_retroachievements("PPSA50011")); // PS5X360
    assert(!ra::supports_retroachievements("PPSA98642")); // YmirStation
    assert(!ra::supports_retroachievements("PPSA99002")); // ProsperoLight
    assert(!ra::supports_retroachievements(""));

    assert(ra::console_id_for_target("PPSA99203", "/roms/game.chd") == 21);
    assert(ra::console_id_for_target("PPSA99764", "/roms/game.iso") == 16);
    assert(ra::console_id_for_target("PPSA99764", "/roms/wii.wbfs") == 0);
    assert(ra::console_id_for_target("PPSA99169", "/roms/mario.nes") == 7);

    assert(ra::grade_for_achievement(5, "") == trophy2::Grade::bronze);
    assert(ra::grade_for_achievement(25, "") == trophy2::Grade::silver);
    assert(ra::grade_for_achievement(50, "") == trophy2::Grade::gold);
    assert(ra::grade_for_achievement(10, "win_condition") == trophy2::Grade::gold);

    assert(ra::parse_ra_timestamp("1970-01-01 00:00:00") == 0);
    assert(ra::parse_ra_timestamp("2026-01-01 00:00:00") == 1767225600LL);
    assert(trophy2::set_id_for_ra_game(19265) == "NPWR89265_00");
}

void test_ucp_and_trptitle()
{
    trophy2::TrophySet set;
    set.np_comm_id = "NPWR89265_00";
    set.title_name = "Test Game";
    set.trophies.push_back({0, trophy2::Grade::platinum, false, "Test Game", "All trophies", {}});
    set.trophies.push_back({1, trophy2::Grade::bronze, false, "First Step", "Start game", {}});
    set.trophies.push_back({2, trophy2::Grade::gold, false, "Champion", "Win game", {}});

    std::vector<unsigned char> ucp;
    unsigned char ucp_sha1[20] = {};
    std::string err;
    assert(trophy2::build_ucp(set, ucp, ucp_sha1, err));
    assert(ucp.size() > 0x100);
    assert(ucp[0] == 0xB2 && ucp[1] == 0x28 && ucp[2] == 0xC6 && ucp[3] == 0x0A);

    // Verify UCP SHA-1 independently
    std::vector<unsigned char> zeroed = ucp;
    std::memset(&zeroed[0x1C], 0, 20);
    unsigned char check[20] = {};
    trophy2::sha1(zeroed.data(), zeroed.size(), check);
    assert(std::memcmp(check, ucp_sha1, 20) == 0);

    // Build TRPTITLE.DAT from template and unlock trophies
    const std::vector<unsigned char> tmpl = make_synthetic_template();
    std::vector<unsigned char> trp;
    assert(trophy2::build_trptitle_from_template(tmpl, set, ucp_sha1, trp, err));
    assert(trophy2::count_unlocked(trp) == 0);

    std::vector<std::uint32_t> newly;
    assert(trophy2::apply_unlocks(trp, set, ucp_sha1, {{1, 1767225600LL}}, newly, err));
    assert(newly.size() == 1 && newly[0] == 1);
    assert(trophy2::count_unlocked(trp) == 1);

    // Re-applying same unlock is idempotent
    assert(trophy2::apply_unlocks(trp, set, ucp_sha1, {{1, 1767225600LL}}, newly, err));
    assert(newly.empty());
    assert(trophy2::count_unlocked(trp) == 1);

    // Unlocking final non-platinum trophy auto-unlocks Platinum (0)
    assert(trophy2::apply_unlocks(trp, set, ucp_sha1, {{2, 1767225700LL}}, newly, err));
    assert(newly.size() == 2 && newly[0] == 2 && newly[1] == 0);
    assert(trophy2::count_unlocked(trp) == 3);

    // Full install_and_sync in a temporary root
    char tmpdir[] = "/tmp/ps5fwd_trophy2_XXXXXX";
    assert(::mkdtemp(tmpdir) != nullptr);
    const std::string root(tmpdir);
    const std::string tdir = root + "/user/home/1b6b0d98/trophy2/nobackup/data/NPWR21085_00";
    std::string cmd = "mkdir -p \"" + tdir + "\"";
    assert(std::system(cmd.c_str()) == 0);
    {
        std::FILE *f = std::fopen((tdir + "/TRPTITLE.DAT").c_str(), "wb");
        assert(f != nullptr);
        assert(std::fwrite(tmpl.data(), 1, tmpl.size(), f) == tmpl.size());
        std::fclose(f);
    }

    int total_unlocked = 0;
    assert(trophy2::install_and_sync(set, {{1, 1767225600LL}}, "", false, newly, total_unlocked,
                                     err, root));
    assert(total_unlocked == 1);
    assert(newly.size() == 1 && newly[0] == 1);

    // Safety guard: refuse to remove retail or RecompTrophy sets
    assert(!trophy2::remove_trophy_set("NPWR21085_00", "", err, root));
    assert(!trophy2::remove_trophy_set("NPWR90001_00", "", err, root));

    // Backup & restore round-trip (only backs up NPWR8xxxx_00, never touches retail NPWR21085_00)
    const std::string bak_dir = root + "/data/retrotile/trophy-backups";
    int backed_sets = 0;
    assert(trophy2::backup_retro_trophies(bak_dir, "", backed_sets, err, root));
    assert(backed_sets == 1);
    struct stat st_chk;
    assert(::stat((bak_dir + "/conf/NPWR89265_00/TROPHY.UCP").c_str(), &st_chk) == 0);
    assert(::stat((bak_dir + "/data/NPWR89265_00/TRPTITLE.DAT").c_str(), &st_chk) == 0);
    assert(::stat((bak_dir + "/data/NPWR21085_00/TRPTITLE.DAT").c_str(), &st_chk) != 0);

    // Valid NPWR8xxxx_00 removal succeeds and deletes files
    assert(trophy2::remove_trophy_set("NPWR89265_00", "", err, root));
    assert(::stat((root + "/user/trophy2/nobackup/conf/NPWR89265_00/TROPHY.UCP").c_str(),
                  &st_chk) != 0);
    assert(::stat((root + "/user/home/1b6b0d98/trophy2/nobackup/data/NPWR89265_00/TRPTITLE.DAT")
                      .c_str(),
                  &st_chk) != 0);

    // Restore brings NPWR89265_00 back cleanly
    int restored_sets = 0;
    assert(trophy2::restore_retro_trophies(bak_dir, "", restored_sets, err, root));
    assert(restored_sets == 1);
    assert(::stat((root + "/user/trophy2/nobackup/conf/NPWR89265_00/TROPHY.UCP").c_str(),
                  &st_chk) == 0);
    assert(::stat((root + "/user/home/1b6b0d98/trophy2/nobackup/data/NPWR89265_00/TRPTITLE.DAT")
                      .c_str(),
                  &st_chk) == 0);

    cmd = "rm -rf \"" + root + "\"";
    (void)std::system(cmd.c_str());
}

} // namespace

int main()
{
    test_hashes();
    test_ra_scope_and_helpers();
    test_ucp_and_trptitle();
    std::printf("test_trophy2: all checks passed.\n");
    return 0;
}
