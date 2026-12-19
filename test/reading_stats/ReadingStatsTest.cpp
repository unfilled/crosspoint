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

std::vector<uint8_t> serializeRawV1(const std::vector<ReadingSessionRecord>& records) {
  std::vector<uint8_t> out{'R', 'S', 'B', '1', 1, 0, 0, 0};
  auto put16 = [](uint8_t* p, const uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
  };
  auto put32 = [](uint8_t* p, const uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  };
  auto put64 = [](uint8_t* p, const uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
  };
  for (const auto& r : records) {
    uint8_t fixed[20] = {};
    put64(fixed, static_cast<uint64_t>(r.startEpoch));
    put32(fixed + 8, r.durationSec);
    put16(fixed + 12, r.startProgressBp);
    put16(fixed + 14, r.endProgressBp);
    put16(fixed + 16, static_cast<uint16_t>(r.bookPath.size()));
    out.insert(out.end(), fixed, fixed + sizeof(fixed));
    out.insert(out.end(), r.bookPath.begin(), r.bookPath.end());
  }
  return out;
}

void setRawBytes(const std::vector<uint8_t>& bytes) {
  fake::add("/.crosspoint/reading_stats.bin",
            std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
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

TEST(ReadingStatsAggregate, FinishedBooksCountsDistinctComplete) {
  // A book counts once no matter how many sessions ended at 100%; 99.99% is
  // not finished.
  auto a1 = rec("/a.epub", NOW - 120, 60);
  a1.endProgressBp = 10000;
  auto a2 = rec("/a.epub", NOW - 60, 60);  // default 200 bp: same book, still one
  auto b = rec("/b.epub", NOW - 60, 60);
  b.endProgressBp = 9999;
  auto c = rec("/c.epub", NOW - 60, 60);
  c.endProgressBp = 10000;

  const auto s = aggregateReadingStats({a1, a2, b, c}, NOW, TZ);
  EXPECT_EQ(s.distinctBooks, 3u);
  EXPECT_EQ(s.finishedBooks, 2u);
}

TEST(ReadingStatsAggregate, BooksListAllBooksSortedWithFinishedFlags) {
  auto a = rec("/a.epub", NOW - 120, 60);
  a.endProgressBp = 10000;
  auto b1 = rec("/b.epub", NOW - 60, 30);
  auto b2 = rec("/b.epub", NOW - 30, 90);  // b totals 120: above a
  auto c = rec("/c.epub", NOW - 60, 10);
  c.endProgressBp = 9999;  // not finished

  const auto s = aggregateReadingStats({a, b1, b2, c}, NOW, TZ);
  ASSERT_EQ(s.books.size(), 3u);
  EXPECT_EQ(s.books[0].path, "/b.epub");
  EXPECT_EQ(s.books[0].seconds, 120u);
  EXPECT_FALSE(s.books[0].finished);
  EXPECT_EQ(s.books[1].path, "/a.epub");
  EXPECT_TRUE(s.books[1].finished);
  EXPECT_EQ(s.books[2].path, "/c.epub");
  EXPECT_FALSE(s.books[2].finished);
  // topBooks is the capped prefix of the same ordering.
  ASSERT_EQ(s.topBooks.size(), 3u);
  EXPECT_EQ(s.topBooks[0].path, s.books[0].path);
}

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

TEST_F(StoreTest, LoadRawSessionsDoesNotRequireMonthlyHistory) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 100, 200));
  fake::add("/.crosspoint/reading_stats_monthly.bin", "invalid monthly data");

  std::vector<ReadingSessionRecord> records;
  ASSERT_TRUE(store.loadRawSessions(records));
  ASSERT_EQ(records.size(), 2u);
  EXPECT_EQ(records[0].bookPath, "/a.epub");
  EXPECT_EQ(records[1].bookPath, "/b.epub");
  const auto& monthlyBytes = fake::files["/.crosspoint/reading_stats_monthly.bin"]->bytes;
  EXPECT_EQ(std::string(monthlyBytes.begin(), monthlyBytes.end()), "invalid monthly data");
}

TEST_F(StoreTest, LoadRawSessionsClearsOutputWhenStoreIsAbsent) {
  std::vector<ReadingSessionRecord> records{rec("/stale.epub", NOW, 60)};
  EXPECT_FALSE(ReadingStatsStore::getInstance().loadRawSessions(records));
  EXPECT_TRUE(records.empty());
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
  EXPECT_EQ(healed.size(), 8u + 20u + 7u + 12u);
}

TEST_F(StoreTest, CurrentRecordHasStandardCrcFooter) {
  ASSERT_TRUE(ReadingStatsStore::getInstance().addSession("/a.epub", NOW - 60, 120, 0, 100));

  const auto& bytes = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  // Independently calculated CRC-32/ISO-HDLC of the 20-byte fixed part + path.
  const uint8_t expected[] = {'R', 'S', 'F', '1', 27, 0, 0, 0, 0xEB, 0x66, 0x05, 0x47};
  ASSERT_GE(bytes.size(), sizeof(expected));
  EXPECT_TRUE(std::equal(expected, expected + sizeof(expected), bytes.end() - sizeof(expected)));
}

TEST_F(StoreTest, AppendKeepsExistingBytesAndGrowsByOneRecord) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  const auto before = fake::files["/.crosspoint/reading_stats.bin"]->bytes;

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 100, 200));

  const auto& after = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  // Grew by exactly one framed record; the previous bytes are untouched — a
  // true append, not a full-file rewrite.
  ASSERT_EQ(after.size(), before.size() + 20u + 7u + 12u);
  EXPECT_TRUE(std::equal(before.begin(), before.end(), after.begin()));
}

TEST_F(StoreTest, V1StoreMigratesOnAppendWithoutLosingSessions) {
  auto& store = ReadingStatsStore::getInstance();
  const auto oldBytes = serializeRawV1({rec("/a.epub", NOW - 60, 120), rec("/old.epub", NOW - 50, 30)});
  setRawBytes(oldBytes);

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 150u);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes, oldBytes);  // reads do not migrate

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));

  const auto& migrated = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  ASSERT_GE(migrated.size(), 8u);
  EXPECT_EQ(migrated[4], 2u);
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 3u);
  EXPECT_EQ(s.totalSeconds, 210u);
  EXPECT_EQ(s.distinctBooks, 3u);
}

TEST_F(StoreTest, EveryTornByteOfSecondRecordIsRepaired) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession("/b.epub", NOW - 50, 30, 0, 100));
  const auto complete = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  constexpr size_t FIRST_END = 8 + 20 + 7 + 12;
  constexpr size_t HEALED_BYTES = FIRST_END + 20 + 7 + 12;

  for (size_t cut = FIRST_END; cut < complete.size(); ++cut) {
    fake::reset();
    setRawBytes(std::vector<uint8_t>(complete.begin(), complete.begin() + static_cast<std::ptrdiff_t>(cut)));
    ASSERT_TRUE(store.addSession("/c.epub", NOW - 30, 60, 0, 100)) << "cut at " << cut;

    const auto& healed = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
    ASSERT_EQ(healed.size(), HEALED_BYTES) << "cut at " << cut;
    EXPECT_TRUE(std::equal(complete.begin(), complete.begin() + FIRST_END, healed.begin())) << "cut at " << cut;
    ReadingStatsSummary s;
    ASSERT_TRUE(store.loadSummary(NOW, TZ, s)) << "cut at " << cut;
    EXPECT_EQ(s.sessions, 2u) << "cut at " << cut;
    EXPECT_EQ(s.totalSeconds, 180u) << "cut at " << cut;
    EXPECT_EQ(s.distinctBooks, 2u) << "cut at " << cut;
  }
}

