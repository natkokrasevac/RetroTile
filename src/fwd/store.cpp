// ps5fwdgen - Reading, writing and listing forwarders under /data/homebrew.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The on-disk format is the PS5 Forwarder Format (external/ps5-forwarder-
// format, SPEC.md); the files are read and written by its library, psfwd.
// This file maps the app's model (a ROM, an exit flag and extra arguments) to
// and from the format's plain argument list.

#include "fwd/store.hpp"

#include "core/json.hpp"
#include "psfwd.h"

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

#if defined(__PROSPERO__) || defined(__ORBIS__)
#include <sqlite3.h>
extern "C"
{
    int sceKernelLoadStartModule(const char *path, std::size_t args, const void *argp,
                                 std::uint32_t flags, const void *opt, int *res);
    int sceKernelDlsym(int handle, const char *symbol, void **addr);
}
#endif

namespace fwd
{

namespace
{

// What the app records as the forwarder's maker.
constexpr const char *kCreator = "RetroTile";

bool is_dir(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_file(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool read_all_text(const std::string &path, std::string &out)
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

bool write_all_text(const std::string &path, const std::string &text)
{
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr)
        return false;
    const std::size_t written = std::fwrite(text.data(), 1, text.size(), file);
    const bool ok = written == text.size() && std::fclose(file) == 0;
    return ok;
}

bool copy_file_mode(const std::string &src, const std::string &dst, mode_t mode)
{
    const int in = ::open(src.c_str(), O_RDONLY);
    if (in < 0)
        return false;
    const int out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out < 0)
    {
        ::close(in);
        return false;
    }
    std::vector<char> buffer(65536);
    bool ok = true;
    for (;;)
    {
        const ssize_t n = ::read(in, buffer.data(), buffer.size());
        if (n == 0)
            break;
        if (n < 0 || ::write(out, buffer.data(), static_cast<std::size_t>(n)) != n)
        {
            ok = false;
            break;
        }
    }
    ::close(in);
    if (::close(out) != 0 || !ok)
        return false;
    (void)::chmod(dst.c_str(), mode);
    return true;
}

#if defined(__PROSPERO__) || defined(__ORBIS__)
void *find_libkernel_syscall_gadget()
{
    static bool resolved = false;
    static void *gadget = nullptr;
    if (!resolved)
    {
        resolved = true;
        // Match ps5-payload-sdk's __crt_syscall_init: getpid + 0x0a is libkernel's
        // `syscall; jb __cerror; ret` gadget. Never read .text bytes (XOM on PS5).
        constexpr int kHandles[] = {1, 0x2001};
        for (int handle : kHandles)
        {
            void *addr = nullptr;
            if (sceKernelDlsym(handle, "getpid", &addr) == 0 && addr != nullptr)
            {
                gadget = static_cast<unsigned char *>(addr) + 0x0a;
                break;
            }
        }
    }
    return gadget;
}

long ps5_syscall2(void *gadget, long num, const char *a1, const char *a2)
{
    long ret = num;
    asm volatile("call *%3"
                 : "+a"(ret), "+D"(a1), "+S"(a2)
                 : "m"(gadget)
                 : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc");
    return ret;
}
#endif

bool try_hardlink(const std::string &src, const std::string &dst)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    void *gadget = find_libkernel_syscall_gadget();
    if (gadget == nullptr)
        return false;
    constexpr long kSysLink = 9; // FreeBSD SYS_link
    return ps5_syscall2(gadget, kSysLink, src.c_str(), dst.c_str()) == 0;
#else
    return ::link(src.c_str(), dst.c_str()) == 0;
#endif
}

bool link_or_copy(const std::string &src, const std::string &dst, bool executable)
{
    (void)::unlink(dst.c_str());
    if (try_hardlink(src, dst))
        return true;
    return copy_file_mode(src, dst, executable ? 0777 : 0666);
}

bool link_tree(const std::string &src_dir, const std::string &dst_dir, bool executable)
{
    if (::mkdir(dst_dir.c_str(), 0777) != 0 && errno != EEXIST)
        return false;
    DIR *dir = ::opendir(src_dir.c_str());
    if (dir == nullptr)
        return false;
    bool ok = true;
    struct dirent *entry = nullptr;
    while (ok && (entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name == "." || name == "..")
            continue;
        const std::string s = src_dir + "/" + name;
        const std::string d = dst_dir + "/" + name;
        if (is_dir(s))
            ok = link_tree(s, d, executable);
        else if (is_file(s))
            ok = link_or_copy(s, d, executable);
    }
    ::closedir(dir);
    return ok;
}

std::string find_target_dir(const std::string &root, const std::string &target)
{
    std::string mount_lnk;
    if (read_all_text("/user/app/" + target + "/mount.lnk", mount_lnk))
    {
        while (!mount_lnk.empty() &&
               (mount_lnk.back() == '\n' || mount_lnk.back() == '\r' || mount_lnk.back() == ' '))
            mount_lnk.pop_back();
        if (!mount_lnk.empty() && is_file(mount_lnk + "/eboot.bin"))
            return mount_lnk;
    }
    const std::string first = root + "/" + target;
    if (is_file(first + "/eboot.bin"))
        return first;
    const std::string fallback = "/data/homebrew/" + target;
    if (fallback != first && is_file(fallback + "/eboot.bin"))
        return fallback;
    return {};
}

bool merge_target_param(const std::string &target_dir, const std::string &tile_dir,
                        const std::string &title_id)
{
    std::string target_text;
    std::string tile_text;
    if (!read_all_text(target_dir + "/sce_sys/param.json", target_text) ||
        !read_all_text(tile_dir + "/sce_sys/param.json", tile_text))
        return true;
    json::Value target_json;
    json::Value tile_json;
    if (!json::parse(target_text, target_json) || !json::parse(tile_text, tile_json) ||
        !target_json.is_object() || !tile_json.is_object())
        return true;
    bool changed = false;
    for (const char *key : {"attribute", "attribute2", "attribute3", "kernel"})
    {
        if (const json::Value *value = target_json.find(key))
        {
            tile_json.set(key, *value);
            changed = true;
        }
    }
    if (!changed)
        return true;
    const std::string merged = tile_json.dump(2) + "\n";
    if (!write_all_text(tile_dir + "/sce_sys/param.json", merged))
        return false;
    // If the tile is already registered on the console, keep its cached param.json in sync.
    const std::string user_param = "/user/app/" + title_id + "/sce_sys/param.json";
    if (is_file(user_param))
        (void)write_all_text(user_param, merged);
    return true;
}

void ensure_ps5sx2_whitelist(const std::string &title_id)
{
    constexpr const char *kWhitelist = "/data/whitelist.txt";
    std::string text;
    (void)read_all_text(kWhitelist, text);
    std::size_t pos = 0;
    while (pos < text.size())
    {
        const std::size_t end = text.find('\n', pos);
        std::string line =
            text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line == title_id)
            return;
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    if (!text.empty() && text.back() != '\n')
        text.push_back('\n');
    text += title_id + "\n";
    (void)write_all_text(kWhitelist, text);
}

void write_ps5sx2_tile_markers(const std::string &tile_dir, const Forwarder &forwarder)
{
    if (forwarder.rom.empty())
        return;
    std::string full_path = forwarder.rom;
    std::string serial;
    const bool is_abs = !full_path.empty() && full_path.front() == '/';

    // Look up full path & serial in PS5SX2's chd-serials.txt cache.
    std::string cache;
    if (read_all_text("/data/PCSX2/chd-serials.txt", cache))
    {
        std::size_t pos = 0;
        while (pos < cache.size())
        {
            const std::size_t end = cache.find('\n', pos);
            std::string line =
                cache.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            while (!line.empty() && line.back() == '\r')
                line.pop_back();
            const std::size_t t1 = line.find('\t');
            if (t1 != std::string::npos)
            {
                const std::string path = line.substr(0, t1);
                const std::size_t slash = path.find_last_of('/');
                const std::string base =
                    slash == std::string::npos ? path : path.substr(slash + 1);
                const bool match = is_abs ? (path == full_path) : (base == forwarder.rom);
                if (match)
                {
                    full_path = path;
                    const std::size_t last_tab = line.find_last_of('\t');
                    if (last_tab != std::string::npos && last_tab + 1 < line.size())
                        serial = line.substr(last_tab + 1);
                    break;
                }
            }
            if (end == std::string::npos)
                break;
            pos = end + 1;
        }
    }

    // Fallback: resolve against PS5SX2/GameFolders in /data/PCSX2/gs.ini.
    if (!full_path.empty() && full_path.front() != '/')
    {
        std::string ini;
        if (read_all_text("/data/PCSX2/gs.ini", ini))
        {
            std::size_t pos = 0;
            while (pos < ini.size())
            {
                const std::size_t end = ini.find('\n', pos);
                std::string line =
                    ini.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                while (!line.empty() && line.back() == '\r')
                    line.pop_back();
                constexpr const char *kKey = "PS5SX2/GameFolders=";
                if (line.rfind(kKey, 0) == 0)
                {
                    std::string folders = line.substr(std::strlen(kKey));
                    std::size_t fp = 0;
                    while (fp < folders.size())
                    {
                        const std::size_t comma = folders.find(',', fp);
                        std::string folder = folders.substr(
                            fp, comma == std::string::npos ? std::string::npos : comma - fp);
                        while (!folder.empty() && folder.back() == '/')
                            folder.pop_back();
                        if (!folder.empty())
                        {
                            const std::string candidate = folder + "/" + forwarder.rom;
                            if (is_file(candidate))
                            {
                                full_path = candidate;
                                break;
                            }
                        }
                        if (comma == std::string::npos)
                            break;
                        fp = comma + 1;
                    }
                    if (!full_path.empty() && full_path.front() == '/')
                        break;
                }
                if (end == std::string::npos)
                    break;
                pos = end + 1;
            }
        }
    }

    std::string marker = full_path + "\n";
    if (!serial.empty())
        marker += "serial=" + serial + "\n";
    marker += "title=" + forwarder.display_name + "\n";
    marker += "tile=" + forwarder.title_id + "\n";
    marker += "rev=1\n";
    (void)write_all_text(tile_dir + "/game-tile.txt", marker);
    (void)write_all_text(tile_dir + "/disc-tile.txt", "game\n");
    ensure_ps5sx2_whitelist(forwarder.title_id);
}

void remove_tile_badge(const std::string &root, const std::string &title_id)
{
    if (!root.empty())
        (void)::unlink((root + "/" + title_id + "/badge.png").c_str());
    (void)::unlink(("/user/appmeta/" + title_id + "/badge.png").c_str());
}

void update_tile_badge(const std::string &root, const std::string &title_id,
                       const std::string &target, const std::string &badge_override,
                       const std::string &template_root)
{
    const std::string badge = resolve_badge_file(target, badge_override);
    if (badge.empty())
    {
        remove_tile_badge(root, title_id);
        return;
    }
    if (template_root.empty())
        return;

    std::string assets_dir = template_root;
    while (!assets_dir.empty() && assets_dir.back() == '/')
        assets_dir.pop_back();
    const std::size_t slash = assets_dir.rfind('/');
    if (slash == std::string::npos)
        return;

    const std::string src_png = assets_dir.substr(0, slash) + "/badges/" + badge;
    if (!is_file(src_png))
        return;

    const std::string tile_dst = root + "/" + title_id + "/badge.png";
    (void)copy_file_mode(src_png, tile_dst, 0644);

    const std::string appmeta_dir = "/user/appmeta/" + title_id;
    if (is_dir(appmeta_dir))
        (void)copy_file_mode(src_png, appmeta_dir + "/badge.png", 0644);
}

bool populate_direct_tile(const std::string &target_dir, const std::string &tile_dir,
                          const std::string &direct_template_root, const Forwarder &forwarder,
                          std::string &error)
{
    const std::string daemon_src = direct_template_root + "/tile-daemon.elf";
    const bool use_nullfs = !direct_template_root.empty() && is_file(daemon_src);

    if (use_nullfs)
    {
        // Zero-copy nullfs mode: ship only the tiny mount daemon + empty mount
        // point directories + small root config files. direct-daemon.elf mounts
        // <target_dir> onto <app0>/emu and each target subdirectory onto
        // <app0>/<subdir> on demand at launch time.
        (void)::unlink((tile_dir + "/emulator.bin").c_str());
        (void)::unlink((tile_dir + "/PS5SXHelper.elf").c_str());
        (void)::unlink((tile_dir + "/PS5SX2Installer.elf").c_str());
        (void)::unlink((tile_dir + "/direct-daemon.elf").c_str());
        if (!copy_file_mode(daemon_src, tile_dir + "/tile-daemon.elf", 0777))
        {
            error = std::string("cannot copy tile-daemon.elf: ") + std::strerror(errno);
            return false;
        }
        // Stage the shared daemons once in /data/retrotile/ so
        // tile-daemon.elf and RetroTile can always locate them even
        // after Lapy elevation removes the sandboxed /app0 view.
        (void)::mkdir("/data/retrotile", 0777);
        (void)copy_file_mode(daemon_src, "/data/retrotile/tile-daemon.elf", 0777);
        const std::string lapy_src = direct_template_root + "/lapy-service.elf";
        if (is_file(lapy_src))
            (void)copy_file_mode(lapy_src, "/data/retrotile/lapy-service.elf", 0777);
        if (::mkdir((tile_dir + "/emu").c_str(), 0777) != 0 && errno != EEXIST)
        {
            error = std::string("cannot create emu mountpoint: ") + std::strerror(errno);
            return false;
        }
        DIR *dir = ::opendir(target_dir.c_str());
        if (dir == nullptr)
        {
            error = "cannot open target emulator directory";
            return false;
        }
        bool ok = true;
        struct dirent *entry = nullptr;
        while (ok && (entry = ::readdir(dir)) != nullptr)
        {
            const std::string name = entry->d_name;
            if (name == "." || name == ".." || name == "eboot.bin" || name == "sce_sys" ||
                name == "emu" || name == "forwarder.json" || name == "lapy.elf" ||
                name == "lapy-manifest.json")
                continue;
            const std::string s = target_dir + "/" + name;
            const std::string d = tile_dir + "/" + name;
            if (is_dir(s))
            {
                if (name != "sce_module")
                    (void)::mkdir(d.c_str(), 0777);
            }
            else if (is_file(s))
            {
                // Skip large binaries, helper ELFs, and runtime logs; copy only small root config files.
                auto has_suffix = [&](const char *suf) {
                    const std::size_t slen = std::strlen(suf);
                    return name.size() >= slen && name.compare(name.size() - slen, slen, suf) == 0;
                };
                if (has_suffix(".elf") || has_suffix(".ELF") || has_suffix(".prx") ||
                    has_suffix(".log") || has_suffix(".bin"))
                    continue;
                struct stat st{};
                if (::stat(s.c_str(), &st) == 0 && st.st_size <= 256 * 1024)
                    ok = link_or_copy(s, d, false);
            }
        }
        ::closedir(dir);
        if (!ok)
        {
            error = std::string("cannot copy emulator config files: ") + std::strerror(errno);
            return false;
        }
    }
    else
    {
        if (!link_or_copy(target_dir + "/eboot.bin", tile_dir + "/emulator.bin", true))
        {
            error = std::string("cannot link emulator.bin: ") + std::strerror(errno);
            return false;
        }
        DIR *dir = ::opendir(target_dir.c_str());
        if (dir == nullptr)
        {
            error = "cannot open target emulator directory";
            return false;
        }
        bool ok = true;
        struct dirent *entry = nullptr;
        while (ok && (entry = ::readdir(dir)) != nullptr)
        {
            const std::string name = entry->d_name;
            if (name == "." || name == ".." || name == "eboot.bin" || name == "sce_sys" ||
                name == "forwarder.json" || name == "lapy.elf" || name == "lapy-manifest.json")
                continue;
            const std::string s = target_dir + "/" + name;
            const std::string d = tile_dir + "/" + name;
            if (name == "sce_module" && is_dir(s))
                ok = link_tree(s, d, true);
            else if (is_dir(s))
                ok = link_tree(s, d, false);
            else if (is_file(s))
                ok = link_or_copy(s, d, false);
        }
        ::closedir(dir);
        if (!ok)
        {
            error = std::string("cannot link emulator runtime files: ") + std::strerror(errno);
            return false;
        }
    }
    if (!merge_target_param(target_dir, tile_dir, forwarder.title_id))
    {
        error = "cannot write merged sce_sys/param.json";
        return false;
    }
    if (forwarder.target == "PPSA99203")
        write_ps5sx2_tile_markers(tile_dir, forwarder);
    return true;
}

// Turns a forwarder's argument list back into rom / exit_after_game / extra.
void split_args(const psfwd_info &info, Forwarder &out)
{
    int i = 0;
    // A target that takes the game's path has it first, alone.
    if (takes_game_path(out.target) && info.argc > 0 &&
        std::string(info.argv[0]).rfind("--", 0) != 0)
        out.rom = info.argv[i++];
    while (i < info.argc)
    {
        const std::string key = info.argv[i];
        if (key == "--rom" && i + 1 < info.argc)
        {
            out.rom = info.argv[i + 1];
            i += 2;
            continue;
        }
        if ((key == "--pc" || key == "--app") && i + 1 < info.argc)
        {
            (key == "--pc" ? out.pc : out.app) = info.argv[i + 1];
            i += 2;
            continue;
        }
        if (key == "--exit-after-game" || key == "--exit-after-stream")
        {
            out.exit_after_game = true;
            i += 1;
            continue;
        }
        // Anything else is kept as an extra argument, pairing a following
        // value that does not itself look like a flag.
        Argument extra;
        extra.key = key;
        if (i + 1 < info.argc)
        {
            const std::string next = info.argv[i + 1];
            if (!next.empty() && next.rfind("--", 0) != 0)
            {
                extra.value = next;
                out.extra_args.push_back(std::move(extra));
                i += 2;
                continue;
            }
        }
        out.extra_args.push_back(std::move(extra));
        i += 1;
    }
}

psfwd_blob blob(const std::vector<unsigned char> &bytes)
{
    return {bytes.empty() ? nullptr : bytes.data(), bytes.size()};
}

} // namespace

bool load_forwarder(const std::string &dir, Forwarder &out)
{
    psfwd_info info;
    if (!psfwd_read(dir.c_str(), &info))
        return false;
    out = Forwarder{};
    out.title_id = info.title_id;
    out.display_name = info.name;
    out.target = info.target;
    split_args(info, out);
    out.has_icon = info.has_icon != 0;
    out.has_backgrounds = info.has_backgrounds != 0;
    out.has_music = info.has_music != 0;
    out.has_logo = is_file(dir + "/logo.png");
    std::string badge_text;
    if (read_all_text(dir + "/badge.txt", badge_text))
    {
        while (!badge_text.empty() &&
               (badge_text.back() == '\n' || badge_text.back() == '\r' || badge_text.back() == ' '))
            badge_text.pop_back();
        out.badge = std::move(badge_text);
    }
    std::string desc_text;
    if (read_all_text(dir + "/description.txt", desc_text))
    {
        while (!desc_text.empty() && (desc_text.back() == '\n' || desc_text.back() == '\r'))
            desc_text.pop_back();
        out.description = std::move(desc_text);
    }
    return true;
}

std::vector<Forwarder> scan_forwarders(const std::string &root)
{
    std::vector<Forwarder> forwarders;
    DIR *dir = ::opendir(root.c_str());
    if (dir == nullptr)
        return forwarders;
    struct dirent *entry;
    while ((entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.')
            continue;
        const std::string path = root + "/" + name;
        if (!is_dir(path) || !psfwd_is_forwarder(path.c_str()))
            continue;
        Forwarder forwarder;
        if (load_forwarder(path, forwarder))
            forwarders.push_back(std::move(forwarder));
    }
    ::closedir(dir);
    std::sort(forwarders.begin(), forwarders.end(),
              [](const Forwarder &a, const Forwarder &b)
              {
                  if (a.display_name != b.display_name)
                      return a.display_name < b.display_name;
                  return a.title_id < b.title_id;
              });
    return forwarders;
}

int upgrade_forwarders(const std::string &root, const std::string &template_root,
                       const std::string &direct_template_root)
{
    // Remember which tiles are Direct Launch before psfwd_upgrade runs so we
    // never leave them downgraded to the Standard Forwarder eboot.bin.
    std::vector<std::string> direct_tiles;
    if (DIR *dir = ::opendir(root.c_str()))
    {
        struct dirent *entry = nullptr;
        while ((entry = ::readdir(dir)) != nullptr)
        {
            const std::string name = entry->d_name;
            if (name == "." || name == "..")
                continue;
            const std::string tile = root + "/" + name;
            if (is_file(tile + "/forwarder.json") &&
                (is_file(tile + "/tile-daemon.elf") || is_file(tile + "/direct-daemon.elf") ||
                 is_file(tile + "/emulator.bin") || is_dir(tile + "/emu")))
                direct_tiles.push_back(tile);
        }
        ::closedir(dir);
    }

    int upgraded = psfwd_upgrade(root.c_str(), template_root.c_str());

    if (!direct_tiles.empty() && !direct_template_root.empty())
    {
        const std::string direct_eboot = direct_template_root + "/eboot.bin";
        const std::string direct_daemon = direct_template_root + "/tile-daemon.elf";
        const std::string lapy_service = direct_template_root + "/lapy-service.elf";
        (void)::mkdir("/data/retrotile", 0777);
        if (is_file(direct_daemon))
            (void)copy_file_mode(direct_daemon, "/data/retrotile/tile-daemon.elf", 0777);
        if (is_file(lapy_service))
            (void)copy_file_mode(lapy_service, "/data/retrotile/lapy-service.elf", 0777);
        for (const std::string &tile : direct_tiles)
        {
            if (is_file(direct_eboot))
                (void)copy_file_mode(direct_eboot, tile + "/eboot.bin", 0777);
            if (is_file(direct_daemon) &&
                (is_file(tile + "/tile-daemon.elf") || is_file(tile + "/direct-daemon.elf") ||
                 is_dir(tile + "/emu")))
            {
                (void)copy_file_mode(direct_daemon, tile + "/tile-daemon.elf", 0777);
                (void)::unlink((tile + "/direct-daemon.elf").c_str());
            }
        }
    }
    return upgraded;
}

WriteResult write_forwarder(const std::string &root, const std::string &template_root,
                            const Forwarder &forwarder, const Assets &assets,
                            const std::string &direct_template_root)
{
    // The format stores a plain argument list.
    std::vector<std::string> args;
    for (const Argument &argument : forwarder.resolved_args())
    {
        args.push_back(argument.key);
        if (!argument.value.empty())
            args.push_back(argument.value);
    }
    std::vector<const char *> argv;
    for (const std::string &arg : args)
        argv.push_back(arg.c_str());

    psfwd_spec spec{};
    spec.title_id = forwarder.title_id.c_str();
    spec.name = forwarder.display_name.c_str();
    spec.target = forwarder.target.c_str();
    spec.argc = static_cast<int>(argv.size());
    spec.argv = argv.empty() ? nullptr : argv.data();
    spec.creator = kCreator;
    spec.icon0_png = blob(assets.icon_png);
    spec.pic0_dds = blob(assets.pic0_dds);
    spec.pic1_dds = blob(assets.pic1_dds);
    spec.snd0_at9 = blob(assets.music_at9);

    const std::string target_dir =
        direct_template_root.empty() ? std::string{} : find_target_dir(root, forwarder.target);
    const bool use_direct =
        !target_dir.empty() && is_file(direct_template_root + "/eboot.bin");
    const std::string &chosen_template = use_direct ? direct_template_root : template_root;

    char error[256] = "";
    if (!psfwd_write(root.c_str(), chosen_template.c_str(), &spec, error, sizeof(error)))
        return {false, error};

    if (use_direct)
    {
        std::string link_error;
        if (!populate_direct_tile(target_dir, root + "/" + forwarder.title_id, direct_template_root,
                                  forwarder, link_error))
            return {false, link_error};
    }
    const std::string badge_file = root + "/" + forwarder.title_id + "/badge.txt";
    if (!forwarder.badge.empty())
        (void)write_all_text(badge_file, forwarder.badge + "\n");
    else
        (void)::unlink(badge_file.c_str());
    update_tile_badge(root, forwarder.title_id, forwarder.target, forwarder.badge, template_root);
    const std::string sce_sys = root + "/" + forwarder.title_id + "/sce_sys";
    if (assets.remove_backgrounds && assets.pic0_dds.empty())
    {
        (void)::unlink((sce_sys + "/pic0.dds").c_str());
        (void)::unlink((sce_sys + "/pic1.dds").c_str());
    }
    if (assets.remove_music && assets.music_at9.empty())
    {
        (void)::unlink((sce_sys + "/snd0.at9").c_str());
    }
    // Keep /user/appmeta/<TITLE_ID>/ presentation assets in sync when editing an already-mounted
    // forwarder so PS5 Home ShellUI picks up updated icon, background, title, and music.
    const std::string appmeta_dir = "/user/appmeta/" + forwarder.title_id;
    if (is_dir(appmeta_dir))
    {
        for (const char *name : {"icon0.png", "pic0.dds", "pic1.dds", "param.json"})
        {
            const std::string src = sce_sys + "/" + name;
            const std::string dst = appmeta_dir + "/" + name;
            if (is_file(src))
                (void)copy_file_mode(src, dst, 0666);
            else if (std::strcmp(name, "pic0.dds") == 0 || std::strcmp(name, "pic1.dds") == 0)
                (void)::unlink(dst.c_str());
        }
        const std::string tile_snd = sce_sys + "/snd0.at9";
        const std::string meta_snd = appmeta_dir + "/snd0.at9";
        if (is_file(tile_snd))
            (void)copy_file_mode(tile_snd, meta_snd, 0666);
        else
            (void)::unlink(meta_snd.c_str());
    }
    const std::string tile_logo = root + "/" + forwarder.title_id + "/logo.png";
    if (!assets.logo_png.empty())
    {
        if (std::FILE *lf = std::fopen(tile_logo.c_str(), "wb"))
        {
            (void)std::fwrite(assets.logo_png.data(), 1, assets.logo_png.size(), lf);
            std::fclose(lf);
            (void)::chmod(tile_logo.c_str(), 0666);
        }
    }
    else if (assets.remove_logo)
    {
        (void)::unlink(tile_logo.c_str());
        (void)::unlink(("/user/appmeta/" + forwarder.title_id + "/logo.png").c_str());
    }
    const std::string desc_file = root + "/" + forwarder.title_id + "/description.txt";
    if (!forwarder.description.empty())
        (void)write_all_text(desc_file, forwarder.description + "\n");
    else
        (void)::unlink(desc_file.c_str());
    sync_tile_logo(root, forwarder.title_id);
    return {true, {}};
}

namespace
{

void apply_appdb_meta(const std::string &title_id, const std::string &logo_path,
                      const std::string &description)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    static constexpr const char *kAppDb = "/system_data/priv/mms/app.db";
    static constexpr const char *kBackupDb = "/data/retrotile/app.db.backup";
    if (!is_file(kAppDb))
        return;
    if (!is_file(kBackupDb))
    {
        (void)::mkdir("/data/retrotile", 0777);
        (void)copy_file_mode(kAppDb, kBackupDb, 0666);
    }
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(kAppDb, &db, SQLITE_OPEN_READWRITE, "unix-none") != SQLITE_OK ||
        db == nullptr)
    {
        if (db != nullptr)
            sqlite3_close(db);
        return;
    }
    sqlite3_busy_timeout(db, 3000);
    (void)sqlite3_exec(db, "PRAGMA journal_mode=MEMORY; PRAGMA temp_store=MEMORY;", nullptr,
                       nullptr, nullptr);
    const char *sql =
        "UPDATE tbl_conceptmetadata SET logoImageInfo = ?1, description = ?2 "
        "WHERE conceptId IN (SELECT conceptId FROM tbl_contentinfo WHERE titleId = ?3) "
        "OR metaDataPath LIKE ?4;";
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt != nullptr)
    {
        std::string val;
        if (!logo_path.empty())
        {
            val = logo_path + "?ts=" + std::to_string(static_cast<long long>(std::time(nullptr)));
            sqlite3_bind_text(stmt, 1, val.c_str(), -1, SQLITE_TRANSIENT);
        }
        else
        {
            sqlite3_bind_null(stmt, 1);
        }
        if (!description.empty())
            sqlite3_bind_text(stmt, 2, description.c_str(), -1, SQLITE_TRANSIENT);
        else
            sqlite3_bind_null(stmt, 2);
        sqlite3_bind_text(stmt, 3, title_id.c_str(), -1, SQLITE_TRANSIENT);
        const std::string like_pat = "%/" + title_id + "%";
        sqlite3_bind_text(stmt, 4, like_pat.c_str(), -1, SQLITE_TRANSIENT);
        (void)sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    // Sce.Vsh.Accessor.Db reads ConceptBrowseItem.Description from per-user
    // tbl_concepticoninfo_<userId>.descriptions (cicon.descriptions).
    std::vector<std::string> cicon_tables;
    sqlite3_stmt *tstmt = nullptr;
    if (sqlite3_prepare_v2(
            db,
            "SELECT name FROM sqlite_master WHERE type='table' AND name LIKE 'tbl_concepticoninfo_%';",
            -1, &tstmt, nullptr) == SQLITE_OK &&
        tstmt != nullptr)
    {
        while (sqlite3_step(tstmt) == SQLITE_ROW)
        {
            const unsigned char *name = sqlite3_column_text(tstmt, 0);
            if (!name)
                continue;
            std::string tbl(reinterpret_cast<const char *>(name));
            bool safe = !tbl.empty();
            for (char c : tbl)
            {
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_'))
                {
                    safe = false;
                    break;
                }
            }
            if (safe)
                cicon_tables.push_back(std::move(tbl));
        }
        sqlite3_finalize(tstmt);
    }
    for (const auto &tbl : cicon_tables)
    {
        const std::string usql =
            "UPDATE " + tbl +
            " SET descriptions = ?1, ucmDescriptions = ?1 "
            "WHERE primaryTitleId = ?2 "
            "OR localConceptId IN (SELECT localConceptId FROM tbl_contentinfo WHERE titleId = ?2);";
        sqlite3_stmt *ustmt = nullptr;
        if (sqlite3_prepare_v2(db, usql.c_str(), -1, &ustmt, nullptr) == SQLITE_OK &&
            ustmt != nullptr)
        {
            if (!description.empty())
                sqlite3_bind_text(ustmt, 1, description.c_str(), -1, SQLITE_TRANSIENT);
            else
                sqlite3_bind_null(ustmt, 1);
            sqlite3_bind_text(ustmt, 2, title_id.c_str(), -1, SQLITE_TRANSIENT);
            (void)sqlite3_step(ustmt);
            sqlite3_finalize(ustmt);
        }
    }
    sqlite3_close(db);
#else
    (void)title_id;
    (void)logo_path;
    (void)description;
#endif
}

} // namespace

