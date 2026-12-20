/**
 * @file        tests/unit/xam/content_package_test.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rex_test.h"

#include <rex/filesystem/file_system_error.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/filesystem/stfs.h>
#include <rex/kernel/types/status.h>
#include <rex/module.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/logger.h>
#include <rex/platform/lock_order.h>
#include <rex/string/text.h>
#include <rex/xam/content_manager.h>
#include <rex/xam/user_profile.h>

#include "fixture_dir.h"
#include "kernel/kernel_fixture.h"
#include "xam/xam_state.h"

using rex::test::Caller;
using rex::test::KernelFixture;

namespace {

constexpr rex::u32 kPackageTitleId = 0x52455831;

constexpr std::streamoff kContentIdOffset = 0x32C;

std::filesystem::path CopyPackage(const KernelFixture& fixture, const std::string& name) {
  const std::filesystem::path copy = fixture.GetRoot() / name;
  std::filesystem::copy_file(rex::test::GetFixtureFolder() / "stfs_con.bin", copy,
                             std::filesystem::copy_options::overwrite_existing);
  return copy;
}

size_t CountEntries(const std::filesystem::path& root) {
  size_t count = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    (void)entry;
    ++count;
  }
  return count;
}

bool HasFileNamed(const std::filesystem::path& root, std::string_view name) {
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    if (entry.path().filename() == name) {
      return true;
    }
  }
  return false;
}

constexpr rex::xam::InstallOptions kAnyTitle{.require_running_title = false};
constexpr rex::xam::InstallOptions kAnyTitleInPlace{.require_running_title = false,
                                                    .extract = false};

std::atomic<int> g_violations{0};

void CountViolation(rex::platform::LockRank, rex::platform::LockRank) {
  ++g_violations;
}

void ShortenFileTable(const std::filesystem::path& package) {
  std::fstream stream(package, std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(stream.is_open());
  rex::filesystem::XContentPackageHeader header;
  stream.read(reinterpret_cast<char*>(&header), sizeof(header));
  REQUIRE(stream);
  ++header.metadata.volume_descriptor.stfs.file_table_block_count;
  stream.seekp(0);
  stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
  REQUIRE(stream);
}

class HoldingSink final : public rex::log::ILogSink {
 public:
  void Write(const rex::log::Message& message) override {
    if (!message.text.contains("directory blocks")) {
      return;
    }
    std::unique_lock lock(mutex_);
    held_ = true;
    changed_.notify_all();
    changed_.wait_for(lock, std::chrono::seconds(10), [this] { return released_; });
  }

  void Flush() override {}

  bool WaitHeld() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(10), [this] { return held_; });
  }

  void Release() {
    {
      std::lock_guard lock(mutex_);
      released_ = true;
    }
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool held_ = false;
  bool released_ = false;
};

bool IsListed(rex::xam::IContentManager& manager,
              const rex::kernel::XCONTENT_AGGREGATE_DATA& data) {
  for (const auto& listed : manager.ListContent(1, 0, data.content_type, data.title_id)) {
    if (listed.GetFileName() == data.GetFileName()) {
      return true;
    }
  }
  return false;
}

}  // namespace

REX_TEST_CASE("InspectPackage reads the header and writes nothing", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path package = CopyPackage(fixture, "package.bin");
    std::array<rex::u8, 20> content_id{};
    for (size_t i = 0; i < content_id.size(); ++i) {
      content_id[i] = static_cast<rex::u8>(0xA0 + i);
    }
    {
      std::fstream stream(package, std::ios::in | std::ios::out | std::ios::binary);
      REQUIRE(stream.is_open());
      stream.seekp(kContentIdOffset);
      stream.write(reinterpret_cast<const char*>(content_id.data()),
                   static_cast<std::streamsize>(content_id.size()));
    }
    const size_t before = CountEntries(fixture.GetRoot());
    auto info = manager.InspectPackage(package);
    REQUIRE(info);
    CHECK(info->title_id == kPackageTitleId);
    CHECK(info->content_id == content_id);
    auto* files = REX_INTERFACE(rex::filesystem::IFileSystemFactory);
    REQUIRE(files);
    auto header = files->ReadPackageHeader(package);
    REQUIRE(header);
    CHECK(std::equal(info->content_id.begin(), info->content_id.end(),
                     std::begin(header->header.content_id)));
    CHECK(CountEntries(fixture.GetRoot()) == before);
    CHECK(manager.ListInstalledPackages(kPackageTitleId).empty());

    auto disc = manager.InspectPackage(rex::test::GetFixtureFolder() / "gdfx.iso");
    REQUIRE_FALSE(disc);
    CHECK(rex::filesystem::CodeOf(disc.error()) == rex::filesystem::FileSystemError::kCorrupt);
    CHECK_FALSE(manager.InspectPackage(rex::test::GetFixtureFolder() / "missing.bin"));
  });
}

REX_TEST_CASE("InstallContent refuses a package of another title unless told otherwise",
              "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path package = CopyPackage(fixture, "package.bin");
    auto refused = manager.InstallContent(package);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().category == rex::ErrorCategory::kValidation);
    CHECK(manager.ListInstalledPackages(kPackageTitleId).empty());

    REQUIRE(manager.InstallContent(package, kAnyTitle));
    CHECK(manager.ListInstalledPackages(kPackageTitleId).size() == 1);
  });
}

REX_TEST_CASE("A disabled package looks like one that is not installed", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    auto installed = manager.InstallContent(CopyPackage(fixture, "package.bin"), kAnyTitle);
    REQUIRE(installed);
    const rex::kernel::XCONTENT_AGGREGATE_DATA data = *installed;
    const auto info_content_id =
        manager.InspectPackage(rex::test::GetFixtureFolder() / "stfs_con.bin")->content_id;
    CHECK(IsListed(manager, data));
    CHECK(manager.HasContent(0, data));

    REQUIRE(manager.SetContentEnabled(data, false));
    CHECK_FALSE(IsListed(manager, data));
    CHECK_FALSE(manager.HasContent(0, data));
    CHECK_FALSE(manager.OpenContent("dlc", 0, data));
    const auto packages = manager.ListInstalledPackages(kPackageTitleId);
    REQUIRE(packages.size() == 1);
    CHECK(packages[0].info.content_id == info_content_id);
    CHECK_FALSE(packages[0].enabled);
    CHECK_FALSE(packages[0].in_place);

    REQUIRE(manager.SetContentEnabled(data, true));
    CHECK(IsListed(manager, data));
    CHECK(manager.HasContent(0, data));
    REQUIRE(manager.OpenContent("dlc", 0, data));
    REQUIRE(manager.CloseContent("dlc"));
    CHECK(manager.ListInstalledPackages(kPackageTitleId)[0].enabled);
  });
}

REX_TEST_CASE("A profile flag wins over the all profiles flag", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const u64 profile = rex::xam::CurrentXAM().GetUserProfile().GetXUID();
    auto installed = manager.InstallContent(CopyPackage(fixture, "package.bin"), kAnyTitle);
    INFO("install error " << (installed ? std::string() : installed.error().GetDescription()));
    REQUIRE(installed);
    const rex::kernel::XCONTENT_AGGREGATE_DATA data = *installed;

    REQUIRE(manager.SetContentEnabled(data, false));
    REQUIRE(manager.SetContentEnabled(data, true, profile));
    CHECK(manager.HasContent(0, data));

    REQUIRE(manager.SetContentEnabled(data, true));
    REQUIRE(manager.SetContentEnabled(data, false, profile));
    CHECK_FALSE(manager.HasContent(0, data));

    REQUIRE(manager.SetContentEnabled(data, false, profile + 1));
    REQUIRE(manager.SetContentEnabled(data, true, profile));
    CHECK(manager.HasContent(0, data));
  });
}

REX_TEST_CASE("An in place package opens and reads without extracting", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    auto installed = manager.InstallContent(CopyPackage(fixture, "inplace.bin"), kAnyTitleInPlace);
    REQUIRE(installed);
    const auto packages = manager.ListInstalledPackages(kPackageTitleId);
    REQUIRE(packages.size() == 1);
    CHECK(packages[0].in_place);
    CHECK_FALSE(HasFileNamed(fixture.GetRoot(), "a.txt"));

    REQUIRE(manager.OpenContent("dlc", 0, *installed));
    auto stat = c.GetRuntime().GetFileSystem().Stat("dlc:\\a.txt");
    REQUIRE(stat);
    CHECK(stat->size > 0);
    auto opened = c.GetRuntime().GetFileSystem().Open("dlc:\\a.txt", {});
    REQUIRE(opened);
    std::vector<rex::u8> bytes(static_cast<size_t>(stat->size));
    auto read = opened->file->Read(bytes, 0);
    REQUIRE(read);
    CHECK(*read == bytes.size());
    opened->file.reset();
    REQUIRE(manager.CloseContent("dlc"));
    CHECK_FALSE(HasFileNamed(fixture.GetRoot(), "a.txt"));
  });
}

REX_TEST_CASE("Deleting an in place package leaves the original file", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path source = CopyPackage(fixture, "inplace.bin");
    auto installed = manager.InstallContent(source, kAnyTitleInPlace);
    REQUIRE(installed);
    REQUIRE(manager.SetContentEnabled(*installed, false));

    REQUIRE(manager.DeleteContent(0, *installed));
    CHECK(std::filesystem::exists(source));
    CHECK(manager.ListInstalledPackages(kPackageTitleId).empty());
    CHECK_FALSE(manager.HasContent(0, *installed));

    auto again = manager.InstallContent(source, kAnyTitleInPlace);
    REQUIRE(again);
    CHECK(manager.ListInstalledPackages(kPackageTitleId)[0].enabled);
  });
}

REX_TEST_CASE("Content writes under a folder that is a file return an error", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    auto installed = manager.InstallContent(CopyPackage(fixture, "package.bin"), kAnyTitle);
    REQUIRE(installed);
    std::filesystem::path content_root;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(fixture.GetRoot())) {
      if (entry.path().filename() == "0000000000000000") {
        content_root = entry.path().parent_path();
        break;
      }
    }
    REQUIRE_FALSE(content_root.empty());

    constexpr rex::u64 kBlockedXuid = 0xABCD;
    {
      std::ofstream blocker(content_root / "000000000000ABCD", std::ios::binary);
      REQUIRE(blocker.is_open());
    }
    rex::kernel::XCONTENT_AGGREGATE_DATA data{};
    data.title_id = kPackageTitleId;
    data.content_type = rex::kernel::XContentType::kSavedGame;
    data.SetFileName("blocked");

    const auto created = manager.CreateContent("blocked", kBlockedXuid, data);
    REQUIRE_FALSE(created);
    CHECK(rex::kernel::ToXResult(created.error()) == rex::kernel::X_ERROR_ACCESS_DENIED);
    const auto header = manager.WriteContentHeaderFile(kBlockedXuid, data);
    REQUIRE_FALSE(header);
    CHECK(rex::kernel::ToXResult(header.error()) == rex::kernel::X_ERROR_ACCESS_DENIED);
    const auto thumbnail = manager.SetContentThumbnail(kBlockedXuid, data, {1, 2, 3});
    REQUIRE_FALSE(thumbnail);
    CHECK(rex::kernel::ToXResult(thumbnail.error()) == rex::kernel::X_ERROR_ACCESS_DENIED);
  });
}

REX_TEST_CASE("OnContentChanged runs once per change", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    int changes = 0;
    {
      auto guard = manager.OnContentChanged([&changes] { ++changes; });
      auto installed = manager.InstallContent(CopyPackage(fixture, "package.bin"), kAnyTitle);
      REQUIRE(installed);
      CHECK(changes == 1);
      REQUIRE(manager.SetContentEnabled(*installed, false));
      CHECK(changes == 2);
      REQUIRE(manager.SetContentEnabled(*installed, false));
      CHECK(changes == 2);
      REQUIRE(manager.DeleteContent(0, *installed));
      CHECK(changes == 3);
    }
    REQUIRE(manager.InstallContent(CopyPackage(fixture, "package.bin"), kAnyTitle));
    CHECK(changes == 3);
  });
}

REX_TEST_CASE("InstallContent logs no line while it holds a leaf lock", "[xam][content]") {
#ifndef REXGLUE_LOCK_RANK_CHECKS
  SKIP("lock order is checked in debug builds only");
#endif
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path package = CopyPackage(fixture, "package.bin");
    ShortenFileTable(package);
    rex::log::LogCaptureSink sink;
    auto sink_guard = REX_LOGGER().AddSink(sink);
    g_violations = 0;
    auto previous = rex::platform::SetLockOrderHandler(&CountViolation);
    auto installed = manager.InstallContent(package, kAnyTitle);
    rex::platform::SetLockOrderHandler(previous);
    sink_guard.Reset();
    std::vector<rex::log::CapturedMessage> entries;
    sink.CopySince(0, entries);
    CHECK(std::ranges::any_of(entries, [](const rex::log::CapturedMessage& entry) {
      return entry.text.contains("directory blocks");
    }));
    REQUIRE(installed);
    CHECK(g_violations == 0);
    CHECK(manager.ListInstalledPackages(kPackageTitleId).size() == 1);
  });
}

REX_TEST_CASE("Two installs of the same package both finish and leave one copy", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path package = CopyPackage(fixture, "package.bin");
    std::array<bool, 2> succeeded{};
    {
      std::array<std::jthread, 2> workers;
      for (size_t i = 0; i < workers.size(); ++i) {
        workers[i] = std::jthread([&, i] {
          succeeded[i] = static_cast<bool>(manager.InstallContent(package, kAnyTitle));
        });
      }
    }
    CHECK(succeeded[0]);
    CHECK(succeeded[1]);
    CHECK(manager.ListInstalledPackages(kPackageTitleId).size() == 1);
  });
}

REX_TEST_CASE("A call that reads the content folders waits for an install in progress",
              "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    const std::filesystem::path package = CopyPackage(fixture, "package.bin");
    ShortenFileTable(package);
    HoldingSink sink;
    auto sink_guard = REX_LOGGER().AddSink(sink);
    bool installed = false;
    size_t listed = 0;
    std::atomic<bool> reader_done{false};
    {
      std::jthread installer(
          [&] { installed = static_cast<bool>(manager.InstallContent(package, kAnyTitle)); });
      REQUIRE(sink.WaitHeld());
      std::jthread reader([&] {
        listed = manager.ListInstalledPackages(kPackageTitleId).size();
        reader_done = true;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      CHECK_FALSE(reader_done);
      sink.Release();
    }
    sink_guard.Reset();
    CHECK(installed);
    CHECK(listed == 1);
  });
}

REX_TEST_CASE("A profile name reaches the title as an Xbox 360 gamertag", "[xam]") {
  rex::xam::UserProfile profile;
  CHECK(profile.GetName() == "User");
  profile.SetName("Gustávo Ñandú García 123");
  CHECK(profile.GetName() == "Gustavo Nandu G");
  profile.SetName("Æsir Œuvre");
  CHECK(profile.GetName() == "AEsir OEuvre");
  profile.SetName("  Ana  ");
  CHECK(profile.GetName() == "Ana");
  profile.SetName("日本語");
  CHECK(profile.GetName() == "User");
  profile.SetName("");
  CHECK(profile.GetName() == "User");
}

namespace {

/** The folder that holds the XUID folders, found after an install made it. */
std::filesystem::path FindContentRoot(const KernelFixture& fixture) {
  for (const auto& entry : std::filesystem::recursive_directory_iterator(fixture.GetRoot())) {
    if (entry.path().filename() == "0000000000000000") {
      return entry.path().parent_path();
    }
  }
  return {};
}

