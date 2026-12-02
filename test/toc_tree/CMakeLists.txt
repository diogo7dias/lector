add_executable(TocTreeTest
  TocTreeTest.cpp
)
target_include_directories(TocTreeTest PRIVATE
  ${REPO_ROOT}/src/util
)
target_link_libraries(TocTreeTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)
gtest_discover_tests(TocTreeTest)