TEST_F(StoreTest, MaxPathTornRecordFitsTheTailWindow) {
  auto& store = ReadingStatsStore::getInstance();
  const std::string pathA(512, 'a');
  const std::string pathB(512, 'b');
  const std::string pathC(512, 'c');
  ASSERT_TRUE(store.addSession(pathA, NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession(pathB, NOW - 50, 30, 0, 100));
  const auto complete = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  constexpr size_t FIRST_END = 8 + 20 + 512 + 12;
  constexpr size_t RECORD_BYTES = 20 + 512 + 12;
  const size_t cuts[] = {FIRST_END + 20, complete.size() - 13, complete.size() - 1};

  for (const size_t cut : cuts) {
    fake::reset();
    setRawBytes(std::vector<uint8_t>(complete.begin(), complete.begin() + static_cast<std::ptrdiff_t>(cut)));
    ASSERT_TRUE(store.addSession(pathC, NOW - 30, 60, 0, 100)) << "cut at " << cut;

    const auto& healed = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
    ASSERT_EQ(healed.size(), FIRST_END + RECORD_BYTES) << "cut at " << cut;
    EXPECT_TRUE(std::equal(complete.begin(), complete.begin() + FIRST_END, healed.begin())) << "cut at " << cut;
    ReadingStatsSummary s;
    ASSERT_TRUE(store.loadSummary(NOW, TZ, s)) << "cut at " << cut;
    EXPECT_EQ(s.sessions, 2u) << "cut at " << cut;
    EXPECT_EQ(s.totalSeconds, 180u) << "cut at " << cut;
  }
}

TEST_F(StoreTest, FooterMagicInsideTornPathDoesNotConfuseAppend) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession("/RSF1/RSF1.epub", NOW - 50, 30, 0, 100));
  auto damaged = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  damaged.resize(damaged.size() - 12);  // scan meets both false path markers before the valid first footer
  setRawBytes(damaged);

  ASSERT_TRUE(store.addSession("/c.epub", NOW - 30, 60, 0, 100));

  const auto& healed = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  ASSERT_EQ(healed.size(), 8u + 2u * (20u + 7u + 12u));
  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 180u);
  EXPECT_EQ(s.distinctBooks, 2u);
}

TEST_F(StoreTest, CorruptLastFooterDropsOnlyThatRecord) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(store.addSession("/b.epub", NOW - 50, 30, 0, 100));
  const auto complete = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  constexpr size_t FIRST_END = 8 + 20 + 7 + 12;
  const size_t offsets[] = {complete.size() - 12,  // footer magic
                            complete.size() - 8,   // body length
                            complete.size() - 1,   // CRC
                            FIRST_END + 20};       // body covered by CRC

  for (const size_t offset : offsets) {
    fake::reset();
    auto damaged = complete;
    damaged[offset] ^= 0x01;
    setRawBytes(damaged);
    ASSERT_TRUE(store.addSession("/c.epub", NOW - 30, 60, 0, 100)) << "corruption at " << offset;

    const auto& healed = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
    ASSERT_EQ(healed.size(), FIRST_END + 20u + 7u + 12u) << "corruption at " << offset;
    EXPECT_TRUE(std::equal(complete.begin(), complete.begin() + FIRST_END, healed.begin()));
    ReadingStatsSummary s;
    ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
    EXPECT_EQ(s.sessions, 2u);
    EXPECT_EQ(s.totalSeconds, 180u);
  }
}

TEST_F(StoreTest, MissingFooterInTailWindowUsesFullRewriteFallback) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  auto& damaged = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  damaged.insert(damaged.end(), 1200, 'x');  // push the valid footer beyond the bounded window

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 180u);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes.size(), 2u * (8u + 20u + 7u + 12u) - 8u);
}

TEST_F(StoreTest, TailBufferAllocationFailureFallsBackToRewrite) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  fake::failAlloc = 0;

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 180u);
}

TEST_F(StoreTest, ColdAppendReadsOnlyHeaderAndBoundedTail) {
  auto& store = ReadingStatsStore::getInstance();
  for (int i = 0; i < 200; ++i) {
    ASSERT_TRUE(store.addSession("/a.epub", NOW - 60 + i, 60, 0, 100));
  }
  fake::resetIoCounters();

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));

  EXPECT_EQ(fake::reads, 2u);  // one header read + one <=1088-byte tail read
  EXPECT_EQ(fake::seeks, 2u);  // header and tail; no per-record seeks
}

TEST_F(StoreTest, HeaderOnlyCurrentStoreAcceptsFirstAppend) {
  setRawBytes({'R', 'S', 'B', '1', 2, 0, 0, 0});
  auto& store = ReadingStatsStore::getInstance();

  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 1u);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes.size(), 8u + 20u + 7u + 12u);
}

TEST_F(StoreTest, UnknownVersionStartsFreshOnAppend) {
  setRawBytes({'R', 'S', 'B', '1', 99, 0, 0, 0, 1, 2, 3});

  ASSERT_TRUE(ReadingStatsStore::getInstance().addSession("/a.epub", NOW - 60, 120, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(ReadingStatsStore::getInstance().loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 1u);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes[4], 2u);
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
  // 40 local days x 4 sessions of the same book: 160 records, 3/4 redundant.
  // The window stays inside the current + previous month so the rollover
  // does not fold the rows away before compaction gets a chance.
  for (int d = 0; d < 40; ++d) {
    for (int sess = 0; sess < 4; ++sess) {
      ASSERT_TRUE(store.addSession("/a.epub", NOW - d * DAY - sess * 3600, 60, 0, 100));
    }
  }

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  // Past the threshold with >=25% savings: the store was rewritten merged,
  // and the summary reflects it (session count included). Totals survive.
  EXPECT_EQ(s.sessions, 40u);
  EXPECT_EQ(s.totalSeconds, 160u * 60u);
  const auto& bytes = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  EXPECT_EQ(bytes.size(), 8u + 40u * (20u + 7u + 12u));

  // A second load sees the already-compacted store, same numbers.
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.sessions, 40u);
  EXPECT_EQ(s.totalSeconds, 160u * 60u);
}

