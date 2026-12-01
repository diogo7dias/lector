add_executable(QuoteSyncMergeTest
  QuoteSyncMergeTest.cpp
)

target_include_directories(QuoteSyncMergeTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(QuoteSyncMergeTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(QuoteSyncMergeTest)
