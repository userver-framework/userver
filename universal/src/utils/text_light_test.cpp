#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <climits>
#include <cstdint>
#include <string>

#include <userver/utest/assert_macros.hpp>
#include <userver/utils/encoding/hex.hpp>
#include <userver/utils/text_light.hpp>

USERVER_NAMESPACE_BEGIN

using utils::encoding::ToHex;
using utils::text::RemoveQuotes;

namespace {

constexpr std::size_t kMaxAsciiPrefixSize = 80;

}  // namespace

TEST(RemoveQuotes, One) {
    EXPECT_STREQ("", RemoveQuotes("").c_str());
    EXPECT_STREQ("abc", RemoveQuotes("abc").c_str());
    EXPECT_STREQ("", RemoveQuotes("\"").c_str());
    EXPECT_STREQ("", RemoveQuotes("\"\"").c_str());
    EXPECT_STREQ("\"abc", RemoveQuotes("\"abc").c_str());
    EXPECT_STREQ("abc\"", RemoveQuotes("abc\"").c_str());
    EXPECT_STREQ("abc", RemoveQuotes("abc").c_str());
    EXPECT_STREQ("abc", RemoveQuotes("\"abc\"").c_str());
}

TEST(Text, StartsWith) {
    EXPECT_TRUE(utils::text::StartsWith("12345", "123"));
    EXPECT_TRUE(utils::text::StartsWith("12345", ""));
    EXPECT_TRUE(utils::text::StartsWith("12345", "12345"));
    EXPECT_FALSE(utils::text::StartsWith("123", "12345"));
    EXPECT_FALSE(utils::text::StartsWith("345", "12345"));
    EXPECT_FALSE(utils::text::StartsWith("123_5", "12345"));
    EXPECT_FALSE(utils::text::StartsWith("", "12345"));
    EXPECT_TRUE(utils::text::StartsWith("", ""));
}

TEST(Text, EndsWith) {
    EXPECT_TRUE(utils::text::EndsWith("12345", "345"));
    EXPECT_TRUE(utils::text::EndsWith("12345", ""));
    EXPECT_TRUE(utils::text::EndsWith("12345", "12345"));
    EXPECT_FALSE(utils::text::EndsWith("123", "12345"));
    EXPECT_FALSE(utils::text::EndsWith("345", "12345"));
    EXPECT_FALSE(utils::text::EndsWith("123_5", "12345"));
    EXPECT_FALSE(utils::text::EndsWith("", "12345"));
    EXPECT_TRUE(utils::text::EndsWith("", ""));
}

TEST(Text, TrimView) {
    EXPECT_EQ(utils::text::TrimView({}), "");
    EXPECT_EQ(utils::text::TrimView("foo"), "foo");
    EXPECT_EQ(utils::text::TrimView(" 1 "), "1");
    EXPECT_EQ(utils::text::TrimView(" \t\r\n\f\v"), "");
    EXPECT_EQ(utils::text::TrimView(" \t\r\n\f\v\xa0 \xa0\v\f\n\r\t "), "\xa0 \xa0");
}

TEST(Text, TrimMovedString) {
    EXPECT_EQ(utils::text::Trim(std::string{}), "");
    EXPECT_EQ(utils::text::Trim(std::string{" \t\r\n\f\v"}), "");
    EXPECT_EQ(utils::text::Trim(std::string{" \tfoo bar\r\n"}), "foo bar");
}

TEST(Text, ICaseStartsWith) {
    EXPECT_TRUE(utils::text::ICaseStartsWith("aBcDeF", "AbC"));
    EXPECT_TRUE(utils::text::ICaseStartsWith("abcdef", ""));
    EXPECT_TRUE(utils::text::ICaseStartsWith("abcdef", "ABCDEF"));
    EXPECT_FALSE(utils::text::ICaseStartsWith("abc", "ABCDEF"));
    EXPECT_FALSE(utils::text::ICaseStartsWith("cde", "abcdef"));
    EXPECT_FALSE(utils::text::ICaseStartsWith("", "abcdef"));
    EXPECT_TRUE(utils::text::ICaseStartsWith("", ""));
}