TEST_F(StoreTest, LoadSkipsCompactionWhenNothingMerges) {
  auto& store = ReadingStatsStore::getInstance();
  // 160 sessions on distinct (day, book) pairs — past the record threshold
  // but nothing to merge, so the store must stay untouched. 40 days x 4
  // books stays inside the rollover window.
  for (int d = 0; d < 40; ++d) {
    for (int b = 0; b < 4; ++b) {
      const std::string path = "/b" + std::to_string(b) + ".epub";
      ASSERT_TRUE(store.addSession(path, NOW - d * DAY - b * 3600, 60, 0, 100));
    }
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

// ------------------------------------------------------- monthly rollups ---

ReadingStatsMonthRollup rollup(const uint16_t year, const uint8_t month) {
  ReadingStatsMonthRollup r;
  r.year = year;
  r.month = month;
  r.totalSeconds = 12345;
  r.sessionCount = 42;
  r.dayMask = 0x0000000Fu;  // days 1..4
  r.maxStreakDays = 4;
  r.books.push_back({"/a.epub", 8000});
  r.books.push_back({"/dir/b fb2.epub", 4345});
  return r;
}

void expectRollupEq(const ReadingStatsMonthRollup& a, const ReadingStatsMonthRollup& b) {
  EXPECT_EQ(a.year, b.year);
  EXPECT_EQ(a.month, b.month);
  EXPECT_EQ(a.totalSeconds, b.totalSeconds);
  EXPECT_EQ(a.sessionCount, b.sessionCount);
  EXPECT_EQ(a.dayMask, b.dayMask);
  EXPECT_EQ(a.maxStreakDays, b.maxStreakDays);
  ASSERT_EQ(a.books.size(), b.books.size());
  for (size_t i = 0; i < a.books.size(); ++i) {
    EXPECT_EQ(a.books[i].path, b.books[i].path);
    EXPECT_EQ(a.books[i].seconds, b.books[i].seconds);
    EXPECT_EQ(a.books[i].finished, b.books[i].finished);
  }
}

TEST(MonthRollups, RoundTripEmpty) {
  const auto bytes = serializeMonthRollups({});
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  EXPECT_TRUE(out.empty());
}

TEST(MonthRollups, RoundTripPreservesEveryField) {
  std::vector<ReadingStatsMonthRollup> in;
  in.push_back(rollup(2026, 10));
  in.push_back(rollup(2026, 11));
  in.back().books.clear();  // a month with no books must round-trip too
  in.push_back(rollup(2027, 1));

  const auto bytes = serializeMonthRollups(in);
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  ASSERT_EQ(out.size(), 3u);
  for (size_t i = 0; i < in.size(); ++i) expectRollupEq(in[i], out[i]);
}

TEST(MonthRollups, RoundTripUtf8AndMaxLengthPaths) {
  ReadingStatsMonthRollup r = rollup(2026, 2);
  r.books[0].path = "/книги/Десятая жертва.epub";
  r.books[1].path.assign(512, 'x');  // on-disk path cap
  const auto bytes = serializeMonthRollups({r});
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(r, out[0]);
}

// Pre-v2 image (no per-book flags byte): proves the parser still accepts the
// old file and the store migrates it to the current version on read.
std::vector<uint8_t> serializeMonthRollupsV1(const std::vector<ReadingStatsMonthRollup>& rollups) {
  std::vector<uint8_t> out;
  auto put16 = [&out](const uint16_t v) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
  };
  auto put32 = [&out](const uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const uint8_t magic[4] = {'R', 'S', 'M', '1'};
  out.insert(out.end(), magic, magic + 4);
  put32(1);  // v1: no flags byte in book entries
  for (const auto& r : rollups) {
    put16(r.year);
    out.push_back(r.month);
    out.push_back(0);
    put32(r.totalSeconds);
    put32(r.sessionCount);
    put32(r.dayMask);
    put16(r.maxStreakDays);
    put16(static_cast<uint16_t>(r.books.size()));
    for (const auto& b : r.books) {
      put32(b.seconds);
      put16(static_cast<uint16_t>(b.path.size()));
      out.insert(out.end(), b.path.begin(), b.path.end());
    }
  }
  return out;
}

TEST(MonthRollups, RoundTripPreservesFinishedFlags) {
  ReadingStatsMonthRollup r = rollup(2026, 10);
  r.books[0].finished = true;
  const auto bytes = serializeMonthRollups({r});
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(r, out[0]);
  EXPECT_TRUE(out[0].books[0].finished);
  EXPECT_FALSE(out[0].books[1].finished);
}

TEST(MonthRollups, V1FileParsesWithBooksNotFinished) {
  const std::vector<ReadingStatsMonthRollup> in{rollup(2026, 10)};
  const auto bytes = serializeMonthRollupsV1(in);
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(in[0], out[0]);  // every field intact; flags default to false
  EXPECT_FALSE(out[0].books[0].finished);
  EXPECT_FALSE(out[0].books[1].finished);
}

TEST(MonthRollups, ParseRejectsBadMagic) {
  auto bytes = serializeMonthRollups({rollup(2026, 10)});
  bytes[0] = 'X';
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(parseMonthRollups(bytes.data(), bytes.size(), out));
  EXPECT_TRUE(out.empty());
}

TEST(MonthRollups, ParseRejectsUnknownVersion) {
  auto bytes = serializeMonthRollups({rollup(2026, 10)});
  bytes[4] = 99;
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(parseMonthRollups(bytes.data(), bytes.size(), out));
}

TEST(MonthRollups, ParseRejectsTruncationAtAnyPoint) {
  const auto bytes = serializeMonthRollups({rollup(2026, 10)});
  std::vector<ReadingStatsMonthRollup> out;
  // Every strict prefix shorter than the full image must fail — except the
  // bare 8-byte header, which is a valid empty store. The fixed record part
  // and each book entry are all bounds-checked.
  for (size_t cut = 0; cut < bytes.size(); ++cut) {
    if (cut == 8u) continue;
    EXPECT_FALSE(parseMonthRollups(bytes.data(), cut, out)) << "cut at " << cut;
  }
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
}

TEST(MonthRollups, ParseRejectsInvalidMonth) {
  auto bytes = serializeMonthRollups({rollup(2026, 10)});
  bytes[8 + 2] = 13;  // first record, month field
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(parseMonthRollups(bytes.data(), bytes.size(), out));
}

TEST(MonthRollups, ParseRejectsZeroPathLen) {
  auto bytes = serializeMonthRollups({rollup(2026, 10)});
  // First record starts at 8; fixed part is 20 bytes, then book 0:
  // u32 seconds, u16 pathLen.
  bytes[8 + 20 + 4] = 0;
  bytes[8 + 20 + 5] = 0;
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(parseMonthRollups(bytes.data(), bytes.size(), out));
}

TEST_F(StoreTest, MonthlyRollupsRoundTripThroughTheFile) {
  auto& store = ReadingStatsStore::getInstance();
  std::vector<ReadingStatsMonthRollup> in;
  in.push_back(rollup(2026, 10));
  in.push_back(rollup(2026, 11));
  ASSERT_TRUE(store.storeMonthRollups(in));

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 2u);
  expectRollupEq(in[0], out[0]);
  expectRollupEq(in[1], out[1]);
}

TEST_F(StoreTest, MonthlyRollupsMissingFileReadsAsAbsent) {
  auto& store = ReadingStatsStore::getInstance();
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(store.loadMonthRollups(out));
  EXPECT_TRUE(out.empty());
}

TEST_F(StoreTest, UpdatePathRepointsRawAndMonthlyRecords) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", NOW - 60, 120, 0, 100));
  auto original = rollup(2026, 10);
  original.books[0].path = "/old.epub";
  ASSERT_TRUE(store.storeMonthRollups({original}));

  ASSERT_TRUE(store.updatePath("/old.epub", "/new.epub"));

  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));
  ASSERT_EQ(summary.topBooks.size(), 1u);
  EXPECT_EQ(summary.topBooks[0].path, "/new.epub");
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].books[0].path, "/new.epub");
  EXPECT_EQ(out[0].books[1].path, "/dir/b fb2.epub");
}

