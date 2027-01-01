// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>

namespace mz700 {
// Fixed-size page of FAT directory entries. No allocation, sorting or limit
// on the total number of files in a directory.
class TapeBrowser {
public:
    static constexpr unsigned Rows = 15, NameCapacity = 64, PathCapacity = 256;
    struct Entry { char name[NameCapacity]; bool directory; };
    char path[PathCapacity] = "0:/mz700";
    Entry entries[Rows]{};
    uint32_t first = 0;
    unsigned count = 0, selected = 0;
    bool more = false;

    static bool validName(const char* name) {
        return *name && std::strcmp(name, ".") && std::strcmp(name, "..") &&
            !std::strpbrk(name, "/\\:") && std::strlen(name) < NameCapacity;
    }
    static bool tapeName(const char* name) {
        if (!validName(name)) return false;
        const size_t len = std::strlen(name);
        if (len <= 4 || name[len - 4] != '.') return false;
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
        return lower(name[len - 3]) == 'm' && lower(name[len - 2]) == 'z' &&
            (lower(name[len - 1]) == 't' || lower(name[len - 1]) == 'f');
    }
    static bool romName(const char* name) {
        if (!validName(name)) return false;
        const size_t len = std::strlen(name);
        if (len <= 4 || name[len - 4] != '.') return false;
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
        return lower(name[len - 3]) == 'r' && lower(name[len - 2]) == 'o' &&
            lower(name[len - 1]) == 'm';
    }
    bool romMode = false; // false: MZT/MZF tapes; true: .rom files
    bool join(char (&dst)[PathCapacity], const char* name) const {
        if (!validName(name)) return false;
        const size_t a = std::strlen(path), b = std::strlen(name);
        if (a + 1 + b >= PathCapacity) return false;
        std::memcpy(dst, path, a);
        dst[a] = '/';
        std::memcpy(dst + a + 1, name, b + 1);
        return true;
    }
    bool matches(const char* name) const { return romMode ? romName(name) : tapeName(name); }
    bool selectedFilePath(char (&dst)[PathCapacity]) const {
        if (selected >= count) return false;
        const auto& e = entries[selected];
        return !e.directory && matches(e.name) && join(dst, e.name);
    }
    bool enter(const char* name) {
        char next[PathCapacity];
        if (!join(next, name)) return false;
        std::strcpy(path, next);
        first = selected = 0;
        return true;
    }
    bool parent() {
        if (std::strcmp(path, "0:/mz700") == 0) return false;
        char* slash = std::strrchr(path, '/');
        if (!slash) return false;
        *slash = '\0';
        first = selected = 0;
        return true;
    }
    void beginScan() { count = 0; more = false; skipped_ = 0; }
    bool offer(const char* name, bool directory) {
        if (!directory && !matches(name)) return true;
        if (directory && !validName(name)) return true;
        if (skipped_ < first) { ++skipped_; return true; }
        if (count == Rows) { more = true; return false; }
        std::strcpy(entries[count].name, name);
        entries[count++].directory = directory;
        return true;
    }
    void endScan() { if (selected >= count) selected = count ? count - 1 : 0; }
    bool nextPage() {
        if (!more || first > UINT32_MAX - Rows) return false;
        first += Rows;
        selected = 0;
        return true;
    }
    bool prevPage() {
        if (!first) return false;
        first -= Rows;
        selected = 0;
        return true;
    }
private:
    uint32_t skipped_ = 0;
};
}