TEST(Text, ICaseEndsWith) {
    EXPECT_TRUE(utils::text::ICaseEndsWith("aBcDeF", "DeF"));
    EXPECT_TRUE(utils::text::ICaseEndsWith("abcdef", ""));
    EXPECT_TRUE(utils::text::ICaseEndsWith("abcdef", "ABCDEF"));
    EXPECT_FALSE(utils::text::ICaseEndsWith("abc", "ABCDEF"));
    EXPECT_FALSE(utils::text::ICaseEndsWith("cde", "abcdef"));
    EXPECT_FALSE(utils::text::ICaseEndsWith("", "abcdef"));
    EXPECT_TRUE(utils::text::ICaseEndsWith("", ""));
}

TEST(Text, SplitSV) {
    {
        std::string input = "1,22,333";
        std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",");
        ASSERT_EQ(input.data(), tokens[0].data());
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "1");
        EXPECT_EQ(tokens[1], "22");
        EXPECT_EQ(tokens[2], "333");
    }
    {
        const std::string input;
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",");
        ASSERT_EQ(tokens.size(), 1);
    }
    {
        const std::string input = ",";
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",");
        ASSERT_EQ(tokens.size(), 2);
    }
    {
        const std::string input = ",,";
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",");
        ASSERT_EQ(tokens.size(), 3);
    }
    {
        const std::string input = ",0,";
        std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",");
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "");
        EXPECT_EQ(tokens[1], "0");
        EXPECT_EQ(tokens[2], "");
    }
}

TEST(Text, SplitStringViewMultiple) {
    {
        /// [SplitStringViewMultiple]
        std::string input = "1,22#333";
        std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, "#,");
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "1");
        EXPECT_EQ(tokens[1], "22");
        EXPECT_EQ(tokens[2], "333");
        /// [SplitStringViewMultiple]
        ASSERT_EQ(input.data(), tokens[0].data());
    }
    {
        const std::string input;
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",#");
        ASSERT_EQ(tokens.size(), 1);
    }
    {
        const std::string input = ",";
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, "#,");
        ASSERT_EQ(tokens.size(), 2);
    }
    {
        const std::string input = ",#";
        const std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, "#,");
        ASSERT_EQ(tokens.size(), 3);
    }
    {
        const std::string input = "#0,";
        std::vector<std::string_view> tokens = utils::text::SplitIntoStringViewVector(input, ",#");
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "");
        EXPECT_EQ(tokens[1], "0");
        EXPECT_EQ(tokens[2], "");
    }
}

TEST(Text, SplitMultiple) {
    {
        /// [SplitMultiple]
        const std::string input = "1,22#333";
        auto tokens = utils::text::Split(input, "#,");
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "1");
        EXPECT_EQ(tokens[1], "22");
        EXPECT_EQ(tokens[2], "333");
        /// [SplitMultiple]
    }
    {
        const std::string input;
        auto tokens = utils::text::SplitIntoStringViewVector(input, ",#");
        ASSERT_EQ(tokens.size(), 1);
    }
    {
        const std::string input = ",";
        auto tokens = utils::text::SplitIntoStringViewVector(input, "#,");
        ASSERT_EQ(tokens.size(), 2);
    }
    {
        const std::string input = ",#";
        auto tokens = utils::text::SplitIntoStringViewVector(input, "#,");
        ASSERT_EQ(tokens.size(), 3);
    }
    {
        const std::string input = "#0,";
        auto tokens = utils::text::SplitIntoStringViewVector(input, ",#");
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "");
        EXPECT_EQ(tokens[1], "0");
        EXPECT_EQ(tokens[2], "");
    }
    {
        const std::string input = "1;;2";
        auto tokens = utils::text::Split(input, ";", utils::text::SplitFlags::kNone);
        ASSERT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], "1");
        EXPECT_EQ(tokens[1], "");
        EXPECT_EQ(tokens[2], "2");
    }
}

