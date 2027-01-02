// vi-ammo-capacity: Standalone configurable per-ammo-type carry limit plugin for VISE.
// Target: GTA VI Story Mode 1.0.2.1 (x64).
// Limit hook RVA and byte signature adapted from Rushzel/rushzel-qol (MIT).
// Zero per-tick overhead: applies once on startup, patches containers before save load, restores on shutdown.
// In-game settings (native_settings.cpp) apply edits at runtime and save them back to the INI.
#include <vise.hpp>
#include "native_settings.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace {

constexpr std::string_view PluginVersion = "1.1.0";
// Set to 1 temporarily to log unknown ammo hashes seen by the capacity hook.
#define VI_AMMO_DIAG 0

struct KnownAmmo {
    uint32_t hash;
    const char* name;  // INI key
    const char* label; // In-game settings label
    const char* group; // In-game settings section
    uint32_t step;     // In-game slider step
};

constexpr const char* Handguns = "Handguns";
constexpr const char* SmgsShotguns = "SMGs & Shotguns";
constexpr const char* RiflesMgs = "Rifles & Machine Guns";
constexpr const char* Heavy = "Heavy";
constexpr const char* Throwables = "Throwables";
constexpr const char* Special = "Special";

constexpr KnownAmmo KnownAmmoTable[] = {
    // Handguns
    {0x743D4F54, "pistol", "Pistol", Handguns, 10},
    {0x64356159, "revolver", "Revolver", Handguns, 10},
    // SMGs & Shotguns
    {0x6C7D23B8, "smg", "SMG", SmgsShotguns, 10},
    {0x90083D3B, "shotgun", "Shotgun", SmgsShotguns, 10},
    // Rifles & Machine Guns
    {0x0D05319F, "rifle", "Rifle", RiflesMgs, 10},
    {0x7BCB8955, "marksman_rifle", "Marksman Rifle", RiflesMgs, 10},
    {0x4C98087B, "sniper_rifle", "Sniper Rifle", RiflesMgs, 10},
    {0x6AA1343F, "machine_gun", "Machine Gun", RiflesMgs, 10},
    {0x0FBFDA6F, "small_game_rifle", "Small Game Rifle", RiflesMgs, 10},
    // Heavy
    {0x57BD498F, "grenade_launcher", "Grenade Launcher", Heavy, 1},
    {0x96A68870, "rpg", "RPG", Heavy, 1},
    // Throwables
    {0x2144350E, "grenade", "Grenade", Throwables, 1},
    {0x5633F9D5, "molotov", "Molotov", Throwables, 1},
    {0xF84B15C2, "sticky_bomb", "Sticky Bomb", Throwables, 1},
    {0x9AAA64AC, "flashbang", "Flashbang", Throwables, 1},
    // Special
    {0x785B097B, "speargun", "Speargun", Special, 1},
    {0x171F0CF9, "flare_gun", "Flare Gun", Special, 1},
    {0x7EE6CAA1, "stun_gun", "Stun Gun", Special, 1},
};

constexpr size_t AmmoCount = std::size(KnownAmmoTable);
static_assert(AmmoCount <= vi_ammo::MaxMenuAmmo, "settings menu capacity");

// Flat hash array (72 bytes) derived at compile time from KnownAmmoTable so the
// capacity hook scans ~1.1 cache lines instead of striding across string pointers.
constexpr auto makeAmmoHashes() {
    std::array<uint32_t, AmmoCount> out{};
    for (size_t i = 0; i < AmmoCount; ++i) out[i] = KnownAmmoTable[i].hash;
    return out;
}
alignas(64) constexpr auto AmmoHashes = makeAmmoHashes();

struct AmmoEntry {
    uint32_t hash = 0;
    const char* name = nullptr;
    uint32_t cap = 0; // 0 = not overridden
    uintptr_t container = 0;
    uint64_t stock = 0;
    uint64_t applied = 0;
    bool hasContainer = false;
};

vise::Host host(nullptr);
vise_handle_t hook{};
vise_handle_t catalogHook{};
uintptr_t gameBase{};
std::atomic<bool> active{false};
std::atomic<bool> stopWatcher{false};
std::mutex patchMutex;
std::thread earlyWatcher;

// Changed at runtime by the in-game settings (under patchMutex); read lock-free by hooks.
std::atomic<bool> cfgEnabled{true};
bool cfgPatchContainers = true;
uint32_t cfgMaxCap = 9999;
std::filesystem::path cfgFile;

// entries[] is guarded by patchMutex. The capacity hook only reads hookTargets
// (indexed like KnownAmmoTable; 0 = no override), so runtime edits never race it.
std::array<AmmoEntry, AmmoCount> entries{};
alignas(64) std::array<std::atomic<uint32_t>, AmmoCount> hookTargets{};

#if VI_AMMO_DIAG
constexpr size_t DiagSize = 64; // power of two
struct DiagSlot {
    std::atomic<uint32_t> hash{0};
    std::atomic<int64_t> base{0};
    std::atomic<uint8_t> logged{1};
};
std::array<DiagSlot, DiagSize> diagSeen{};
vise_handle_t diagTick{};
bool diagDumpedPool = false;

