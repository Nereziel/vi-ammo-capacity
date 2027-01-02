// vi-ammo-capacity: native in-game settings page. See native_settings.h.
#include "native_settings.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace vi_ammo {

bool MenuEdits::empty() const noexcept {
    if (enabled) return false;
    for (const auto& cap : caps) {
        if (cap) return false;
    }
    return true;
}

void MenuEdits::merge(const MenuEdits& newer) noexcept {
    if (newer.enabled) enabled = newer.enabled;
    for (size_t i = 0; i < MaxMenuAmmo; ++i) {
        if (newer.caps[i]) caps[i] = newer.caps[i];
    }
}

int32_t snapToStep(int32_t value, int32_t lo, int32_t hi, int32_t step) noexcept {
    if (lo > hi) std::swap(lo, hi);
    const int64_t clamped = std::clamp<int64_t>(value, lo, hi);
    if (step <= 1) return static_cast<int32_t>(clamped);
    const int64_t offset = clamped - lo;
    const int64_t snapped = lo + ((offset + step / 2) / step) * step;
    return static_cast<int32_t>(std::clamp<int64_t>(snapped, lo, hi));
}

// MISC::GET_GAME_TIMER hash (used only on VISE 1.2.5 fallback when on_settings_page_closed is absent).
constexpr uint64_t NativeGetGameTimer = 0x582C0998B0981713ULL;

bool NativeSettingsMenu::supported(const vise_gameui_api_v1& ui) noexcept {
    // Core native Settings page surface available since VISE 1.2.0 / 1.2.5.
    return ui.version == VISE_GAMEUI_API_VERSION && ui.available && ui.ctx &&
           ui.size >= offsetof(vise_gameui_api_v1, settings_page_is_open) + sizeof(ui.settings_page_is_open) &&
           ui.settings_page_create && ui.settings_page_destroy && ui.settings_page_tab_add &&
           ui.settings_page_section_add && ui.settings_page_row_add && ui.settings_page_row_poll &&
           ui.settings_page_open && ui.settings_page_is_open;
}

bool NativeSettingsMenu::supportsClose(const vise_gameui_api_v1& ui) noexcept {
    // Added in VISE 1.2.6 for immediate zero-tick cleanup on page close.
    return ui.size >= offsetof(vise_gameui_api_v1, on_settings_page_closed) + sizeof(ui.on_settings_page_closed) &&
           ui.on_settings_page_closed;
}

bool NativeSettingsMenu::bind(const vise_gameui_api_v1& ui, MenuBackend& backend) noexcept {
    if (!supported(ui)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (page_ != 0) return false;
    ui_ = ui;
    hasClose_ = supportsClose(ui);
    watching_ = false;
    backend_ = &backend;
    stopping_ = false;
    return true;
}

uint32_t NativeSettingsMenu::page() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return page_;
}

void NativeSettingsMenu::log(vise_log_level_t level, const char* message) noexcept {
    if (backend_) backend_->log(level, message);
}