TEST(Text, SplitBoundaries) {
    EXPECT_THAT(utils::text::Split({}, ","), ::testing::ElementsAre(""));
    EXPECT_THAT(utils::text::Split(",,", ","), ::testing::ElementsAre("", ""));
    EXPECT_THAT(utils::text::Split(",,a,#b##", ",#"), ::testing::ElementsAre("", "a", "b", ""));
    EXPECT_THAT(utils::text::Split("a,b", ""), ::testing::ElementsAre("a,b"));
    EXPECT_THAT(utils::text::SplitIntoStringViewVector({}, ","), ::testing::ElementsAre(""));
}

TEST(Text, SplitBinarySeparators) {
    const std::string_view input{"a\0b\xff", 4};
    const std::string_view separators{"\0\xff", 2};
    EXPECT_THAT(utils::text::Split(input, separators), ::testing::ElementsAre("a", "b", ""));
}

TEST(Text, Join) {
    EXPECT_EQ(utils::text::Join({}, ","), "");
    EXPECT_EQ(utils::text::Join({"", "a", "", "b", ""}, ","), ",a,,b,");
    EXPECT_EQ(utils::text::Join({"a", "b"}, ""), "ab");
    EXPECT_EQ(utils::text::Join({"a", "b"}, std::string_view{"\0", 1}), std::string("a\0b", 3));
}

TEST(TestIsAscii, IsAscii) {
    EXPECT_TRUE(utils::text::IsAscii("valid ascii"));

    EXPECT_FALSE(utils::text::IsAscii("\xa0\xa1"));
}

TEST(Text, AsciiToLowerConvertsUppercaseLetters) {
    std::string value = "ABCDEFGHIJKLMNOPQRSTUVWXYZ-abc_09";
    utils::text::AsciiToLower(value);
    EXPECT_EQ(value, "abcdefghijklmnopqrstuvwxyz-abc_09");
}

TEST(Text, AsciiToLowerHandlesNullBytes) {
    std::string value{"A\0Z", 3};
    utils::text::AsciiToLower(value);
    EXPECT_EQ(value, (std::string{"a\0z", 3}));
}

#ifndef NDEBUG
TEST(AsciiToLowerDeathTest, RejectsNonAscii) {
    std::string value = "\xc3\x84";
    UEXPECT_DEATH(utils::text::AsciiToLower(value), testing::HasSubstr("IsAscii(str)"));
}
#endif

TEST(TestIsUtf8, IsUtf8) {
    EXPECT_TRUE(utils::text::IsUtf8("hello world"));

    EXPECT_TRUE(utils::text::IsUtf8("ol\xc3\xa1"));

    EXPECT_TRUE(utils::text::IsUtf8("{\"order\": {\"comment\": \"test\"}}"));

    EXPECT_TRUE(utils::text::IsUtf8("{\"comment\": \"\u041c\u043e\u0441\"}"));

    EXPECT_TRUE(utils::text::IsUtf8("\u041c\u043e\u0441\u043a\u0432\u0430"));

    EXPECT_TRUE(utils::text::IsUtf8("\xf4\x80\x83\x92"));
    EXPECT_TRUE(utils::text::IsUtf8("\xed\x80\xbf"));

    EXPECT_FALSE(utils::text::IsUtf8("\xa0\xa1"));

    EXPECT_FALSE(utils::text::IsUtf8("\xf0\x28\x8c\xbc"));

    EXPECT_FALSE(utils::text::IsUtf8("\xc0\xaf"));

    EXPECT_FALSE(utils::text::IsUtf8("\xe0\x9f\x80"));
}