TEST_F(StoreTest, UpdatePathRepointsMonthlyRecordsWithoutRawStore) {
  auto& store = ReadingStatsStore::getInstance();
  auto original = rollup(2026, 10);
  original.books[0].path = "/old.epub";
  ASSERT_TRUE(store.storeMonthRollups({original}));
  ASSERT_FALSE(Storage.exists("/.crosspoint/reading_stats.bin"));

  ASSERT_TRUE(store.updatePath("/old.epub", "/new.epub"));

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].books[0].path, "/new.epub");
}

TEST_F(StoreTest, RawBackupIsRecoveredWhenMainFileIsMissing) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(Storage.rename("/.crosspoint/reading_stats.bin", "/.crosspoint/reading_stats.bak"));

  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));
  EXPECT_EQ(summary.sessions, 1u);
  EXPECT_EQ(summary.totalSeconds, 120u);
  EXPECT_TRUE(Storage.exists("/.crosspoint/reading_stats.bin"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/reading_stats.bak"));
}

TEST_F(StoreTest, AddSessionRecoversRawBackupBeforeAppending) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(Storage.rename("/.crosspoint/reading_stats.bin", "/.crosspoint/reading_stats.bak"));

  ASSERT_TRUE(store.addSession("/b.epub", NOW - 30, 60, 0, 100));

  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));
  EXPECT_EQ(summary.sessions, 2u);
  EXPECT_EQ(summary.totalSeconds, 180u);
}

TEST_F(StoreTest, MonthlyBackupIsRecoveredWhenMainFileIsMissing) {
  auto& store = ReadingStatsStore::getInstance();
  const auto original = rollup(2026, 10);
  ASSERT_TRUE(store.storeMonthRollups({original}));
  ASSERT_TRUE(Storage.rename("/.crosspoint/reading_stats_monthly.bin", "/.crosspoint/reading_stats_monthly.bak"));

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(original, out[0]);
  EXPECT_TRUE(Storage.exists("/.crosspoint/reading_stats_monthly.bin"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/reading_stats_monthly.bak"));
}

TEST_F(StoreTest, FailedRawPromotionRestoresPreviousStore) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", NOW - 60, 120, 0, 100));
  fake::failRename = 1;  // final -> backup succeeds; temp -> final fails

  EXPECT_FALSE(store.updatePath("/old.epub", "/new.epub"));

  EXPECT_TRUE(Storage.exists("/.crosspoint/reading_stats.bin"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/reading_stats.bak"));
  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));
  ASSERT_EQ(summary.topBooks.size(), 1u);
  EXPECT_EQ(summary.topBooks[0].path, "/old.epub");
}

TEST_F(StoreTest, FailedMonthlyPromotionRestoresPreviousStore) {
  auto& store = ReadingStatsStore::getInstance();
  const auto original = rollup(2026, 10);
  ASSERT_TRUE(store.storeMonthRollups({original}));
  fake::failRename = 1;  // final -> backup succeeds; temp -> final fails

  EXPECT_FALSE(store.storeMonthRollups({rollup(2026, 11)}));

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(original, out[0]);
}

TEST_F(StoreTest, FailedRawTempClosePreservesPreviousStore) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", NOW - 60, 120, 0, 100));
  fake::failClosePath = "/.crosspoint/reading_stats.tmp";

  EXPECT_FALSE(store.updatePath("/old.epub", "/new.epub"));

  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));
  ASSERT_EQ(summary.topBooks.size(), 1u);
  EXPECT_EQ(summary.topBooks[0].path, "/old.epub");
}

TEST_F(StoreTest, FailedMonthlyTempClosePreservesPreviousStore) {
  auto& store = ReadingStatsStore::getInstance();
  const auto original = rollup(2026, 10);
  ASSERT_TRUE(store.storeMonthRollups({original}));
  fake::failClosePath = "/.crosspoint/reading_stats_monthly.tmp";

  EXPECT_FALSE(store.storeMonthRollups({rollup(2026, 11)}));

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(original, out[0]);
}

TEST_F(StoreTest, SummarySkipsMonthlyBookPayloads) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.storeMonthRollups({rollup(2026, 10), rollup(2026, 11)}));
  fake::resetIoCounters();

  ReadingStatsSummary summary;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, summary));

  EXPECT_EQ(summary.sessions, 0u);
  // One header, two fixed month records and four fixed book records. The
  // four variable-length paths are sought over, never read or materialized.
  EXPECT_EQ(fake::reads, 7u);
  EXPECT_EQ(fake::seeks, 4u);
}

TEST_F(StoreTest, SummaryRejectsTruncatedMonthlyBookPayload) {
  auto bytes = serializeMonthRollups({rollup(2026, 10)});
  bytes.resize(bytes.size() - 1);
  fake::add("/.crosspoint/reading_stats_monthly.bin",
            std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));

  ReadingStatsSummary summary;
  EXPECT_FALSE(ReadingStatsStore::getInstance().loadSummary(NOW, TZ, summary));
  EXPECT_EQ(summary.sessions, 0u);
}

TEST_F(StoreTest, SummaryReadsV1MonthlyHeaders) {
  const auto bytes = serializeMonthRollupsV1({rollup(2026, 10)});
  fake::add("/.crosspoint/reading_stats_monthly.bin",
            std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  fake::resetIoCounters();

  ReadingStatsSummary summary;
  ASSERT_TRUE(ReadingStatsStore::getInstance().loadSummary(NOW, TZ, summary));
  EXPECT_EQ(summary.sessions, 0u);
  EXPECT_EQ(fake::reads, 4u);
  EXPECT_EQ(fake::seeks, 2u);
}

TEST_F(StoreTest, LoadHistoryClearsOutputsWhenBackupRecoveryFails) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/a.epub", NOW - 60, 120, 0, 100));
  ASSERT_TRUE(Storage.rename("/.crosspoint/reading_stats.bin", "/.crosspoint/reading_stats.bak"));
  fake::failRename = 0;  // recovery itself fails
  std::vector<ReadingSessionRecord> records{rec("/stale.epub", NOW - 30, 60)};
  std::vector<ReadingStatsMonthRollup> rollups{rollup(2026, 10)};

  EXPECT_FALSE(store.loadHistory(NOW, TZ, records, rollups));
  EXPECT_TRUE(records.empty());
  EXPECT_TRUE(rollups.empty());
}