void sync_tile_logo(const std::string &root, const std::string &title_id)
{
    if (title_id.empty())
        return;
    const std::string tile_dir = root + "/" + title_id;
    const std::string tile_logo = tile_dir + "/logo.png";
    const std::string appmeta_dir = "/user/appmeta/" + title_id;
    const std::string meta_logo = appmeta_dir + "/logo.png";
    std::string desc;
    if (read_all_text(tile_dir + "/description.txt", desc))
    {
        while (!desc.empty() && (desc.back() == '\n' || desc.back() == '\r'))
            desc.pop_back();
    }
    if (is_file(tile_logo))
    {
        (void)::mkdir(appmeta_dir.c_str(), 0777);
        (void)copy_file_mode(tile_logo, meta_logo, 0644);
        apply_appdb_meta(title_id, meta_logo, desc);
    }
    else
    {
        if (is_file(meta_logo))
            (void)::unlink(meta_logo.c_str());
        apply_appdb_meta(title_id, {}, desc);
    }
}

void sync_all_tile_logos(const std::string &root)
{
    DIR *dir = ::opendir(root.c_str());
    if (dir == nullptr)
        return;
    struct dirent *entry = nullptr;
    while ((entry = ::readdir(dir)) != nullptr)
    {
        const std::string name = entry->d_name;
        if (name.size() != 9 || name[0] == '.')
            continue;
        const std::string tdir = root + "/" + name;
        if (is_file(tdir + "/logo.png") || is_file(tdir + "/description.txt"))
            sync_tile_logo(root, name);
    }
    ::closedir(dir);
}