bool NativeSettingsMenu::build(const MenuState& state) noexcept {
    page_ = 0;
    enabledRow_ = 0;
    rows_ = {};
    ammoCount_ = std::min(state.count, MaxMenuAmmo);
    const int32_t maxCap = static_cast<int32_t>(std::clamp<uint32_t>(state.maxCap, 1, 65535));

    if (ui_.settings_page_create(ui_.ctx, Title, &page_) != VISE_OK) {
        page_ = 0;
        return false;
    }
    uint32_t tab = 0, section = 0;
    if (ui_.settings_page_tab_add(ui_.ctx, page_, "Ammo Capacity", &tab) != VISE_OK ||
        ui_.settings_page_section_add(ui_.ctx, tab, "General", &section) != VISE_OK)
        return false;

    vise_gameui_settings_row_desc_v1 d{};
    d.size = sizeof(d);
    d.kind = VISE_SETTINGS_ROW_BOOL;
    d.label = "Enabled";
    d.help = "Turns all ammo capacity overrides on or off. When off, every ammo type uses its game default limit.";
    d.int_value = state.enabled ? 1 : 0;
    d.int_default = 1;
    enabledInitial_ = d.int_value;
    if (ui_.settings_page_row_add(ui_.ctx, section, &d, &enabledRow_) != VISE_OK) return false;

    const char* group = nullptr;
    for (size_t i = 0; i < ammoCount_; ++i) {
        const MenuAmmo& a = state.ammo[i];
        if (!a.label) return false;
        const char* heading = a.group ? a.group : "Ammo";
        if (!group || std::strcmp(group, heading) != 0) {
            group = heading;
            if (ui_.settings_page_section_add(ui_.ctx, tab, heading, &section) != VISE_OK) return false;
        }
        auto& help = help_[i];
        if (a.stock) {
            std::snprintf(help.data(), help.size(),
                          "Maximum carried %s ammo. 0 uses the game default (%u). Restore Default resets it.",
                          a.label, a.stock);
        } else {
            std::snprintf(help.data(), help.size(),
                          "Maximum carried %s ammo. 0 uses the game default. Restore Default resets it.",
                          a.label);
        }
        const int32_t step = static_cast<int32_t>(std::clamp<uint32_t>(a.step, 1, 1000));
        d = {};
        d.size = sizeof(d);
        d.kind = VISE_SETTINGS_ROW_INT;
        d.label = a.label;
        d.help = help.data();
        d.int_min = 0;
        d.int_max = maxCap;
        d.int_step = step;
        d.int_default = 0; // Game default: no override.
        d.int_value = static_cast<int32_t>(std::min<uint32_t>(a.cap, static_cast<uint32_t>(maxCap)));
        initial_[i] = snapToStep(d.int_value, 0, maxCap, step);
        if (ui_.settings_page_row_add(ui_.ctx, section, &d, &rows_[i]) != VISE_OK) return false;
    }
    return true;
}

void NativeSettingsMenu::collect() noexcept {
    MenuEdits edits;
    size_t failed = 0;
    int32_t value = 0, changed = 0;
    if (enabledRow_) {
        if (ui_.settings_page_row_poll(ui_.ctx, enabledRow_, &value, nullptr, &changed) == VISE_OK) {
            if ((value != 0) != (enabledInitial_ != 0)) edits.enabled = value != 0;
        } else {
            ++failed;
        }
    }
    for (size_t i = 0; i < ammoCount_; ++i) {
        if (!rows_[i]) continue;
        if (ui_.settings_page_row_poll(ui_.ctx, rows_[i], &value, nullptr, &changed) != VISE_OK) {
            ++failed;
            continue;
        }
        // Compare with the snapshot rather than the consumed changed flag: this also ignores
        // edits the player undid and catches Restore Default / Restore All.
        if (value != initial_[i]) edits.caps[i] = static_cast<uint32_t>(std::max(value, 0));
    }
    if (failed) {
        char line[128];
        std::snprintf(line, sizeof(line), "vi-ammo-capacity: could not read %zu in-game setting row(s)", failed);
        log(VISE_LOG_WARN, line);
    }
    if (!edits.empty() && backend_) backend_->submit(edits);
}

void NativeSettingsMenu::release() noexcept {
    if (page_ && ui_.settings_page_destroy(ui_.ctx, page_) != VISE_OK) {
        log(VISE_LOG_WARN, "vi-ammo-capacity: failed to release the settings page");
    }
    page_ = 0;
    enabledRow_ = 0;
    rows_ = {};
    watching_ = false;
    clockSample_.reset();
    missingClock_ = 0;
    hasOpenPage_.store(false, std::memory_order_release);
}

bool NativeSettingsMenu::resumed(const vise::Host& host) noexcept {
    int32_t open = 0;
    if (ui_.settings_page_is_open(ui_.ctx, page_, &open) != VISE_OK || open) {
        clockSample_.reset();
        missingClock_ = 0;
        return false;
    }
    vise_native_ctx_v1 timer{};
    timer.size = sizeof(timer);
    if (host.invoke_native(NativeGetGameTimer, &timer) != VISE_OK || !timer.return_count) {
        clockSample_.reset();
        return ++missingClock_ >= 3;
    }
    missingClock_ = 0;
    const auto now = static_cast<uint32_t>(timer.returns[0]);
    if (!clockSample_) clockSample_ = now;
    return *clockSample_ != now;
}

