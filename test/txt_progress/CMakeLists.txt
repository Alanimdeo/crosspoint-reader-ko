add_executable(TxtProgressTest TxtProgressTest.cpp)

target_include_directories(TxtProgressTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(TxtProgressTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(TxtProgressTest)