bool isKnownAmmo(uint32_t hash) {
    for (const auto& k : KnownAmmoTable) {
        if (k.hash == hash) return true;
    }
    return false;
}

void recordUnknown(uint32_t hash, int64_t base) {
    if (!hash || isKnownAmmo(hash)) return;
    const size_t start = (hash * 2654435761u) >> 26;
    for (size_t step = 0; step < DiagSize; ++step) {
        const size_t idx = (start + step) & (DiagSize - 1);
        uint32_t cur = diagSeen[idx].hash.load(std::memory_order_relaxed);
        if (cur == hash) return;
        if (cur == 0) {
            uint32_t expected = 0;
            if (diagSeen[idx].hash.compare_exchange_strong(expected, hash, std::memory_order_acq_rel)) {
                diagSeen[idx].base.store(base, std::memory_order_relaxed);
                diagSeen[idx].logged.store(0, std::memory_order_release);
                return;
            }
            if (expected == hash) return;
        }
    }
}
#endif

// ---- String / INI helpers ----
// Keep this in sync with the packaged INI (verified by CI).
constexpr std::string_view DefaultConfig = R"INI(; vi-ammo-capacity configuration (GTA VI Story Mode 1.0.2.1)
; Place this file next to vi-ammo-capacity.asi inside your runner's plugins\ folder.
;
; All caps are plain integers (fixed maxammo overrides); 0 keeps the game default.
; You can also change them in-game: Pause > VISE Plugins > VI Ammo Capacity (VISE 1.2.6+).

[general]
enabled = true
; Also raise the matching inventory container max count (recommended)
patch_containers = true
; Hard safety ceiling for any configured ammo limit (1..65535)
max_cap = 9999

[ammo]
; Handguns
pistol = 300
revolver = 200
; SMGs & Shotguns
smg = 900
shotgun = 200
; Rifles & Machine Guns
rifle = 600
marksman_rifle = 180
sniper_rifle = 100
machine_gun = 800
small_game_rifle = 200
; Heavy
grenade_launcher = 24
rpg = 10
; Throwables
grenade = 10
molotov = 10
sticky_bomb = 10
flashbang = 10
; Special
speargun = 20
flare_gun = 12
stun_gun = 24)INI";

enum class ConfigCreation { Created, Exists, Failed };
enum class ConfigLoad { Loaded, Created, Failed };

ConfigCreation createDefaultConfig(const std::filesystem::path& path) {
#ifdef _WIN32
    // CREATE_NEW is atomic: even an unreadable or concurrently created file
    // must not be truncated or replaced. Keep the handle exclusive until all
    // bytes are written; on failure discard only the file this handle created.
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS || error == ERROR_SHARING_VIOLATION
            ? ConfigCreation::Exists : ConfigCreation::Failed;
    }
    DWORD written = 0;
    const DWORD size = static_cast<DWORD>(DefaultConfig.size());
    const bool ok = WriteFile(file, DefaultConfig.data(), size, &written, nullptr)
                    && written == size && FlushFileBuffers(file);
    if (!ok) {
        FILE_DISPOSITION_INFO discard{TRUE};
        SetFileInformationByHandle(file, FileDispositionInfo, &discard, sizeof(discard));
    }
    CloseHandle(file);
    return ok ? ConfigCreation::Created : ConfigCreation::Failed;
#else
    // The game plugin targets Windows; keep the config helper testable on POSIX.
    std::FILE* file = std::fopen(path.c_str(), "wbx");
    if (!file) return errno == EEXIST ? ConfigCreation::Exists : ConfigCreation::Failed;
    const bool written = std::fwrite(DefaultConfig.data(), 1, DefaultConfig.size(), file)
                         == DefaultConfig.size();
    const bool closed = std::fclose(file) == 0;
    return written && closed ? ConfigCreation::Created : ConfigCreation::Failed;
#endif
}
std::string trim(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parseBool(std::string_view sv, bool& out) {
    const std::string s = lower(trim(sv));
    if (s == "true" || s == "1" || s == "yes" || s == "on") { out = true; return true; }
    if (s == "false" || s == "0" || s == "no" || s == "off") { out = false; return true; }
    return false;
}

bool parseUInt(std::string_view sv, uint32_t& out) {
    std::string s = trim(sv);
    if (s.empty()) return false;
    uint32_t val = 0;
    auto r = std::from_chars(s.c_str(), s.c_str() + s.size(), val, 10);
    if (r.ec != std::errc{} || r.ptr != s.c_str() + s.size()) return false;
    out = val;
    return true;
}

size_t findAmmoIndex(std::string_view key) {
    std::string norm = lower(trim(key));
    for (char& c : norm) {
        if (c == ' ' || c == '-') c = '_';
    }
    for (size_t i = 0; i < AmmoCount; ++i) {
        if (norm == KnownAmmoTable[i].name) return i;
    }
    return AmmoCount;
}

std::string defaultConfigPath() {
#ifdef _WIN32
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&defaultConfigPath), &self) && self) {
        char path[MAX_PATH]{};
        DWORD len = GetModuleFileNameA(self, path, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::string full(path, len);
            auto slash = full.find_last_of("\\/");
            if (slash != std::string::npos) {
                return full.substr(0, slash + 1) + "vi-ammo-capacity.ini";
            }
        }
    }
