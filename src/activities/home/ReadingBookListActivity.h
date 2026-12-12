#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "activities/UiListActivity.h"

// List of the books behind a stats counter: every book of the period, or only
// the finished ones (the caller passes the pre-filtered, seconds-descending
// entries with titles already resolved). A short tap is informational only —
// it goes nowhere; a long press (touch hold or Confirm hold) opens the book
// in the reader, like the file browser's entry actions.
class ReadingBookListActivity final : public UiListActivity {
 public:
  struct Entry {
    std::string title;  // display title, resolved by the caller
    uint32_t seconds = 0;
    bool finished = false;  // a session in the period ended at 100% progress
    std::string path;   // book file path, for the long-press "open" action
  };

  ReadingBookListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string title,
                          std::vector<Entry> entries)
      : UiListActivity("ReadingBookList", renderer, mappedInput, /*wantsTouchLongPress=*/true),
        title(std::move(title)),
        entries(std::move(entries)) {}

  void onEnter() override;

 private:
  struct Row {
    std::string label;
    std::string value;
    bool finished = false;  // book rows: checked vs empty checkbox icon
  };

  std::string title;
  std::vector<Entry> entries;
  std::vector<Row> rows;

  void openBook(int index);

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override { return title.c_str(); }
  static void provideRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
};
