#include "../native_settings.h"

#include <cassert>
#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct FakeRow {
    uint32_t kind = 0;
    std::string label;
    std::string help;
    int32_t intValue = 0;
    int32_t intMin = 0;
    int32_t intMax = 0;
    int32_t intStep = 1;
    int32_t intDefault = 0;
    int32_t changed = 0;
};

struct FakeGameUi {
    uint32_t nextPage = 1;
    uint32_t activePage = 0;
    bool openAccepted = true;
    bool pageOpen = false;
    int openCalls = 0;
    int destroyCalls = 0;
    int createCalls = 0;
    int pollCalls = 0;
    uint32_t lastTab = 0;
    uint32_t lastSection = 0;
    std::vector<std::string> sections;
    std::vector<FakeRow> rows;
    vise_gameui_settings_page_closed_fn closedCb = nullptr;
    void* closedUser = nullptr;
    uint32_t closedPage = 0;
    int unregCalls = 0;

    static FakeGameUi* self(void* ctx) { return static_cast<FakeGameUi*>(ctx); }

    vise_gameui_api_v1 api() {
        vise_gameui_api_v1 a{};
        a.size = sizeof(vise_gameui_api_v1);
        a.version = VISE_GAMEUI_API_VERSION;
        a.available = 1;
        a.ctx = this;
        a.settings_page_create = [](void* ctx, const char* title, uint32_t* out) -> vise_status_t {
            auto* f = self(ctx);
            assert(std::string(title) == "VI Ammo Capacity");
            ++f->createCalls;
            f->activePage = f->nextPage++;
            f->rows.clear();
            f->sections.clear();
            *out = f->activePage;
            return VISE_OK;
        };
        a.settings_page_destroy = [](void* ctx, uint32_t pageId) -> vise_status_t {
            auto* f = self(ctx);
            ++f->destroyCalls;
            if (f->activePage == pageId) f->activePage = 0;
            return VISE_OK;
        };
        a.settings_page_tab_add = [](void* ctx, uint32_t pageId, const char*, uint32_t* out) -> vise_status_t {
            auto* f = self(ctx);
            assert(pageId == f->activePage);
            *out = ++f->lastTab;
            return VISE_OK;
        };
        a.settings_page_section_add = [](void* ctx, uint32_t, const char* label, uint32_t* out) -> vise_status_t {
            auto* f = self(ctx);
            f->sections.emplace_back(label);
            *out = ++f->lastSection;
            return VISE_OK;
        };
        a.settings_page_row_add = [](void* ctx, uint32_t, const vise_gameui_settings_row_desc_v1* d, uint32_t* out) -> vise_status_t {
            auto* f = self(ctx);
            assert(d && d->size == sizeof(*d) && d->label);
            FakeRow r;
            r.kind = d->kind;
            r.label = d->label;
            r.help = d->help ? d->help : "";
            r.intValue = d->int_value;
            r.intMin = d->int_min;
            r.intMax = d->int_max;
            r.intStep = d->int_step;
            r.intDefault = d->int_default;
            f->rows.push_back(std::move(r));
            *out = static_cast<uint32_t>(f->rows.size()); // 1-based
            return VISE_OK;
        };
        a.settings_page_row_poll = [](void* ctx, uint32_t rowId, int32_t* outInt, float*, int32_t* outChanged) -> vise_status_t {
            auto* f = self(ctx);
            ++f->pollCalls;
            if (rowId == 0 || rowId > f->rows.size()) return VISE_ERR_NOT_FOUND;
            auto& r = f->rows[rowId - 1];
            if (outInt) *outInt = r.intValue;
            if (outChanged) *outChanged = r.changed;
            r.changed = 0;
            return VISE_OK;
        };
        a.settings_page_open = [](void* ctx, uint32_t) -> vise_status_t {
            auto* f = self(ctx);
            ++f->openCalls;
            return f->openAccepted ? VISE_OK : VISE_ERR_UNAVAILABLE;
        };
        a.settings_page_is_open = [](void* ctx, uint32_t pageId, int32_t* outOpen) -> vise_status_t {
            auto* f = self(ctx);
            if (outOpen) *outOpen = (f->activePage == pageId && f->pageOpen) ? 1 : 0;
            return VISE_OK;
        };
        a.on_settings_page_closed = [](void* ctx, uint32_t pageId, vise_gameui_settings_page_closed_fn cb, void* user) -> vise_status_t {
            auto* f = self(ctx);
            if (!cb) {
                ++f->unregCalls;
                f->closedCb = nullptr;
                f->closedUser = nullptr;
                return f->activePage == pageId ? VISE_OK : VISE_ERR_NOT_FOUND;
            }
            f->closedCb = cb;
            f->closedUser = user;
            f->closedPage = pageId;
            return VISE_OK;
        };
        return a;
    }