#endif
    return "plugins\\vi-ammo-capacity.ini";
}

bool loadConfig(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) return false;

    cfgEnabled.store(true, std::memory_order_relaxed);
    cfgPatchContainers = true;
    cfgMaxCap = 9999;
    for (size_t i = 0; i < AmmoCount; ++i) {
        entries[i] = AmmoEntry{KnownAmmoTable[i].hash, KnownAmmoTable[i].name, 0, 0, 0, 0, false};
    }

    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        auto comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.resize(comment);
        std::string t = trim(line);
        if (t.empty()) continue;
        if (t.front() == '[' && t.back() == ']') {
            section = lower(trim(std::string_view(t).substr(1, t.size() - 2)));
            continue;
        }
        auto eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(std::string_view(t).substr(0, eq));
        std::string val = trim(std::string_view(t).substr(eq + 1));
        if (section == "general") {
            const std::string lk = lower(key);
            if (lk == "enabled") {
                bool enabled = true;
                if (parseBool(val, enabled)) {
                    cfgEnabled.store(enabled, std::memory_order_relaxed);
                } else {
                    host.log(VISE_LOG_WARN, "vi-ammo-capacity: invalid boolean for 'enabled' ('" + val + "')");
                }
            } else if (lk == "patch_containers") {
                if (!parseBool(val, cfgPatchContainers)) {
                    host.log(VISE_LOG_WARN, "vi-ammo-capacity: invalid boolean for 'patch_containers' ('" + val + "')");
                }
            } else if (lk == "max_cap") {
                uint32_t m = 0;
                if (parseUInt(val, m) && m >= 1 && m <= 65535) {
                    cfgMaxCap = m;
                } else {
                    host.log(VISE_LOG_WARN, "vi-ammo-capacity: invalid max_cap '" + val + "' (expected 1..65535); keeping " + std::to_string(cfgMaxCap));
                }
            } else {
                host.log(VISE_LOG_WARN, "vi-ammo-capacity: unknown [general] setting '" + key + "' ignored");
            }
        } else if (section == "ammo") {
            const size_t idx = findAmmoIndex(key);
            uint32_t cap = 0;
            if (idx >= AmmoCount) {
                host.log(VISE_LOG_WARN, "vi-ammo-capacity: unknown [ammo] key '" + key + "' ignored");
            } else if (!parseUInt(val, cap)) {
                host.log(VISE_LOG_WARN, "vi-ammo-capacity: invalid ammo cap for '" + key + "': '" + val + "' (expected 0 or a positive integer)");
            } else {
                entries[idx].cap = cap; // 0 = game default (no override)
            }
        }
    }

    if (in.bad()) return false;
    for (auto& e : entries) {
        if (e.cap > cfgMaxCap) {
            host.log(VISE_LOG_WARN, std::string("vi-ammo-capacity: '") + e.name + "' cap " + std::to_string(e.cap) +
                     " clamped to max_cap " + std::to_string(cfgMaxCap));
            e.cap = cfgMaxCap;
        }
    }
    return true;
}

ConfigLoad loadOrCreateConfig(const std::filesystem::path& path) {
    if (loadConfig(path)) return ConfigLoad::Loaded;
    switch (createDefaultConfig(path)) {
    case ConfigCreation::Created:
        return loadConfig(path) ? ConfigLoad::Created : ConfigLoad::Failed;
    case ConfigCreation::Exists:
        // Another process may have just created it. Never overwrite it.
        return loadConfig(path) ? ConfigLoad::Loaded : ConfigLoad::Failed;
    default:
        return ConfigLoad::Failed;
    }
}

struct ConfigUpdates {
    std::optional<bool> enabled;
    std::array<std::optional<uint32_t>, AmmoCount> caps{};

    bool empty() const noexcept {
        if (enabled) return false;
        for (const auto& c : caps) {
            if (c) return false;
        }
        return true;
    }
    void merge(const ConfigUpdates& newer) noexcept {
        if (newer.enabled) enabled = newer.enabled;
        for (size_t i = 0; i < AmmoCount; ++i) {
            if (newer.caps[i]) caps[i] = newer.caps[i];
        }
    }
};

std::string updateIniLineValue(std::string_view line, std::string_view newValue) {
    // Preserve indentation, key spelling, separator spacing, and trailing comment.
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) return std::string(line);
    size_t valStart = eq + 1;
    while (valStart < line.size() && (line[valStart] == ' ' || line[valStart] == '\t')) ++valStart;
    size_t valEnd = line.find_first_of(";#", valStart);
    if (valEnd == std::string_view::npos) valEnd = line.size();
    while (valEnd > valStart && (line[valEnd - 1] == ' ' || line[valEnd - 1] == '\t')) --valEnd;
    std::string out;
    out.reserve(line.size() + newValue.size());
    out.append(line.substr(0, valStart));
    out.append(newValue);
    out.append(line.substr(valEnd));
    return out;
}

