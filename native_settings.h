// vi-ammo-capacity: native in-game settings page (Pause -> VISE Plugins -> VI Ammo Capacity).
// UI only. Uses the official VISE native Settings page API (VISE 1.2.5+, Game UI table v1;
// uses on_settings_page_closed when available on 1.2.6+ for zero-tick cleanup). It reads values
// from and submits edits to a MenuBackend and knows nothing about hooks, game memory or the INI file.
#pragma once

#include <vise.hpp>
#include <vise/game_ui.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace vi_ammo {

constexpr size_t MaxMenuAmmo = 32;

struct MenuAmmo {
    const char* label = nullptr; // Display name, e.g. "Pistol"
    const char* group = nullptr; // Section heading, e.g. "Handguns"
    uint32_t cap = 0;            // Configured limit; 0 = game default (no override)
    uint32_t stock = 0;          // Game default limit if known, otherwise 0
    uint32_t step = 1;           // Slider step
};

struct MenuState {
    bool enabled = true;
    uint32_t maxCap = 9999;
    size_t count = 0;
    std::array<MenuAmmo, MaxMenuAmmo> ammo{};
};

// Only the values the player actually changed; 0 in caps means "restore the game default".
struct MenuEdits {
    std::optional<bool> enabled;
    std::array<std::optional<uint32_t>, MaxMenuAmmo> caps{};

    [[nodiscard]] bool empty() const noexcept;
    void merge(const MenuEdits& newer) noexcept; // Newer values win per key.
};

// Implemented by the core. All members must be thread-safe; snapshot and submit are called on
// the game UI path while the game is paused, so they must stay short and never block on I/O.
class MenuBackend {
public:
    virtual MenuState snapshot() = 0;
    virtual void submit(const MenuEdits& edits) = 0;
    virtual void log(vise_log_level_t level, const char* message) = 0;

protected:
    ~MenuBackend() = default;
};

// Snaps like the VISE integer slider so an untouched row never produces an edit.
int32_t snapToStep(int32_t value, int32_t lo, int32_t hi, int32_t step) noexcept;

// One settings page per visit: built on selection, read once and destroyed on close.
class NativeSettingsMenu {
public:
    static constexpr const char* Title = "VI Ammo Capacity";

    [[nodiscard]] static bool supported(const vise_gameui_api_v1& ui) noexcept;
    [[nodiscard]] static bool supportsClose(const vise_gameui_api_v1& ui) noexcept;
    bool bind(const vise_gameui_api_v1& ui, MenuBackend& backend) noexcept;
    [[nodiscard]] bool hasCloseCallback() const noexcept { return hasClose_; }
    int32_t select() noexcept;                 // Pause entry selection (UI path)
    void closed(uint32_t pageId) noexcept;     // Page close callback (UI path, VISE 1.2.6+)
    void tick(const vise::Host& host) noexcept; // Resume-collect fallback (VISE 1.2.5)
    bool stop() noexcept;                      // Drains callbacks and releases the page
    [[nodiscard]] uint32_t page() noexcept;

private:
    bool build(const MenuState& state) noexcept;
    void collect() noexcept;
    void release() noexcept;
    bool resumed(const vise::Host& host) noexcept;
    void log(vise_log_level_t level, const char* message) noexcept;
    static void VISE_CALL onClosed(void* user, uint32_t pageId);

    vise_gameui_api_v1 ui_{};
    MenuBackend* backend_ = nullptr;
    std::mutex mutex_;
    std::atomic<bool> hasOpenPage_{false};
    uint32_t page_ = 0;
    uint32_t lastWatched_ = 0;
    uint32_t enabledRow_ = 0;
    int32_t enabledInitial_ = 1;
    size_t ammoCount_ = 0;
    std::array<uint32_t, MaxMenuAmmo> rows_{};
    std::array<int32_t, MaxMenuAmmo> initial_{};
    std::array<std::array<char, 192>, MaxMenuAmmo> help_{};
    std::optional<uint32_t> clockSample_;
    unsigned missingClock_ = 0;
    bool hasClose_ = false;
    bool watching_ = false;
    bool opening_ = false;
    bool stopping_ = false;
};

// Plugin wiring: registers the pause entry once (retrying from a dormant script tick only if the
// Game UI table is not published yet). No ticks, polls or threads run while the menu is closed.
vise_status_t startNativeSettings(const vise::Host& host, MenuBackend& backend) noexcept;
void stopNativeSettings(const vise::Host& host) noexcept;

} // namespace vi_ammo
