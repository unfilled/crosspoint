#pragma once

#include <array>
#include <string>
#include <vector>

#include "HomeCoverCache.h"
#include "RecentBooksStore.h"
#include "UiAppHost.h"
#include "components/bars/tab-bar.h"
#include "components/media/book-card.h"
#include "components/media/cover-grid.h"
#include "util/ReadingStats.h"

class CoverGridHomeUi final : public UiAppHost {
 public:
  static constexpr int THUMB_HEIGHT = 400;
  static constexpr int GRID_COLUMNS = 3;
  static constexpr int GRID_ROWS = 2;
  static constexpr int MAX_BOOKS = 1 + GRID_COLUMNS * GRID_ROWS;
  static_assert(MAX_BOOKS <= HomeCoverCache::MAX_COVERS);
  // selectedAction() return values are >= 0 for books/tabs; this negative
  // sentinel reports a tap on the dashboard cards band (opens reading stats).
  static constexpr int ACTION_OPEN_STATS = -2;
  explicit CoverGridHomeUi(GfxRenderer& renderer);
  void begin(const std::vector<RecentBook>& books, bool hasOpds, bool hasContinueReading);
  void refreshCoverPaths();
  void setSelection(int selection) { selected = selection; }
  // Dashboard layout: the grid area is replaced by the reading-stats cards
  // (month calendar, today/streak).
  void setDashboardLayout(bool on) { dashboardLayout = on; }
  void setStatsSummary(const ReadingStatsSummary* summary) { stats = summary; }
  // Right card heading: the aggregation's local "today" as DD.MM.YYYY (set on
  // stats load). Falls back to the translated "Today" string when unset
  // (untrusted clock).
  void setTodayLabel(const char* text);
  // Hero card meta line: the current book's reading time within the raw stats
  // window (current + previous month), formatted "H:MM"; empty hides the line.
  void setCurrentBookTime(const char* text);
  // Dashboard cover badges: percent per grid cover, refreshed per home entry
  // (progress changes while reading).
  void loadCoverPercents();
  int selectedAction(const MappedInputManager& input);
  // Exact generation height, shared by every slot and recorded during draw.
  // Thumbs must be generated at the drawn size: rescaling a dithered 1-bit
  // image aliases badly.
  int thumbHeightFor() const;
  bool takeThumbHeightChanged();

 private:
  static void screenFn(UiScreen& screen, void* user);
  static void onAction(const freeink::ui::ActionEvent& event, void* user);
  void draw(UiScreen& screen);
  void drawHeaderBand();
  void drawEmpty(UiScreen& screen);
  void drawCurrent(UiScreen& screen, freeink::ui::Rect rect, int coverRowHeight);
  void drawGrid(UiScreen& screen);
  void drawDashboardCards(UiScreen& screen, freeink::ui::Rect rect);
  freeink::ui::Rect layoutGrid(freeink::ui::Rect rect);
  void drawTabs(UiScreen& screen, freeink::ui::Rect rect);
  bool paintFramedCover(freeink::ui::DrawTarget& target, freeink::ui::Rect rect, size_t index);
  void refreshCoverPath(size_t index);
  void noteThumbHeight(int slotHeight);
  // Dashboard cover badges: text per grid cover (books 1..3) — "NN%", "NEW",
  // or empty when the slot has no book (filled by loadCoverPercents).
  char coverBadgeText[GRID_COLUMNS][8] = {};
  bool coverPercentsLoaded = false;
  freeink::ui::TextStyle dashBadgeStyle{};
  bool dashBadgeStyleValid = false;

  HomeCoverCache coverCache;
  GfxRenderer& renderer;
  const std::vector<RecentBook>* books = nullptr;
  std::array<std::string, MAX_BOOKS> coverPaths;
  int thumbHeight = 0;
  bool thumbHeightChanged = false;
  int selected = 0;
  int pending = -1;
  int progress = -1;
  bool hasOpds = false;
  bool hasContinueReading = false;
  char progressText[12]{};
  char todayLabelText[16]{};  // DD.MM.YYYY of the loaded summary's local day
  char currentBookTimeText[16]{};  // hero card meta line: current book's "H:MM"
  bool dashboardLayout = false;
  freeink::ui::Rect dashCardsRect{};  // dashboard cards band; tap opens stats
  const ReadingStatsSummary* stats = nullptr;
  // Component styles and interaction tables stay off the render task's stack.
  freeink::ui::BookCardProps card;
  freeink::ui::CoverGridProps grid;
  freeink::ui::Rect gridBounds{};
  freeink::ui::TabBarProps tabs;
  std::array<freeink::ui::TabItem, 6> tabItems;
};