std::string updateConfigText(std::string_view existing, const ConfigUpdates& updates) {
    const std::string_view nl = existing.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < existing.size()) {
        const size_t end = existing.find('\n', pos);
        if (end == std::string_view::npos) {
            lines.emplace_back(existing.substr(pos));
            break;
        }
        std::string_view line = existing.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lines.emplace_back(line);
        pos = end + 1;
    }

    bool wroteEnabled = !updates.enabled.has_value();
    std::array<bool, AmmoCount> wroteCap{};
    for (size_t i = 0; i < AmmoCount; ++i) wroteCap[i] = !updates.caps[i].has_value();

    std::string section;
    size_t lastGeneralLine = std::string::npos;
    size_t lastAmmoLine = std::string::npos;
    size_t generalHeaderLine = std::string::npos;
    size_t ammoHeaderLine = std::string::npos;

    for (size_t idx = 0; idx < lines.size(); ++idx) {
        std::string& line = lines[idx];
        std::string_view code = line;
        const size_t comment = code.find_first_of(";#");
        if (comment != std::string_view::npos) code = code.substr(0, comment);
        const std::string t = trim(code);
        if (t.empty()) continue;

        if (t.front() == '[' && t.back() == ']') {
            section = lower(trim(std::string_view(t).substr(1, t.size() - 2)));
            if (section == "general") generalHeaderLine = idx;
            else if (section == "ammo") ammoHeaderLine = idx;
            continue;
        }
        if (section == "general") lastGeneralLine = idx;
        else if (section == "ammo") lastAmmoLine = idx;

        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(std::string_view(t).substr(0, eq));
        if (section == "general" && updates.enabled && lower(key) == "enabled") {
            line = updateIniLineValue(line, *updates.enabled ? "true" : "false");
            wroteEnabled = true;
        } else if (section == "ammo") {
            const size_t ai = findAmmoIndex(key);
            if (ai < AmmoCount && updates.caps[ai]) {
                line = updateIniLineValue(line, std::to_string(*updates.caps[ai]));
                wroteCap[ai] = true;
            }
        }
    }

    // Collect missing ammo keys and missing enabled key.
    std::vector<std::string> missingAmmo;
    for (size_t i = 0; i < AmmoCount; ++i) {
        if (!wroteCap[i]) {
            missingAmmo.push_back(std::string(KnownAmmoTable[i].name) + " = " + std::to_string(*updates.caps[i]));
        }
    }

    auto insertAfter = [&](size_t at, const std::vector<std::string>& extra) {
        if (extra.empty()) return;
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at + 1), extra.begin(), extra.end());
    };

    // Insert into ammo first if ammo appears after general so general indices stay valid.
    const bool ammoAfterGeneral = (ammoHeaderLine != std::string::npos && generalHeaderLine != std::string::npos &&
                                   ammoHeaderLine > generalHeaderLine);
    auto appendGeneral = [&]() {
        if (wroteEnabled) return;
        const std::string entry = std::string("enabled = ") + (*updates.enabled ? "true" : "false");
        if (generalHeaderLine != std::string::npos) {
            const size_t at = lastGeneralLine != std::string::npos ? lastGeneralLine : generalHeaderLine;
            insertAfter(at, {entry});
            if (ammoHeaderLine != std::string::npos && ammoHeaderLine > at) ++ammoHeaderLine;
            if (lastAmmoLine != std::string::npos && lastAmmoLine > at) ++lastAmmoLine;
        } else {
            if (!lines.empty() && !lines.back().empty()) lines.emplace_back();
            lines.emplace_back("[general]");
            lines.push_back(entry);
        }
    };
    auto appendAmmo = [&]() {
        if (missingAmmo.empty()) return;
        if (ammoHeaderLine != std::string::npos) {
            const size_t at = lastAmmoLine != std::string::npos ? lastAmmoLine : ammoHeaderLine;
            insertAfter(at, missingAmmo);
            if (generalHeaderLine != std::string::npos && generalHeaderLine > at) generalHeaderLine += missingAmmo.size();
            if (lastGeneralLine != std::string::npos && lastGeneralLine > at) lastGeneralLine += missingAmmo.size();
        } else {
            if (!lines.empty() && !lines.back().empty()) lines.emplace_back();
            lines.emplace_back("[ammo]");
            lines.insert(lines.end(), missingAmmo.begin(), missingAmmo.end());
        }
    };

    if (ammoAfterGeneral) {
        appendAmmo();
        appendGeneral();
    } else {
        appendGeneral();
        appendAmmo();
    }

    const bool trailingNewline = !existing.empty() && existing.back() == '\n';
    std::string out;
    out.reserve(existing.size() + 256);
    for (size_t i = 0; i < lines.size(); ++i) {
        out.append(lines[i]);
        if (i + 1 < lines.size() || trailingNewline) out.append(nl);
    }
    return out;
}