void NativeSettingsMenu::tick(const vise::Host& host) noexcept {
    if (!hasOpenPage_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || opening_ || !page_ || watching_) return;
    if (resumed(host)) {
        collect();
        release();
    }
}

int32_t NativeSettingsMenu::select() noexcept {
    // Snapshot outside the menu lock: the backend takes its own locks.
    MenuBackend* backend = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (opening_ || stopping_ || !backend_) return 1;
        backend = backend_;
    }
    const MenuState state = backend->snapshot();

    std::unique_lock<std::mutex> lock(mutex_);
    if (opening_ || stopping_) return 1;
    // A page whose open request was accepted but never shown is reused as-is.
    const bool reuse = page_ != 0;
    if (!reuse) {
        if (!build(state)) {
            log(VISE_LOG_WARN, "vi-ammo-capacity: could not build the settings page");
            release();
            return 1;
        }
        const uint32_t id = page_;
        watching_ = false;
        if (hasClose_) {
            lock.unlock(); // Registration waits for in-flight close callbacks, which take this lock.
            const vise_status_t rc = ui_.on_settings_page_closed(ui_.ctx, id, &NativeSettingsMenu::onClosed, this);
            lock.lock();
            if (rc == VISE_OK) {
                watching_ = true;
                lastWatched_ = id;
            } else {
                log(VISE_LOG_WARN, "vi-ammo-capacity: close callback unavailable; falling back to resume poll");
            }
        }
        if (page_ != id || stopping_) return 1;
    }
    clockSample_.reset();
    missingClock_ = 0;
    opening_ = true;
    const uint32_t id = page_;
    lock.unlock(); // Opening can route UI events synchronously.
    const vise_status_t rc = ui_.settings_page_open(ui_.ctx, id);
    lock.lock();
    opening_ = false;
    if (rc != VISE_OK) {
        log(VISE_LOG_WARN, "vi-ammo-capacity: could not open the settings page");
        if (!reuse && page_ == id) release();
        return 1;
    }
    if (!watching_) hasOpenPage_.store(true, std::memory_order_release);
    return 1;
}

void NativeSettingsMenu::closed(uint32_t pageId) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || !page_ || pageId != page_) return;
    collect();
    release(); // Return the rows to the shared pool immediately.
}

void VISE_CALL NativeSettingsMenu::onClosed(void* user, uint32_t pageId) {
    static_cast<NativeSettingsMenu*>(user)->closed(pageId);
}

bool NativeSettingsMenu::stop() noexcept {
    uint32_t watched = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        watched = lastWatched_;
    }
    if (watched && hasClose_ && ui_.on_settings_page_closed) {
        // Waits for in-flight close callbacks, even when the page is already gone.
        ui_.on_settings_page_closed(ui_.ctx, watched, nullptr, nullptr);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    lastWatched_ = 0;
    release();
    backend_ = nullptr;
    return page_ == 0;
}

