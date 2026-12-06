add_executable(HangulComposerTest
  HangulComposerTest.cpp
  ${REPO_ROOT}/src/util/HangulComposer.cpp
)

target_link_libraries(HangulComposerTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(HangulComposerTest)
