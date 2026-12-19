#pragma once

// Reading statistics: a small append-fast store of completed reading sessions
// plus the aggregation behind the stats screen.
//
// Sessions are recorded from ReaderActivity::flushReaderSession() (the same
// place that feeds the plugin event), so only "emit-worthy" sessions land
// here: wall-clock time was trusted and at least ~10 s of reading time
// accumulated. Page-level granularity stays inside ReaderSession; this store
// keeps one row per flush (reader exit / sleep). loadSummary self-compacts:
// past a size threshold, sessions of the same book and local day merge into
// one row — every aggregated figure is a per-(day, book) sum and survives,
// only the raw session count shrinks.
//
// File format (docs/file-formats.md): /.crosspoint/reading_stats.bin
//   header  8 bytes: "RSB1" + u32 version (little-endian)
//   record  20 bytes fixed + path bytes + 12-byte v2 footer:
//           i64 startEpoch, u32 durationSec, u16 startProgressBp,
//           u16 endProgressBp, u16 pathLen, u16 reserved(0), char path[pathLen]
//           "RSF1", u32 bodyBytes (20 + pathLen), u32 crc32(body)
// V1 records have no footer and are migrated on the next append. A torn tail
// record (power loss mid-append) is dropped on read and truncated before append.

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

// UTC offset (seconds) of the active timezone (TZ is pushed into newlib at
// boot); 0 when wall-clock time is not trusted yet. Both mktime() calls read
// the struct as local time: local fields land back on `now`, while utc-as-
// local lands `offset` behind it — hence local minus utc (the reversed order
// returns the negated offset and, with tm_isdst unset by gmtime_r, also a
// wrong magnitude: the stats day would roll over at noon instead of midnight).
inline int32_t readingStatsTzOffsetSec(int64_t nowEpoch) {
  if (nowEpoch <= 0) return 0;
  const time_t now = static_cast<time_t>(nowEpoch);
  struct tm local {};
  struct tm utc {};
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
  return static_cast<int32_t>(mktime(&local) - mktime(&utc));
}

// Local day index (days since the Unix epoch, in the active timezone): the
// aggregation's day key. Shared so callers (e.g. the dashboard's day-watch)
// compute exactly the same bucket the aggregation uses.
inline int32_t readingStatsLocalDayIndex(const int64_t epoch, const int32_t tzOffsetSec) {
  return static_cast<int32_t>((epoch + tzOffsetSec) / 86400);
}

// Local (year, month 1..12) of an epoch: gmtime of the tz-shifted value reads
// as the local wall clock (same trick as the day index).
inline std::pair<uint16_t, uint8_t> readingStatsLocalYearMonth(const int64_t epoch, const int32_t tzOffsetSec) {
  const time_t shifted = epoch + tzOffsetSec;
  struct tm local {};
  gmtime_r(&shifted, &local);
  return {static_cast<uint16_t>(local.tm_year + 1900), static_cast<uint8_t>(local.tm_mon + 1)};
}

struct ReadingSessionRecord {
  int64_t startEpoch = 0;
  uint32_t durationSec = 0;
  uint16_t startProgressBp = 0;
  uint16_t endProgressBp = 0;
  std::string bookPath;
};

struct ReadingStatsDay {
  int32_t dayIndex = 0;  // local days since the Unix epoch
  uint32_t seconds = 0;
};

struct ReadingStatsBook {
  std::string path;
  uint32_t seconds = 0;
  uint32_t sessions = 0;
  bool finished = false;  // a window session of this book ended at 100% progress
};

// One row of the month calendar grid (sleep-screen dashboard): local day
// index (to derive the weekday / day-of-month) and reading seconds that day.
struct ReadingStatsMonthDay {
  int32_t dayIndex = 0;  // local days since the Unix epoch
  uint32_t seconds = 0;
};

struct ReadingStatsBookToday {
  std::string path;
  uint32_t seconds = 0;
};

