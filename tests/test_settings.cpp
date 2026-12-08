// ps5fwdgen - Host tests for where settings live and that they round-trip.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/settings.hpp"
#include "platform/app_paths.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace
{

int failures = 0;

void expect(const char *what, const std::string &actual, const std::string &expected)
{
    if (actual != expected)
    {
        std::fprintf(stderr, "%s: \"%s\", expected \"%s\"\n", what, actual.c_str(),
                     expected.c_str());
        ++failures;
    }
}

void check_download_root(const char *app_root, const char *expected)
{
    expect(app_root, paths::download_root_for(app_root), expected);
}

} // namespace

int main()
{
    // Sandboxed, and after elevation (the title's sandbox mount).
    check_download_root("/app0", "/download0");
    check_download_root("/mnt/sandbox/PPSA99930_000/app0", "/mnt/sandbox/PPSA99930_000/download0");
    check_download_root("/mnt/sandbox/PPSA99930_002/app0", "/mnt/sandbox/PPSA99930_002/download0");
    // Anything else keeps the sandbox path.
    check_download_root("/data/homebrew/PPSA99930", "/download0");
    check_download_root("", "/download0");
    check_download_root("/mnt/sandbox/PPSA99930_000/app01", "/download0");

    // Sandbox instance scan: skip empty leftover _000/_001 mounts and pick active _002.
    {
        char sandbox[] = "/tmp/fwd-sandbox-XXXXXX";
        if (::mkdtemp(sandbox) == nullptr)
        {
            std::perror("mkdtemp");
            return 1;
        }
        const std::string root(sandbox);
        ::mkdir((root + "/PPSA99930_000").c_str(), 0755);
        ::mkdir((root + "/PPSA99930_001").c_str(), 0755);
        ::mkdir((root + "/PPSA99930_002").c_str(), 0755);
        ::mkdir((root + "/PPSA99930_002/app0").c_str(), 0755);
        ::mkdir((root + "/PPSA99930_002/app0/sce_sys").c_str(), 0755);
        const std::string param = root + "/PPSA99930_002/app0/sce_sys/param.json";
        if (std::FILE *file = std::fopen(param.c_str(), "wb"))
        {
            std::fputs("{\"titleId\":\"PPSA99930\"}\n", file);
            std::fclose(file);
        }
        expect("sandbox scan _002", paths::find_sandbox_app_root(root, "PPSA99930"),
               root + "/PPSA99930_002/app0");
        expect("sandbox scan other title", paths::find_sandbox_app_root(root, "PPSA00001"), "");
        ::unlink(param.c_str());
        ::rmdir((root + "/PPSA99930_002/app0/sce_sys").c_str());
        ::rmdir((root + "/PPSA99930_002/app0").c_str());
        ::rmdir((root + "/PPSA99930_002").c_str());
        ::rmdir((root + "/PPSA99930_001").c_str());
        ::rmdir((root + "/PPSA99930_000").c_str());
        ::rmdir(sandbox);
    }

    // A custom forwarders folder survives a save and a fresh load.
    char directory[] = "/tmp/fwd-settings-XXXXXX";
    if (::mkdtemp(directory) == nullptr)
    {
        std::perror("mkdtemp");
        return 1;
    }
    const std::string path = std::string(directory) + "/settings.txt";
    expect("default root", fwd::Settings::load(path).forwarders_root, "/data/homebrew");
    expect("default direct_launch", fwd::Settings::load(path).direct_launch ? "1" : "0", "1");
    fwd::Settings settings;
    settings.forwarders_root = "/data/forwarders";
    settings.sounds = false;
    settings.direct_launch = false;
    if (!settings.save(path).empty())
    {
        std::fprintf(stderr, "save failed: %s\n", path.c_str());
        ++failures;
    }
    const fwd::Settings loaded = fwd::Settings::load(path);
    expect("saved root", loaded.forwarders_root, "/data/forwarders");
    expect("saved sounds", loaded.sounds ? "1" : "0", "0");
    expect("saved direct_launch", loaded.direct_launch ? "1" : "0", "0");
    ::unlink(path.c_str());
    ::rmdir(directory);

    if (failures != 0)
    {
        std::fprintf(stderr, "test_settings: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_settings: ok\n");
    return 0;
}
