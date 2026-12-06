add_executable(LlmProtocolTest
  LlmProtocolTest.cpp
  ${REPO_ROOT}/src/ai/LlmProtocol.cpp
)

target_link_libraries(LlmProtocolTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(LlmProtocolTest)
