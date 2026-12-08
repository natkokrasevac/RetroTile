// ps5fwdgen - Where the app's own files live, before and after elevation.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A sandboxed title reads itself at /app0. Once Lapy has lifted the sandbox
// the process root is the console's, so the same files are reached through
// the install folder instead. Nothing else in the app hard-codes /app0.
#pragma once

#include <string>

namespace paths
{

// Resolves the root that holds eboot.bin, sce_sys/ and assets/ for this
// title. Probes /app0 first, then the sandbox mount, then /data/homebrew.
// The result is cached; call refresh() after elevation changes the root.
const std::string &app_root();
void refresh();

// Convenience: app_root() + "/assets".
std::string assets();

// The title ID read from the app's own param.json (empty when unreadable).
const std::string &title_id();

// The title's own writable storage (its download0). Bare /download0 only
// resolves inside the sandbox; after elevation it is the sibling of the
// resolved app root (/mnt/sandbox/<TITLE>_NNN/download0).
std::string download_root();

// download_root() for a given app root: ".../app0" -> ".../download0", and
// "/download0" for any other root.
std::string download_root_for(const std::string &app_root);

// Scans a sandbox directory (e.g. "/mnt/sandbox") for an active
// "<title_id>_*/app0" mount whose sce_sys/param.json is readable, preferring
// the highest-numbered instance when more than one exists.
std::string find_sandbox_app_root(const std::string &sandbox_dir, const std::string &title_id);

} // namespace paths
