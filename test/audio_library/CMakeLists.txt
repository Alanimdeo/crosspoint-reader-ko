add_executable(AudioLibraryTest
  AudioLibraryTest.cpp
  ${REPO_ROOT}/src/audio/Mp3Metadata.cpp
)

target_include_directories(AudioLibraryTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
)

target_link_libraries(AudioLibraryTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(AudioLibraryTest)
