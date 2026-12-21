add_executable(NoteTextTest
  NoteTextTest.cpp
  ${REPO_ROOT}/src/notes/NoteText.cpp
)

target_link_libraries(NoteTextTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(NoteTextTest)
