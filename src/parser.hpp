// Rekursiv absteigender Parser für die C++-Teilmenge.
#pragma once

#include <string>

#include "ast.hpp"

namespace cpp2c {

/// Parst die (vorverarbeiteten) Tokens. Wirft `CompileError`.
ast::Program parse(std::vector<Token> tokens);  // als Wert: mit std::move ohne Kopie

/// Bequemlichkeit für Tests: vorverarbeiten und parsen.
ast::Program parse(const std::string& src);

}  // namespace cpp2c
