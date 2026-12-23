#include "ghwor_init.h"
#include "ghwor_title.h"

#include <rex/filesystem/file_system_factory.h>
#include <rex/filesystem/stfs.h>
#include <rex/init.h>
#include <rex/settings_registry.h>
#include <zlib.h>
#include <array>
#include <stdexcept>

namespace {
template<class T>
T Require(rex::Result<T> result, const char* step) {
    if (!result) throw std::runtime_error(std::string(step) + ": " + result.error().message);
    return std::move(result).value();
}

void CheckDisc(const std::filesystem::path& iso) {
    using namespace rex::filesystem;
    if (!std::filesystem::is_regular_file(iso))
        throw std::runtime_error("Select a local, readable Xbox 360 disc image.");
    auto* factory = rex::AppInterfaces::Get<IFileSystemFactory>();
    if (!factory) throw std::runtime_error("ReXGlue filesystem is unavailable");
    auto disc = Require(factory->OpenContainer(iso), "Open GHWoR ISO");
    if (disc->GetType() != ContainerType::kGDFX)
        throw std::runtime_error("Expected an Xbox 360 GDFX disc image");

    // Match the build used by the static address map before loading any title.
    const auto* xex = disc->Find("default.xex");
    if (!xex || xex->info.size != 10006528)
        throw std::runtime_error("Missing or unsupported GHWoR default.xex");
    const auto bytes = disc->View(*xex);
    if (bytes.size() != xex->info.size ||
        crc32(0, bytes.data(), static_cast<uInt>(bytes.size())) != 0x62201F03)
        throw std::runtime_error("GHWoR default.xex does not match this APK");

    // GDFX files are single extents. View checks bounds without reading the
    // whole disc into RAM. A truncated dump may still contain a valid XEX.
    for (const auto& node : disc->GetNodes()) {
        if (!rex::HasFlags(node.info.attributes, FileAttributes::kDirectory) &&
            disc->View(node).size() != node.info.size)
            throw std::runtime_error("Incomplete ISO at " + disc->GetNodePath(node));
    }
}
} // namespace

std::unique_ptr<rex::kernel::TitleRuntime> LoadGhworTitle(const std::filesystem::path& iso) {
    CheckDisc(iso);
    auto* settings = rex::AppInterfaces::Get<rex::ISettingsRegistry>();
    if (!settings) throw std::runtime_error("ReXGlue settings are unavailable");
    Require(settings->SetText(rex::SettingLayer::kTitle, "title.game_root", iso.string()),
            "Set GHWoR ISO");
    Require(settings->SetText(rex::SettingLayer::kTitle, "title.entry", "default.xex"),
            "Set GHWoR entry");
    auto title = std::make_unique<rex::kernel::TitleRuntime>(kPPCImageConfig);
    Require(title->Load(), "Load GHWoR");
    if (title->GetTitleID() != 0x41560883 ||
        Require(title->FindFunction(0x822CB0A0), "Resolve GHWoR entry") != &xstart ||
        Require(title->FindFunction(0x827BE1B4), "Resolve GHWoR import") != &__imp__KeQuerySystemTime)
        throw std::runtime_error("GHWoR title ID or recompiled function map mismatch");

    // Verify an asset through the actual mount the guest will use.
    auto toc = Require(title->GetFileSystem().Open("game:\\data\\compressed\\compress.toc.xen",
                                                   {.require_file = true}), "Open GHWoR TOC");
    std::array<rex::u8, 16> header{};
    if (Require(toc.file->Read(header, 0), "Read GHWoR TOC") != header.size())
        throw std::runtime_error("Truncated GHWoR table of contents");
    return title;
}
