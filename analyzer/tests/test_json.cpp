#include <gtest/gtest.h>

#include <string>

#include "ctnet/json.hpp"

namespace json = ctnet::json;

TEST(Json, ParsesScalarsAndContainers) {
    const json::Value value = json::parse(R"( {"n": -42, "s": "hi", "t": true, "f": false, "z": null, "a": [1, [2], {}]} )");
    ASSERT_TRUE(value.is_object());
    EXPECT_EQ(value.find("n")->as_int(), -42);
    EXPECT_EQ(value.find("s")->as_string(), "hi");
    EXPECT_TRUE(std::get<bool>(value.find("t")->data));
    EXPECT_FALSE(std::get<bool>(value.find("f")->data));
    EXPECT_TRUE(value.find("z")->is_null());
    ASSERT_EQ(value.find("a")->as_array().size(), 3U);
    EXPECT_EQ(value.find("a")->as_array()[1].as_array()[0].as_int(), 2);
    EXPECT_TRUE(value.find("a")->as_array()[2].as_object().empty());
    EXPECT_EQ(value.find("missing"), nullptr);
    EXPECT_EQ(value.find("n")->find("x"), nullptr);
}

TEST(Json, KeepsMemberOrder) {
    const json::Value value = json::parse(R"({"zeta": 1, "alpha": 2, "mid": 3})");
    const json::Value::Object& members = value.as_object();
    ASSERT_EQ(members.size(), 3U);
    EXPECT_EQ(members[0].first, "zeta");
    EXPECT_EQ(members[1].first, "alpha");
    EXPECT_EQ(members[2].first, "mid");
}

TEST(Json, DecodesEscapes) {
    EXPECT_EQ(json::parse(R"("a\"b\\c\/d\n\t\r\b\f")").as_string(), "a\"b\\c/d\n\t\r\b\f");
    EXPECT_EQ(json::parse(R"("Aé€")").as_string(), "A\xC3\xA9\xE2\x82\xAC");
    EXPECT_EQ(json::parse(R"("😀")").as_string(), "\xF0\x9F\x98\x80");
    // Yosys cell names carry backslashes and dollar signs.
    EXPECT_EQ(json::parse(R"("$memrd$\\mem$41")").as_string(), "$memrd$\\mem$41");
}

TEST(Json, ParsesNumbers) {
    EXPECT_EQ(json::parse("0").as_int(), 0);
    EXPECT_EQ(json::parse("9223372036854775807").as_int(), 9223372036854775807LL);
    EXPECT_DOUBLE_EQ(std::get<double>(json::parse("1.5e2").data), 150.0);
    EXPECT_DOUBLE_EQ(std::get<double>(json::parse("-0.25").data), -0.25);
    // Too large for 64 bits: kept as a real number instead of wrapping.
    EXPECT_DOUBLE_EQ(std::get<double>(json::parse("18446744073709551616").data), 18446744073709551616.0);
}

class JsonRejects : public testing::TestWithParam<const char*> {};

TEST_P(JsonRejects, MalformedInput) {
    EXPECT_THROW((void)json::parse(GetParam()), json::ParseError) << GetParam();
}

INSTANTIATE_TEST_SUITE_P(Json, JsonRejects,
                         testing::Values("", "   ", "{", "[1,]", "[1 2]", R"({"a" 1})", R"({"a": 1,})", R"({a: 1})",
                                         "01", "-", "1.", "1e", "\"abc", "tru", "nul", "1 2", R"("\x")", R"("\u12")",
                                         R"("\ud83d")", R"("\ude00")", "\"line\nbreak\"", "}", "[}"));

TEST(Json, RejectsRunawayNesting) {
    EXPECT_THROW((void)json::parse(std::string(100000, '[')), json::ParseError);
    EXPECT_NO_THROW((void)json::parse(std::string(200, '[') + std::string(200, ']')));
}

TEST(Json, ErrorNamesLineAndColumn) {
    try {
        (void)json::parse("{\n  \"a\": 1,\n  \"b\": ?\n}");
        FAIL() << "expected a ParseError";
    } catch (const json::ParseError& error) {
        EXPECT_NE(std::string(error.what()).find("line 3, column 8"), std::string::npos) << error.what();
    }
}

TEST(Json, EscapeRoundTrips) {
    const std::string original = "$procmux$12 \\mem \"q\"\n\t\x01 end";
    EXPECT_EQ(json::parse("\"" + json::escape(original) + "\"").as_string(), original);
}
