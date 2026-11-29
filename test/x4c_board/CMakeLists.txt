add_executable(X4cBoardTest
  X4cBoardTest.cpp
  ${REPO_ROOT}/src/network/FirmwareBoardTag.cpp
)

target_compile_definitions(X4cBoardTest PRIVATE FREEINK_DEVICE_X4CLASSIC=1)
target_include_directories(X4cBoardTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/freeink-sdk/libs/hardware/BoardConfig/include
  ${REPO_ROOT}/lib/hal
  ${REPO_ROOT}/src/network
)

target_link_libraries(X4cBoardTest PRIVATE
  GTest::gtest_main
)

gtest_discover_tests(X4cBoardTest)