TEST_F(StoreTest, MonthlyRollupsGarbageFileReadsAsAbsent) {
  fake::add("/.crosspoint/reading_stats_monthly.bin", "not a rollup file");
  auto& store = ReadingStatsStore::getInstance();
  std::vector<ReadingStatsMonthRollup> out;
  EXPECT_FALSE(store.loadMonthRollups(out));
  EXPECT_TRUE(out.empty());
}

TEST_F(StoreTest, MonthlyRollupsV1FileMigratesToV2) {
  const std::vector<ReadingStatsMonthRollup> in{rollup(2026, 10)};
  const auto v1 = serializeMonthRollupsV1(in);
  fake::add("/.crosspoint/reading_stats_monthly.bin",
            std::string(reinterpret_cast<const char*>(v1.data()), v1.size()));
  auto& store = ReadingStatsStore::getInstance();

  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(store.loadMonthRollups(out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(in[0], out[0]);

  // The file on disk was upgraded in place: version field reads 2 and the
  // image equals a fresh v2 serialization of the parsed data.
  const auto& after = fake::files["/.crosspoint/reading_stats_monthly.bin"]->bytes;
  ASSERT_GE(after.size(), 8u);
  EXPECT_EQ(static_cast<uint8_t>(after[4]), 2u);
  const auto expected = serializeMonthRollups(out);
  EXPECT_EQ(after, expected);
}

// -------------------------------------------------- rollup construction ---

// Epoch of a local wall-clock moment under the test TZ: build the moment as
// UTC fields with timegm, then shift back by the offset.
int64_t localEpoch(const int y, const int mon, const int d, const int h = 12, const int min = 0) {
  struct tm t {};
  t.tm_year = y - 1900;
  t.tm_mon = mon - 1;
  t.tm_mday = d;
  t.tm_hour = h;
  t.tm_min = min;
  return static_cast<int64_t>(timegm(&t)) - TZ;
}

TEST(MonthRollupBuild, DaysInMonthLeapRules) {
  EXPECT_EQ(readingStatsDaysInMonth(2026, 1), 31u);
  EXPECT_EQ(readingStatsDaysInMonth(2026, 2), 28u);
  EXPECT_EQ(readingStatsDaysInMonth(2028, 2), 29u);  // leap
  EXPECT_EQ(readingStatsDaysInMonth(2000, 2), 29u);  // leap (400-rule)
  EXPECT_EQ(readingStatsDaysInMonth(2100, 2), 28u);  // not leap (100-rule)
  EXPECT_EQ(readingStatsDaysInMonth(2026, 4), 30u);
  EXPECT_EQ(readingStatsDaysInMonth(2026, 0), 0u);
  EXPECT_EQ(readingStatsDaysInMonth(2026, 13), 0u);
}

TEST(MonthRollupBuild, MaxStreakFromMask) {
  EXPECT_EQ(readingStatsMaxStreakFromMask(0, 31), 0u);
  EXPECT_EQ(readingStatsMaxStreakFromMask(0x7FFFFFFFu, 31), 31u);   // full month
  EXPECT_EQ(readingStatsMaxStreakFromMask(0x00000007u, 31), 3u);    // days 1..3
  EXPECT_EQ(readingStatsMaxStreakFromMask(0x00000017u, 31), 3u);    // days 1..3 + 5
  EXPECT_EQ(readingStatsMaxStreakFromMask(0x00000017u, 4), 3u);     // day 5 beyond a 4-day month
}

TEST(MonthRollupBuild, EmptyMonthYieldsEmptyRollup) {
  const auto r = buildMonthRollup({rec("/a.epub", localEpoch(2026, 11, 5), 120)}, 2026, 10, TZ);
  EXPECT_EQ(r.year, 2026u);
  EXPECT_EQ(r.month, 10u);
  EXPECT_EQ(r.totalSeconds, 0u);
  EXPECT_EQ(r.sessionCount, 0u);
  EXPECT_EQ(r.dayMask, 0u);
  EXPECT_EQ(r.maxStreakDays, 0u);
  EXPECT_TRUE(r.books.empty());
}

TEST(MonthRollupBuild, SumsAndMaskCoverOnlyTheRequestedMonth) {
  std::vector<ReadingSessionRecord> records;
  records.push_back(rec("/a.epub", localEpoch(2026, 10, 1, 9), 100));
  records.push_back(rec("/a.epub", localEpoch(2026, 10, 1, 21), 50));   // same day again
  records.push_back(rec("/b.epub", localEpoch(2026, 10, 3), 200));
  records.push_back(rec("/a.epub", localEpoch(2026, 9, 30, 23), 999));   // previous month
  records.push_back(rec("/a.epub", localEpoch(2026, 11, 1, 0, 1), 888)); // next month

  const auto r = buildMonthRollup(records, 2026, 10, TZ);
  EXPECT_EQ(r.totalSeconds, 350u);
  EXPECT_EQ(r.sessionCount, 3u);
  EXPECT_EQ(r.dayMask, 0x00000005u);  // days 1 and 3
  EXPECT_EQ(r.maxStreakDays, 1u);
  ASSERT_EQ(r.books.size(), 2u);
  // Sorted by seconds desc: b (200) before a (150).
  EXPECT_EQ(r.books[0].path, "/b.epub");
  EXPECT_EQ(r.books[0].seconds, 200u);
  EXPECT_EQ(r.books[1].path, "/a.epub");
  EXPECT_EQ(r.books[1].seconds, 150u);
}

TEST(MonthRollupBuild, MonthBoundaryFollowsLocalTime) {
  // UTC+6: local Nov 1 01:00 is still Oct 31 19:00 UTC. The session belongs
  // to November, day 1.
  const auto atBoundary = localEpoch(2026, 11, 1, 1);
  std::vector<ReadingSessionRecord> records{rec("/a.epub", atBoundary, 60)};

  const auto oct = buildMonthRollup(records, 2026, 10, TZ);
  EXPECT_EQ(oct.totalSeconds, 0u);
  const auto nov = buildMonthRollup(records, 2026, 11, TZ);
  EXPECT_EQ(nov.totalSeconds, 60u);
  EXPECT_EQ(nov.dayMask, 0x00000001u);
}

TEST(MonthRollupBuild, StreakAcrossWholeMonthIsExact) {
  std::vector<ReadingSessionRecord> records;
  for (int d = 5; d <= 19; ++d) records.push_back(rec("/a.epub", localEpoch(2026, 10, d), 60));
  const auto r = buildMonthRollup(records, 2026, 10, TZ);
  EXPECT_EQ(r.maxStreakDays, 15u);
}

TEST(MonthRollupBuild, BuiltRollupSurvivesSerialization) {
  std::vector<ReadingSessionRecord> records;
  records.push_back(rec("/a.epub", localEpoch(2026, 10, 1), 100));
  records.push_back(rec("/b.epub", localEpoch(2026, 10, 2), 200));
  const auto built = buildMonthRollup(records, 2026, 10, TZ);

  const auto bytes = serializeMonthRollups({built});
  std::vector<ReadingStatsMonthRollup> out;
  ASSERT_TRUE(parseMonthRollups(bytes.data(), bytes.size(), out));
  ASSERT_EQ(out.size(), 1u);
  expectRollupEq(built, out[0]);
}

TEST(MonthRollupBuild, FinishedFlagNeedsCompleteProgress) {
  auto a = rec("/a.epub", localEpoch(2026, 4, 3), 100);
  a.endProgressBp = 10000;
  auto b = rec("/b.epub", localEpoch(2026, 4, 4), 100);
  b.endProgressBp = 9999;
  // A 100% session in a DIFFERENT month must not leak into this one.
  auto c = rec("/c.epub", localEpoch(2026, 3, 5), 100);
  c.endProgressBp = 10000;

  const auto r = buildMonthRollup({a, b, c}, 2026, 4, TZ);
  ASSERT_EQ(r.books.size(), 2u);  // seconds tie -> path asc: a, b
  EXPECT_EQ(r.books[0].path, "/a.epub");
  EXPECT_TRUE(r.books[0].finished);
  EXPECT_EQ(r.books[1].path, "/b.epub");
  EXPECT_FALSE(r.books[1].finished);
}

// -------------------------------------------------------------- rollover ---

std::pair<uint16_t, uint8_t> localYMof(const int64_t epoch) {
  const time_t shifted = epoch + TZ;
  struct tm local {};
  gmtime_r(&shifted, &local);
  return {static_cast<uint16_t>(local.tm_year + 1900), static_cast<uint8_t>(local.tm_mon + 1)};
}

std::pair<uint16_t, uint8_t> shiftMonths(const uint16_t y, const uint8_t m, const int delta) {
  const int v = y * 12 + (m - 1) + delta;
  return {static_cast<uint16_t>(v / 12), static_cast<uint8_t>(v % 12 + 1)};
}

// Noon of the 15th of the month `monthsBack` before the current local month.
int64_t epochMonthsBack(const int monthsBack) {
  const auto [y, m] = localYMof(NOW);
  const auto [ty, tm] = shiftMonths(y, m, -monthsBack);
  return localEpoch(ty, tm, 15);
}

TEST_F(StoreTest, RolloverFoldsCompletedMonthsIntoTheRollupStore) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", epochMonthsBack(3), 300, 0, 100));
  ASSERT_TRUE(store.addSession("/old.epub", epochMonthsBack(3) + DAY, 100, 0, 100));  // day 16: streak of 2
  ASSERT_TRUE(store.addSession("/mid.epub", epochMonthsBack(2), 200, 0, 100));
  ASSERT_TRUE(store.addSession("/prev.epub", epochMonthsBack(1), 400, 0, 100));
  ASSERT_TRUE(store.addSession("/cur.epub", NOW - 60, 500, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));

  const auto [curY, curM] = localYMof(NOW);
  std::vector<ReadingStatsMonthRollup> rollups;
  ASSERT_TRUE(store.loadMonthRollups(rollups));
  ASSERT_EQ(rollups.size(), 2u);  // sorted by (year, month)
  const auto [y3, m3] = shiftMonths(curY, curM, -3);
  const auto [y2, m2] = shiftMonths(curY, curM, -2);
  EXPECT_EQ(rollups[0].year, y3);
  EXPECT_EQ(rollups[0].month, m3);
  EXPECT_EQ(rollups[0].totalSeconds, 400u);
  EXPECT_EQ(rollups[0].sessionCount, 2u);
  EXPECT_EQ(rollups[0].maxStreakDays, 2u);
  ASSERT_EQ(rollups[0].books.size(), 1u);
  EXPECT_EQ(rollups[0].books[0].path, "/old.epub");
  EXPECT_EQ(rollups[0].books[0].seconds, 400u);
  EXPECT_EQ(rollups[1].year, y2);
  EXPECT_EQ(rollups[1].month, m2);
  EXPECT_EQ(rollups[1].totalSeconds, 200u);

  // The raw store keeps the current + previous month only, and the summary
  // is exactly that raw window (the rolled-up months live on the history
  // screens now): prev.epub 400 s + cur.epub 500 s.
  EXPECT_EQ(s.sessions, 2u);
  EXPECT_EQ(s.totalSeconds, 900u);
  EXPECT_EQ(s.distinctBooks, 2u);
  ASSERT_FALSE(s.topBooks.empty());
  EXPECT_EQ(s.topBooks[0].path, "/cur.epub");
  EXPECT_EQ(s.topBooks[0].seconds, 500u);
}

TEST_F(StoreTest, RolloverMarksBooksFinishedFromRawProgress) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/done.epub", epochMonthsBack(3), 300, 0, 10000));
  ASSERT_TRUE(store.addSession("/wip.epub", epochMonthsBack(3) + DAY, 100, 0, 9999));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));  // triggers the rollover

  std::vector<ReadingStatsMonthRollup> rollups;
  ASSERT_TRUE(store.loadMonthRollups(rollups));
  ASSERT_EQ(rollups.size(), 1u);
  ASSERT_EQ(rollups[0].books.size(), 2u);  // seconds desc: done 300, wip 100
  EXPECT_EQ(rollups[0].books[0].path, "/done.epub");
  EXPECT_TRUE(rollups[0].books[0].finished);
  EXPECT_EQ(rollups[0].books[1].path, "/wip.epub");
  EXPECT_FALSE(rollups[0].books[1].finished);
}

