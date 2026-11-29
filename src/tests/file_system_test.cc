#include "aim/core/file_system.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace aim {
namespace {

namespace fs = std::filesystem;

class CopyLegacyUserFolderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("gyar_fs_test_" + std::to_string(std::random_device{}()));
    fs::create_directories(root_);
    old_ = root_ / "FpsAimForge";
    new_ = root_ / "gyar";
  }
  void TearDown() override {
    fs::remove_all(root_);
  }

  static void Write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
  }
  static std::string Read(const fs::path& p) {
    std::ifstream in(p);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }

  void MakeOldFolder() {
    Write(old_ / "settings.json", "{\"a\":1}");
    Write(old_ / "db" / "aim.db", "stats");
    Write(old_ / "resources" / "sounds" / "hit.ogg", "ogg");
    Write(old_ / "aimforge_pid_lock.txt", "123");
  }

  fs::path root_;
  fs::path old_;
  fs::path new_;
  std::string message_;
};

TEST_F(CopyLegacyUserFolderTest, CopiesIntoMissingFolderAndKeepsTheOld) {
  MakeOldFolder();
  EXPECT_TRUE(CopyLegacyUserFolder(old_, new_, &message_)) << message_;
  EXPECT_EQ(Read(new_ / "settings.json"), "{\"a\":1}");
  EXPECT_EQ(Read(new_ / "db" / "aim.db"), "stats");
  EXPECT_EQ(Read(new_ / "resources" / "sounds" / "hit.ogg"), "ogg");
  EXPECT_FALSE(fs::exists(new_ / "aimforge_pid_lock.txt"));
  EXPECT_FALSE(fs::exists(root_ / "gyar.copying"));
  // The old folder is untouched.
  EXPECT_EQ(Read(old_ / "db" / "aim.db"), "stats");
  EXPECT_TRUE(fs::exists(old_ / "aimforge_pid_lock.txt"));
}

TEST_F(CopyLegacyUserFolderTest, CopiesIntoEmptyFolderGivenWithTrailingSlash) {
  MakeOldFolder();
  fs::create_directories(new_);
  EXPECT_TRUE(CopyLegacyUserFolder(old_ / "", new_ / "", &message_)) << message_;
  EXPECT_EQ(Read(new_ / "db" / "aim.db"), "stats");
}

TEST_F(CopyLegacyUserFolderTest, LeavesExistingDataAlone) {
  MakeOldFolder();
  Write(new_ / "settings.json", "{\"mine\":true}");
  EXPECT_FALSE(CopyLegacyUserFolder(old_, new_, &message_));
  EXPECT_EQ(Read(new_ / "settings.json"), "{\"mine\":true}");
  EXPECT_FALSE(fs::exists(new_ / "db"));
}

TEST_F(CopyLegacyUserFolderTest, NothingToCopyWithoutAnOldFolder) {
  EXPECT_FALSE(CopyLegacyUserFolder(old_, new_, &message_));
  EXPECT_FALSE(fs::exists(new_ / "settings.json"));
}

}  // namespace
}  // namespace aim