bool writeFileAtomic(const std::filesystem::path& path, std::string_view content) {
    const std::filesystem::path tmp = path.parent_path() / (path.filename().string() + ".tmp");
#ifdef _WIN32
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const DWORD size = static_cast<DWORD>(content.size());
    const bool ok = (size == 0 || (WriteFile(file, content.data(), size, &written, nullptr) && written == size)) &&
                    FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
#else
    std::FILE* file = std::fopen(tmp.c_str(), "wb");
    if (!file) return false;
    const bool ok = (content.empty() || std::fwrite(content.data(), 1, content.size(), file) == content.size()) &&
                    std::fclose(file) == 0;
    if (!ok) {
        std::remove(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
#endif
}

bool saveConfigUpdates(const std::filesystem::path& path, const ConfigUpdates& updates) {
    if (updates.empty()) return true;
    std::string existing;
    {
        std::ifstream in(path, std::ios::binary);
        if (in.is_open()) {
            existing.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (in.bad()) return false;
        }
    }
    const std::string updated = updateConfigText(existing, updates);
    return writeFileAtomic(path, updated);
}

// ---- Memory helpers (GTA VI 1.0.2.1) ----
#ifdef _WIN32
template<class T>
bool readField(uintptr_t address, T& value) {
    if (address < 0x10000 || address > 0x00007FFFFFFEFFFFULL) return false;
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
                EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool swapCount(uintptr_t at, uint64_t from, uint64_t to) {
    if (at < 0x10000 || at > 0x00007FFFFFFEFFFFULL || at % 8) return false;
    __try {
        return InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(at),
                                              LONG64(to), LONG64(from)) == LONG64(from);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
                EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

struct Cell {
    uintptr_t address = 0;
    uint64_t value = 0;
};

struct ContainerTable {
    uintptr_t manager = 0;
    uintptr_t rows = 0;
    uint16_t count = 0;

    bool valid() const { return manager && rows && count; }
    bool operator==(const ContainerTable& o) const {
        return manager == o.manager && rows == o.rows && count == o.count;
    }
};

ContainerTable readContainerTable() {
    ContainerTable t{};
    if (!readField(gameBase + 0xABB75A0, t.manager) || !t.manager ||
        !readField(t.manager + 0x58, t.rows) || !t.rows ||
        !readField(t.manager + 0x60, t.count) || !t.count) return {};
    return t;
}

Cell findContainer(const ContainerTable& tbl, uint32_t hash) {
    if (!hash || !tbl.valid()) return {};
    size_t lo = 0, hi = tbl.count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        uintptr_t row = tbl.rows + mid * 0x68;
        uint32_t key{}, id{}, cls{};
        if (!readField(row, key)) return {};
        if (key < hash) { lo = mid + 1; continue; }
        if (key > hash) { hi = mid; continue; }
        uintptr_t rowEntries{};
        uint16_t count{};
        if (!readField(row + 0x10, id) || id != hash ||
            !readField(row + 0x18, cls) || cls != 0x125B4637 ||
            !readField(row + 0x48, rowEntries) || !rowEntries || rowEntries % 8 ||
            !readField(row + 0x50, count) || !count || count > 128) return {};
        Cell found;
        for (size_t j = 0; j < count; ++j) {
            uintptr_t at = rowEntries + j * 16;
            uint32_t slot{};
            if (!readField(at + 8, slot)) return {};
            if (slot != 0xB0117842) continue;
            if (found.address || !readField(at, found.value)) return {};
            found.address = at;
        }
        return found;
    }
    return {};
}

Cell findContainer(uint32_t hash) {
    return findContainer(readContainerTable(), hash);
}

bool patchEntryContainer(const ContainerTable& tbl, AmmoEntry& e, bool isReapply, bool& didSwap) {
    didSwap = false;
    const Cell cell = findContainer(tbl, e.hash);
    if (!cell.address || cell.value == 0) return false;

    const bool wasNew = !e.hasContainer;
    if (wasNew) {
        e.stock = cell.value;
    }
    e.container = cell.address;
    e.applied = cell.value;
    e.hasContainer = true;

    if (cell.value <= cfgMaxCap && e.cap != cell.value) {
        if (swapCount(e.container, cell.value, e.cap)) {
            e.applied = e.cap;
            didSwap = true;
            char line[192];
            std::snprintf(line, sizeof(line),
                          "vi-ammo-capacity: %s0x%08X (%s) %llu -> %u (container+hook)",
                          isReapply ? "re-applied " : "",
                          e.hash, e.name,
                          static_cast<unsigned long long>(cell.value), e.cap);
            host.log(VISE_LOG_INFO, line);
        }
    }
    return true;
}

bool ensureContainers(const ContainerTable& tbl, bool isReapply, bool tableChanged, bool& anySwapped) {
    bool stillPending = false;
    anySwapped = false;
    for (auto& e : entries) {
        if (e.cap == 0) continue;
        if (!isReapply && e.hasContainer) continue;
        if (e.hasContainer && isReapply && !tableChanged) {
            uint64_t cur = 0;
            if (readField(e.container, cur) && cur == e.applied) continue;
        }
        bool didSwap = false;
        if (patchEntryContainer(tbl, e, isReapply && e.hasContainer, didSwap)) {
            if (didSwap) anySwapped = true;
        } else if (!e.hasContainer) {
            stillPending = true;
        }
    }
    return stillPending;
}

void publishHookTargets() {
    // Caller holds patchMutex (or runs before the hooks are installed).
    const bool on = cfgEnabled.load(std::memory_order_relaxed);
    for (size_t i = 0; i < AmmoCount; ++i) {
        hookTargets[i].store(on ? entries[i].cap : 0, std::memory_order_release);
    }
}

size_t overrideCount() {
    size_t n = 0;
    for (const auto& e : entries) {
        if (e.cap > 0) ++n;
    }
    return n;
}

bool applyStartup() {
    publishHookTargets();
    bool anyPatched = false;
    const bool anyPending = cfgPatchContainers && cfgEnabled.load(std::memory_order_relaxed) &&
                            ensureContainers(readContainerTable(), false, true, anyPatched);

    char summary[192];
    std::snprintf(summary, sizeof(summary),
                  "vi-ammo-capacity: active on %zu/%zu ammo types (enabled=%s, patch_containers=%s)",
                  overrideCount(), AmmoCount, cfgEnabled.load() ? "on" : "off", cfgPatchContainers ? "on" : "off");
    host.log(VISE_LOG_INFO, summary);
    return anyPending;
}

void restoreEntry(const ContainerTable& tbl, AmmoEntry& e) {
    if (!e.hasContainer || !e.container || e.applied == e.stock) return;
    // Re-verify the container pointer is still live before restoring (guards against table rebuilds).
    const Cell cur = findContainer(tbl, e.hash);
    if (cur.address != e.container) return;
    if (swapCount(e.container, e.applied, e.stock)) {
        e.applied = e.stock;
    }
}

void restoreAll() {
    const ContainerTable tbl = readContainerTable();
    for (auto& e : entries) restoreEntry(tbl, e);
}

#if VI_AMMO_DIAG
void dumpWeaponAmmoPool() {
    uintptr_t manager{}, heap{}, tablePtr{};
    uint32_t n{};
    if (!readField(gameBase + 0xA922FC0, manager) || !manager ||
        !readField(gameBase + 0xAB83EC0, heap) || !heap ||
        !readField(manager + 0x14, n) || !n || n > 20000 ||
        !readField(manager + 0x18, tablePtr) || !tablePtr) {
        return;
    }
    diagDumpedPool = true;

    std::array<uint32_t, DiagSize> seenHashes{};
    size_t seenCount = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t offset{}, group{}, kind{};
        uintptr_t info{}, spec{}, ammo{};
        if (!readField(tablePtr + 4 * i, offset) || !offset ||
            !readField(heap + offset + 0x28, info) || !info ||
            !readField(info + 0x10, spec) || !spec ||
            !readField(spec + 0x2C, group) ||
            !readField(info + 0xF0, ammo) || !ammo ||
            !readField(ammo + 0x18, kind) || !kind) continue;
        if (isKnownAmmo(kind)) continue;
        bool dup = false;
        for (size_t j = 0; j < seenCount; ++j) {
            if (seenHashes[j] == kind) { dup = true; break; }
        }
        if (dup) continue;
        if (seenCount < DiagSize) seenHashes[seenCount++] = kind;

        const Cell cell = findContainer(kind);
        char line[128];
        std::snprintf(line, sizeof(line),
                      "vi-ammo-capacity [diag] pool: 0x%08X  group=0x%08X  stock=%llu",
                      kind, group, static_cast<unsigned long long>(cell.value));
        host.log(VISE_LOG_INFO, line);
    }
}

void VISE_CALL onDiagTick(void*, double) {
    if (!diagDumpedPool) {
        dumpWeaponAmmoPool();
    }
    for (auto& s : diagSeen) {
        uint8_t expected = 0;
        if (!s.logged.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) continue;
        const uint32_t hash = s.hash.load(std::memory_order_relaxed);
        const int64_t base = s.base.load(std::memory_order_relaxed);
        if (!hash) continue;
        char line[96];
        std::snprintf(line, sizeof(line), "vi-ammo-capacity [diag]: 0x%08X  stock=%lld",
                      hash, static_cast<long long>(base));
        host.log(VISE_LOG_INFO, line);
    }
}
#endif
#endif

// ---- Background INI writer (lazy: only started when the player changes a setting in-game) ----
std::mutex saveMutex;
std::condition_variable saveCv;
ConfigUpdates pendingSave{};
bool stopSaver = false;
std::thread saverThread;

void runSaver() {
    for (;;) {
        ConfigUpdates batch;
        {
            std::unique_lock<std::mutex> lock(saveMutex);
            saveCv.wait(lock, [] { return stopSaver || !pendingSave.empty(); });
            if (pendingSave.empty() && stopSaver) return;
            batch = pendingSave;
            pendingSave = {};
        }
        if (!cfgFile.empty() && !saveConfigUpdates(cfgFile, batch)) {
            host.log(VISE_LOG_WARN, "vi-ammo-capacity: failed to save in-game settings to " + cfgFile.string());
        }
    }
}

void enqueueSave(const ConfigUpdates& updates) {
    if (updates.empty()) return;
    {
        std::lock_guard<std::mutex> lock(saveMutex);
        pendingSave.merge(updates);
        if (!saverThread.joinable() && !stopSaver) {
            saverThread = std::thread(runSaver);
        }
    }
    saveCv.notify_one();
}

void stopSaveWorker() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(saveMutex);
        stopSaver = true;
        toJoin = std::move(saverThread);
    }
    saveCv.notify_all();
    if (toJoin.joinable()) toJoin.join();
}

