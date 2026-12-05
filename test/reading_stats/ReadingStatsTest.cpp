#include <gtest/gtest.h>

#include <HalStorage.h>

#include <algorithm>

#include "ReadingStats.h"

namespace {

constexpr int64_t NOW = 1800000000;              // arbitrary fixed "now"
constexpr int32_t TZ = 6 * 3600;                 // UTC+6
constexpr int64_t DAY = 86400;

// Mirror of the aggregation's localDayIndex ((epoch + tz) / 86400) so tests
// can name days without reaching into the library's internals.
int32_t dayOf(const int64_t epoch) { return static_cast<int32_t>((epoch + TZ) / 86400); }

ReadingSessionRecord rec(const char* path, const int64_t startEpoch, const uint32_t durationSec) {
  ReadingSessionRecord r;
  r.startEpoch = startEpoch;
  r.durationSec = durationSec;
  r.startProgressBp = 100;
  r.endProgressBp = 200;
  r.bookPath = path;
  return r;
}

class StoreTest : public ::testing::Test {
 protected:
  void SetUp() override { fake::reset(); }
};

}  // namespace

// ---------------------------------------------------------------- pure core ---

TEST(ReadingStatsAggregate, EmptyRecordsGiveZeroedSummary) {
  const auto s = aggregateReadingStats({}, NOW, TZ);
  EXPECT_EQ(s.sessions, 0u);
  EXPECT_EQ(s.totalSeconds, 0u);
  EXPECT_EQ(s.distinctBooks, 0u);
  EXPECT_EQ(s.days.size(), 14u);
  EXPECT_TRUE(s.topBooks.empty());
}

TEST(ReadingStatsAggregate, UntrustedNowYieldsEmptySummary) {
  const auto s = aggregateReadingStats({rec("/a.epub", NOW - 60, 120)}, 0, TZ);
  EXPECT_EQ(s.sessions, 0u);
  EXPECT_TRUE(s.days.empty());
}

TEST(ReadingStatsAggregate, SessionTodayCountsEverywhere) {
  const auto s = aggregateReadingStats({rec("/a.epub", NOW - 60, 120)}, NOW, TZ);
  EXPECT_EQ(s.sessions, 1u);
  EXPECT_EQ(s.totalSeconds, 120u);
  EXPECT_EQ(s.todaySeconds, 120u);
  EXPECT_EQ(s.weekSeconds, 120u);
  EXPECT_EQ(s.distinctBooks, 1u);
  ASSERT_EQ(s.days.size(), 14u);
  EXPECT_EQ(s.days.back().seconds, 120u);  // last bucket is today
  ASSERT_EQ(s.topBooks.size(), 1u);
  EXPECT_EQ(s.topBooks[0].path, "/a.epub");
}

TEST(ReadingStatsAggregate, OldSessionLeavesRecentBuckets) {
  const auto s = aggregateReadingStats({rec("/a.epub", NOW - 20 * DAY, 300)}, NOW, TZ);
  EXPECT_EQ(s.totalSeconds, 300u);
  EXPECT_EQ(s.todaySeconds, 0u);
  EXPECT_EQ(s.weekSeconds, 0u);
  for (const auto& d : s.days) EXPECT_EQ(d.seconds, 0u);
}

TEST(ReadingStatsAggregate, LocalMidnightBoundaryUsesTzOffset) {
  // One hour before local midnight: with UTC+6 that is 18:00 UTC today but
  // 00:00 local tomorrow boundary math puts it in the previous local day.
  const int64_t localMidnightUtc = (NOW + TZ) / DAY * DAY - TZ;  // today's 00:00 local, in UTC
  const auto s = aggregateReadingStats({rec("/a.epub", localMidnightUtc - 3600, 60)}, NOW, TZ);
  ASSERT_EQ(s.days.size(), 14u);
  EXPECT_EQ(s.days.back().seconds, 0u);          // nothing today
  EXPECT_EQ(s.days[s.days.size() - 2].seconds, 60u);  // everything yesterday
  EXPECT_EQ(s.todaySeconds, 0u);
  EXPECT_EQ(s.weekSeconds, 60u);                 // but still inside the week
}

TEST(ReadingStatsAggregate, TopBooksSortedAndCapped) {
  std::vector<ReadingSessionRecord> records;
  for (int i = 0; i < 12; ++i) {
    const std::string path = "/book" + std::to_string(i) + ".epub";
    records.push_back(rec(path.c_str(), NOW - 60, static_cast<uint32_t>((i + 1) * 10)));
  }
  const auto s = aggregateReadingStats(records, NOW, TZ);
  EXPECT_EQ(s.distinctBooks, 12u);
  ASSERT_EQ(s.topBooks.size(), 10u);
  EXPECT_EQ(s.topBooks[0].seconds, 120u);
  for (size_t i = 1; i < s.topBooks.size(); ++i) {
    EXPECT_GE(s.topBooks[i - 1].seconds, s.topBooks[i].seconds);
  }
}

