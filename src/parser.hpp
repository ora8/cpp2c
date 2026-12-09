// Recursive descent parser for the C++ subset.
#pragma once

#include <string>

#include "ast.hpp"

namespace cpp2c {

/// Parses the (preprocessed) tokens. Throws `CompileError`.
/// `file_tu`: for a program of several source files, the number (1, 2, ...) of the source
/// file for each file id (0: a header); empty for a single source file.
ast::Program parse(std::vector<Token> tokens,
                   std::vector<int> file_tu = {});  // by value: moved in with std::move, no copy

/// Convenience for tests: preprocess and parse.
ast::Program parse(const std::string& src);

}  // namespace cpp2c
