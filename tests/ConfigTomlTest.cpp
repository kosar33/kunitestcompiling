#include "util/config_toml.h"
#include <gtest/gtest.h>

namespace {
toml::ordered_value parse(std::string text) {
    return toml::parse_str<toml::ordered_type_config>(std::move(text));
}

std::string serialize(toml::ordered_value value) {
    util::formatConfigToml(value);
    return toml::format(value);
}
} // namespace

TEST(ConfigToml, ImplicitParentAcceptsPopulatedDefaults) {
    auto value = parse("[general]\ntelegram_enabled = false\n[capabilities.proxy]\nenabled = false\n");
    value["capabilities"].comments().push_back(" Optional builtin modules");
    value["capabilities"]["proxy"]["port"] = 10434;
    const auto result = parse(serialize(value));
    EXPECT_FALSE(toml::find<bool>(result, "general", "telegram_enabled"));
    EXPECT_FALSE(toml::find<bool>(result, "capabilities", "proxy", "enabled"));
    EXPECT_EQ(toml::find<int>(result, "capabilities", "proxy", "port"), 10434);
    const auto& comments = toml::find(result, "capabilities").comments();
    ASSERT_EQ(comments.size(), 1);
    EXPECT_EQ(comments.front(), "# Optional builtin modules");
}

TEST(ConfigToml, UnknownTablesAndRootValuesSurviveRoundTrip) {
    const auto value = parse("version = 7\n[custom]\nanswer = 42\n[empty]\n");
    const auto result = parse(serialize(value));
    EXPECT_EQ(toml::find<int>(result, "version"), 7);
    EXPECT_EQ(toml::find<int>(result, "custom", "answer"), 42);
    EXPECT_TRUE(toml::find(result, "empty").is_table());
    EXPECT_TRUE(toml::find(result, "empty").as_table().empty());
}

TEST(ConfigToml, NestedTableHeaderCommentsRemainVisible) {
    auto value = parse("[capabilities.foo.bar]\nenabled = true\n");
    value["capabilities"]["foo"]["bar"].comments().push_back(" retain nested table comment");
    const auto text = serialize(value);
    EXPECT_NE(text.find("# retain nested table comment"), std::string::npos);
    const auto result = parse(text);
    EXPECT_TRUE(toml::find<bool>(result, "capabilities", "foo", "bar", "enabled"));
    const auto& comments = toml::find(result, "capabilities", "foo", "bar").comments();
    ASSERT_EQ(comments.size(), 1);
    EXPECT_EQ(comments.front(), "# retain nested table comment");
}

TEST(ConfigToml, ArraysOfTablesKeepValuesAndHeaderComments) {
    auto value = parse("[[custom.servers]]\nport = 1\n[[custom.servers]]\nport = 2\n");
    value["custom"]["servers"].as_array().front().comments().push_back(" retain server comment");
    const auto text = serialize(value);
    EXPECT_NE(text.find("# retain server comment"), std::string::npos);
    const auto result = parse(text);
    const auto& servers = toml::find(result, "custom", "servers").as_array();
    ASSERT_EQ(servers.size(), 2);
    EXPECT_EQ(toml::find<int>(servers[0], "port"), 1);
    EXPECT_EQ(toml::find<int>(servers[1], "port"), 2);
    ASSERT_EQ(servers[0].comments().size(), 1);
    EXPECT_EQ(servers[0].comments().front(), "# retain server comment");
    EXPECT_TRUE(servers[1].comments().empty());
}
