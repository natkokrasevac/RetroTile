// ps5fwdgen - Zero-copy nullfs mount daemon for Direct Launch tiles.
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Listens on 127.0.0.1:10201. When a Direct Launch stub starts inside a tile
// sandbox (/mnt/sandbox/<TITLE>_NNN/app0), it requests:
//   MOUNT <tileId> <targetId>\n
// The daemon bind-mounts the target emulator directory onto <app0>/emu and
// each target subdirectory (sce_module, assets, ui, memcards, ...) onto
// <app0>/<subdir> via FreeBSD nullfs (nmount), then replies "OK\n".
// A background reaper thread monitors live processes for <tileId> via
// KERN_PROC_PROC + sceKernelGetAppInfo and unmounts everything cleanly with
// MNT_FORCE once the game exits.

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <ps5/kernel.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#define DIRECT_DAEMON_PORT 10201
#define ELFLDR_PORT 9021
#define LOG_DIR "/data/retrotile"
#define LOG_PATH LOG_DIR "/tile-daemon.log"
#define LAPY_SERVICE_PATH LOG_DIR "/lapy-service.elf"
#define LAPY_BOOT_STAMP LOG_DIR "/lapy-service.boot"
#define MAX_SESSIONS 8
#define MAX_MOUNTS 96
#define PATH_MAX_LEN 512

extern int sceKernelGetAppInfo(pid_t pid, void *info);
extern int sceKernelSetProcessName(const char *name);
extern int sceUserServiceInitialize(void *params);
extern int sceKernelLoadStartModule(const char *path, size_t args, const void *argp,
                                    uint32_t flags, const void *opt, int *res);

typedef struct
{
    bool active;
    char title_id[16];
    char sandbox_app0[PATH_MAX_LEN];
    char mounts[MAX_MOUNTS][PATH_MAX_LEN];
    int mount_count;
    int miss_ticks;
    time_t mounted_at;
    char cleanup_file[PATH_MAX_LEN];
} MountSession;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static MountSession g_sessions[MAX_SESSIONS];
static volatile int g_quit = 0;
static int g_log_fd = -1;

static void log_line(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n > sizeof(buf) - 2)
        n = (int)sizeof(buf) - 2;
    buf[n++] = '\n';
    if (g_log_fd >= 0)
    {
        (void)write(g_log_fd, buf, (size_t)n);
        (void)fsync(g_log_fd);
    }
}

static bool dir_has_only_libc_prx(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir)
        return true;
    bool only_libc = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL)
    {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (strcmp(ent->d_name, "libc.prx") != 0)
        {
            only_libc = false;
            break;
        }
    }
    closedir(dir);
    return only_libc;
}

static bool valid_title_id(const char *s)
{
    if (!s)
        return false;
    size_t len = strlen(s);
    if (len < 4 || len > 12)
        return false;
    for (size_t i = 0; i < len; ++i)
    {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c))
            return false;
    }
    return true;
}

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool read_small_file(const char *path, char *out, size_t out_size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, out, out_size - 1);
    close(fd);
    if (n <= 0)
        return false;
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
        out[--n] = '\0';
    return n > 0;
}

static bool find_title_dir(const char *title_id, bool require_eboot, char *out, size_t out_size)
{
    char lnk_path[256];
    char lnk_val[PATH_MAX_LEN];
    snprintf(lnk_path, sizeof(lnk_path), "/user/app/%s/mount.lnk", title_id);
    if (read_small_file(lnk_path, lnk_val, sizeof(lnk_val)))
    {
        char probe[PATH_MAX_LEN + 32];
        snprintf(probe, sizeof(probe), "%s/eboot.bin", lnk_val);
        if (!require_eboot ? is_dir(lnk_val) : is_file(probe))
        {
            snprintf(out, out_size, "%s", lnk_val);
            return true;
        }
    }
    snprintf(out, out_size, "/data/homebrew/%s", title_id);
    if (require_eboot)
    {
        char probe[PATH_MAX_LEN + 32];
        snprintf(probe, sizeof(probe), "%s/eboot.bin", out);
        return is_file(probe);
    }
    return is_dir(out);
}

