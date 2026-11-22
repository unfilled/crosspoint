#pragma once
#include <string>

#include "activities/UiListActivity.h"

// Clock configuration under System settings: timezone, 12/24-hour format,
// home-header display, manual NTP sync, and a manual date/time set for
// devices that never see Wi-Fi. Only reachable when halClock.isAvailable()
// — SettingsActivity gates the entry.
class ClockSettingsActivity final : public UiListActivity {
 public:
  explicit ClockSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  static constexpr int ITEM_COUNT = 6;

  void onEnter() override;

 private:
  int listCount() const override { return ITEM_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
  // Parses "DD.MM.YYYY HH:MM" (local wall clock), validates it as a real
  // date, and hands the epoch to trustedtime::adoptManual().
  void applyManualClock(const std::string& text);

  // Row values are flash/translation strings assigned directly into rowItems_;
  // the formatted values (the sync row's live time, the manual row's date)
  // live here so their pointers stay valid across the frame.
  char syncTime_[9] = {0};   // fits "HH:MM PM" + NUL
  char dateText_[11] = {0};  // fits "DD.MM.YYYY" + NUL
  freeink::ui::ListItem rowItems_[ITEM_COUNT]{};
};