// ---- Runtime updates from native in-game settings ----
void applyMenuEdits(const vi_ammo::MenuEdits& edits) {
    ConfigUpdates updates;
    {
        std::lock_guard<std::mutex> lock(patchMutex);
        const bool wasEnabled = cfgEnabled.load(std::memory_order_relaxed);
        bool enabledChanged = false;
        if (edits.enabled && *edits.enabled != wasEnabled) {
            cfgEnabled.store(*edits.enabled, std::memory_order_relaxed);
            updates.enabled = *edits.enabled;
            enabledChanged = true;
        }
        std::array<bool, AmmoCount> capChanged{};
        for (size_t i = 0; i < AmmoCount; ++i) {
            if (!edits.caps[i]) continue;
            const uint32_t clamped = std::min(*edits.caps[i], cfgMaxCap);
            if (clamped != entries[i].cap) {
                entries[i].cap = clamped;
                updates.caps[i] = clamped;
                capChanged[i] = true;
            }
        }
        if (updates.empty()) return;

        publishHookTargets();

#ifdef _WIN32
        if (cfgPatchContainers && gameBase) {
            const ContainerTable tbl = readContainerTable();
            if (!cfgEnabled.load(std::memory_order_relaxed)) {
                restoreAll();
            } else if (tbl.valid()) {
                for (size_t i = 0; i < AmmoCount; ++i) {
                    if (!enabledChanged && !capChanged[i]) continue;
                    if (entries[i].cap == 0) {
                        restoreEntry(tbl, entries[i]);
                    } else {
                        bool didSwap = false;
                        patchEntryContainer(tbl, entries[i], true, didSwap);
                    }
                }
            }
        }
#endif
    }

    char line[128];
    std::snprintf(line, sizeof(line),
                  "vi-ammo-capacity: applied in-game settings (enabled=%s, overrides=%zu/%zu)",
                  cfgEnabled.load(std::memory_order_relaxed) ? "on" : "off",
                  overrideCount(), AmmoCount);
    host.log(VISE_LOG_INFO, line);
    enqueueSave(updates);
}

