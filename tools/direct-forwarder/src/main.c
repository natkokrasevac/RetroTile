/*
 * Direct-exec forwarder template (eboot.bin).
 * Copyright (C) 2026 natko
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Reads /app0/forwarder.json and runs the target emulator directly under this
 * tile's own Title ID (native PS5 play time and zero ShadowMountPlus mount-slot
 * conflicts).
 *
 * Two modes:
 *   1. Legacy copied tile: /app0/emulator.bin exists -> LoadExec immediately.
 *   2. Zero-copy nullfs tile: ensures direct-daemon.elf is listening on
 *      127.0.0.1:10201 (injecting /app0/direct-daemon.elf via elfldr:9021 if
 *      needed), requests "MOUNT <titleId> <targetId>", then calls
 *      sceSystemServiceLoadExec("/app0/emu/eboot.bin", argv).
 */
#include "psfwd.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define DIRECT_DAEMON_PORT 10201
#define ELFLDR_PORT 9021

struct notification
{
    uint8_t reserved[45];
    char message[3075];
};

int sceKernelSendNotificationRequest(uint32_t device, void *request, size_t size, int blocking);
int sceKernelDebugOutText(int channel, const char *text);
int sceSystemServiceLoadExec(const char *path, const char *const argv[]);

static void log_line(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void log_line(const char *format, ...)
{
    char text[1024];
    char line[1100];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    (void)snprintf(line, sizeof(line), "[ps5-direct-fwd] %s\n", text);
    (void)sceKernelDebugOutText(0, line);
}

static void close_app(void) __attribute__((noreturn));
static void close_app(void)
{
    (void)sceSystemServiceLoadExec("exit", NULL);
    for (;;)
        usleep(100 * 1000);
}

static void fail(const char *message) __attribute__((noreturn));
static void fail(const char *message)
{
    log_line("FAILED: %s", message);
    static struct notification request;
    memset(&request, 0, sizeof(request));
    (void)snprintf(request.message, sizeof(request.message), "RetroTile: %s", message);
    (void)sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
    close_app();
}

static int file_readable(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

static int read_own_title_id(char *out, size_t out_size)
{
    int fd = open("/app0/sce_sys/param.json", O_RDONLY);
    if (fd < 0)
        return 0;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    const char *key = strstr(buf, "\"titleId\"");
    if (!key)
        return 0;
    const char *colon = strchr(key + 9, ':');
    if (!colon)
        return 0;
    const char *q1 = strchr(colon + 1, '"');
    if (!q1)
        return 0;
    const char *q2 = strchr(q1 + 1, '"');
    if (!q2)
        return 0;
    size_t len = (size_t)(q2 - (q1 + 1));
    if (len == 0 || len >= out_size)
        return 0;
    memcpy(out, q1 + 1, len);
    out[len] = '\0';
    return 1;
}

static int connect_local(uint16_t port, int timeout_sec)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct timeval tv;
    tv.tv_sec = timeout_sec;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0)
    {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0)
            return 0;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 1;
}

static int daemon_command(const char *cmd, char *reply, size_t reply_size, int timeout_sec)
{
    int fd = connect_local(DIRECT_DAEMON_PORT, timeout_sec);
    if (fd < 0)
        return 0;
    int ok = send_all(fd, cmd, strlen(cmd));
    size_t got = 0;
    if (ok)
    {
        while (got + 1 < reply_size)
        {
            ssize_t n = recv(fd, reply + got, reply_size - 1 - got, 0);
            if (n <= 0)
                break;
            got += (size_t)n;
            if (memchr(reply, '\n', got) != NULL)
                break;
        }
    }
    close(fd);
    reply[got] = '\0';
    while (got > 0 && (reply[got - 1] == '\n' || reply[got - 1] == '\r'))
        reply[--got] = '\0';
    return ok && got > 0;
}