static bool find_sandbox_app0(const char *title_id, char *out, size_t out_size)
{
    DIR *dir = opendir("/mnt/sandbox");
    if (!dir)
        return false;
    size_t prefix_len = strlen(title_id);
    int best_idx = -1;
    char best_path[PATH_MAX_LEN] = "";
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL)
    {
        const char *name = ent->d_name;
        if (strncmp(name, title_id, prefix_len) != 0 || name[prefix_len] != '_')
            continue;
        const char *num = name + prefix_len + 1;
        if (*num == '\0')
            continue;
        bool all_digits = true;
        for (const char *p = num; *p; ++p)
        {
            if (!isdigit((unsigned char)*p))
            {
                all_digits = false;
                break;
            }
        }
        if (!all_digits)
            continue;
        int idx = atoi(num);
        char candidate[PATH_MAX_LEN];
        char param[PATH_MAX_LEN + 32];
        snprintf(candidate, sizeof(candidate), "/mnt/sandbox/%s/app0", name);
        snprintf(param, sizeof(param), "%s/sce_sys/param.json", candidate);
        if (is_file(param) && idx >= best_idx)
        {
            best_idx = idx;
            snprintf(best_path, sizeof(best_path), "%s", candidate);
        }
    }
    closedir(dir);
    if (best_idx < 0)
        return false;
    snprintf(out, out_size, "%s", best_path);
    return true;
}

static int mount_nullfs(const char *src, const char *dst)
{
    struct iovec iov[6];
    iov[0].iov_base = (void *)"fstype";
    iov[0].iov_len = 7;
    iov[1].iov_base = (void *)"nullfs";
    iov[1].iov_len = 7;
    iov[2].iov_base = (void *)"fspath";
    iov[2].iov_len = 7;
    iov[3].iov_base = (void *)dst;
    iov[3].iov_len = strlen(dst) + 1;
    iov[4].iov_base = (void *)"target";
    iov[4].iov_len = 7;
    iov[5].iov_base = (void *)src;
    iov[5].iov_len = strlen(src) + 1;
    return nmount(iov, 6, 0);
}

// Try safe non-forced unmount(path, 0) on every mount in reverse order.
// Returns true once every mount is gone (0, ENOENT, or EINVAL); returns false
// if any mount is still EBUSY so the reaper can retry on the next 50 ms tick.
static bool unmount_session_locked(MountSession *s, const char *reason)
{
    if (!s->active)
        return true;
    int remaining = 0;
    for (int i = s->mount_count - 1; i >= 0; --i)
    {
        if (s->mounts[i][0] == '\0')
            continue;
        log_line("unmount %s (%s): trying %s", s->title_id, reason, s->mounts[i]);
        int rc = unmount(s->mounts[i], 0);
        int e = errno;
        if (rc == 0 || e == ENOENT || e == EINVAL)
        {
            log_line("  unmount(%s) done rc=%d errno=%d", s->mounts[i], rc, e);
            s->mounts[i][0] = '\0';
        }
        else
        {
            log_line("  unmount(%s) busy/err rc=%d errno=%d", s->mounts[i], rc, e);
            remaining++;
        }
    }
    if (remaining == 0)
    {
        if (s->cleanup_file[0] != '\0')
        {
            if (unlink(s->cleanup_file) == 0 || errno == ENOENT)
                log_line("cleanup %s (%s): unlinked %s", s->title_id, reason, s->cleanup_file);
            else
                log_line("cleanup %s (%s): unlink(%s) failed errno=%d", s->title_id, reason,
                         s->cleanup_file, errno);
        }
        log_line("unmount %s (%s): all mounts cleared", s->title_id, reason);
        memset(s, 0, sizeof(*s));
        return true;
    }
    return false;
}

static bool buf_contains_title_id(const char *buf, size_t len, const char *title_id)
{
    size_t tid_len = strlen(title_id);
    if (tid_len == 0 || len <= tid_len)
        return false;
    for (size_t i = 0; i + tid_len < len; ++i)
    {
        if (memcmp(buf + i, title_id, tid_len) == 0 && buf[i + tid_len] == '\0')
            return true;
    }
    return false;
}

static bool title_has_live_process(const char *title_id)
{
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t buf_size = 0;
    if (sysctl(mib, 4, NULL, &buf_size, NULL, 0) != 0 || buf_size == 0)
        return true; // fail safe: don't unmount on sysctl error
    char *buf = (char *)malloc(buf_size);
    if (!buf)
        return true;
    bool alive = false;
    if (sysctl(mib, 4, buf, &buf_size, NULL, 0) == 0)
    {
        for (size_t off = 0; off + sizeof(struct kinfo_proc) <= buf_size;)
        {
            struct kinfo_proc *ki = (struct kinfo_proc *)(buf + off);
            if (ki->ki_structsize <= 0)
                break;
            off += (size_t)ki->ki_structsize;
            if (ki->ki_pid <= 1 || ki->ki_stat == SZOMB)
                continue;
            char app_info[256];
            memset(app_info, 0, sizeof(app_info));
            if (sceKernelGetAppInfo(ki->ki_pid, app_info) == 0 &&
                buf_contains_title_id(app_info, sizeof(app_info), title_id))
            {
                alive = true;
                break;
            }
        }
    }
    else
    {
        alive = true;
    }
    free(buf);
    return alive;
}

