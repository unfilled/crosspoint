#pragma once

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "util/ReadingStats.h"

// Read-only reading-statistics screen: summary rows (books/sessions/time,
// today, week), per-day rows for the last 14 local days, and the top books
// by total time. Data comes from ReadingStatsStore; rows are materialized
// once on enter (bounded: 5 summary + 14 days + 10 books), so the row
// provider just points into the vector.
class ReadingStatsActivity final : public UiListActivity {
 public:
  explicit ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("ReadingStats", renderer, mappedInput) {}

  void onEnter() override;

 private:
  // What tapping a row opens. ROW_NONE rows are informational.
  enum RowAction : uint8_t { ROW_NONE, ROW_HISTORY, ROW_ALL_BOOKS, ROW_FINISHED_BOOKS };

  struct Row {
    std::string label;
    std::string value;
    std::string heading;  // section heading carried by the section's first row
    RowAction action = ROW_NONE;
    // Book rows only: 0 = no icon, 1 = unfinished (empty box), 2 = finished (checked).
    uint8_t checkIcon = 0;
  };

  std::vector<Row> rows;
  std::vector<ReadingStatsBook> allBooks;  // window books behind the counters, for the list screens

  // Pushes the book list screen with the window books (optionally only the
  // finished ones); titles are resolved at tap time.
  void openBookList(const char* listTitle, bool onlyFinished);

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
  static void provideRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
};
