// Fehlertyp und Quelltextpositionen.
#pragma once

#include <stdexcept>
#include <string>

namespace cpp2c {

/// Position im Quelltext (1-basiert, Spalte in Zeichen).
struct Span {
    int line = 0;
    int col = 0;
    bool operator==(const Span&) const = default;
};

/// Fehler aus einer beliebigen Compilerphase.
class CompileError : public std::runtime_error {
public:
    CompileError(std::string msg, Span span)
        : std::runtime_error(msg), msg_(std::move(msg)), span_(span) {}

    const std::string& msg() const { return msg_; }
    Span span() const { return span_; }

    /// Darstellung im Stil von rustc/gcc mit Quelltextzeile und Markierung.
    std::string render(const std::string& src, const std::string& file) const;

private:
    std::string msg_;
    Span span_;
};

[[noreturn]] inline void fail(std::string msg, Span span) {
    throw CompileError(std::move(msg), span);
}

}  // namespace cpp2c