static void *reaper_thread(void *arg)
{
    (void)arg;
    while (!g_quit)
    {
        bool any_active = false;
        pthread_mutex_lock(&g_lock);
        time_t now = time(NULL);
        for (int i = 0; i < MAX_SESSIONS; ++i)
        {
            MountSession *s = &g_sessions[i];
            if (!s->active)
                continue;
            any_active = true;
            // Give LoadExec handoff at least 3 seconds before checking exit.
            if (now - s->mounted_at < 3)
                continue;
            if (title_has_live_process(s->title_id))
            {
                s->miss_ticks = 0;
            }
            else
            {
                s->miss_ticks++;
                unmount_session_locked(s, "title exited");
            }
        }
        pthread_mutex_unlock(&g_lock);
        usleep(any_active ? 50000 : 250000); // 50 ms when active, 250 ms when idle
    }
    return NULL;
}

static bool has_suffix(const char *s, const char *suffix)
{
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    return slen >= suflen && strcmp(s + slen - suflen, suffix) == 0;
}

static bool should_skip_root_file(const char *name)
{
    if (strcmp(name, "eboot.bin") == 0 ||
        strcmp(name, "forwarder.json") == 0 ||
        strcmp(name, "direct-daemon.elf") == 0 ||
        strcmp(name, "emulator.bin") == 0 ||
        strcmp(name, "lapy.elf") == 0 ||
        strcmp(name, "lapy-manifest.json") == 0 ||
        strcmp(name, "lapy-root-daemon.elf") == 0 ||
        strcmp(name, "self-updater.elf") == 0 ||
        strcmp(name, "PS5SX2Installer.elf") == 0)
        return true;
    if (has_suffix(name, ".log") ||
        strncmp(name, "trace", 5) == 0 ||
        strncmp(name, "webui-daemon", 12) == 0)
        return true;
    return false;
}

static bool copy_file_bytes(const char *src, const char *dst)
{
    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0)
        return false;
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (out_fd < 0)
    {
        close(in_fd);
        return false;
    }
    unsigned char buf[32768];
    bool ok = true;
    for (;;)
    {
        ssize_t n = read(in_fd, buf, sizeof(buf));
        if (n < 0)
        {
            ok = false;
            break;
        }
        if (n == 0)
            break;
        ssize_t off = 0;
        while (off < n)
        {
            ssize_t w = write(out_fd, buf + off, (size_t)(n - off));
            if (w <= 0)
            {
                ok = false;
                break;
            }
            off += w;
        }
        if (!ok)
            break;
    }
    close(out_fd);
    close(in_fd);
    return ok;
}

static void sync_target_root_files(const char *target_dir, const char *tile_dir)
{
    DIR *dir = opendir(target_dir);
    if (!dir)
        return;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL)
    {
        const char *name = ent->d_name;
        if (name[0] == '.' || should_skip_root_file(name))
            continue;
        char src_path[PATH_MAX_LEN + 64];
        snprintf(src_path, sizeof(src_path), "%s/%s", target_dir, name);
        struct stat src_st;
        if (stat(src_path, &src_st) != 0 || !S_ISREG(src_st.st_mode))
            continue;
        if (src_st.st_size > (4 * 1024 * 1024))
            continue;
        char dst_path[PATH_MAX_LEN + 64];
        snprintf(dst_path, sizeof(dst_path), "%s/%s", tile_dir, name);
        struct stat dst_st;
        if (stat(dst_path, &dst_st) == 0 && S_ISREG(dst_st.st_mode) &&
            dst_st.st_size == src_st.st_size && dst_st.st_mtime >= src_st.st_mtime)
            continue;
        if (copy_file_bytes(src_path, dst_path))
            log_line("  synced root file %s (%lld bytes)", name, (long long)src_st.st_size);
        else
            log_line("  WARN copy root file %s failed errno=%d", name, errno);
    }
    closedir(dir);
}

