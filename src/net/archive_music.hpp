// ps5fwdgen - Search and download game soundtrack MP3s from Internet Archive (archive.org).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "net/youtube.hpp"

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

namespace archive
{

// Search Internet Archive audio collections for game soundtrack MP3 tracks.
// Each returned Video has `id = "ia:<direct_mp3_url>"`.
yt::Result search(const std::string &query, std::vector<yt::Video> &out);

// Download an Archive.org MP3 (up to `max_bytes`) with progress and cancel support.
yt::Result download_mp3(const std::string &mp3_url, std::size_t max_bytes,
                        std::vector<unsigned char> &out_mp3, std::string &out_filename,
                        const yt::Progress &progress = {},
                        const std::atomic<bool> *cancel = nullptr);

} // namespace archive
