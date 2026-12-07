// Recursive descent parser for the C++ subset.
#pragma once

#include <string>

#include "ast.hpp"

namespace cpp2c {

/// Parses the (preprocessed) tokens. Throws `CompileError`.
ast::Program parse(std::vector<Token> tokens);  // by value: moved in with std::move, no copy

/// Convenience for tests: preprocess and parse.
ast::Program parse(const std::string& src);

}  // namespace cpp2c