static void ensure_elf_once_per_boot(const char *elf_path, const char *stamp_path,
                                     unsigned int wait_us);

static void ensure_lapy_service_once_per_boot(void)
{
    ensure_elf_once_per_boot(LAPY_SERVICE_PATH, LAPY_BOOT_STAMP, 250000);
}

static void extract_launch_error(const char *tile_dir, char *out, size_t out_size)
{
    static const char *const kLogs[] = {"retroarch-game.log", "retroarch.log", "trace.txt"};
    char best[256] = "";
    int best_prio = 0; // 1=trace/generic, 2=[ERROR], 3=[libretro ERROR]

    for (size_t li = 0; li < sizeof(kLogs) / sizeof(kLogs[0]); ++li)
    {
        char path[PATH_MAX_LEN + 64];
        snprintf(path, sizeof(path), "%s/%s", tile_dir, kLogs[li]);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        off_t sz = lseek(fd, 0, SEEK_END);
        if (sz > 16384)
            (void)lseek(fd, sz - 16384, SEEK_SET);
        else
            (void)lseek(fd, 0, SEEK_SET);

        char buf[16385];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0)
            continue;
        buf[n] = '\0';

        char *p = buf;
        while (*p)
        {
            char *nl = strchr(p, '\n');
            if (nl)
                *nl = '\0';
            size_t len = strlen(p);
            while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t'))
                p[--len] = '\0';

            const char *msg = NULL;
            int prio = 0;
            const char *tag = NULL;
            if ((tag = strstr(p, "[libretro ERROR]")) != NULL)
            {
                msg = tag + 16;
                prio = 3;
            }
            else if ((tag = strstr(p, "[ERROR]")) != NULL)
            {
                msg = tag + 7;
                // Prefer specific [ERROR] lines over generic "Failed to load content."
                prio = (strstr(msg, "Failed to load content") != NULL) ? 1 : 2;
            }
            else if (li == 2 && strstr(p, "forwarder:") != NULL && strstr(p, "quit (status ") != NULL)
            {
                msg = p;
                prio = 1;
            }

            if (msg != NULL && prio >= best_prio)
            {
                while (*msg == ' ' || *msg == '\t')
                    ++msg;
                if (*msg != '\0')
                {
                    snprintf(best, sizeof(best), "%s", msg);
                    best_prio = prio;
                }
            }

            if (!nl)
                break;
            p = nl + 1;
        }
        if (best_prio >= 3)
            break;
    }

    if (best[0] != '\0')
    {
        for (size_t i = 0; best[i] != '\0'; ++i)
        {
            if ((unsigned char)best[i] < 0x20)
                best[i] = ' ';
        }
        snprintf(out, out_size, "%s", best);
    }
    else
    {
        snprintf(out, out_size, "emulator exited immediately (crash loop prevented)");
    }
}

