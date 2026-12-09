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

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#if defined(__PROSPERO__) || defined(__ORBIS__)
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
constexpr const char *kCreator = "Forwarder Manager";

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

const char *badge_file_for_target(const std::string &target)
{
    if (target == "PPSA99248" || target == "PPSA98510")
        return "ps1.png";
    if (target == "PPSA99203" || target == "PPSA99249")
        return "ps2.png";
    if (target == "PPSA99008" || target == "PPSA99016")
        return "switch.png";
    if (target == "PPSA50011")
        return "x360.png";
    if (target == "PPSA99764")
        return "gc.png";
    if (target == "PPSA99002")
        return "steam.png";
    return nullptr;
}

void update_zhithemes_badge(const std::string &title_id, const std::string &target,
                            const std::string &template_root)
{
    const char *badge = badge_file_for_target(target);
    if (badge == nullptr || !is_dir("/data/ZhiThemes/Assets/badges"))
        return;
    const std::string dst_png = std::string("/data/ZhiThemes/Assets/badges/") + badge;
    if (!is_file(dst_png) && !template_root.empty())
    {
        std::string assets_dir = template_root;
        while (!assets_dir.empty() && assets_dir.back() == '/')
            assets_dir.pop_back();
        const std::size_t slash = assets_dir.rfind('/');
        if (slash != std::string::npos)
        {
            const std::string src_png = assets_dir.substr(0, slash) + "/badges/" + badge;
            if (is_file(src_png))
                (void)copy_file_mode(src_png, dst_png, 0644);
        }
    }
    const std::string path = "/data/ZhiThemes/Assets/badges/badges.json";
    json::Value map = json::Value::object();
    std::string text;
    if (read_all_text(path, text))
    {
        json::Value parsed;
        if (json::parse(text, parsed) && parsed.is_object())
            map = std::move(parsed);
    }
    map.set(title_id, json::Value(badge));
    (void)write_all_text(path, map.dump(2) + "\n");
}

void remove_zhithemes_badge(const std::string &title_id)
{
    const std::string path = "/data/ZhiThemes/Assets/badges/badges.json";
    std::string text;
    if (!read_all_text(path, text))
        return;
    json::Value parsed;
    if (!json::parse(text, parsed) || !parsed.is_object() || !parsed.has(title_id))
        return;
    json::Value cleaned = json::Value::object();
    for (const auto &kv : parsed.members())
    {
        if (kv.first != title_id)
            cleaned.set(kv.first, kv.second);
    }
    (void)write_all_text(path, cleaned.dump(2) + "\n");
}

bool populate_direct_tile(const std::string &target_dir, const std::string &tile_dir,
                          const std::string &direct_template_root, const Forwarder &forwarder,
                          std::string &error)
{
    const std::string daemon_src = direct_template_root + "/direct-daemon.elf";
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
        if (!copy_file_mode(daemon_src, tile_dir + "/direct-daemon.elf", 0777))
        {
            error = std::string("cannot copy direct-daemon.elf: ") + std::strerror(errno);
            return false;
        }
        // Stage the shared wildcard Lapy service daemon once in /data/forwarder-manager/
        // so direct-daemon.elf can auto-start it once per boot (zero manual setup).
        const std::string lapy_src = direct_template_root + "/lapy-service.elf";
        if (is_file(lapy_src))
        {
            (void)::mkdir("/data/forwarder-manager", 0777);
            (void)copy_file_mode(lapy_src, "/data/forwarder-manager/lapy-service.elf", 0777);
        }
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
                (is_file(tile + "/direct-daemon.elf") || is_file(tile + "/emulator.bin") ||
                 is_dir(tile + "/emu")))
                direct_tiles.push_back(tile);
        }
        ::closedir(dir);
    }

    int upgraded = psfwd_upgrade(root.c_str(), template_root.c_str());

    if (!direct_tiles.empty() && !direct_template_root.empty())
    {
        const std::string direct_eboot = direct_template_root + "/eboot.bin";
        const std::string direct_daemon = direct_template_root + "/direct-daemon.elf";
        const std::string lapy_service = direct_template_root + "/lapy-service.elf";
        if (is_file(lapy_service))
        {
            (void)::mkdir("/data/forwarder-manager", 0777);
            (void)copy_file_mode(lapy_service, "/data/forwarder-manager/lapy-service.elf", 0777);
        }
        for (const std::string &tile : direct_tiles)
        {
            if (is_file(direct_eboot))
                (void)copy_file_mode(direct_eboot, tile + "/eboot.bin", 0777);
            if (is_file(direct_daemon) && is_file(tile + "/direct-daemon.elf"))
                (void)copy_file_mode(direct_daemon, tile + "/direct-daemon.elf", 0777);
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
    update_zhithemes_badge(forwarder.title_id, forwarder.target, template_root);
    return {true, {}};
}

void uninstall_ps5_title(const std::string &title_id)
{
#if defined(__PROSPERO__) || defined(__ORBIS__)
    using InitFn = int (*)();
    using UninstallFn = int (*)(const char *);
    static int mod = -1;
    static InitFn init_fn = nullptr;
    static UninstallFn uninstall_fn = nullptr;
    static bool initialized = false;
    if (mod < 0)
    {
        mod = sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx", 0, nullptr, 0,
                                       nullptr, nullptr);
        if (mod >= 0)
        {
            void *p1 = nullptr;
            void *p2 = nullptr;
            if (sceKernelDlsym(mod, "sceAppInstUtilInitialize", &p1) == 0)
                init_fn = reinterpret_cast<InitFn>(p1);
            if (sceKernelDlsym(mod, "sceAppInstUtilAppUnInstall", &p2) == 0)
                uninstall_fn = reinterpret_cast<UninstallFn>(p2);
        }
    }
    if (!initialized && init_fn != nullptr)
    {
        (void)init_fn();
        initialized = true;
    }
    if (uninstall_fn != nullptr)
        (void)uninstall_fn(title_id.c_str());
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
        remove_zhithemes_badge(title_id);
    return ok;
}

} // namespace fwd