TEST(TestTrimUtf8Truncated, TrimTruncatedEnding) {
    auto test_trim = [](std::string test_str, const std::string expected) {
        auto test_str_orig = test_str;

        auto test_view_str = test_str;
        auto test_view = std::string_view{test_view_str};

        UEXPECT_NO_THROW(utils::text::utf8::TrimTruncatedEnding(test_str)
        ) << "hex(test_str_orig): "
          << ToHex(test_str_orig);
        EXPECT_EQ(test_str, expected) << "hex(test_str_orig): " << ToHex(test_str_orig);

        UEXPECT_NO_THROW(utils::text::utf8::TrimViewTruncatedEnding(test_view)
        ) << "hex(test_str_orig): "
          << ToHex(test_str_orig);
        EXPECT_EQ(test_view, std::string_view{expected}) << "hex(test_str_orig): " << ToHex(test_str_orig);

        // have to check, that TrimViewTruncatedEnding
        // did not change the original string
        EXPECT_EQ(test_view_str, test_str_orig);
    };

    test_trim("", "");
    test_trim("hello world", "hello world");

    test_trim("ol\xc3\xa1", "ol\xc3\xa1");
    test_trim("ol\xc3", "ol");
    test_trim("ol\xc3\xa1\xc3", "ol\xc3\xa1");
    test_trim("\u041c\u043e\u0441\u043a\u0432\u0430", "\u041c\u043e\u0441\u043a\u0432\u0430");
    test_trim("\xf4\x80\x83\x92", "\xf4\x80\x83\x92");
    test_trim("\xf4\x80\x83\x92\xf4\x80\x83", "\xf4\x80\x83\x92");
    test_trim("\xf4\x80\x83\x92\xf4\x80", "\xf4\x80\x83\x92");
    test_trim("\xf4\x80\x83\x92\xf4", "\xf4\x80\x83\x92");
    test_trim("\xf4\x80\x83", "");
    test_trim("\xed\x80\xbf", "\xed\x80\xbf");
    test_trim("\xed\x80\xbf\xed\x80", "\xed\x80\xbf");
    test_trim("\xed\x80\xbf\xed", "\xed\x80\xbf");

    // some not utf-8 strings
    test_trim("\xa0\xa1", "\xa0\xa1");
    test_trim("\xa0", "\xa0");
    test_trim("\xf0\x28\x8c\xbc", "\xf0\x28\x8c\xbc");
    test_trim("\xc0\xaf", "\xc0\xaf");

    // TrimTruncatedEnding does not validate all string characters
    test_trim("\xe0\x9f\xc3", "\xe0\x9f");
}

TEST(TextUtils, CamelCaseToSnake) {
    using utils::text::CamelCaseToSnake;

    EXPECT_STREQ("", CamelCaseToSnake("").c_str());
    EXPECT_STREQ("a", CamelCaseToSnake("A").c_str());
    EXPECT_STREQ("_", CamelCaseToSnake("_").c_str());
    EXPECT_STREQ("-", CamelCaseToSnake("-").c_str());
    EXPECT_STREQ("a_b_c_d", CamelCaseToSnake("ABCD").c_str());
    EXPECT_STREQ("__a", CamelCaseToSnake("_A").c_str());
    EXPECT_STREQ(" _ab_f/_bcd_e-_kq_ ", CamelCaseToSnake(" AbF/BcdE-Kq_ ").c_str());
}

TEST(TextUtils, SnakeCaseToCamel) {
    using utils::text::SnakeCaseToCamel;

    EXPECT_EQ("", SnakeCaseToCamel(""));
    EXPECT_EQ("A", SnakeCaseToCamel("a"));
    EXPECT_EQ("_", SnakeCaseToCamel("_"));
    EXPECT_EQ("-", SnakeCaseToCamel("-"));
    EXPECT_EQ("ABCD", SnakeCaseToCamel("a_b_c_d"));
    EXPECT_EQ("FooBar", SnakeCaseToCamel("foo_bar"));
    EXPECT_EQ("FooBar", SnakeCaseToCamel("FOO_BAR"));
    EXPECT_EQ("_A", SnakeCaseToCamel("__A"));
    EXPECT_EQ(" AbF/BcdE-Kq ", SnakeCaseToCamel(" _AB_F/_BCD_E-_KQ_ "));
}

TEST(CheckTextTest, Ascii) {
    using utils::text::IsPrintable;

    EXPECT_FALSE(IsPrintable(std::string(1, '\0')));
    EXPECT_FALSE(IsPrintable("\x01"));
    EXPECT_FALSE(IsPrintable("\x1f"));
    EXPECT_FALSE(IsPrintable("\x7f"));

    EXPECT_TRUE(IsPrintable("abcxyzABC0123XYZ_;#\x20\x7e"));
    EXPECT_FALSE(IsPrintable("\xa0\xa1"));
}

