// Öffentliche Schnittstelle: C++-Quelltext → C-Quelltext.
//
//   Quelltext ─► lex ─► parse ─► analyze ─► generate ─► C11-Quelltext
//                Tokens   AST     TIR
#pragma once

#include <string>

#include "error.hpp"

namespace cpp2c {

/// Übersetzt ein C++-Programm nach C. Wirft `CompileError`.
std::string compile(const std::string& src);

}  // namespace cpp2c
