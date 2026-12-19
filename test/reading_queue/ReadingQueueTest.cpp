#include <gtest/gtest.h>

#include <string>

#include "ReadingQueueModel.h"

namespace {

ReadingQueueModel makeQueue() {
  ReadingQueueModel queue;
  EXPECT_TRUE(queue.add("/a.epub", 100));
  EXPECT_TRUE(queue.add("/b.fb2", 200));
  EXPECT_TRUE(queue.add("/c.xtc", 300));
  EXPECT_TRUE(queue.add("/d.epub", 400));
  return queue;
}

void expectOrder(const ReadingQueueModel& queue, const std::vector<std::string>& paths) {
  ASSERT_EQ(queue.size(), paths.size());
  for (size_t i = 0; i < paths.size(); ++i) EXPECT_EQ(queue.getEntries()[i].path, paths[i]);
}

TEST(ReadingQueue, AddKeepsInsertionOrderAndTimestamp) {
  ReadingQueueModel queue;
  EXPECT_TRUE(queue.add("/a.fb2", 123456));
  EXPECT_TRUE(queue.add("/b.fb2", 0));
  ASSERT_EQ(queue.size(), 2U);
  EXPECT_EQ(queue.getEntries()[0].path, "/a.fb2");
  EXPECT_EQ(queue.getEntries()[0].addedAt, 123456);
  EXPECT_EQ(queue.getEntries()[1].addedAt, 0);
}

TEST(ReadingQueue, AddRejectsEmptyDuplicateAndFull) {
  ReadingQueueModel queue;
  EXPECT_FALSE(queue.add("", 1));
  EXPECT_TRUE(queue.add("/same.epub", 1));
  EXPECT_FALSE(queue.add("/same.epub", 2));
  EXPECT_EQ(queue.getEntries()[0].addedAt, 1);

  for (size_t i = queue.size(); i < ReadingQueueModel::MAX_BOOKS; ++i) {
    EXPECT_TRUE(queue.add("/book/" + std::to_string(i) + ".fb2", static_cast<int64_t>(i)));
  }
  EXPECT_TRUE(queue.isFull());
  EXPECT_FALSE(queue.add("/overflow.epub", 999));
  EXPECT_EQ(queue.size(), ReadingQueueModel::MAX_BOOKS);
}

TEST(ReadingQueue, RemoveAndRenamePreserveOtherPositions) {
  auto queue = makeQueue();
  EXPECT_TRUE(queue.remove("/b.fb2"));
  expectOrder(queue, {"/a.epub", "/c.xtc", "/d.epub"});
  EXPECT_FALSE(queue.remove("/missing.epub"));

  EXPECT_TRUE(queue.updatePath("/c.xtc", "/renamed.xtc"));
  expectOrder(queue, {"/a.epub", "/renamed.xtc", "/d.epub"});
  EXPECT_FALSE(queue.updatePath("/renamed.xtc", "/a.epub"));
  EXPECT_FALSE(queue.updatePath("/renamed.xtc", ""));
  EXPECT_FALSE(queue.updatePath("/missing", "/new"));
}

TEST(ReadingQueue, MoveForwardOneAndFive) {
  auto queue = makeQueue();
  EXPECT_TRUE(queue.move(0, 1));
  expectOrder(queue, {"/b.fb2", "/a.epub", "/c.xtc", "/d.epub"});
  EXPECT_TRUE(queue.move(3, 0));
  expectOrder(queue, {"/d.epub", "/b.fb2", "/a.epub", "/c.xtc"});
}

TEST(ReadingQueue, MoveBackwardRotatesCorrectBook) {
  auto queue = makeQueue();
  EXPECT_TRUE(queue.move(2, 0));
  expectOrder(queue, {"/c.xtc", "/a.epub", "/b.fb2", "/d.epub"});
  EXPECT_TRUE(queue.move(3, 1));
  expectOrder(queue, {"/c.xtc", "/d.epub", "/a.epub", "/b.fb2"});
}

TEST(ReadingQueue, MoveBoundariesAreNoOpOrRejected) {
  auto queue = makeQueue();
  EXPECT_TRUE(queue.move(2, 2));
  expectOrder(queue, {"/a.epub", "/b.fb2", "/c.xtc", "/d.epub"});
  EXPECT_FALSE(queue.move(4, 0));
  EXPECT_FALSE(queue.move(0, 4));
  EXPECT_FALSE(queue.move(99, 99));

  ReadingQueueModel empty;
  EXPECT_FALSE(empty.move(0, 0));
}

}  // namespace