TEST_F(StoreTest, RolloverIsIdempotent) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/old.epub", epochMonthsBack(3), 300, 0, 100));
  ASSERT_TRUE(store.addSession("/cur.epub", NOW - 60, 500, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  const auto rawAfterFirst = fake::files["/.crosspoint/reading_stats.bin"]->bytes;
  const auto rollAfterFirst = fake::files["/.crosspoint/reading_stats_monthly.bin"]->bytes;

  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes, rawAfterFirst);
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats_monthly.bin"]->bytes, rollAfterFirst);
  EXPECT_EQ(s.sessions, 1u);        // the raw window keeps only /cur.epub
  EXPECT_EQ(s.totalSeconds, 500u);
}

TEST_F(StoreTest, RolloverKeepsStoreUntouchedWithoutOldRecords) {
  auto& store = ReadingStatsStore::getInstance();
  ASSERT_TRUE(store.addSession("/prev.epub", epochMonthsBack(1), 400, 0, 100));
  ASSERT_TRUE(store.addSession("/cur.epub", NOW - 60, 500, 0, 100));
  const auto before = fake::files["/.crosspoint/reading_stats.bin"]->bytes;

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(fake::files["/.crosspoint/reading_stats.bin"]->bytes, before);
  EXPECT_EQ(fake::files.count("/.crosspoint/reading_stats_monthly.bin"), 0u);
  EXPECT_EQ(s.sessions, 2u);
}

