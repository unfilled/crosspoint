#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "util/ReadingStats.h"

// Month/year reading history (stats v2, see stats-v2-plan.md).
//
// Overview mode (no constructor args) lists years newest-first with their
// months nested underneath; each row carries the total time with the YoY
// change (years) or MoM change (months), plus the book count with the same
// growth in the subtitle. Activating a year or month row pushes this same
// activity in detail mode: totals, longest streak, growth rows and the top
// 10 books. The books/finished counters in detail mode open the book list
// screen with the period's full list (filtered for finished). Data comes
// from ReadingStatsStore::loadHistory — the raw window (current + previous
// month) plus the completed-month rollups — so entering the screen also
// runs the monthly rollover.
class ReadingHistoryActivity final : public UiListActivity {
 public:
  // year == 0: overview. month == 0 (with year): year detail. Both: month detail.
  ReadingHistoryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, uint16_t year = 0,
                         uint8_t month = 0)
      : UiListActivity("ReadingHistory", renderer, mappedInput), year(year), month(month) {}

  void onEnter() override;

 private:
  // What tapping a row opens, on top of overview navigation. ROW_NONE rows
  // are informational.
  enum RowAction : uint8_t { ROW_NONE, ROW_ALL_BOOKS, ROW_FINISHED_BOOKS };

  struct Row {
    std::string label;
    std::string value;
    std::string subtitle;
    std::string heading;     // section heading carried by the section's first row
    uint16_t rowYear = 0;    // navigation target for overview rows
    uint8_t rowMonth = 0;    // 0 = year row
    bool navigable = false;  // overview rows push the detail screen
    RowAction action = ROW_NONE;
    // Book rows only: 0 = no icon, 1 = unfinished (empty box), 2 = finished (checked).
    uint8_t checkIcon = 0;
  };

  const uint16_t year;
  const uint8_t month;
  std::vector<Row> rows;
  std::string title;
  std::vector<ReadingStatsMonthBook> detailBooks;  // books behind the detail counters, for the list screens

  void buildOverview(int64_t now, int32_t tzOffsetSec);
  void buildDetail(int64_t now, int32_t tzOffsetSec);
  // Pushes the book list screen with the detail period's books (optionally
  // only the finished ones); titles are resolved at tap time.
  void openBookList(const char* listTitle, bool onlyFinished);

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
  static void provideRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
};
