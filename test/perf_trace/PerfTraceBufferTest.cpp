#include "PerfTraceBuffer.h"

#include <gtest/gtest.h>

#include <array>
#include <string>

TEST(PerfTraceBuffer, AppendsCsvRecords) {
  std::array<char, 256> storage{};
  PerfTraceBuffer buffer;
  buffer.reset(storage.data(), storage.size());

  ASSERT_TRUE(buffer.append(123, "home.on_enter", 45, 0));
  ASSERT_TRUE(buffer.append(456, "section.load_page", 7, -2));

  const std::string text(buffer.data(), buffer.size());
  EXPECT_EQ(text, "123,home.on_enter,45,0\n456,section.load_page,7,-2\n");
  EXPECT_EQ(buffer.recordCount(), 2u);
  EXPECT_EQ(buffer.droppedCount(), 0u);
}

TEST(PerfTraceBuffer, FullBufferDropsWholeRecords) {
  std::array<char, 32> storage{};
  PerfTraceBuffer buffer;
  buffer.reset(storage.data(), storage.size());

  const std::string longEvent = "an_event_name_that_cannot_fit";
  EXPECT_FALSE(buffer.append(1, longEvent.c_str(), 2, 3));
  EXPECT_EQ(buffer.size(), 0u);
  EXPECT_EQ(buffer.recordCount(), 0u);
  EXPECT_EQ(buffer.droppedCount(), 1u);

  ASSERT_TRUE(buffer.append(1, "ok", 2, 3));
  EXPECT_EQ(std::string(buffer.data(), buffer.size()), "1,ok,2,3\n");
  EXPECT_EQ(buffer.recordCount(), 1u);
}

TEST(PerfTraceBuffer, ClearReusesStorageAndResetsAccounting) {
  std::array<char, 128> storage{};
  PerfTraceBuffer buffer;
  buffer.reset(storage.data(), storage.size());
  ASSERT_TRUE(buffer.append(10, "home.render", 20, 1));

  buffer.clear();

  EXPECT_EQ(buffer.size(), 0u);
  EXPECT_EQ(buffer.recordCount(), 0u);
  EXPECT_EQ(buffer.droppedCount(), 0u);
  ASSERT_TRUE(buffer.append(30, "sleep.total_to_dump", 40, 0));
  EXPECT_EQ(std::string(buffer.data(), buffer.size()), "30,sleep.total_to_dump,40,0\n");
}

TEST(PerfTraceBuffer, NullStorageFailsWithoutWriting) {
  PerfTraceBuffer buffer;
  buffer.reset(nullptr, 0);

  EXPECT_FALSE(buffer.append(1, "event", 2, 3));
  EXPECT_EQ(buffer.size(), 0u);
  EXPECT_EQ(buffer.droppedCount(), 1u);
}