TEST_F(StoreTest, AlreadyRolledMonthIsNotMergedTwice) {
  auto& store = ReadingStatsStore::getInstance();
  // A torn earlier rollover: the month is in the rollup store while its raw
  // rows are still on disk. The merge must not sum them a second time.
  const auto [curY, curM] = localYMof(NOW);
  const auto [y3, m3] = shiftMonths(curY, curM, -3);
  ReadingStatsMonthRollup existing;
  existing.year = y3;
  existing.month = m3;
  existing.totalSeconds = 777;
  existing.sessionCount = 5;
  ASSERT_TRUE(store.storeMonthRollups({existing}));
  ASSERT_TRUE(store.addSession("/old.epub", epochMonthsBack(3), 300, 0, 100));
  ASSERT_TRUE(store.addSession("/cur.epub", NOW - 60, 500, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));

  std::vector<ReadingStatsMonthRollup> rollups;
  ASSERT_TRUE(store.loadMonthRollups(rollups));
  ASSERT_EQ(rollups.size(), 1u);
  EXPECT_EQ(rollups[0].totalSeconds, 777u);
  EXPECT_EQ(rollups[0].sessionCount, 5u);
  // ...and the duplicated raw rows are gone now: the summary is the raw
  // window only, i.e. just the retained current-month session.
  EXPECT_EQ(s.sessions, 1u);
  EXPECT_EQ(s.totalSeconds, 500u);
}

TEST_F(StoreTest, RolloverMigratesManyOldMonthsSorted) {
  auto& store = ReadingStatsStore::getInstance();
  for (int back = 6; back >= 2; --back) {
    ASSERT_TRUE(store.addSession("/m.epub", epochMonthsBack(back), static_cast<uint32_t>(back * 100), 0, 100));
  }
  ASSERT_TRUE(store.addSession("/cur.epub", NOW - 60, 50, 0, 100));

  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));

  std::vector<ReadingStatsMonthRollup> rollups;
  ASSERT_TRUE(store.loadMonthRollups(rollups));
  ASSERT_EQ(rollups.size(), 5u);
  const auto [curY, curM] = localYMof(NOW);
  for (int i = 0; i < 5; ++i) {
    const auto [ey, em] = shiftMonths(curY, curM, -(6 - i));
    EXPECT_EQ(rollups[i].year, ey);
    EXPECT_EQ(rollups[i].month, em);
    EXPECT_EQ(rollups[i].totalSeconds, static_cast<uint32_t>((6 - i) * 100));
  }
}

// --------------------------------------------------- combined aggregation ---

ReadingStatsMonthRollup rollupWith(const uint16_t year, const uint8_t month, const uint32_t totalSeconds,
                                   const uint32_t sessionCount, const uint32_t dayMask,
                                   std::vector<ReadingStatsMonthBook> books) {
  ReadingStatsMonthRollup r;
  r.year = year;
  r.month = month;
  r.totalSeconds = totalSeconds;
  r.sessionCount = sessionCount;
  r.dayMask = dayMask;
  r.maxStreakDays = readingStatsMaxStreakFromMask(dayMask, readingStatsDaysInMonth(year, month));
  r.books = std::move(books);
  return r;
}

TEST(CurrentStreak, EmptyWithoutReading) {
  EXPECT_EQ(readingStatsCurrentStreak({}, {}, NOW, TZ), 0u);
}

TEST(CurrentStreak, CrossesIntoRolledUpMonth) {
  // NOW is locally the 15th. Raw: reading on days 1..15 of the current
  // month. Rolled-up previous month: mask with the last 3 days set. The
  // streak must walk across the boundary: 15 raw + 3 rolled up.
  const auto [curY, curM] = localYMof(NOW);
  std::vector<ReadingSessionRecord> records;
  for (int d = 1; d <= 15; ++d) records.push_back(rec("/a.epub", localEpoch(curY, curM, d), 60));
  const auto [py, pm] = shiftMonths(curY, curM, -1);
  const uint8_t pmDays = readingStatsDaysInMonth(py, pm);
  uint32_t mask = 0;
  for (int d = pmDays - 2; d <= pmDays; ++d) mask |= 1u << (d - 1);
  std::vector<ReadingStatsMonthRollup> rollups{rollupWith(py, pm, 1000, 3, mask, {{"/a.epub", 1000}})};

  EXPECT_EQ(readingStatsCurrentStreak(records, rollups, NOW, TZ), 18u);
}

TEST(CurrentStreak, CrossesTwoRolledUpMonths) {
  // Same 15 raw days; previous month fully masked, the one before with its
  // last 2 days set: 15 + pmDays + 2.
  const auto [curY, curM] = localYMof(NOW);
  std::vector<ReadingSessionRecord> records;
  for (int d = 1; d <= 15; ++d) records.push_back(rec("/a.epub", localEpoch(curY, curM, d), 60));
  const auto [py, pm] = shiftMonths(curY, curM, -1);
  const auto [pyy, pmm] = shiftMonths(curY, curM, -2);
  const uint8_t pmDays = readingStatsDaysInMonth(py, pm);
  const uint8_t pmmDays = readingStatsDaysInMonth(pyy, pmm);
  const uint32_t fullMask = pmDays == 31 ? 0x7FFFFFFFu : ((1u << pmDays) - 1);
  uint32_t tailMask = 0;
  for (int d = pmmDays - 1; d <= pmmDays; ++d) tailMask |= 1u << (d - 1);
  std::vector<ReadingStatsMonthRollup> rollups{rollupWith(py, pm, 1000, 10, fullMask, {}),
                                               rollupWith(pyy, pmm, 500, 2, tailMask, {})};

  EXPECT_EQ(readingStatsCurrentStreak(records, rollups, NOW, TZ), static_cast<uint16_t>(15 + pmDays + 2));
}

TEST(CurrentStreak, StopsAtUnrolledGap) {
  // Raw days 1..15; previous month rolled up WITHOUT its last day: the walk
  // stops at the boundary, streak is the raw 15.
  const auto [curY, curM] = localYMof(NOW);
  std::vector<ReadingSessionRecord> records;
  for (int d = 1; d <= 15; ++d) records.push_back(rec("/a.epub", localEpoch(curY, curM, d), 60));
  const auto [py, pm] = shiftMonths(curY, curM, -1);
  std::vector<ReadingStatsMonthRollup> rollups{rollupWith(py, pm, 1000, 3, 0x00000007u, {})};  // days 1..3 only

  EXPECT_EQ(readingStatsCurrentStreak(records, rollups, NOW, TZ), 15u);
}

TEST_F(StoreTest, StreakSurvivesRolloverEndToEnd) {
  // Reading every day from 40 days ago through today: after the rollover the
  // days older than the previous month live only in rollup masks, and the
  // dashboard streak must still read 41.
  auto& store = ReadingStatsStore::getInstance();
  for (int d = 40; d >= 0; --d) {
    ASSERT_TRUE(store.addSession("/a.epub", NOW - d * DAY - 3600, 60, 0, 100));
  }
  ReadingStatsSummary s;
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.streakDays, 41u);

  // And again from the persisted stores (the rollover has committed).
  ASSERT_TRUE(store.loadSummary(NOW, TZ, s));
  EXPECT_EQ(s.streakDays, 41u);
}

// -------------------------------------------------------- yearly summary ---