class AmmoMenuBackend final : public vi_ammo::MenuBackend {
public:
    vi_ammo::MenuState snapshot() override {
        vi_ammo::MenuState s;
        std::lock_guard<std::mutex> lock(patchMutex);
        s.enabled = cfgEnabled.load(std::memory_order_relaxed);
        s.maxCap = cfgMaxCap;
        s.count = AmmoCount;
        for (size_t i = 0; i < AmmoCount; ++i) {
            s.ammo[i] = vi_ammo::MenuAmmo{
                KnownAmmoTable[i].label,
                KnownAmmoTable[i].group,
                entries[i].cap,
                entries[i].hasContainer ? static_cast<uint32_t>(std::min<uint64_t>(entries[i].stock, UINT32_MAX)) : 0u,
                KnownAmmoTable[i].step,
            };
        }
        return s;
    }

    void submit(const vi_ammo::MenuEdits& edits) override {
        applyMenuEdits(edits);
    }

    void log(vise_log_level_t level, const char* message) override {
        host.log(level, message);
    }
};

AmmoMenuBackend menuBackend;

// ---- Catalog activation hook (GTA VI 1.0.2.1: FUN_1458a5eb0, called by SetCatalog 0x58A5DF0) ----
// Re-applies container caps synchronously before save deserialization finishes.
// Does not touch SetCatalog (0x58A5DF0) itself, avoiding conflicts with WardrobeStudioArchives.dll.
#ifdef _WIN32
using CatalogActivated = void(uintptr_t, uintptr_t, uintptr_t);
CatalogActivated* originalCatalogActivated = nullptr;

void onCatalogActivated(uintptr_t slot, uintptr_t load, uintptr_t oldCatalog) {
    originalCatalogActivated(slot, load, oldCatalog);
    if (!active.load(std::memory_order_acquire) || !cfgPatchContainers) return;
    if (!cfgEnabled.load(std::memory_order_acquire)) return;
    const ContainerTable tbl = readContainerTable();
    if (!tbl.valid()) return;
    bool anySwapped = false;
    std::lock_guard<std::mutex> lock(patchMutex);
    if (!cfgEnabled.load(std::memory_order_relaxed)) return;
    ensureContainers(tbl, true, true, anySwapped);
}
#endif