// ---- Plugin wiring ----
namespace {

enum class Attempt { Registered, Retry, Unsupported };

constexpr double RetrySeconds = 5.0;
constexpr unsigned MaxRetries = 36; // About three minutes.

vise::Host menuHost(nullptr);
MenuBackend* menuBackend = nullptr;
NativeSettingsMenu menu; // Static storage keeps the callback user pointer stable.
vise_handle_t pauseEntry{};
vise_handle_t retryTick{};
std::atomic<bool> settled{false};
double retryIn = RetrySeconds;
unsigned retries = 0;

int32_t VISE_CALL onSelect(void* user, vise_handle_t) {
    return static_cast<NativeSettingsMenu*>(user)->select();
}

void logUnsupported() {
    menuHost.log(VISE_LOG_WARN,
                 "vi-ammo-capacity: in-game settings need VISE 1.2.5 or newer with native Settings pages; "
                 "edit vi-ammo-capacity.ini instead");
}

void VISE_CALL onFallbackTick(void*, double) {
    menu.tick(menuHost);
}

Attempt tryRegister() {
#ifdef _WIN32
    using GetGameUi = int(VISE_CALL*)(void*, uint32_t);
    const HMODULE core = GetModuleHandleW(L"vise_core.dll");
    const auto get = core ? reinterpret_cast<GetGameUi>(reinterpret_cast<void*>(
                                GetProcAddress(core, "vise_core_get_gameui_api")))
                          : nullptr;
    if (!get) return Attempt::Unsupported;
    vise_gameui_api_v1 ui{};
    if (!get(&ui, sizeof(ui)) || !ui.available) return Attempt::Retry;
    if (!menuBackend || !menu.bind(ui, *menuBackend)) return Attempt::Unsupported;
    const vise_status_t rc = menuHost.register_pause_entry(NativeSettingsMenu::Title, &onSelect, nullptr,
                                                           &menu, &pauseEntry);
    if (rc != VISE_OK) {
        pauseEntry = {};
        char line[112];
        std::snprintf(line, sizeof(line), "vi-ammo-capacity: pause entry registration failed (status %d)",
                      static_cast<int>(rc));
        menuHost.log(VISE_LOG_WARN, line);
        return rc == VISE_ERR_NOT_SUPPORTED ? Attempt::Unsupported : Attempt::Retry;
    }
    if (!menu.hasCloseCallback() && retryTick.id == 0) {
        // VISE 1.2.5 lacks on_settings_page_closed; register a dormant resume-collect tick.
        if (menuHost.register_tick(&onFallbackTick, nullptr, &retryTick) != VISE_OK) {
            retryTick = {};
            menuHost.log(VISE_LOG_WARN, "vi-ammo-capacity: VISE 1.2.5 fallback tick unavailable");
        } else {
            menuHost.log(VISE_LOG_INFO, "vi-ammo-capacity: in-game settings using VISE 1.2.5 resume-collect mode");
        }
    }
    menuHost.log(VISE_LOG_INFO, "vi-ammo-capacity: in-game settings available under Pause > VISE Plugins > VI Ammo Capacity");
    return Attempt::Registered;
#else
    return Attempt::Unsupported;
#endif
}

void VISE_CALL onRetryTick(void*, double dt) {
    if (settled.load(std::memory_order_relaxed)) {
        // If registered on VISE 1.2.5 (no close callback), reuse this tick for resume collection.
        menu.tick(menuHost);
        return;
    }
    retryIn -= dt;
    if (retryIn > 0) return;
    retryIn = RetrySeconds;
    const Attempt result = tryRegister();
    if (result == Attempt::Retry && ++retries < MaxRetries) return;
    if (result != Attempt::Registered) logUnsupported();
    settled.store(true, std::memory_order_relaxed);
}

} // namespace

vise_status_t startNativeSettings(const vise::Host& host, MenuBackend& backend) noexcept {
    menuHost = host;
    menuBackend = &backend;
    settled.store(false, std::memory_order_relaxed);
    retryIn = RetrySeconds;
    retries = 0;
    if (!host.has_pause_menu()) {
        logUnsupported();
        return VISE_ERR_NOT_SUPPORTED;
    }
    switch (tryRegister()) {
    case Attempt::Registered:
        settled.store(true, std::memory_order_relaxed);
        return VISE_OK;
    case Attempt::Unsupported:
        logUnsupported();
        return VISE_ERR_NOT_SUPPORTED;
    case Attempt::Retry:
        break;
    }
    // The core publishes the Game UI table after some plugins load; retry briefly.
    const vise_status_t rc = host.register_tick(&onRetryTick, nullptr, &retryTick);
    if (rc != VISE_OK) {
        retryTick = {};
        logUnsupported();
    }
    return rc;
}

void stopNativeSettings(const vise::Host& host) noexcept {
    settled.store(true, std::memory_order_relaxed);
    if (retryTick.id != 0) {
        host.unregister_tick(retryTick);
        retryTick = {};
    }
    if (pauseEntry.id != 0) {
        host.unregister_pause_entry(pauseEntry);
        pauseEntry = {};
    }
    menu.stop();
    menuBackend = nullptr;
}

} // namespace vi_ammo