static bool handle_mount(const char *title_id, const char *target_id, char *err, size_t err_size)
{
    ensure_lapy_service_once_per_boot();
    char target_dir[PATH_MAX_LEN];
    char tile_dir[PATH_MAX_LEN];
    char app0[PATH_MAX_LEN];

    if (!find_title_dir(target_id, true, target_dir, sizeof(target_dir)))
    {
        snprintf(err, err_size, "target emulator %s not found", target_id);
        return false;
    }
    {
        char target_lapy[PATH_MAX_LEN + 32];
        char target_stamp[PATH_MAX_LEN];
        snprintf(target_lapy, sizeof(target_lapy), "%s/lapy-root-daemon.elf", target_dir);
        snprintf(target_stamp, sizeof(target_stamp), "%s/lapy-%s.boot", LOG_DIR, target_id);
        ensure_elf_once_per_boot(target_lapy, target_stamp, 500000);
    }
    if (!find_title_dir(title_id, false, tile_dir, sizeof(tile_dir)))
    {
        snprintf(err, err_size, "tile dir %s not found", title_id);
        return false;
    }
    if (!find_sandbox_app0(title_id, app0, sizeof(app0)))
    {
        snprintf(err, err_size, "active sandbox for %s not found", title_id);
        return false;
    }

    log_line("MOUNT %s -> %s (target=%s app0=%s)", title_id, target_id, target_dir, app0);

    pthread_mutex_lock(&g_lock);
    MountSession *slot = NULL;
    for (int i = 0; i < MAX_SESSIONS; ++i)
    {
        if (g_sessions[i].active && strcmp(g_sessions[i].title_id, title_id) == 0)
        {
            time_t elapsed = time(NULL) - g_sessions[i].mounted_at;
            if (elapsed <= 10)
            {
                log_line("MOUNT %s: rapid remount after %ld s -> aborting crash loop",
                         title_id, (long)elapsed);
                unmount_session_locked(&g_sessions[i], "crash loop guard");
                pthread_mutex_unlock(&g_lock);
                extract_launch_error(tile_dir, err, err_size);
                log_line("MOUNT %s: launch error: %s", title_id, err);
                return false;
            }
            unmount_session_locked(&g_sessions[i], "remount");
            slot = &g_sessions[i];
            break;
        }
        if (!g_sessions[i].active && slot == NULL)
            slot = &g_sessions[i];
    }
    if (slot == NULL)
    {
        pthread_mutex_unlock(&g_lock);
        snprintf(err, err_size, "too many active mount sessions");
        return false;
    }

    memset(slot, 0, sizeof(*slot));
    slot->active = true;
    snprintf(slot->title_id, sizeof(slot->title_id), "%s", title_id);
    snprintf(slot->sandbox_app0, sizeof(slot->sandbox_app0), "%s", app0);
    slot->mounted_at = time(NULL);

    // 1. Mount <target_dir> -> <app0>/emu
    char tile_emu[PATH_MAX_LEN + 16];
    char app0_emu[PATH_MAX_LEN + 16];
    snprintf(tile_emu, sizeof(tile_emu), "%s/emu", tile_dir);
    snprintf(app0_emu, sizeof(app0_emu), "%s/emu", app0);
    (void)mkdir(tile_emu, 0777);
    if (mount_nullfs(target_dir, app0_emu) != 0)
    {
        int e = errno;
        log_line("  nmount(%s -> %s) FAILED errno=%d", target_dir, app0_emu, e);
        unmount_session_locked(slot, "emu mount failed");
        pthread_mutex_unlock(&g_lock);
        snprintf(err, err_size, "nmount emu failed errno=%d", e);
        return false;
    }
    snprintf(slot->mounts[slot->mount_count++], PATH_MAX_LEN, "%s", app0_emu);
    log_line("  mounted %s -> %s", target_dir, app0_emu);

    // 2. Mount every subdirectory of <target_dir> (except sce_sys) onto <app0>/<subdir>
    DIR *dir = opendir(target_dir);
    if (dir)
    {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && slot->mount_count < MAX_MOUNTS)
        {
            const char *name = ent->d_name;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
                strcmp(name, "sce_sys") == 0 || strcmp(name, "emu") == 0)
                continue;
            char src_sub[PATH_MAX_LEN + 64];
            snprintf(src_sub, sizeof(src_sub), "%s/%s", target_dir, name);
            if (!is_dir(src_sub))
                continue;
            // Never overmount sce_module while direct-forwarder has libc.prx open
            // unless the target emulator actually ships extra PRX modules.
            if (strcmp(name, "sce_module") == 0 && dir_has_only_libc_prx(src_sub))
                continue;
            char tile_sub[PATH_MAX_LEN + 64];
            char app0_sub[PATH_MAX_LEN + 64];
            snprintf(tile_sub, sizeof(tile_sub), "%s/%s", tile_dir, name);
            snprintf(app0_sub, sizeof(app0_sub), "%s/%s", app0, name);
            (void)mkdir(tile_sub, 0777);
            // RetroArch (PPSA99169) resolves /app0 to /data/homebrew/<tileId>
            // after Lapy elevation, so mount its subdirs onto <tile_dir>/<subdir>.
            // All other emulators read from sandboxed <app0>/<subdir>. Never mount
            // both at once (overlapping nullfs mounts above+below the same vnode).
            const char *mount_dst = (strcmp(target_id, "PPSA99169") == 0) ? tile_sub : app0_sub;
            if (mount_nullfs(src_sub, mount_dst) == 0)
            {
                snprintf(slot->mounts[slot->mount_count++], PATH_MAX_LEN, "%s", mount_dst);
                log_line("  mounted %s -> %s", src_sub, mount_dst);
            }
            else
            {
                log_line("  WARN nmount(%s -> %s) errno=%d", src_sub, mount_dst, errno);
            }
        }
        closedir(dir);
    }

    // 3. Sync small helper/config files from <target_dir> root (e.g. lapy.elf,
    // lapy-manifest.json, sandbox-elevator.elf, *.cfg) into <tile_dir> so they
    // are visible at /app0/<name> inside the sandbox.
    sync_target_root_files(target_dir, tile_dir);

    pthread_mutex_unlock(&g_lock);
    return true;
}

