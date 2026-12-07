// Built-in standard library headers (`<string>`, `<vector>`), embedded from `lib/`.
#pragma once

#include <optional>
#include <string_view>

namespace cpp2c {

/// Source text of the built-in header `<name>`, or nothing if there is none.
/// Defined in the file `std_headers.cpp` that CMake generates from `lib/`.
std::optional<std::string_view> builtin_header(std::string_view name);

}  // namespace cpp2c
