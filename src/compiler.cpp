#include "compiler.hpp"

#include "codegen.hpp"
#include "parser.hpp"
#include "sema.hpp"

namespace cpp2c {

std::string compile(const std::string& src) {
    ast::Program program = parse(src);
    TProgram tir = analyze(program);
    return generate(tir);
}

}  // namespace cpp2c
