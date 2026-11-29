#include "aim/common/fuzzy_match.h"

#include <gtest/gtest.h>

namespace aim {
namespace {

TEST(FuzzyMatchTest, EmptyQueryMatchesEverything) {
  EXPECT_EQ(FuzzyMatchScore("", "anything"), 0);
}

TEST(FuzzyMatchTest, RequiresCharactersInOrder) {
  EXPECT_TRUE(FuzzyMatchScore("gs", "Gridshot").has_value());
  EXPECT_FALSE(FuzzyMatchScore("sg", "Gridshot").has_value());
  EXPECT_FALSE(FuzzyMatchScore("xyz", "Gridshot").has_value());
}

TEST(FuzzyMatchTest, CaseInsensitive) {
  EXPECT_TRUE(FuzzyMatchScore("GRID", "gridshot").has_value());
}

TEST(FuzzyMatchTest, SubstringBeatsScattered) {
  EXPECT_GT(*FuzzyMatchScore("track", "Smooth Tracking"),
            *FuzzyMatchScore("track", "Tile Rack Kit"));
}

TEST(FuzzyMatchTest, WordStartBeatsMiddle) {
  EXPECT_GT(*FuzzyMatchScore("bot", "Bot Strafe"), *FuzzyMatchScore("bot", "Robot Strafe"));
}

TEST(FuzzyMatchTest, InitialsMatch) {
  EXPECT_GT(*FuzzyMatchScore("vt", "Voltaic Tracking"), *FuzzyMatchScore("vt", "Overtime"));
}

TEST(FuzzyMatchTest, ShorterWinsTie) {
  EXPECT_GT(*FuzzyMatchScore("dot", "Dot"), *FuzzyMatchScore("dot", "Dot Extended"));
}

}  // namespace
}  // namespace aim
