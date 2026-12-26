#include "../vi-ammo-capacity.cpp"
#include <cassert>
#include <chrono>
#include <iostream>
#include <iterator>

namespace fs = std::filesystem;

std::string readBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    assert(in.is_open());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeBytes(const fs::path& path, std::string_view content) {
    std::ofstream out(path, std::ios::binary);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    assert(out.good());
}

int main() {
    const auto root = fs::temp_directory_path() /
        ("vi-ammo-config-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    const auto path = root / "vi-ammo-capacity.ini";
    // First launch without INI: create and apply the complete defaults.
    assert(loadOrCreateConfig(path) == ConfigLoad::Created);
    assert(readBytes(path) == DefaultConfig);
    std::ifstream packaged("vi-ammo-capacity.ini"); // text mode handles CRLF checkouts
    const std::string packagedText{std::istreambuf_iterator<char>(packaged), std::istreambuf_iterator<char>()};
    assert(packagedText == DefaultConfig);
    assert(cfgEnabled && cfgPatchContainers && cfgMaxCap == 9999);
    for (const auto& entry : entries) assert(entry.cap > 0);
    assert(entries[findAmmoIndex("smg")].cap == 900);
    // Repeated creation must not truncate or change even a default INI.
    assert(createDefaultConfig(path) == ConfigCreation::Exists);
    assert(loadOrCreateConfig(path) == ConfigLoad::Loaded);
    assert(readBytes(path) == DefaultConfig);
    // Existing user settings remain byte-for-byte identical and take effect.
    constexpr std::string_view custom = "; custom config\n[general]\nenabled = false\npatch_containers = false\nmax_cap = 450\n[ammo]\nsmg = 600\npistol = 123\n";
    writeBytes(path, custom);
    assert(createDefaultConfig(path) == ConfigCreation::Exists);
    assert(loadOrCreateConfig(path) == ConfigLoad::Loaded);
    assert(readBytes(path) == custom);
    assert(!cfgEnabled && !cfgPatchContainers && cfgMaxCap == 450);
    assert(entries[findAmmoIndex("smg")].cap == 450);
    assert(entries[findAmmoIndex("pistol")].cap == 123);
    assert(entries[findAmmoIndex("rifle")].cap == 0);
#ifdef _WIN32
    HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(locked != INVALID_HANDLE_VALUE);
    assert(loadOrCreateConfig(path) == ConfigLoad::Failed);
    CloseHandle(locked);
    assert(readBytes(path) == custom);
#endif
    // An intentionally empty INI is also preserved.
    writeBytes(path, "");
    assert(loadOrCreateConfig(path) == ConfigLoad::Loaded);
    assert(readBytes(path).empty());
    for (const auto& entry : entries) assert(entry.cap == 0);
    // Removing the INI makes the next launch regenerate defaults.
    assert(fs::remove(path));
    assert(loadOrCreateConfig(path) == ConfigLoad::Created);
    assert(cfgEnabled && cfgPatchContainers && cfgMaxCap == 9999);
    // A missing parent, directory in place of INI, or another I/O error
    // must never turn into an overwrite or a successful initialization.
    const auto missing = root / "missing" / "config.ini";
    assert(loadOrCreateConfig(missing) == ConfigLoad::Failed);
    assert(!fs::exists(missing));
    const auto directory = root / "directory.ini";
    assert(fs::create_directory(directory));
    assert(loadOrCreateConfig(directory) == ConfigLoad::Failed);
    assert(fs::is_directory(directory));
    // Two creators racing for the same missing name: only one may create it.
    const auto race = root / "race.ini";
    ConfigCreation first{}, second{};
    std::thread a([&] { first = createDefaultConfig(race); });
    std::thread b([&] { second = createDefaultConfig(race); });
    a.join();
    b.join();
    assert((first == ConfigCreation::Created && second == ConfigCreation::Exists) ||
           (second == ConfigCreation::Created && first == ConfigCreation::Exists));
    assert(readBytes(race) == DefaultConfig);
    fs::remove_all(root);
    std::cout << "Config creation, preservation, parsing and error tests passed.\n";
}
