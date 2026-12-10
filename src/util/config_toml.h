#pragma once

#include <toml.hpp>

namespace util {
namespace detail {

// Dotted serialization does not emit nested table headers or their comments.
inline bool formatConfigTable(toml::ordered_value& value) {
    if (!value.is_table()) {
        return value.is_array() && value.as_array_fmt().fmt == toml::array_format::array_of_tables;
    }
    bool needsHeader = !value.comments().empty() || value.as_table().empty();
    for (auto& [key, child] : value.as_table()) {
        const bool childNeedsHeader = formatConfigTable(child);
        needsHeader = needsHeader || childNeedsHeader;
    }
    value.as_table_fmt().fmt = needsHeader ? toml::table_format::multiline : toml::table_format::dotted;
    return needsHeader;
}

} // namespace detail

inline void formatConfigToml(toml::ordered_value& root) {
    // A parsed implicit root rejects dotted children. Emit a regular root table
    // while retaining dotted formatting where it cannot discard table comments.
    root.as_table_fmt().fmt = toml::table_format::multiline;
    for (auto& [key, child] : root.as_table()) {
        detail::formatConfigTable(child);
    }
}

} // namespace util
