#include <gtest/gtest.h>

#include <string_view>

#include "util/operator_commands.h"

TEST(OperatorCommands, AcceptsOnlyExplicitSlashCommands) {
    using util::operator_commands::Action;
    using util::operator_commands::parse;

    EXPECT_EQ(parse("/help"), Action::Help);
    EXPECT_EQ(parse("/status"), Action::Status);
    EXPECT_EQ(parse("/quit"), Action::Quit);
    EXPECT_EQ(parse("help"), Action::Unknown);
    EXPECT_EQ(parse("/quit "), Action::Unknown);
    EXPECT_EQ(parse(""), Action::Unknown);
}

TEST(OperatorCommands, HelpTextNamesEverySupportedCommand) {
    const auto text = util::operator_commands::helpText();
    EXPECT_NE(text.find("/help"), std::string_view::npos);
    EXPECT_NE(text.find("/status"), std::string_view::npos);
    EXPECT_NE(text.find("/quit"), std::string_view::npos);
}
