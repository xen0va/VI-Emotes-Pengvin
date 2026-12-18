// What plugin.cpp and pose_core.hpp need in place of Windows and VISE's SDK.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

// The title's functions use the Win64 calling convention.
#define TITLE_ABI __attribute__((ms_abi))

enum vise_log_level_t : int { VISE_LOG_WARN = 1, VISE_LOG_INFO = 2 };

// Filled by src/pose.rs and valid for the whole session.
struct VieHost {
    uint64_t base;
    const char* scripts_dir; // UTF-8, no trailing slash
    void (*log)(int level, const char* text, size_t len);
    void (*status)(const char* json, size_t len);
    bool (*guard)(void (*run)(uintptr_t), uintptr_t arg); // false when run() faulted
    bool (*detour)(uintptr_t target, uintptr_t hook, uintptr_t* original);
    bool (*music_play)(const char* intro, const char* loop, bool repeat, float volume, bool paused);
    void (*music_stop)();
    void (*music_volume)(float volume);
    void (*music_paused)(bool paused);
};

inline std::wstring widen(std::string_view s)
{
    std::wstring out;
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        uint32_t v = n == 1 ? c : c & (0xFFu >> (n + 1));
        for (int k = 1; k < n && i + k < s.size(); ++k)
            v = (v << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
        out.push_back(static_cast<wchar_t>(v));
        i += n;
    }
    return out;
}

inline std::string narrow(std::wstring_view s)
{
    std::string out;
    for (const wchar_t w : s) {
        const auto v = static_cast<uint32_t>(w);
        if (v < 0x80) {
            out.push_back(static_cast<char>(v));
        } else if (v < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (v >> 6)));
            out.push_back(static_cast<char>(0x80 | (v & 0x3F)));
        } else if (v < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (v >> 12)));
            out.push_back(static_cast<char>(0x80 | ((v >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (v & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (v >> 18)));
            out.push_back(static_cast<char>(0x80 | ((v >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((v >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (v & 0x3F)));
        }
    }
    return out;
}

inline int _wfopen_s(FILE** f, const wchar_t* path, const wchar_t*)
{
    *f = std::fopen(narrow(path).c_str(), "rbe");
    return *f ? 0 : 1;
}
