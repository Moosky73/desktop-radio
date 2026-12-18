// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace radio {
// Read-only Chromium Simple Cache lookup; never scans or modifies Spotify data.
std::vector<unsigned char> cachedArtwork(const std::string& url,
    const std::vector<std::filesystem::path>& roots);
std::vector<std::filesystem::path> spotifyCacheRoots();
// QBZ's cached copy of a Qobuz cover link, or empty.
std::vector<unsigned char> qbzArtwork(const std::string& url);
}
