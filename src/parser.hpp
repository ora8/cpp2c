// Rekursiv absteigender Parser für die C++-Teilmenge.
#pragma once

#include <string>

#include "ast.hpp"

namespace cpp2c {

/// Zerlegt und parst den Quelltext. Wirft `CompileError`.
ast::Program parse(const std::string& src);

}  // namespace cpp2c