struct ReadingStatsSummary {
  uint32_t sessions = 0;
  uint64_t totalSeconds = 0;
  uint32_t todaySeconds = 0;
  uint32_t weekSeconds = 0;  // last 7 local days, including today
  uint32_t distinctBooks = 0;
  uint32_t finishedBooks = 0;  // distinct books with a window session ending at 100%
  std::vector<ReadingStatsDay> days;       // last 14 local days, oldest first, zero-filled
  std::vector<ReadingStatsBook> topBooks;  // up to 10, seconds descending
  std::vector<ReadingStatsBook> books;     // every book in the window, seconds descending
  // Dashboard extensions (this fork), computed from the same raw records:
  uint16_t streakDays = 0;  // consecutive days with reading, ending today or yesterday
  std::vector<ReadingStatsMonthDay> monthDays;  // local days of the month containing `now`, 1st..month end
  std::vector<ReadingStatsBookToday> todayBooks;  // per-book seconds today, seconds descending
};

// Pure aggregation (host-testable): bucket sessions into local days using the
// passed UTC offset; `nowEpoch` <= 0 yields an empty summary.
ReadingStatsSummary aggregateReadingStats(const std::vector<ReadingSessionRecord>& records, int64_t nowEpoch,
                                          int32_t tzOffsetSec);

// Monthly rollup (stats v2, see stats-v2-plan.md): raw sessions are kept for
// the current and previous month only; completed months fold into
// /.crosspoint/reading_stats_monthly.bin:
//   header  8 bytes: "RSM1" + u32 version (little-endian)
//   record  20 bytes fixed + per-book entries:
//           u16 year, u8 month, u8 reserved(0),
//           u32 totalSeconds, u32 sessionCount, u32 dayMask,
//           u16 maxStreakDays, u16 bookCount,
//           then bookCount x { u32 seconds, u8 flags, u16 pathLen, char path[pathLen] }
// flags bit 0 = the book reached 100% that month ("finished"). Version 1 had
// no flags byte (6-byte book entry); the parser accepts both and reads v1
// books as not-finished — their finish state is unrecoverable.
// dayMask bit i marks reading on the (i+1)-th of the month, so cross-month
// streaks and the month's max streak stay exact after raw rows are dropped.
// The full per-book map (not just a top-10) makes yearly distinct-book and
// top-book figures exact unions of the months.
struct ReadingStatsMonthBook {
  std::string path;
  uint32_t seconds = 0;
  bool finished = false;  // a session this month ended at 100% progress
};

struct ReadingStatsMonthRollup {
  uint16_t year = 0;  // full year, e.g. 2026
  uint8_t month = 0;  // 1..12
  uint32_t totalSeconds = 0;
  uint32_t sessionCount = 0;
  uint32_t dayMask = 0;  // bit i = reading on day (i+1)
  uint16_t maxStreakDays = 0;
  std::vector<ReadingStatsMonthBook> books;  // every book read that month
};

// Pure serialization (host-testable): rollups <-> byte image of the whole
// RSM1 file, little-endian. serializeMonthRollups always writes the current
// version; parseMonthRollups also accepts older known versions (v1 books get
// finished=false) but stays strict otherwise: any malformation (bad magic,
// unknown version, truncated record, bad path length) fails the whole parse
// and `out` stays empty — the caller then treats the rollup file as absent
// (raw sessions are authoritative and rebuild it).
std::vector<uint8_t> serializeMonthRollups(const std::vector<ReadingStatsMonthRollup>& rollups);
bool parseMonthRollups(const uint8_t* data, size_t size, std::vector<ReadingStatsMonthRollup>& out);

// Rollup construction (host-testable). buildMonthRollup folds the raw
// sessions of one local month (year 2026..., month 1..12) into a rollup:
// per-book seconds, session count, dayMask over the month's days and the
// max streak within the month. Records outside the month are ignored; books
// come out sorted by seconds desc, path asc (stable file image).
ReadingStatsMonthRollup buildMonthRollup(const std::vector<ReadingSessionRecord>& records, uint16_t year,
                                         uint8_t month, int32_t tzOffsetSec);
