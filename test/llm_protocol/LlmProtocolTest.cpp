#include <gtest/gtest.h>

#include "src/ai/LlmProtocol.h"

TEST(LlmProtocol, EscapesJsonSpecials) {
  std::string out;
  ai::appendJsonEscaped(out, "a\"b\\c\nd\te\x01");
  EXPECT_EQ(out, "a\\\"b\\\\c\\nd\\te\\u0001");
}

TEST(LlmProtocol, KeepsUtf8) {
  std::string out;
  ai::appendJsonEscaped(out, "한글");
  EXPECT_EQ(out, "한글");
}

TEST(LlmProtocol, BuildsChatRequest) {
  std::string out;
  ASSERT_TRUE(ai::buildChatRequest("deepseek-v4.1-flash", "", "안녕", out));
  EXPECT_NE(out.find("\"model\":\"deepseek-v4.1-flash\""), std::string::npos);
  EXPECT_NE(out.find("\"messages\":[{\"role\":\"system\""), std::string::npos);
  EXPECT_NE(out.find("},{\"role\":\"user\",\"content\":\"안녕\"}"), std::string::npos);
  EXPECT_NE(out.find("\"stream\":false"), std::string::npos);
  EXPECT_EQ(out.find("},,{"), std::string::npos);
}

TEST(LlmProtocol, AddsAutoAcceptFlag) {
  std::string out;
  ASSERT_TRUE(ai::buildChatRequest("m", "", "q", out, true));
  EXPECT_NE(out.find("\"auto_accept\":true"), std::string::npos);
  ASSERT_TRUE(ai::buildChatRequest("m", "", "q", out, false));
  EXPECT_NE(out.find("\"auto_accept\":false"), std::string::npos);
  EXPECT_NE(out.find("\"task\":false"), std::string::npos);
  ASSERT_TRUE(ai::buildChatRequest("m", "", "q", out, false, true));
  EXPECT_NE(out.find("\"task\":true"), std::string::npos);
}

TEST(LlmProtocol, AddsContextBetweenSystemAndQuestion) {
  std::string out;
  ASSERT_TRUE(ai::buildChatRequest(
      "m", "{\"role\":\"user\",\"content\":\"q1\"},{\"role\":\"assistant\",\"content\":\"a1\"}", "q2", out));
  EXPECT_NE(out.find("\"content\":\"a1\"},{\"role\":\"user\",\"content\":\"q2\""), std::string::npos);
}

TEST(LlmProtocol, TruncatesOnUtf8Boundary) {
  const std::string text = "가나다";  // 9 bytes
  EXPECT_EQ(ai::truncateUtf8(text, 9, false), text);
  EXPECT_EQ(ai::truncateUtf8(text, 8, false), "가나");
  EXPECT_EQ(ai::truncateUtf8(text, 5, false), "가");
  EXPECT_EQ(ai::truncateUtf8(text, 6, true), "가…");
  EXPECT_EQ(ai::truncateUtf8(text, 0, true), "");
  EXPECT_EQ(ai::truncateUtf8(text, 2, true), "");

  std::string inPlace = text;
  ai::truncateUtf8InPlace(inPlace, 6, true);
  EXPECT_EQ(inPlace, "가…");
}

TEST(LlmProtocol, TrimsAnIncompleteTrailingSequence) {
  std::string cut = "가";  // 3-byte syllable
  cut.pop_back();
  ai::trimToUtf8End(cut);
  EXPECT_EQ(cut, "");

  std::string complete = "가a";
  ai::trimToUtf8End(complete);
  EXPECT_EQ(complete, "가a");
}

TEST(LlmProtocol, ValidEndpoint) {
  EXPECT_TRUE(ai::validEndpoint("http://192.168.0.2:8080/v1/chat/completions"));
  EXPECT_TRUE(ai::validEndpoint("https://example.com/v1/chat/completions"));
  EXPECT_FALSE(ai::validEndpoint("example.com/v1"));
  EXPECT_FALSE(ai::validEndpoint("ftp://example.com"));
  EXPECT_FALSE(ai::validEndpoint("https://"));
  EXPECT_FALSE(ai::validEndpoint("https://bad host/v1"));
  EXPECT_FALSE(ai::validEndpoint("https://example.com/a b"));
  EXPECT_FALSE(ai::validEndpoint("https://example.com/a\r\nX-Test: 1"));
}

TEST(LlmProtocol, BuildsGatewayEndpoint) {
  std::string out;
  ASSERT_TRUE(ai::buildGatewayEndpoint("192.168.43.1", out));
  EXPECT_EQ(out, "http://192.168.43.1:8080");
  EXPECT_TRUE(ai::validEndpoint(out));

  ASSERT_TRUE(ai::buildGatewayEndpoint("10.0.0.1", out));
  EXPECT_EQ(out, "http://10.0.0.1:8080");
}

TEST(LlmProtocol, RejectsUnusableGateway) {
  std::string out = "stale";
  EXPECT_FALSE(ai::buildGatewayEndpoint("", out));
  EXPECT_TRUE(out.empty());

  EXPECT_FALSE(ai::buildGatewayEndpoint("0.0.0.0", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("192.168.43", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("192.168.43.1.5", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("192.168.43.256", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("192.168.43.1/x", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("192.168.43.1:8080", out));
  EXPECT_FALSE(ai::buildGatewayEndpoint("fe80::1", out));
  EXPECT_TRUE(out.empty());
}

TEST(LlmProtocol, SelectsLastCompleteContextLines) {
  std::string out;
  ASSERT_TRUE(
      ai::selectContextLines("{\"role\":\"user\",\"content\":\"a\"}\n{\"role\":\"assistant\",\"content\":\"b\"}\n"
                             "{\"role\":\"user\",\"content\":\"c\"}\n",
                             false, 2, out));
  EXPECT_EQ(out, "{\"role\":\"assistant\",\"content\":\"b\"},{\"role\":\"user\",\"content\":\"c\"}");

  ASSERT_TRUE(ai::selectContextLines(
      "partial\n{\"role\":\"user\",\"content\":\"a\"}\n{\"role\":\"assistant\",\"content\":\"b\"}\n", true, 2, out));
  EXPECT_EQ(out, "{\"role\":\"user\",\"content\":\"a\"},{\"role\":\"assistant\",\"content\":\"b\"}");

  EXPECT_FALSE(ai::selectContextLines("partial", true, 2, out));
  EXPECT_FALSE(ai::selectContextLines("{\"role\":\"user\",\"content\":\"a\"}", false, 2, out));  // incomplete line
}

TEST(LlmProtocol, SkipsMergedCorruptContextLines) {
  std::string out;
  ASSERT_TRUE(
      ai::selectContextLines("{\"role\":\"user\",\"content\":\"a\"}\n"
                             "{\"role\":\"assistant\",\"content\":\"b\"}{\"role\":\"user\",\"content\":\"c\"}\n"
                             "{\"role\":\"user\",\"content\":\"d\"}\n",
                             false, 4, out));
  EXPECT_EQ(out, "{\"role\":\"user\",\"content\":\"a\"},{\"role\":\"user\",\"content\":\"d\"}");
}

TEST(LlmProtocol, RejectsAPowerLossMidStringMerge) {
  std::string out;
  EXPECT_FALSE(ai::selectContextLines("{\"role\":\"user\",\"content\":\"ab{\"role\":\"user\",\"content\":\"Q\"}\n",
                                      false, 4, out));
}
