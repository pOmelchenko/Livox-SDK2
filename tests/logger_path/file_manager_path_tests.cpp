// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Pavel Omelchenko.

#include "logger_handler/directory_creation_plan.h"
#include "logger_handler/file_manager.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

using livox::lidar::detail::DirectoryCreationPlan;
using livox::lidar::detail::DirectoryPathStyle;

int failures = 0;

void Expect(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << std::endl;
    ++failures;
  }
}

void ExpectPlan(const std::string& label, const std::string& input,
                DirectoryPathStyle style,
                const std::string& expected_normalized,
                const std::string& expected_required_root,
                const std::string& expected_creation_prefix,
                const std::vector<std::string>& expected_components) {
  DirectoryCreationPlan plan;
  Expect(livox::lidar::detail::BuildDirectoryCreationPlan(
             input, style, &plan),
         label + " should produce a plan");
  Expect(plan.normalized_path == expected_normalized,
         label + " normalized path");
  Expect(plan.required_existing_root == expected_required_root,
         label + " required root");
  Expect(plan.creation_prefix == expected_creation_prefix,
         label + " creation prefix");
  Expect(plan.components == expected_components, label + " components");
}

void TestPathPlans() {
  ExpectPlan("Windows drive rooted", "C:\\logs\\nested",
             DirectoryPathStyle::kWindows, "C:/logs/nested", "",
             "C:/", {"logs", "nested"});
  ExpectPlan("Windows drive relative", "C:logs\\nested",
             DirectoryPathStyle::kWindows, "C:logs/nested", "",
             "C:", {"logs", "nested"});
  ExpectPlan("Windows current drive rooted", "\\logs\\nested",
             DirectoryPathStyle::kWindows, "/logs/nested", "",
             "/", {"logs", "nested"});
  ExpectPlan("Windows UNC", "\\\\server\\share\\logs\\nested",
             DirectoryPathStyle::kWindows, "//server/share/logs/nested",
             "//server/share", "//server/share", {"logs", "nested"});
  ExpectPlan("Unix literal backslash", "/tmp/logs\\2026",
             DirectoryPathStyle::kUnix, "/tmp/logs\\2026", "",
             "/", {"tmp", "logs\\2026"});

  DirectoryCreationPlan invalid_plan;
  Expect(!livox::lidar::detail::BuildDirectoryCreationPlan(
             "\\\\server", DirectoryPathStyle::kWindows, &invalid_plan),
         "UNC path without a share should be rejected");
}

void TestPlanStorageIsLinear() {
  constexpr std::size_t kComponentCount = 5000;
  std::string path;
  path.reserve(kComponentCount * 2);
  for (std::size_t index = 0; index < kComponentCount; ++index) {
    if (!path.empty()) {
      path.push_back('/');
    }
    path.push_back('a');
  }

  DirectoryCreationPlan plan;
  Expect(livox::lidar::detail::BuildDirectoryCreationPlan(
             path, DirectoryPathStyle::kUnix, &plan),
         "many-component path should produce a plan");
  std::size_t stored_component_bytes = 0;
  for (const auto& component : plan.components) {
    stored_component_bytes += component.size();
  }
  Expect(plan.components.size() == kComponentCount,
         "many-component plan should retain every component");
  Expect(stored_component_bytes == kComponentCount,
         "many-component plan storage should be linear in input size");
}

void TestNativeFilesystem() {
  const auto unique =
      std::chrono::high_resolution_clock::now().time_since_epoch().count();
  const fs::path base =
      fs::temp_directory_path() /
      ("livox_sdk2_logger_path_" + std::to_string(unique));
  const fs::path nested = base / "nested" / "leaf";

  Expect(livox::lidar::MakeDirecotory(nested.string()),
         "native nested path should be created");
  Expect(fs::is_directory(nested), "native nested path should exist");

  const fs::path quota_dir = base / "quota";
  fs::create_directories(quota_dir);
  const std::string completed_name =
      "2026-01-02_03-04-05_device_0_1.dat";
  const std::string active_name = "." + completed_name;
  std::ofstream(quota_dir / completed_name).put('c');
  std::ofstream(quota_dir / active_name).put('a');
  std::multimap<std::string, std::string> completed_files;
  Expect(livox::lidar::GetFileNames(quota_dir.string(), completed_files),
         "logger quota directory should be readable");
  bool found_completed = false;
  bool found_active = false;
  for (const auto& entry : completed_files) {
    found_completed = found_completed || entry.second == completed_name;
    found_active = found_active || entry.second == active_name;
  }
  Expect(found_completed, "completed logger files should be reclaimable");
  Expect(!found_active, "active logger files should not be reclaimable");

#ifdef WIN32
  const fs::path original_current = fs::current_path();
  fs::current_path(base);
  const std::string drive_component =
      "livox_sdk2_drive_relative_" + std::to_string(unique);
  const std::string drive_relative =
      base.root_name().string() + drive_component + "\\nested";
  Expect(livox::lidar::MakeDirecotory(drive_relative),
         "Windows drive-relative path should be created");
  Expect(fs::is_directory(base / drive_component / "nested"),
         "Windows drive-relative path should stay below the drive CWD");
  fs::current_path(original_current);

  std::error_code escaped_cleanup_error;
  fs::remove_all(base.root_path() / drive_component, escaped_cleanup_error);
  Expect(!escaped_cleanup_error, "escaped drive-root cleanup");
#else
  const fs::path literal_backslash = base / "logs\\2026";
  const fs::path split_path = base / "logs" / "2026";
  Expect(livox::lidar::MakeDirecotory(literal_backslash.string()),
         "Unix literal-backslash path should be created");
  Expect(fs::is_directory(literal_backslash),
         "Unix literal-backslash directory should exist");
  Expect(!fs::exists(split_path),
         "Unix literal backslash should not create split directories");
#endif

  std::error_code cleanup_error;
  fs::remove_all(base, cleanup_error);
  Expect(!cleanup_error, "temporary directory cleanup");
}

}  // namespace

int main() {
  TestPathPlans();
  TestPlanStorageIsLinear();
  TestNativeFilesystem();
  return failures == 0 ? 0 : 1;
}