uint8_t readingStatsDaysInMonth(uint16_t year, uint8_t month);
uint16_t readingStatsMaxStreakFromMask(uint32_t dayMask, uint8_t daysInMonth);

// Current reading streak (host-testable): consecutive local days with
// reading, counting back from today through the raw records, then through the
// rollup dayMasks for days older than the raw window — a streak spanning
// rolled-up months still reads true.
uint16_t readingStatsCurrentStreak(const std::vector<ReadingSessionRecord>& records,
                                   const std::vector<ReadingStatsMonthRollup>& rollups, int64_t nowEpoch,
                                   int32_t tzOffsetSec);

// Yearly aggregate (stats v2, derived — never persisted).
struct ReadingStatsYearSummary {
  uint16_t year = 0;
  uint32_t totalSeconds = 0;
  uint32_t sessionCount = 0;
  uint16_t distinctBooks = 0;
  uint16_t finishedBooks = 0;                     // distinct books that hit 100% within the year
  uint16_t maxStreakDays = 0;                     // longest run of reading days, stitched across months
  std::vector<ReadingStatsMonthBook> topBooks;    // up to 10, seconds descending
  std::vector<ReadingStatsMonthBook> books;       // every book read in the year, seconds descending
};

// Builds the year's aggregate from its rollup months plus the raw records of
// the year's not-yet-rolled months (the current/previous month window).
// Months present in `rollups` are authoritative: raw rows of such a month
// are skipped (belt and braces against double counting a torn rollover).
ReadingStatsYearSummary buildYearSummary(uint16_t year, const std::vector<ReadingStatsMonthRollup>& rollups,
                                         const std::vector<ReadingSessionRecord>& records, int32_t tzOffsetSec);

// Growth between two totals in tenths of a percent: pctX10 = 125 means
// "+12.5%", -500 means "-50.0%". False when base == 0 (the UI hides the
// figure — no meaningful baseline).
bool readingStatsGrowthPctX10(uint32_t current, uint32_t base, int32_t& pctX10);

class ReadingStatsStore {
 public:
  static ReadingStatsStore& getInstance() {
    static ReadingStatsStore instance;
    return instance;
  }

  // Appends one session. The V2 fast path validates at most two maximum-size
  // records at the tail and truncates a torn suffix before O_APPEND. V1 and
  // stores without a valid tail use the recoverable full stream-rewrite.
  bool addSession(const std::string& bookPath, int64_t startEpoch, uint32_t durationSec, uint16_t startProgressBp,
                  uint16_t endProgressBp);
  // Re-point rows after a book rename in both raw and monthly stores.
  bool updatePath(const std::string& oldPath, const std::string& newPath);
  // Reads the raw store, runs the completed-month rollover when needed and
  // aggregates the raw window (current + previous month) for the summary
  // screen. Only monthly headers are loaded for streaks outside that window.
  bool loadSummary(int64_t nowEpoch, int32_t tzOffsetSec, ReadingStatsSummary& out);
  // Monthly rollups (stats v2). loadMonthRollups returns false when the file
  // is absent or unparsable (out is empty either way). Full rewrites retain a
  // .bak until the temp file is promoted and recover it after an interrupted
  // replacement, for both monthly and raw stores.
  bool loadMonthRollups(std::vector<ReadingStatsMonthRollup>& out);
  bool storeMonthRollups(const std::vector<ReadingStatsMonthRollup>& rollups);
  // Reads only raw sessions, without loading monthly history or running a
  // rollover. Callers select the time window they need.
  bool loadRawSessions(std::vector<ReadingSessionRecord>& recordsOut);
  // Raw records + monthly rollups for the history screens, after running the
  // completed-month rollover (so the raw window invariant holds). False when
  // neither store exists.
  bool loadHistory(int64_t nowEpoch, int32_t tzOffsetSec, std::vector<ReadingSessionRecord>& recordsOut,
                   std::vector<ReadingStatsMonthRollup>& rollupsOut);

 private:
  ReadingStatsStore() = default;
};

#define READING_STATS_STORE ReadingStatsStore::getInstance()
