// Codegenerierung: TIR → C11.
#pragma once

#include <string>

#include "tir.hpp"

namespace cpp2c {

/// Erzeugt das vollständige C-Programm.
std::string generate(const TProgram& program);

/// C-Zeichenkettenliteral (UTF-8 bleibt lesbar erhalten).
std::string c_string(const std::string& bytes);
/// C-Zeichenliteral.
std::string c_char(unsigned char b);

}  // namespace cpp2c