// ---- Capacity hook ----
using Limit = int64_t(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
Limit* original = nullptr;

int64_t capacity(uintptr_t owner, uintptr_t item, uintptr_t c, uintptr_t d) {
    const int64_t base = original(owner, item, c, d);
    if (base <= 0 || !active.load(std::memory_order_acquire) || !cfgEnabled.load(std::memory_order_acquire))
        return base;
    const uint32_t hash = static_cast<uint32_t>(item);
#if VI_AMMO_DIAG
    recordUnknown(hash, base);
#endif
    for (size_t i = 0; i < AmmoCount; ++i) {
        if (AmmoHashes[i] == hash) {
            const uint32_t target = hookTargets[i].load(std::memory_order_acquire);
            return target ? static_cast<int64_t>(target) : base;
        }
    }
    return base;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* api, vise_plugin_info_v1* info) {
    host = vise::Host(api);
    if (auto st = host.check(); st != VISE_OK) return st;
    if (!host.has_hooks()) return VISE_ERR_NOT_SUPPORTED;
    vise_target_image_info_v1 image{};
    if (host.target_image(&image) != VISE_OK || vise::view(image.build) != "1.0.2.1")
        return VISE_ERR_NOT_SUPPORTED;
    gameBase = image.base_address;
    if (auto st = vise::fill_info(info, "vi-ammo-capacity", PluginVersion, "Nereziel"); st != VISE_OK) return st;

    const std::string cfgPath = defaultConfigPath();
    cfgFile = cfgPath;
    const auto config = loadOrCreateConfig(cfgPath);
    if (config == ConfigLoad::Failed) {
        host.log(VISE_LOG_INFO, ("vi-ammo-capacity: cannot read or create config at " + cfgPath + ", nothing to override").c_str());
        return VISE_OK;
    }
    if (config == ConfigLoad::Created) {
        host.log(VISE_LOG_INFO, ("vi-ammo-capacity: created default config at " + cfgPath).c_str());
    }
    host.log(VISE_LOG_INFO, ("vi-ammo-capacity: loaded config from " + cfgPath).c_str());

    if (!cfgEnabled.load(std::memory_order_relaxed) || overrideCount() == 0) {
        host.log(VISE_LOG_INFO, "vi-ammo-capacity: disabled or no overrides configured (can still be changed in-game)");
    }

    constexpr uint8_t expected[] = {0x56, 0x57, 0x48, 0x81, 0xec, 0x98, 0, 0, 0};
    if (auto st = host.register_hook(0x149E500, &capacity, &original, &hook, expected); st != VISE_OK)
        return st;

#ifdef _WIN32
    bool initialPending = applyStartup();
    active.store(true, std::memory_order_release);

    if (cfgPatchContainers) {
        constexpr uint8_t catalogExpected[] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28};
        if (host.register_hook(0x58A5EB0, &onCatalogActivated, &originalCatalogActivated, &catalogHook, catalogExpected) == VISE_OK) {
            host.log(VISE_LOG_INFO, "vi-ammo-capacity: catalog activation hook active (0x58A5EB0)");
        } else {
            host.log(VISE_LOG_WARN, "vi-ammo-capacity: catalog hook unavailable; relying on watcher fallback");
            stopWatcher.store(false, std::memory_order_release);
            earlyWatcher = std::thread([initialPending]() {
                bool pending = initialPending;
                ContainerTable lastTbl = readContainerTable();
                bool loggedInitialDone = !initialPending;
                while (!stopWatcher.load(std::memory_order_acquire)) {
                    if (pending) {
                        Sleep(5);
                    } else {
                        for (int i = 0; i < 10 && !stopWatcher.load(std::memory_order_acquire); ++i) {
                            Sleep(100);
                        }
                    }
                    if (stopWatcher.load(std::memory_order_acquire)) break;
                    if (!cfgEnabled.load(std::memory_order_acquire)) continue;

                    const ContainerTable tbl = readContainerTable();
                    if (!tbl.valid()) continue;

                    const bool tableChanged = !(tbl == lastTbl);
                    bool anySwapped = false;
                    {
                        std::lock_guard<std::mutex> lock(patchMutex);
                        if (!cfgEnabled.load(std::memory_order_relaxed)) continue;
                        if (pending) {
                            pending = ensureContainers(tbl, false, tableChanged, anySwapped);
                            if (!pending && !loggedInitialDone) {
                                loggedInitialDone = true;
                                host.log(VISE_LOG_INFO, "vi-ammo-capacity: all pending ammo containers patched");
                            }
                        } else {
                            ensureContainers(tbl, true, tableChanged, anySwapped);
                        }
                    }
                    if (tableChanged) lastTbl = tbl;
                }
            });
        }
    }
#if VI_AMMO_DIAG
    host.register_tick(&onDiagTick, nullptr, &diagTick);
    host.log(VISE_LOG_INFO, "vi-ammo-capacity [diag]: unknown ammo hash logging enabled");
#endif
#endif

    {
        std::lock_guard<std::mutex> lock(saveMutex);
        stopSaver = false;
    }
    vi_ammo::startNativeSettings(host, menuBackend);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1*) {
    vi_ammo::stopNativeSettings(host);
    active.store(false, std::memory_order_release);
    stopWatcher.store(true, std::memory_order_release);
    if (earlyWatcher.joinable()) {
        earlyWatcher.join();
    }
    stopSaveWorker();
#if VI_AMMO_DIAG
    if (diagTick.id != 0) {
        host.unregister_tick(diagTick);
        diagTick = {};
    }
#endif
    if (catalogHook.id != 0) {
        host.unregister_hook(catalogHook);
        catalogHook = {};
    }
    if (hook.id != 0) {
        host.unregister_hook(hook);
        hook = {};
    }
#ifdef _WIN32
    {
        std::lock_guard<std::mutex> lock(patchMutex);
        restoreAll();
    }
#endif
}
