add_executable(ReadingStatsTest
  ReadingStatsTest.cpp
  ${REPO_ROOT}/src/util/ReadingStats.cpp
)

target_include_directories(ReadingStatsTest PRIVATE
  ../library_builder/stubs
  ${REPO_ROOT}/src/util
)

# GCC 9 needs this switch for the C++20 requires clauses in Memory.h.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 10)
  target_compile_options(ReadingStatsTest PRIVATE -fconcepts)
endif()

target_link_libraries(ReadingStatsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReadingStatsTest)