// ---------------------------------------------------- dashboard extensions ---

// NOW must resolve to a local day-of-month so the month grid can be checked
// against the calendar length independently of the aggregation.
TEST(ReadingStatsAggregate, MonthGridSpansTheWholeMonth) {
  const int32_t today = dayOf(NOW);
  const auto s = aggregateReadingStats({rec("/a.epub", NOW - 60, 120)}, NOW, TZ);
  ASSERT_FALSE(s.monthDays.empty());
  // Contiguous grid: front..back with no gaps.
  EXPECT_EQ(s.monthDays.front().dayIndex + s.monthDays.size() - 1, static_cast<size_t>(s.monthDays.back().dayIndex));
  // The grid covers the whole month: today falls inside, and future days of
  // the month are included as empty cells (the sleep dashboard draws them as
  // dashed placeholders, like the reference design).
  EXPECT_LE(s.monthDays.front().dayIndex, today);
  EXPECT_GE(s.monthDays.back().dayIndex, today);
  EXPECT_LT(s.monthDays.back().dayIndex - today, 31);
  EXPECT_EQ(s.monthDays[today - s.monthDays.front().dayIndex].dayIndex, today);
}

TEST(ReadingStatsAggregate, MonthGridBucketsTodaySessions) {
  const auto s = aggregateReadingStats({rec("/a.epub", NOW - 60, 120)}, NOW, TZ);
  const int32_t today = dayOf(NOW);
  uint32_t bucketForToday = 0;
  for (const auto& md : s.monthDays) {
    if (md.dayIndex == today) bucketForToday = md.seconds;
  }
  EXPECT_EQ(bucketForToday, 120u);
  // Days before today stay empty in this single-session scenario.
  uint32_t others = 0;
  for (const auto& md : s.monthDays) {
    if (md.dayIndex != today) others += md.seconds;
  }
  EXPECT_EQ(others, 0u);
}

TEST(ReadingStatsAggregate, MonthGridSeesRecordsOlderThan14Days) {
  // Local date at NOW is the 15th, so at NOW+DAY it is the 16th: a record
  // 15 days back lands on the 1st of the SAME month — outside the 14-day
  // summary window but still on the calendar grid (a long streak would
  // otherwise show empty cells for those days).
  const int64_t now = NOW + DAY;
  const auto s = aggregateReadingStats({rec("/a.epub", now - 15 * DAY, 300)}, now, TZ);
  ASSERT_FALSE(s.monthDays.empty());
  EXPECT_EQ(s.monthDays.front().dayIndex, dayOf(now) - 15);
  EXPECT_EQ(s.monthDays.front().seconds, 300u);
}

TEST(ReadingStatsAggregate, StreakCountsConsecutiveReadingDays) {
  const int32_t today = dayOf(NOW);
  std::vector<ReadingSessionRecord> records;
  // Days -4..-1 and today have reading; -5 and older do not -> streak = 5.
  for (int age = 4; age >= 0; --age) {
    records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - age) * DAY + 3600, 60));
  }
  records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - 7) * DAY + 3600, 60));  // older, breaks nothing
  const auto s = aggregateReadingStats(records, NOW, TZ);
  EXPECT_EQ(s.streakDays, 5u);
}

TEST(ReadingStatsAggregate, StreakSurvivesTodayWithoutReading) {
  const int32_t today = dayOf(NOW);
  std::vector<ReadingSessionRecord> records;
  // Reading yesterday and the day before, none today yet: the streak through
  // yesterday still counts (the day is not over).
  records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - 1) * DAY + 3600, 60));
  records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - 2) * DAY + 3600, 60));
  const auto s = aggregateReadingStats(records, NOW, TZ);
  EXPECT_EQ(s.streakDays, 2u);
}

TEST(ReadingStatsAggregate, StreakBreaksOnEmptyDay) {
  const int32_t today = dayOf(NOW);
  std::vector<ReadingSessionRecord> records;
  records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - 1) * DAY + 3600, 60));
  records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - 3) * DAY + 3600, 60));  // gap at -2
  const auto s = aggregateReadingStats(records, NOW, TZ);
  EXPECT_EQ(s.streakDays, 1u);
}

TEST(ReadingStatsAggregate, StreakSpansBeyondThe14DayWindow) {
  // The dashboard streak comes from ALL records, not the 14-day summary
  // window: 20 consecutive days ending today must read as 20, not clamp.
  const int32_t today = dayOf(NOW);
  std::vector<ReadingSessionRecord> records;
  for (int age = 19; age >= 0; --age) {
    records.push_back(rec("/a.epub", (static_cast<int64_t>(today) - age) * DAY + 3600, 60));
  }
  const auto s = aggregateReadingStats(records, NOW, TZ);
  EXPECT_EQ(s.streakDays, 20u);
}

