#pragma once

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

class ReadingQueueActivity final : public UiListActivity {
 public:
  ReadingQueueActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("ReadingQueue", renderer, mappedInput, /*wantsTouchLongPress=*/true) {}

  void onEnter() override;
  void render(RenderLock&& lock) override;

 private:
  struct Row {
    std::string title;
    std::string eta;
  };

  std::vector<Row> rows;
  OptionPopup optionPopup;

  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
  bool handleCustomInput() override;
  bool handleButtons() override;
  void onBackButton() override { onGoHome(); }
  const char* headerTitle() const override;
  static void provideRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);

  void showEntryActions();
  void moveSelected(size_t to);
  void removeSelected();
};
