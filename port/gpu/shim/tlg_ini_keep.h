// SPDX-License-Identifier: GPL-2.0-or-later
// tlg.ini writes (TlgSettings::Save): keep the keys this version does not write, replace the file atomically.
#pragma once
#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>

namespace TlgIni {
/// Keys of the old file that Save() does not write (a player's own lines, keys of a newer or older version) are kept,
/// after the written ones; the file is written to <path>.tmp and renamed over it, so a crash never leaves half a file
/// (as iss_pc #953). Comments and blank lines of the old file are not kept: Save() writes its own header.
inline void KeepUnknownKeysAndReplace(FILE* file, const std::string& tmp, const char* path) {
    std::fflush(file);
    std::string written;
    if (FILE* in = std::fopen(tmp.c_str(), "r")) {
        char line[4096];
        while (std::fgets(line, sizeof(line), in)) written += line;
        std::fclose(in);
    }
    auto key_of = [](std::string_view l) {
        const auto eq = l.find('=');
        if (eq == std::string_view::npos || l.empty() || l[0] == '#') return std::string_view{};
        auto k = l.substr(0, eq);
        while (!k.empty() && std::isspace(static_cast<unsigned char>(k.back()))) k.remove_suffix(1);
        while (!k.empty() && std::isspace(static_cast<unsigned char>(k.front()))) k.remove_prefix(1);
        return k;
    };
    if (FILE* old = std::fopen(path, "r")) {
        char line[4096];
        while (std::fgets(line, sizeof(line), old)) {
            const std::string_view l{line};
            const auto k = key_of(l);
            if (k.empty()) continue;
            const std::string needle = "\n" + std::string(k) + "=";
            if (written.find(needle) != std::string::npos ||
                written.compare(0, needle.size() - 1, needle, 1) == 0) continue;
            std::fputs(line, file);
            if (l.back() != '\n') std::fputc('\n', file);
        }
        std::fclose(old);
    }
    if (std::fclose(file) != 0 || std::rename(tmp.c_str(), path) != 0) {
        std::printf("Settings: cannot write %s\n", path);
        std::remove(tmp.c_str());
    }
}

} // namespace TlgIni