static int ensure_daemon_running(void)
{
    char reply[64];
    if (daemon_command("PING\n", reply, sizeof(reply), 1) && strcmp(reply, "PONG") == 0)
        return 1;

    int efd = open("/app0/tile-daemon.elf", O_RDONLY);
    if (efd < 0)
        efd = open("/app0/direct-daemon.elf", O_RDONLY);
    if (efd < 0)
        return 0;
    size_t cap = 256 * 1024;
    unsigned char *elf = (unsigned char *)malloc(cap);
    size_t size = 0;
    if (!elf)
    {
        close(efd);
        return 0;
    }
    for (;;)
    {
        if (size == cap)
        {
            cap *= 2;
            unsigned char *next = (unsigned char *)realloc(elf, cap);
            if (!next)
            {
                free(elf);
                close(efd);
                return 0;
            }
            elf = next;
        }
        ssize_t n = read(efd, elf + size, cap - size);
        if (n <= 0)
            break;
        size += (size_t)n;
    }
    close(efd);

    int s = connect_local(ELFLDR_PORT, 3);
    int sent = 0;
    if (s >= 0 && size > 0)
    {
        sent = send_all(s, elf, size);
        close(s);
    }
    free(elf);
    if (!sent)
        return 0;

    for (int i = 0; i < 30; ++i)
    {
        usleep(100 * 1000);
        if (daemon_command("PING\n", reply, sizeof(reply), 1) && strcmp(reply, "PONG") == 0)
            return 1;
    }
    return 0;
}

int main(void)
{
    static psfwd_info config;
    if (!psfwd_read("/app0", &config))
        fail("forwarder.json missing or invalid");

    const char *exec_path = "/app0/emulator.bin";
    if (!file_readable(exec_path))
    {
        char title_id[32] = "";
        if (!read_own_title_id(title_id, sizeof(title_id)))
            fail("cannot read titleId from param.json");
        if (!ensure_daemon_running())
            fail("tile-daemon not running (is elfldr on 9021?)");

        char cmd[128];
        char reply[256];
        (void)snprintf(cmd, sizeof(cmd), "MOUNT %s %s\n", title_id, config.target);
        if (!daemon_command(cmd, reply, sizeof(reply), 5) || strcmp(reply, "OK") != 0)
        {
            char msg[300];
            if (strncmp(reply, "ERR ", 4) == 0 && reply[4] != '\0')
                (void)snprintf(msg, sizeof(msg), "%s", reply + 4);
            else
                (void)snprintf(msg, sizeof(msg), "mount failed: %s", reply[0] ? reply : "no reply");
            fail(msg);
        }
        if (strcmp(config.target, "PPSA99021") == 0)
        {
            const char *rom_path = NULL;
            if (config.argc >= 2 && strcmp(config.argv[0], "--rom") == 0)
                rom_path = config.argv[1];
            else if (config.argc >= 1 && config.argv[0][0] != '\0')
                rom_path = config.argv[0];
            if (rom_path != NULL && rom_path[0] != '\0')
            {
                char lcmd[768];
                (void)snprintf(lcmd, sizeof(lcmd), "MARIACHII_LAUNCH %s %s\n", title_id, rom_path);
                if (!daemon_command(lcmd, reply, sizeof(reply), 5) || strcmp(reply, "OK") != 0)
                {
                    char msg[300];
                    (void)snprintf(msg, sizeof(msg), "mariachii launch.txt failed: %s",
                                   reply[0] ? reply : "no reply");
                    fail(msg);
                }
            }
        }
        exec_path = "/app0/emu/eboot.bin";
    }

    // sceSystemServiceLoadExec passes argv[0] directly as the child's argv[0]
    // (unlike sceSystemServiceLaunchApp, which prepends the executable name).
    // Prepend exec_path as argv[0] so emulators that parse from argv[1]
    // (such as SwanStationPS5 and PS5X360) see every forwarder argument.
    const char *argv[PSFWD_MAX_ARGS + 2];
    int n = config.argc;
    if (n > PSFWD_MAX_ARGS)
        n = PSFWD_MAX_ARGS;
    argv[0] = exec_path;
    for (int i = 0; i < n; ++i)
        argv[i + 1] = config.argv[i];
    argv[n + 1] = NULL;

    log_line("LoadExec %s argc=%d", exec_path, n + 1);
    for (int i = 0; i <= n; ++i)
        log_line("  argv[%d] = %s", i, argv[i]);

    const int rc = sceSystemServiceLoadExec(exec_path, argv);
    char msg[160];
    (void)snprintf(msg, sizeof(msg), "LoadExec %s failed rc=0x%08X", exec_path, (unsigned)rc);
    fail(msg);
}