TEST(CheckTextTest, Utf8) {
    using utils::text::IsPrintable;

    EXPECT_FALSE(IsPrintable(std::string(1, '\0'), false));
    EXPECT_FALSE(IsPrintable("\x01", false));
    EXPECT_FALSE(IsPrintable("\x1f", false));
    EXPECT_FALSE(IsPrintable("\x7f", false));

    EXPECT_TRUE(IsPrintable("abcxyzABC0123XYZ_;#\x20\x7e", false));
    EXPECT_TRUE(IsPrintable("Абвгд", false));
    EXPECT_FALSE(IsPrintable("\xa0\xa1", false));
}

TEST(GetCodePointsCountTest, All) {
    using utils::text::utf8::GetCodePointsCount;
    const std::string bad(1, static_cast<char>(0xff));

    ASSERT_EQ(0U, GetCodePointsCount(""));
    UEXPECT_THROW(GetCodePointsCount(bad + "anton"), std::runtime_error);
    ASSERT_EQ(5U, GetCodePointsCount("anton"));
    ASSERT_EQ(5U, GetCodePointsCount("Антон"));
    ASSERT_EQ(11U, GetCodePointsCount("Антон anton"));
    UEXPECT_THROW(GetCodePointsCount("Ант" + bad + "он"), std::runtime_error);
}

TEST(GetCodePointsCountTest, AsciiBoundariesAndAlignment) {
    using utils::text::utf8::GetCodePointsCount;
    for (std::size_t size = 0; size <= kMaxAsciiPrefixSize; ++size) {
        for (std::size_t offset = 0; offset < sizeof(std::uint64_t); ++offset) {
            const std::string storage(size + offset, 'a');
            EXPECT_EQ(size, GetCodePointsCount(std::string_view{storage}.substr(offset)));
        }
        EXPECT_EQ(size, GetCodePointsCount(std::string(size, '\0')));
    }
}

TEST(GetCodePointsCountTest, Utf8AfterAsciiPrefix) {
    using utils::text::utf8::GetCodePointsCount;
    for (std::size_t size = 0; size <= kMaxAsciiPrefixSize; ++size) {
        const std::string prefix(size, 'a');
        EXPECT_EQ(size + 6, GetCodePointsCount(prefix + "\xc2\x80\xdf\xbfАн\xe2\x82\xac\xf0\x9f\x98\x80"));
        EXPECT_EQ(size + 7, GetCodePointsCount(prefix + "Антон a"));
    }
}

TEST(GetCodePointsCountTest, InvalidSuffixAfterFastPaths) {
    using utils::text::utf8::GetCodePointsCount;
    for (std::size_t size = 0; size <= kMaxAsciiPrefixSize; ++size) {
        for (const std::string_view valid_suffix : {"", "Антон", "\xc2\x80\xdf\xbf"}) {
            const auto prefix = std::string(size, 'a') + std::string(valid_suffix);
            for (const std::string_view invalid :
                 {"\x80",
                  "\xc0\x80",
                  "\xc1\xbf",
                  "\xc2",
                  "\xc2x",
                  "\xdf",
                  "\xdf\xff",
                  "\xe0\x80\x80",
                  "\xed\xa0\x80",
                  "\xe2\x82",
                  "\xf0\x80\x80\x80",
                  "\xf4\x90\x80\x80",
                  "\xf0\x9f\x98",
                  "\xff"})
            {
                UEXPECT_THROW_MSG(
                    GetCodePointsCount(prefix + std::string(invalid)),
                    std::runtime_error,
                    "GetCodePointsCount: text is not in utf-8"
                );
            }
        }
    }
}

