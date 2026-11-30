# PngDecoder (lib/PngToBmpConverter), the one PNG decoder for covers and page images, on the
# fuzz harnesses' in-memory HalStorage.
add_executable(PngDecoderTest
  PngDecoderTest.cpp
  ${REPO_ROOT}/lib/PngToBmpConverter/PngDecoder.cpp
  ${REPO_ROOT}/lib/miniz/src/InflateStream.cpp
  ${REPO_ROOT}/lib/miniz/src/miniz_impl.c
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
)
target_include_directories(PngDecoderTest PRIVATE
  ${REPO_ROOT}/test/fuzz/common
  ${REPO_ROOT}/lib/PngToBmpConverter
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/miniz/src
)
target_link_libraries(PngDecoderTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PngDecoderTest)
