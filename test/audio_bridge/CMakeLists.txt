add_executable(AudioBridgeProtocolTest
  AudioBridgeProtocolTest.cpp
)

target_include_directories(AudioBridgeProtocolTest PRIVATE
  ${REPO_ROOT}/shared/audio_bridge
)

target_link_libraries(AudioBridgeProtocolTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(AudioBridgeProtocolTest)
