add_executable(SyntheticPageTest
  SyntheticPageTest.cpp
)
target_include_directories(SyntheticPageTest PRIVATE
  ${REPO_ROOT}/lib/Epub
)
target_link_libraries(SyntheticPageTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)
gtest_discover_tests(SyntheticPageTest)