void WriteContentPackagesList(const std::filesystem::path& content_root,
                              const std::vector<std::string>& lines) {
  const std::filesystem::path folder =
      content_root / "0000000000000000" / std::format("{:08X}", kPackageTitleId);
  std::filesystem::create_directories(folder);
  std::ofstream list(folder / "content_packages.txt", std::ios::binary);
  REQUIRE(list.is_open());
  for (const std::string& line : lines) {
    list << line << '\n';
  }
}

std::vector<rex::kernel::XCONTENT_AGGREGATE_DATA> ListDownloadableContent(
    rex::xam::IContentManager& manager) {
  return manager.ListContent(1, 0, rex::kernel::XContentType::kMarketplaceContent, kPackageTitleId);
}

}  // namespace

REX_TEST_CASE("A listed package is downloadable content read in place", "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    REQUIRE(manager.InstallContent(CopyPackage(fixture, "seed.bin"), kAnyTitle));
    const std::filesystem::path content_root = FindContentRoot(fixture);
    REQUIRE_FALSE(content_root.empty());

    // The fixture is a saved game: one listed is offered as downloadable content.
    const std::filesystem::path package = CopyPackage(fixture, "listed.bin");
    const std::string long_name = std::string(50, 'x') + ".bin";
    const std::filesystem::path long_package = CopyPackage(fixture, long_name);
    const std::filesystem::path not_package = fixture.GetRoot() / "notes.txt";
    {
      std::ofstream notes(not_package, std::ios::binary);
      notes << "not a package";
    }
    WriteContentPackagesList(
        content_root, {"# a comment", rex::string::PathToUTF8(package) + "\r",
                       rex::string::PathToUTF8(fixture.GetRoot() / "missing.bin"),
                       rex::string::PathToUTF8(not_package), rex::string::PathToUTF8(package),
                       rex::string::PathToUTF8(long_package)});

    const auto listed = ListDownloadableContent(manager);
    REQUIRE(listed.size() == 2);
    const auto data = std::ranges::find_if(
        listed, [](const auto& entry) { return entry.GetFileName() == "listed.bin"; });
    REQUIRE(data != listed.end());
    CHECK(data->content_type == rex::kernel::XContentType::kMarketplaceContent);
    CHECK(data->title_id == kPackageTitleId);
    CHECK(data->xuid == 0);
    const auto cut = std::ranges::find_if(
        listed, [](const auto& entry) { return entry.GetFileName() != "listed.bin"; });
    REQUIRE(cut != listed.end());
    CHECK(cut->GetFileName().size() == 42);
    CHECK(cut->GetFileName().starts_with(std::string(33, 'x') + "~"));

    CHECK(manager.HasContent(0, *data));
    REQUIRE(manager.OpenContent("dlc", 0, *data));
    auto stat = c.GetRuntime().GetFileSystem().Stat("dlc:\\a.txt");
    REQUIRE(stat);
    CHECK(stat->size > 0);
    REQUIRE(manager.CloseContent("dlc"));

    const auto info = manager.InspectPackage(package);
    REQUIRE(info);
    const auto thumbnail = manager.GetContentThumbnail(0, *data);
    CHECK(static_cast<bool>(thumbnail) == !info->thumbnail.empty());
    const auto set_thumbnail = manager.SetContentThumbnail(0, *data, {1, 2, 3});
    REQUIRE_FALSE(set_thumbnail);
    CHECK(rex::kernel::ToXResult(set_thumbnail.error()) == rex::kernel::X_ERROR_ACCESS_DENIED);
    const auto deleted = manager.DeleteContent(0, *data);
    REQUIRE_FALSE(deleted);
    CHECK(rex::kernel::ToXResult(deleted.error()) == rex::kernel::X_ERROR_ACCESS_DENIED);
    CHECK(std::filesystem::is_regular_file(package));
    CHECK(manager.ListInstalledPackages(kPackageTitleId).size() == 1);

    WriteContentPackagesList(content_root, {});
    CHECK(ListDownloadableContent(manager).empty());
    CHECK_FALSE(manager.HasContent(0, *data));
  });
}

REX_TEST_CASE("A folder of downloadable content comes before a listed package of its name",
              "[xam][content]") {
  KernelFixture fixture;
  fixture.RunOnGuestThread([&](Caller& c) {
    auto& manager = c.GetRuntime().GetContentManager();
    REQUIRE(manager.InstallContent(CopyPackage(fixture, "seed.bin"), kAnyTitle));
    const std::filesystem::path content_root = FindContentRoot(fixture);
    REQUIRE_FALSE(content_root.empty());

    rex::kernel::XCONTENT_AGGREGATE_DATA folder{};
    folder.title_id = kPackageTitleId;
    folder.content_type = rex::kernel::XContentType::kMarketplaceContent;
    folder.SetFileName("listed.bin");
    REQUIRE(manager.CreateContent("folder", 0, folder));
    REQUIRE(manager.CloseContent("folder"));

    const std::filesystem::path package = CopyPackage(fixture, "listed.bin");
    WriteContentPackagesList(content_root, {rex::string::PathToUTF8(package)});
    const auto listed = ListDownloadableContent(manager);
    REQUIRE(listed.size() == 1);
    REQUIRE(manager.DeleteContent(0, listed[0]));
    CHECK(std::filesystem::is_regular_file(package));
  });
}
