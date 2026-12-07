// Code generation: TIR → C11.
#pragma once

#include <string>

#include "tir.hpp"

namespace cpp2c {

/// Generates the complete C program.
std::string generate(const TProgram& program);

/// C string literal (UTF-8 is kept readable).
std::string c_string(const std::string& bytes);
/// C character literal.
std::string c_char(unsigned char b);

}  // namespace cpp2c