TEST(ReadingStatsAggregate, TodayBooksPerBookMinutes) {
  const auto s = aggregateReadingStats(
      {
          rec("/a.epub", NOW - 60, 300),
          rec("/a.epub", NOW - 30, 120),
          rec("/b.epub", NOW - 40, 90),
          rec("/c.epub", NOW - DAY, 500),  // yesterday: not a today row
      },
      NOW, TZ);
  ASSERT_EQ(s.todayBooks.size(), 2u);
  EXPECT_EQ(s.todayBooks[0].path, "/a.epub");  // seconds descending
  EXPECT_EQ(s.todayBooks[0].seconds, 420u);
  EXPECT_EQ(s.todayBooks[1].path, "/b.epub");
  EXPECT_EQ(s.todayBooks[1].seconds, 90u);
}

// ------------------------------------------------------------- store (fake FS) ---

TEST_F(StoreTest, AddSessionsRoundTripsThroughTheFile) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 100, 200));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 180u);
  EXPECT_EQ(s.distinctBooks, 2u);
}

TEST_F(StoreTest, UpdatePathRepointsExistingRecords) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.updatePath("/old.epub", "/new.epub"));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  ASSERT_EQ(s.topBooks.size(), 1u);
  EXPECT_EQ(s.topBooks[0].path, "/new.epub");
}

TEST_F(StoreTest, UpdatePathWithoutStoreIsANoOp) {
  EXPECT_TRUE(ReadingStatsStore::getInstance().updatePath("/old.epub", "/new.epub"));
}

TEST_F(StoreTest, TornTailRecordIsDropped) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  // Corrupt: chop the file mid-record (power loss mid-append).
  auto& bytes = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  bytes.resize(bytes.size() - 3);

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 0u);

  // The store recovers: the next append truncates the torn tail first, so the
  // new record never gets stranded behind unreadable bytes.
  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 1u);
  EXPECT_EQ(s.totalSeconds, 60u);
  // Nothing but the header and the one clean record remains.
  const auto& healed = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  EXPECT_EQ(healed.size(), 8u + 20u + 7u);
}

TEST_F(StoreTest, AppendKeepsExistingBytesAndGrowsByOneRecord) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  const auto before = fake::files["/.crosspoint/reading_stats.bin"]->bytes;

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 100, 200));

  const auto& after = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  // Grew by exactly one record (20 fixed + path bytes); the previous bytes
  // are untouched — a true append, not a full-file rewrite.
  ASSERT_EQ(after.size(), before.size() + 20u + 7u);
  EXPECT_TRUE(std::equal(before.begin(), before.end(), after.begin()));
}

TEST_F(StoreTest, FailedAppendWriteFallsBackToRewrite) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  fake::failWritePath = "/.crosspoint/reading_stats.bin";  // one-shot

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 100, 200));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 180u);
}

TEST_F(StoreTest, ShortGarbageFileStartsFreshOnAppend) {
  fake::add("/.crosspoint/reading_stats.bin", "bad");  // shorter than the header
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 1u);
}

TEST_F(StoreTest, LoadCompactsMergedDayBookRows) {
  auto& store = ReadingStatsStore::getInstance();
  // 100 local days x 2 sessions of the same book: 200 records, half redundant.
  for (int d = 0; d < 100; ++d) {
    ASSERT_TRUE(store.addSession("/a.epub", NOW - d * DAY, 120, 0, 100));
    ASSERT_TRUE(store.addSession("/a.epub", NOW - d * DAY - 3600, 60, 100, 200));
  }

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  // Past the threshold with >=25% savings: the store was rewritten merged,
  // and the summary reflects it (session count included). Totals survive.
  EXPECT_EQ(s.sessions, 100u);
  EXPECT_EQ(s.totalSeconds, 100u * 180u);
  const auto& bytes = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  EXPECT_EQ(bytes.size(), 8u + 100u * (20u + 7u));

  // A second load sees the already-compacted store, same numbers.
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 100u);
  EXPECT_EQ(s.totalSeconds, 100u * 180u);
}

TEST_F(StoreTest, LoadSkipsCompactionWhenNothingMerges) {
  auto& store = ReadingStatsStore::getInstance();
  // 160 sessions, one per local day: past the record threshold but nothing
  // to merge, so the store must stay untouched.
  for (int d = 0; d < 160; ++d) {
    ASSERT_TRUE(store.addSession("/a.epub", NOW - d * DAY, 60, 0, 100));
  }
  const auto before = fake::files["/.crosspoint/reading_stats.bin"]->bytes.size();

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 160u);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes.size(), before);
}

TEST_F(StoreTest, GarbageFileStartsFreshOnAppend) {
  fake::add("/.crosspoint/reading_stats.bin", "not a stats file at all");
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 1u);
}
