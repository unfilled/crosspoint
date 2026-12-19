#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "ReadingSpeed.h"

namespace {

TEST(ReadingSpeed, SampleUsesSourceBytesAndPositiveProgress) {
  ReadingSpeedSample sample;
  ASSERT_TRUE(makeReadingSpeedSample(1000000, 120, 1000, 2000, sample));
  EXPECT_EQ(sample.bytesRead, 100000U);
  EXPECT_EQ(sample.durationSec, 120U);
}

TEST(ReadingSpeed, SampleRejectsUnrepresentativeSessions) {
  ReadingSpeedSample sample;
  EXPECT_FALSE(makeReadingSpeedSample(1000000, 59, 1000, 2000, sample));
  EXPECT_FALSE(makeReadingSpeedSample(1000000, 60, 1000, 1000, sample));
  EXPECT_FALSE(makeReadingSpeedSample(1000000, 60, 2000, 1000, sample));
  EXPECT_FALSE(makeReadingSpeedSample(1000000, 60, 9000, 10000, sample));
  EXPECT_FALSE(makeReadingSpeedSample(0, 60, 1000, 2000, sample));
  EXPECT_FALSE(makeReadingSpeedSample(1, 60, 0, 1, sample));  // positive delta rounds to zero source bytes
}

TEST(ReadingSpeed, PercentileUsesNearestRankPerSessionSpeed) {
  std::vector<ReadingSpeedSample> samples;
  for (uint64_t speed : {500U, 100U, 400U, 200U, 300U}) {
    samples.push_back({speed * 100, 100});
  }
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 10), 100000U);
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 50), 300000U);
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 90), 500000U);
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 0), 0U);
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 101), 0U);
}

TEST(ReadingSpeed, PercentileRequiresFiveValidSamples) {
  std::vector<ReadingSpeedSample> samples(4, {10000, 100});
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 50), 0U);
  samples.push_back({0, 100});
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 50), 0U);
  samples.back() = {50000, 100};
  EXPECT_EQ(readingSpeedPercentileMilliBps(samples, 50), 100000U);
}

TEST(ReadingSpeed, RemainingTimeUsesUnreadSourceBytesAndRoundsUp) {
  uint64_t seconds = 0;
  ASSERT_TRUE(readingSpeedRemainingSeconds(1000000, 50, 100000, seconds));
  EXPECT_EQ(seconds, 5000U);
  ASSERT_TRUE(readingSpeedRemainingSeconds(1000000, -1, 100000, seconds));
  EXPECT_EQ(seconds, 10000U);
  ASSERT_TRUE(readingSpeedRemainingSeconds(1000000, 100, 100000, seconds));
  EXPECT_EQ(seconds, 0U);
  ASSERT_TRUE(readingSpeedRemainingSeconds(1000, 0, 333, seconds));
  EXPECT_EQ(seconds, 3004U);
}

TEST(ReadingSpeed, RemainingTimeIsUnavailableWithoutSizeOrSpeed) {
  uint64_t seconds = 123;
  EXPECT_FALSE(readingSpeedRemainingSeconds(1000, 0, 0, seconds));
  EXPECT_EQ(seconds, 0U);
  EXPECT_FALSE(readingSpeedRemainingSeconds(0, 0, 100000, seconds));
  EXPECT_EQ(seconds, 0U);
}

TEST(ReadingSpeed, EtaFormatsHoursAndSubHourRemainder) {
  std::string eta;
  ASSERT_TRUE(formatReadingSpeedEta(2880000, 50, 100000, eta));
  EXPECT_EQ(eta, "~4 h");
  ASSERT_TRUE(formatReadingSpeedEta(359900, 0, 100000, eta));
  EXPECT_EQ(eta, "<1 h");
}

TEST(ReadingSpeed, EtaIsUnavailableWhenFinishedOrWithoutEstimate) {
  std::string eta = "stale";
  EXPECT_FALSE(formatReadingSpeedEta(1000000, 100, 100000, eta));
  EXPECT_TRUE(eta.empty());
  EXPECT_FALSE(formatReadingSpeedEta(1000000, 50, 0, eta));
  EXPECT_TRUE(eta.empty());
}

}  // namespace