TEST(YearSummary, UnionsRollupsAndRawWithoutDoubleCounting) {
  // 2026: October rolled up; November still raw. A torn-rollover raw row for
  // October must be skipped (the rollup month is authoritative).
  std::vector<ReadingStatsMonthRollup> rollups{rollupWith(2026, 10, 1000, 7, 0x7, {{"/b.epub", 600}, {"/a.epub", 400}})};
  std::vector<ReadingSessionRecord> records;
  records.push_back(rec("/a.epub", localEpoch(2026, 11, 5), 300));       // November raw: counts
  records.push_back(rec("/c.epub", localEpoch(2026, 11, 6), 100));       // November raw: counts
  records.push_back(rec("/a.epub", localEpoch(2026, 10, 20), 999));      // rolled month: skipped
  records.push_back(rec("/a.epub", localEpoch(2025, 12, 31, 23), 555));  // other year: ignored

  const auto y = buildYearSummary(2026, rollups, records, TZ);
  EXPECT_EQ(y.totalSeconds, 1400u);   // 1000 + 300 + 100
  EXPECT_EQ(y.sessionCount, 9u);      // 7 + 2
  EXPECT_EQ(y.distinctBooks, 3u);     // a, b, c
  ASSERT_EQ(y.topBooks.size(), 3u);
  EXPECT_EQ(y.topBooks[0].path, "/a.epub");  // 400 + 300
  EXPECT_EQ(y.topBooks[0].seconds, 700u);
  EXPECT_EQ(y.topBooks[1].path, "/b.epub");
  EXPECT_EQ(y.topBooks[2].path, "/c.epub");
}

TEST(YearSummary, FinishedBooksUnionRollupsAndRaw) {
  // October rolled up with /b.epub finished; November raw finishes /c.epub.
  // A raw 100% row in the rolled month must not count (rollup authoritative).
  auto rolled = rollupWith(2026, 10, 1000, 7, 0x7, {{"/b.epub", 600}, {"/a.epub", 400}});
  rolled.books[0].finished = true;  // /b.epub
  auto c = rec("/c.epub", localEpoch(2026, 11, 5), 100);
  c.endProgressBp = 10000;
  auto dup = rec("/d.epub", localEpoch(2026, 10, 20), 100);
  dup.endProgressBp = 10000;

  const auto y = buildYearSummary(2026, {rolled}, {c, dup}, TZ);
  EXPECT_EQ(y.finishedBooks, 2u);  // b from the rollup + c from raw
}

TEST(YearSummary, BooksListAllBooksSortedWithFinishedFlags) {
  // October rolled with finished /b; November raw finishes /c. The full book
  // list keeps the union, seconds descending, flags per book.
  auto rolled = rollupWith(2026, 10, 1000, 7, 0x7, {{"/b.epub", 600}, {"/a.epub", 400}});
  rolled.books[0].finished = true;  // /b.epub
  auto a = rec("/a.epub", localEpoch(2026, 11, 5), 300);
  auto c = rec("/c.epub", localEpoch(2026, 11, 6), 100);
  c.endProgressBp = 10000;

  const auto y = buildYearSummary(2026, {rolled}, {a, c}, TZ);
  ASSERT_EQ(y.books.size(), 3u);
  EXPECT_EQ(y.books[0].path, "/a.epub");  // 400 + 300
  EXPECT_EQ(y.books[0].seconds, 700u);
  EXPECT_FALSE(y.books[0].finished);
  EXPECT_EQ(y.books[1].path, "/b.epub");
  EXPECT_TRUE(y.books[1].finished);
  EXPECT_EQ(y.books[2].path, "/c.epub");
  EXPECT_TRUE(y.books[2].finished);
}

TEST(YearSummary, MaxStreakStitchesAcrossMonths) {
  // January 30..31 + February 1..2: a 4-day run no single month contains.
  std::vector<ReadingStatsMonthRollup> rollups{
      rollupWith(2026, 1, 100, 2, (1u << 29) | (1u << 30), {}),
      rollupWith(2026, 2, 100, 2, 0x3, {}),
  };
  const auto y = buildYearSummary(2026, rollups, {}, TZ);
  EXPECT_EQ(y.maxStreakDays, 4u);
}

TEST(YearSummary, MaxStreakBreaksOnEmptyMonth) {
  // January fully read, February empty, March 1: no stitch across the gap.
  std::vector<ReadingStatsMonthRollup> rollups{
      rollupWith(2026, 1, 100, 31, 0x7FFFFFFFu, {}),
      rollupWith(2026, 3, 100, 1, 0x1, {}),
  };
  const auto y = buildYearSummary(2026, rollups, {}, TZ);
  EXPECT_EQ(y.maxStreakDays, 31u);
}

TEST(YearSummary, LeapFebruaryLengthRespected) {
  // 2028-02-29 set: the streak walk must look at day 29.
  std::vector<ReadingStatsMonthRollup> rollups{
      rollupWith(2028, 2, 100, 2, (1u << 27) | (1u << 28), {}),  // days 28, 29
      rollupWith(2028, 3, 100, 1, 0x1, {}),                      // day 1
  };
  const auto y = buildYearSummary(2028, rollups, {}, TZ);
  EXPECT_EQ(y.maxStreakDays, 3u);
}

TEST(YearSummary, TopBooksCappedAtTen) {
  ReadingStatsMonthRollup r = rollupWith(2026, 5, 0, 0, 0x1, {});
  for (int i = 0; i < 15; ++i) {
    r.books.push_back({"/book" + std::to_string(i) + ".epub", static_cast<uint32_t>((i + 1) * 10)});
    r.totalSeconds += static_cast<uint32_t>((i + 1) * 10);
  }
  const auto y = buildYearSummary(2026, {r}, {}, TZ);
  EXPECT_EQ(y.distinctBooks, 15u);
  ASSERT_EQ(y.topBooks.size(), 10u);
  EXPECT_EQ(y.topBooks[0].seconds, 150u);
}

TEST(YearSummary, EmptyInputsGiveZeroedYear) {
  const auto y = buildYearSummary(2026, {}, {}, TZ);
  EXPECT_EQ(y.year, 2026u);
  EXPECT_EQ(y.totalSeconds, 0u);
  EXPECT_EQ(y.sessionCount, 0u);
  EXPECT_EQ(y.distinctBooks, 0u);
  EXPECT_EQ(y.maxStreakDays, 0u);
  EXPECT_TRUE(y.topBooks.empty());
}

TEST(GrowthPct, ComputesTenthsOfPercent) {
  int32_t pct = 0;
  ASSERT_TRUE(readingStatsGrowthPctX10(1125, 1000, pct));
  EXPECT_EQ(pct, 125);    // +12.5%
  ASSERT_TRUE(readingStatsGrowthPctX10(500, 1000, pct));
  EXPECT_EQ(pct, -500);   // -50.0%
  ASSERT_TRUE(readingStatsGrowthPctX10(1000, 1000, pct));
  EXPECT_EQ(pct, 0);
  ASSERT_TRUE(readingStatsGrowthPctX10(0, 1000, pct));
  EXPECT_EQ(pct, -1000);  // -100.0%
}

TEST(GrowthPct, ZeroBaseHasNoMeaningfulFigure) {
  int32_t pct = 0;
  EXPECT_FALSE(readingStatsGrowthPctX10(100, 0, pct));
  EXPECT_FALSE(readingStatsGrowthPctX10(0, 0, pct));
}