    void closePage() {
        assert(closedCb);
        auto cb = closedCb;
        auto* user = closedUser;
        const uint32_t id = closedPage;
        closedCb = nullptr;
        cb(user, id);
    }

    void restoreAll() {
        for (auto& r : rows) {
            if (r.intValue != r.intDefault) {
                r.intValue = r.intDefault;
                r.changed = 1;
            }
        }
    }
};

struct FakeBackend final : vi_ammo::MenuBackend {
    vi_ammo::MenuState state;
    vi_ammo::MenuEdits lastEdits;
    int submitCalls = 0;
    int warnings = 0;

    vi_ammo::MenuState snapshot() override { return state; }
    void submit(const vi_ammo::MenuEdits& edits) override {
        ++submitCalls;
        lastEdits = edits;
        if (edits.enabled) state.enabled = *edits.enabled;
        for (size_t i = 0; i < state.count; ++i) {
            if (edits.caps[i]) state.ammo[i].cap = *edits.caps[i];
        }
    }
    void log(vise_log_level_t level, const char*) override {
        if (level == VISE_LOG_WARN) ++warnings;
    }
};

} // namespace

int main() {
    // snapToStep matches VISE's integer slider snapping.
    assert(vi_ammo::snapToStep(123, 0, 9999, 10) == 120);
    assert(vi_ammo::snapToStep(125, 0, 9999, 10) == 130);
    assert(vi_ammo::snapToStep(5, 0, 100, 1) == 5);
    assert(vi_ammo::snapToStep(20000, 0, 9999, 10) == 9999);

    FakeGameUi fake;
    auto api = fake.api();

    // Version / table size gate: VISE 1.2.5 (no on_settings_page_closed) is supported via resume polling;
    // older tables missing settings_page_is_open are rejected.
    assert(vi_ammo::NativeSettingsMenu::supported(api));
    assert(vi_ammo::NativeSettingsMenu::supportsClose(api));
    auto api125 = api;
    api125.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, on_settings_page_closed));
    api125.on_settings_page_closed = nullptr;
    assert(vi_ammo::NativeSettingsMenu::supported(api125));
    assert(!vi_ammo::NativeSettingsMenu::supportsClose(api125));
    auto oldApi = api;
    oldApi.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, settings_page_is_open));
    assert(!vi_ammo::NativeSettingsMenu::supported(oldApi));
    auto noAvail = api;
    noAvail.available = 0;
    assert(!vi_ammo::NativeSettingsMenu::supported(noAvail));

    FakeBackend backend;
    backend.state.enabled = true;
    backend.state.maxCap = 9999;
    backend.state.count = 3;
    backend.state.ammo[0] = {"Pistol", "Handguns", 300, 100, 10};
    backend.state.ammo[1] = {"SMG", "SMGs & Shotguns", 900, 200, 10};
    backend.state.ammo[2] = {"RPG", "Heavy", 10, 5, 1};

    vi_ammo::NativeSettingsMenu menu;
    assert(menu.bind(api, backend));

    // Open -> edit Pistol & toggle Enabled -> close -> verify edits submitted and page destroyed.
    assert(menu.select() == 1);
    assert(fake.createCalls == 1 && fake.openCalls == 1);
    assert(fake.rows.size() == 4); // Enabled + 3 ammo types
    assert(fake.sections.size() == 4); // General + 3 groups
    assert(fake.rows[0].intDefault == 1 && fake.rows[0].intValue == 1);
    assert(fake.rows[1].intDefault == 0 && fake.rows[1].intValue == 300);
    assert(fake.rows[1].help.find("100") != std::string::npos);

    fake.rows[0].intValue = 0; // disable
    fake.rows[1].intValue = 500; // change Pistol
    fake.rows[2].intValue = 950;
    fake.rows[2].intValue = 900; // undone edit must not be submitted
    fake.closePage();

    assert(fake.destroyCalls == 1);
    assert(menu.page() == 0);
    assert(backend.submitCalls == 1);
    assert(backend.lastEdits.enabled.has_value() && !*backend.lastEdits.enabled);
    assert(backend.lastEdits.caps[0].has_value() && *backend.lastEdits.caps[0] == 500);
    assert(!backend.lastEdits.caps[1].has_value());
    assert(!backend.lastEdits.caps[2].has_value());

    // Reopen without changes: closing releases page with no submit.
    assert(menu.select() == 1);
    assert(fake.createCalls == 2);
    assert(fake.rows[0].intValue == 0);
    assert(fake.rows[1].intValue == 500);
    fake.closePage();
    assert(fake.destroyCalls == 2);
    assert(backend.submitCalls == 1);

    // Restore All resets Enabled -> 1 and all ammo rows -> 0 (game default).
    assert(menu.select() == 1);
    fake.restoreAll();
    fake.closePage();
    assert(backend.submitCalls == 2);
    assert(backend.state.enabled);
    assert(backend.state.ammo[0].cap == 0);
    assert(backend.state.ammo[1].cap == 0);
    assert(backend.state.ammo[2].cap == 0);

    // Unshown accepted open request: selecting again reuses the page without creating a second one.
    assert(menu.select() == 1);
    assert(fake.createCalls == 4);
    assert(menu.select() == 1);
    assert(fake.createCalls == 4 && fake.openCalls == 5);
    fake.closePage();
    assert(menu.page() == 0);

    // Shutdown drains callbacks via unregister(lastWatched, nullptr, nullptr).
    assert(menu.stop());
    assert(fake.unregCalls == 1);
    assert(backend.warnings == 0);

    // Edit merging: newer edit wins per key.
    vi_ammo::MenuEdits a, b;
    a.enabled = false;
    a.caps[0] = 200;
    b.caps[0] = 400;
    b.caps[1] = 0;
    a.merge(b);
    assert(a.enabled.has_value() && !*a.enabled);
    assert(a.caps[0] == 400u && a.caps[1] == 0u);

    // VISE 1.2.5 fallback: no on_settings_page_closed; edits are collected on resume tick.
    {
        FakeGameUi fake125;
        auto a125 = fake125.api();
        a125.size = static_cast<uint32_t>(offsetof(vise_gameui_api_v1, on_settings_page_closed));
        a125.on_settings_page_closed = nullptr;
        FakeBackend b125;
        b125.state.enabled = true;
        b125.state.maxCap = 9999;
        b125.state.count = 1;
        b125.state.ammo[0] = {"Pistol", "Handguns", 300, 100, 10};
        vi_ammo::NativeSettingsMenu m125;
        assert(m125.bind(a125, b125));
        assert(!m125.hasCloseCallback());
        assert(m125.select() == 1);
        fake125.rows[0].intValue = 0;
        fake125.rows[1].intValue = 420;
        fake125.pageOpen = false;
        vise::Host emptyHost(nullptr);
        // Without timer native, collects after 3 closed samples.
        m125.tick(emptyHost);
        m125.tick(emptyHost);
        assert(b125.submitCalls == 0);
        m125.tick(emptyHost);
        assert(b125.submitCalls == 1);
        assert(!b125.state.enabled && b125.state.ammo[0].cap == 420);
        assert(fake125.destroyCalls == 1 && m125.page() == 0);
        assert(m125.stop());
    }

    std::cout << "Native settings menu tests passed.\n";
    return 0;
}
