add_executable(HtmlTokenizerParityTest
  HtmlTokenizerParityTest.cpp
  ${REPO_ROOT}/src/util/HtmlToPlainText.cpp
  ${REPO_ROOT}/lib/Epub/Epub/FootnoteExtractor.cpp
  ${REPO_ROOT}/lib/Epub/Epub/HtmlTokenizer.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(HtmlTokenizerParityTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Utf8
)

target_compile_definitions(HtmlTokenizerParityTest PRIVATE FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(HtmlTokenizerParityTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(HtmlTokenizerParityTest)