void request_shellui_reload()
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    auto send_reload = [](bool &connected) -> bool {
        connected = false;
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return false;
        timeval tv{};
        tv.tv_sec = 2;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(10201);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0)
        {
            ::close(fd);
            return false;
        }
        connected = true;
        const char cmd[] = "RELOAD_SHELLUI\n";
        const ssize_t sent = ::send(fd, cmd, sizeof(cmd) - 1, 0);
        char reply[32] = {};
        const ssize_t got = sent > 0 ? ::recv(fd, reply, sizeof(reply) - 1, 0) : -1;
        ::close(fd);
        return got > 0 && std::strncmp(reply, "OK", 2) == 0;
    };

    bool connected = false;
    if (send_reload(connected) || connected)
        return;

    std::vector<unsigned char> elf;
    for (const char *candidate : {"/app0/assets/tile-template/tile-daemon.elf",
                                  "/data/homebrew/PPSA99940/assets/tile-template/tile-daemon.elf",
                                  "/data/retrotile/tile-daemon.elf"})
    {
        std::FILE *f = std::fopen(candidate, "rb");
        if (!f)
            continue;
        unsigned char buf[16384];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            elf.insert(elf.end(), buf, buf + n);
        std::fclose(f);
        if (!elf.empty())
            break;
    }
    if (!elf.empty())
    {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s >= 0)
        {
            timeval tv{};
            tv.tv_sec = 2;
            ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(9021);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (::connect(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0)
            {
                std::size_t off = 0;
                while (off < elf.size())
                {
                    const ssize_t w = ::send(s, elf.data() + off, elf.size() - off, 0);
                    if (w <= 0)
                        break;
                    off += static_cast<std::size_t>(w);
                }
            }
            ::close(s);
            for (int i = 0; i < 10; ++i)
            {
                ::usleep(150 * 1000);
                if (send_reload(connected))
                    break;
            }
        }
    }