static int handle_uninstall(const char *title_id)
{
    typedef int (*init_fn_t)(void);
    typedef int (*uninstall_fn_t)(const char *);
    static int mod = -1;
    static init_fn_t init_fn = NULL;
    static uninstall_fn_t uninstall_fn = NULL;
    static bool user_inited = false;
    log_line("UNINSTALL %s: starting", title_id);
    if (!user_inited)
    {
        (void)sceUserServiceInitialize(NULL);
        user_inited = true;
    }
    if (mod < 0)
    {
        mod = sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx", 0, NULL, 0,
                                       NULL, NULL);
        if (mod >= 0)
        {
            const pid_t self = getpid();
            init_fn = (init_fn_t)kernel_dynlib_dlsym(self, (uint32_t)mod,
                                                      "sceAppInstUtilInitialize");
            uninstall_fn = (uninstall_fn_t)kernel_dynlib_dlsym(self, (uint32_t)mod,
                                                                "sceAppInstUtilAppUnInstall");
        }
        log_line("UNINSTALL init: mod=0x%x init=%p uninstall=%p", mod, (void *)init_fn,
                 (void *)uninstall_fn);
    }
    if (mod < 0)
        return mod;
    if (!init_fn || !uninstall_fn)
        return -2;
    int irc = init_fn();
    if (irc < 0)
    {
        log_line("sceAppInstUtilInitialize failed rc=0x%08x", (unsigned)irc);
        return irc;
    }
    int rc = uninstall_fn(title_id);
    log_line("UNINSTALL %s rc=0x%08x", title_id, (unsigned)rc);
    return rc;
}

static volatile int g_reload_pending = 0;

static pid_t find_pid_by_name(const char *name)
{
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0)
        return -1;
    char *buf = (char *)malloc(sz);
    if (!buf)
        return -1;
    pid_t found = -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) == 0)
    {
        for (size_t off = 0; off + sizeof(struct kinfo_proc) <= sz;)
        {
            const struct kinfo_proc *ki = (const struct kinfo_proc *)(buf + off);
            if (ki->ki_structsize <= 0)
                break;
            off += (size_t)ki->ki_structsize;
            if (ki->ki_pid <= 1 || ki->ki_stat == SZOMB)
                continue;
            if (strcmp(ki->ki_comm, name) == 0)
            {
                found = ki->ki_pid;
                break;
            }
        }
    }
    free(buf);
    return found;
}

static bool is_title_running(const char *tid)
{
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0)
        return false;
    char *buf = (char *)malloc(sz);
    if (!buf)
        return false;
    bool running = false;
    const size_t tlen = strlen(tid);
    if (sysctl(mib, 4, buf, &sz, NULL, 0) == 0)
    {
        for (size_t off = 0; off + sizeof(struct kinfo_proc) <= sz;)
        {
            const struct kinfo_proc *ki = (const struct kinfo_proc *)(buf + off);
            if (ki->ki_structsize <= 0)
                break;
            off += (size_t)ki->ki_structsize;
            if (ki->ki_pid <= 1 || ki->ki_stat == SZOMB)
                continue;
            char app_info[256] = {};
            if (sceKernelGetAppInfo(ki->ki_pid, app_info) != 0)
                continue;
            for (size_t i = 0; i + tlen < sizeof(app_info); ++i)
            {
                if (memcmp(app_info + i, tid, tlen) == 0 && app_info[i + tlen] == '\0')
                {
                    running = true;
                    break;
                }
            }
            if (running)
                break;
        }
    }
    free(buf);
    return running;
}

static void *reload_shellui_thread(void *arg)
{
    (void)arg;
    log_line("RELOAD_SHELLUI: waiting for PPSA99940 to exit...");
    for (int i = 0; i < 600 && !g_quit; ++i)
    {
        if (!is_title_running("PPSA99940"))
            break;
        usleep(500 * 1000);
    }
    if (!g_quit)
    {
        usleep(500 * 1000);
        pid_t spid = find_pid_by_name("SceShellUI");
        if (spid > 1)
        {
            log_line("RELOAD_SHELLUI: restarting SceShellUI (pid=%d)", (int)spid);
            (void)kill(spid, SIGKILL);
        }
    }
    g_reload_pending = 0;
    return NULL;
}

