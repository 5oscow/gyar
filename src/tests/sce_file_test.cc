#include "aim/kovaaks/sce_file.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

namespace aim::kovaaks {
namespace {

using ::testing::ElementsAre;

constexpr std::string_view kSample =
    "\xEF\xBB\xBFName=VT Test S5\r\n"
    "BotCharacters=Pasu Bot.bot;Knocker 1.bot\r\n"
    "Timelimit=60.0\r\n"
    "AddedBots=Pasu Bot.bot;Pasu Bot.bot;Knocker 1.bot\r\n"
    "BotTeams=2;;1\r\n"
    "ScoreMultAccuracy=true\r\n"
    "Description=Line one[nl][nl]Line two = still the value\r\n"
    "\r\n"
    "[Bot Profile]\r\n"
    "Name=Pasu Bot\r\n"
    "DodgeProfileNames=Air Long Strafes;;\r\n"
    "\r\n"
    "[Character Profile]\r\n"
    "Name=Knocker 1\r\n"
    "MaxHealth=100.0\r\n"
    "\r\n"
    "[Weapon Profile]\r\n"
    "Name=pistol\r\n"
    "ChargeStartVelocity=X=500.000 Y=-1.500 Z=0.000\r\n"
    "WeaponProfileNames=a;b\r\n"
    "WeaponProfileNames=c\r\n"
    "\r\n"
    "[Map Data]\r\n"
    "reflex map version 8\r\n"
    "global\r\n"
    "\tentity\r\n"
    "\t\ttype WorldSpawn\r\n";

TEST(SceFileTest, ParsesSectionsAndValues) {
  SceParseResult result = ParseSce(kSample);
  ASSERT_TRUE(result.file.has_value()) << result.error;
  const SceFile& sce = *result.file;

  EXPECT_EQ(sce.name(), "VT Test S5");
  EXPECT_EQ(sce.scenario.type(), "Scenario");
  EXPECT_FLOAT_EQ(sce.scenario.GetFloat("Timelimit", 0), 60.0f);
  EXPECT_TRUE(sce.scenario.GetBool("ScoreMultAccuracy", false));
  EXPECT_FALSE(sce.scenario.GetBool("Missing").has_value());
  EXPECT_THAT(sce.scenario.GetList("AddedBots"),
              ElementsAre("Pasu Bot.bot", "Pasu Bot.bot", "Knocker 1.bot"));
  // Empty items are kept so lists stay aligned with AddedBots.
  EXPECT_THAT(sce.scenario.GetList("BotTeams"), ElementsAre("2", "", "1"));
  // Only the first '=' separates key and value.
  EXPECT_EQ(DecodeSceText(sce.scenario.GetString("Description")),
            "Line one\n\nLine two = still the value");

  ASSERT_EQ(sce.profiles.size(), 3);
  EXPECT_EQ(sce.profiles[0].type(), "Bot Profile");
  EXPECT_EQ(sce.profiles[2].name(), "pistol");
  EXPECT_THAT(sce.profiles[2].GetAll("WeaponProfileNames"), ElementsAre("a;b", "c"));

  auto velocity = sce.profiles[2].GetVec3("ChargeStartVelocity");
  ASSERT_TRUE(velocity.has_value());
  EXPECT_FLOAT_EQ(velocity->x, 500.0f);
  EXPECT_FLOAT_EQ(velocity->y, -1.5f);
  EXPECT_FLOAT_EQ(velocity->z, 0.0f);

  EXPECT_EQ(sce.map_format(), SceMapFormat::kReflexBrushes);
  EXPECT_TRUE(sce.map_data.starts_with("reflex map version 8"));
}

TEST(SceFileTest, FindsProfilesByReference) {
  SceParseResult result = ParseSce(kSample);
  ASSERT_TRUE(result.file.has_value()) << result.error;
  const SceFile& sce = *result.file;

  const SceSection* bot = sce.FindProfile("Bot Profile", "Pasu Bot.bot");
  ASSERT_NE(bot, nullptr);
  EXPECT_EQ(bot->name(), "Pasu Bot");
  // References differ in case from the profile name, e.g. "knocker 1.bot" vs "Knocker 1".
  EXPECT_NE(sce.FindProfile("Character Profile", "knocker 1.bot"), nullptr);
  EXPECT_EQ(sce.FindProfile("Bot Profile", "Knocker 1.bot"), nullptr);
  EXPECT_EQ(sce.ProfilesOfType("Weapon Profile").size(), 1);
  EXPECT_EQ(sce.ResolveAddedBot("Pasu Bot.bot"), bot);

  SceParseResult rotation = ParseSce(
      "Name=x\n"
      "AddedBots=Spin.rot\n"
      "[Bot Profile]\nName=Spin\n"
      "[Bot Rotation Profile]\nName=Spin\n");
  ASSERT_TRUE(rotation.file.has_value()) << rotation.error;
  const SceSection* slot = rotation.file->ResolveAddedBot("Spin.rot");
  ASSERT_NE(slot, nullptr);
  EXPECT_EQ(slot->type(), "Bot Rotation Profile");
}

TEST(SceFileTest, Helpers) {
  EXPECT_EQ(StripProfileExtension("Pasu Bot.bot"), "Pasu Bot");
  EXPECT_EQ(StripProfileExtension("Wall-less Wall.json"), "Wall-less Wall");
  EXPECT_EQ(StripProfileExtension("Track Master 2.5"), "Track Master 2.5");
  EXPECT_EQ(StripProfileExtension("NoExtension"), "NoExtension");
}

TEST(SceFileTest, RejectsMalformedText) {
  EXPECT_FALSE(ParseSce("").file.has_value());
  EXPECT_FALSE(ParseSce("Timelimit=60\n").file.has_value());
  SceParseResult result = ParseSce(
      "Name=x\n"
      "// Note: a comment\n"
      "this line has no separator\n"
      "ADSResetsChargetrue\n"
      "Other=1\n");
  ASSERT_TRUE(result.file.has_value()) << result.error;
  EXPECT_THAT(result.file->warnings, ElementsAre(::testing::HasSubstr("Line 3")));
  EXPECT_EQ(result.file->scenario.GetBool("ADSResetsCharge"), true);
  EXPECT_EQ(result.file->scenario.GetString("Other"), "1");
  EXPECT_EQ(result.file->scenario.entries().size(), 3);

  SceParseResult json = ParseSce("Name=x\n[Map Data]\n{\n  \"a\": 1\n}\n");
  ASSERT_TRUE(json.file.has_value());
  EXPECT_EQ(json.file->map_format(), SceMapFormat::kJson);
  EXPECT_EQ(ParseSce("Name=x\n").file->map_format(), SceMapFormat::kNone);
}

// Parses every .sce under FPSAIMFORGE_KOVAAKS_CORPUS when it is set. KovaaK's scenarios are not
// redistributable, so they are never checked in.
TEST(SceFileTest, ParsesLocalCorpus) {
  const char* corpus = std::getenv("FPSAIMFORGE_KOVAAKS_CORPUS");
  if (corpus == nullptr || !std::filesystem::is_directory(corpus)) {
    GTEST_SKIP() << "FPSAIMFORGE_KOVAAKS_CORPUS is not set";
  }
  int parsed = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(corpus)) {
    if (entry.path().extension() != ".sce") {
      continue;
    }
    SceParseResult result = LoadSce(entry.path());
    ASSERT_TRUE(result.file.has_value()) << entry.path() << ": " << result.error;
    const SceFile& sce = *result.file;
    EXPECT_THAT(sce.warnings, ::testing::IsEmpty()) << entry.path();
    EXPECT_NE(sce.map_format(), SceMapFormat::kUnknown) << entry.path();
    EXPECT_GT(sce.scenario.GetFloat("Timelimit", 0), 0) << entry.path();
    for (const std::string& bot : sce.scenario.GetList("AddedBots")) {
      EXPECT_NE(sce.ResolveAddedBot(bot), nullptr) << entry.path() << " bot " << bot;
    }
    ++parsed;
  }
  EXPECT_GT(parsed, 0);
  std::cout << "Parsed " << parsed << " scenarios\n";
}

}  // namespace
}  // namespace aim::kovaaks