TEST(CheckIsCString, IsCString) {
    using utils::text::IsCString;

    EXPECT_TRUE(IsCString("test"));

    std::string all_chars;
    for (int i = 1; i < (1 << CHAR_BIT); ++i) {
        all_chars.push_back(i);
    }
    EXPECT_TRUE(IsCString(all_chars));

    EXPECT_FALSE(IsCString(std::string("\0", 1)));
    EXPECT_FALSE(IsCString(std::string("a\0", 2)));
    EXPECT_FALSE(IsCString(std::string("\0a", 2)));
    EXPECT_FALSE(IsCString(std::string("a\0b", 3)));
    EXPECT_FALSE(IsCString(std::string("a\0\0b", 4)));
    EXPECT_FALSE(IsCString(std::string("a\0b\0", 4)));
    EXPECT_FALSE(IsCString(std::string("\0a\0b\0", 5)));
}

TEST(GetTextPosByCodePointPosTakePrefixRemovePrefix, Utf8) {
    const auto& do_check =
        [](const std::string_view text,    //
           const std::size_t count,        //
           const std::size_t text_pos,     //
           const std::string_view prefix,  //
           const std::string_view suffix) {
            using utils::text::utf8::GetTextPosByCodePointPos;
            ASSERT_EQ(text_pos, GetTextPosByCodePointPos(text, count));

            {
                auto temp = std::string{text};
                utils::text::utf8::TakePrefix(temp, count);
                ASSERT_EQ(prefix, temp);
            }

            {
                auto temp = text;
                utils::text::utf8::TakeViewPrefix(temp, count);
                ASSERT_EQ(prefix, temp);
            }

            {
                auto temp = std::string{text};
                utils::text::utf8::RemovePrefix(temp, count);
                ASSERT_EQ(suffix, temp);
            }

            {
                auto temp = text;
                utils::text::utf8::RemoveViewPrefix(temp, count);
                ASSERT_EQ(suffix, temp);
            }
        };

    // NOLINTNEXTLINE(readability-redundant-string-init)
    constexpr std::string_view kEmptyText{""};
    do_check(kEmptyText, 0, 0, "", "");
    do_check(kEmptyText, 1, 0, "", "");

    constexpr std::string_view kSimpleText{"abc"};
    do_check(kSimpleText, 0, 0, "", "abc");
    do_check(kSimpleText, 1, 1, "a", "bc");
    do_check(kSimpleText, 2, 2, "ab", "c");
    do_check(kSimpleText, 3, 3, "abc", "");
    do_check(kSimpleText, 4, 3, "abc", "");

    constexpr std::string_view kComplexText{"aЭ百Юb度科dЯ"};
    do_check(kComplexText, 0, 0, "", "aЭ百Юb度科dЯ");
    do_check(kComplexText, 1, 1, "a", "Э百Юb度科dЯ");
    do_check(kComplexText, 2, 3, "aЭ", "百Юb度科dЯ");
    do_check(kComplexText, 3, 6, "aЭ百", "Юb度科dЯ");
    do_check(kComplexText, 4, 8, "aЭ百Ю", "b度科dЯ");
    do_check(kComplexText, 5, 9, "aЭ百Юb", "度科dЯ");
    do_check(kComplexText, 6, 12, "aЭ百Юb度", "科dЯ");
    do_check(kComplexText, 7, 15, "aЭ百Юb度科", "dЯ");
    do_check(kComplexText, 8, 16, "aЭ百Юb度科d", "Я");
    do_check(kComplexText, 9, 18, "aЭ百Юb度科dЯ", "");
    do_check(kComplexText, 10, 18, "aЭ百Юb度科dЯ", "");
    do_check(kComplexText, 99, 18, "aЭ百Юb度科dЯ", "");

    // invalid utf-8
    do_check("\xF7", 1, 1, "\xF7", "");
    do_check("\xC2_bcdef", 1, 2, "\xC2_", "bcdef");
    do_check("\xE0_bcdef", 1, 3, "\xE0_b", "cdef");
    do_check("\xF0_bcdef", 1, 4, "\xF0_bc", "def");
    do_check("\xFF_bcdef", 1, 4, "\xFF_bc", "def");
    do_check("\xFF_bcdef", 2, 5, "\xFF_bcd", "ef");
    do_check("\xE0_b\xC0", 2, 4, "\xE0_b\xC0", "");
}

USERVER_NAMESPACE_END