#endif
}

void uninstall_ps5_title(const std::string &title_id)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    auto send_cmd = [](const std::string &cmd, bool &connected) -> bool
    {
        connected = false;
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return false;
        timeval tv{};
        tv.tv_sec = 2;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(10201);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0)
        {
            ::close(fd);
            return false;
        }
        connected = true;
        const ssize_t sent = ::send(fd, cmd.data(), cmd.size(), 0);
        char reply[64] = {};
        const ssize_t got = sent > 0 ? ::recv(fd, reply, sizeof(reply) - 1, 0) : -1;
        ::close(fd);
        return got > 0 && std::strncmp(reply, "OK", 2) == 0;
    };

    bool connected = false;
    if (send_cmd("UNINSTALL " + title_id + "\n", connected))
        return;

    // If fwd-direct-daemon isn't running yet, inject the latest direct-daemon.elf
    // via elfldr:9021 and retry UNINSTALL.
    if (connected)
        return;
    std::vector<unsigned char> elf;
    for (const char *candidate : {"/data/retrotile/tile-daemon.elf",
                                  "/app0/assets/tile-template/tile-daemon.elf",
                                  "/mnt/usb0/PPSA99940/assets/tile-template/tile-daemon.elf",
                                  "/data/homebrew/PPSA99940/assets/tile-template/tile-daemon.elf"})
    {
        std::FILE *f = std::fopen(candidate, "rb");
        if (!f)
            continue;
        unsigned char buf[16384];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            elf.insert(elf.end(), buf, buf + n);
        std::fclose(f);
        if (!elf.empty())
            break;
    }
    if (!elf.empty())
    {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s >= 0)
        {
            timeval tv{};
            tv.tv_sec = 2;
            ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(9021);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (::connect(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0)
            {
                std::size_t off = 0;
                while (off < elf.size())
                {
                    const ssize_t w = ::send(s, elf.data() + off, elf.size() - off, 0);
                    if (w <= 0)
                        break;
                    off += static_cast<std::size_t>(w);
                }
            }
            ::close(s);
            for (int attempt = 0; attempt < 8; ++attempt)
            {
                ::usleep(150000);
                if (send_cmd("UNINSTALL " + title_id + "\n", connected) || connected)
                    break;
            }
        }
    }
#else
    (void)title_id;
#endif
}

bool remove_forwarder(const std::string &root, const std::string &title_id)
{
    // Unregister from the PS5 home screen / app.db before deleting the folder
    // on disk (same API ProsperoStore uses) so no ghost tile stays behind.
    uninstall_ps5_title(title_id);
    const bool ok = psfwd_remove(root.c_str(), title_id.c_str()) != 0;
    if (ok)
        remove_tile_badge(root, title_id);
    return ok;
}

} // namespace fwd