static void schedule_shellui_reload(void)
{
    if (__sync_lock_test_and_set(&g_reload_pending, 1) != 0)
        return;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, reload_shellui_thread, NULL) != 0)
        g_reload_pending = 0;
    pthread_attr_destroy(&attr);
}

static bool handle_mariachii_launch(const char *title_id, const char *rom_path, char *err,
                                    size_t err_size)
{
    static const char *kLaunchDir = "/data/mariachii";
    static const char *kLaunchPath = "/data/mariachii/launch.txt";

    (void)mkdir(kLaunchDir, 0777);
    int fd = open(kLaunchPath, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
    {
        snprintf(err, err_size, "open launch.txt failed errno=%d", errno);
        return false;
    }
    size_t len = strlen(rom_path);
    ssize_t w1 = write(fd, rom_path, len);
    ssize_t w2 = write(fd, "\n", 1);
    int we = errno;
    close(fd);
    if (w1 != (ssize_t)len || w2 != 1)
    {
        snprintf(err, err_size, "write launch.txt failed errno=%d", we);
        return false;
    }

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_SESSIONS; ++i)
    {
        if (g_sessions[i].active && strcmp(g_sessions[i].title_id, title_id) == 0)
        {
            snprintf(g_sessions[i].cleanup_file, sizeof(g_sessions[i].cleanup_file), "%s",
                     kLaunchPath);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    log_line("MARIACHII_LAUNCH %s -> %s", title_id, rom_path);
    return true;
}

static void handle_client(int fd)
{
    struct timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char req[1024];
    size_t got = 0;
    while (got + 1 < sizeof(req))
    {
        ssize_t n = recv(fd, req + got, sizeof(req) - 1 - got, 0);
        if (n <= 0)
            break;
        got += (size_t)n;
        if (memchr(req, '\n', got) != NULL)
            break;
    }
    req[got] = '\0';
    while (got > 0 && (req[got - 1] == '\n' || req[got - 1] == '\r'))
        req[--got] = '\0';

    if (strcmp(req, "PING") == 0)
    {
        (void)send(fd, "PONG\n", 5, 0);
        return;
    }
    if (strcmp(req, "RELOAD_SHELLUI") == 0)
    {
        schedule_shellui_reload();
        (void)send(fd, "OK\n", 3, 0);
        return;
    }
    if (strcmp(req, "QUIT") == 0)
    {
        (void)send(fd, "BYE\n", 4, 0);
        g_quit = 1;
        return;
    }
    if (strncmp(req, "UNINSTALL ", 10) == 0)
    {
        char tid[32] = "";
        if (sscanf(req + 10, "%31s", tid) != 1 || !valid_title_id(tid))
        {
            (void)send(fd, "ERR bad title id\n", 17, 0);
            return;
        }
        int rc = handle_uninstall(tid);
        if (rc == 0)
        {
            (void)send(fd, "OK\n", 3, 0);
        }
        else
        {
            char reply[64];
            int n = snprintf(reply, sizeof(reply), "ERR rc=0x%08x\n", (unsigned)rc);
            (void)send(fd, reply, (size_t)n, 0);
        }
        return;
    }
    if (strncmp(req, "MOUNT ", 6) == 0)
    {
        char tid[32] = "";
        char target[32] = "";
        if (sscanf(req + 6, "%31s %31s", tid, target) != 2 ||
            !valid_title_id(tid) || !valid_title_id(target))
        {
            (void)send(fd, "ERR bad arguments\n", 18, 0);
            return;
        }
        char err[256] = "";
        if (handle_mount(tid, target, err, sizeof(err)))
        {
            (void)send(fd, "OK\n", 3, 0);
        }
        else
        {
            char reply[300];
            int n = snprintf(reply, sizeof(reply), "ERR %s\n", err);
            (void)send(fd, reply, (size_t)n, 0);
        }
        return;
    }
    if (strncmp(req, "MARIACHII_LAUNCH ", 17) == 0)
    {
        const char *p = req + 17;
        const char *sp = strchr(p, ' ');
        if (!sp || sp == p || (size_t)(sp - p) >= 32)
        {
            (void)send(fd, "ERR bad arguments\n", 18, 0);
            return;
        }
        char tid[32];
        memcpy(tid, p, (size_t)(sp - p));
        tid[sp - p] = '\0';
        const char *rom_path = sp + 1;
        while (*rom_path == ' ')
            ++rom_path;
        if (!valid_title_id(tid) || *rom_path == '\0')
        {
            (void)send(fd, "ERR bad arguments\n", 18, 0);
            return;
        }
        char err[256] = "";
        if (handle_mariachii_launch(tid, rom_path, err, sizeof(err)))
        {
            (void)send(fd, "OK\n", 3, 0);
        }
        else
        {
            char reply[300];
            int n = snprintf(reply, sizeof(reply), "ERR %s\n", err);
            (void)send(fd, reply, (size_t)n, 0);
        }
        return;
    }
    (void)send(fd, "ERR unknown command\n", 20, 0);
}

static void ensure_elf_once_per_boot(const char *elf_path, const char *stamp_path,
                                     unsigned int wait_us)
{
    if (!is_file(elf_path))
        return;

    struct timeval bt = {0, 0};
    size_t bt_len = sizeof(bt);
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    if (sysctl(mib, 2, &bt, &bt_len, NULL, 0) != 0 || bt.tv_sec == 0)
        return;

    char boot_str[64];
    snprintf(boot_str, sizeof(boot_str), "%lld", (long long)bt.tv_sec);
    char prev_str[64] = "";
    if (read_small_file(stamp_path, prev_str, sizeof(prev_str)) &&
        strcmp(prev_str, boot_str) == 0)
        return;

    int efd = open(elf_path, O_RDONLY);
    if (efd < 0)
        return;
    struct stat st;
    if (fstat(efd, &st) != 0 || st.st_size <= 0 || st.st_size > (8 * 1024 * 1024))
    {
        close(efd);
        return;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)st.st_size);
    if (!buf)
    {
        close(efd);
        return;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size)
    {
        ssize_t n = read(efd, buf + got, (size_t)st.st_size - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(efd);

    bool sent = false;
    if (got == (size_t)st.st_size)
    {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s >= 0)
        {
            struct timeval tv = {3, 0};
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons(ELFLDR_PORT);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) == 0)
            {
                size_t off = 0;
                while (off < got)
                {
                    ssize_t n = send(s, buf + off, got - off, 0);
                    if (n <= 0)
                        break;
                    off += (size_t)n;
                }
                sent = (off == got);
            }
            close(s);
        }
    }
    free(buf);

    if (sent)
    {
        int sfd = open(stamp_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (sfd >= 0)
        {
            (void)write(sfd, boot_str, strlen(boot_str));
            (void)write(sfd, "\n", 1);
            close(sfd);
        }
        log_line("auto-injected %s (%zu bytes) for boot=%s", elf_path, got, boot_str);
        if (wait_us > 0)
            usleep(wait_us);
    }
    else
    {
        log_line("WARN failed to auto-inject %s via elfldr:%d", elf_path, ELFLDR_PORT);
    }
}

static void stop_existing_daemon(void)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return;
    struct timeval tv = {1, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DIRECT_DAEMON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) == 0)
    {
        (void)send(s, "QUIT\n", 5, 0);
        char buf[16];
        (void)recv(s, buf, sizeof(buf), 0);
        usleep(200000);
    }
    close(s);
}

int main(void)
{
    (void)sceKernelSetProcessName("retrotile-daemon");
    (void)mkdir(LOG_DIR, 0777);
    g_log_fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
    log_line("=== tile-daemon starting (pid=%d) ===", (int)getpid());

    stop_existing_daemon();
    ensure_lapy_service_once_per_boot();

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0)
    {
        log_line("socket failed errno=%d", errno);
        return 1;
    }
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DIRECT_DAEMON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 8) != 0)
    {
        log_line("bind/listen on 127.0.0.1:%d failed errno=%d", DIRECT_DAEMON_PORT, errno);
        close(srv);
        return 1;
    }
    log_line("listening on 127.0.0.1:%d", DIRECT_DAEMON_PORT);

    pthread_t reaper;
    pthread_create(&reaper, NULL, reaper_thread, NULL);

    while (!g_quit)
    {
        int c = accept(srv, NULL, NULL);
        if (c < 0)
        {
            if (errno == EINTR)
                continue;
            usleep(50000);
            continue;
        }
        handle_client(c);
        close(c);
    }

    close(srv);
    pthread_join(reaper, NULL);

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_SESSIONS; ++i)
        unmount_session_locked(&g_sessions[i], "daemon quit");
    pthread_mutex_unlock(&g_lock);

    log_line("=== tile-daemon stopped ===");
    if (g_log_fd >= 0)
        close(g_log_fd);
    return 0;
}
