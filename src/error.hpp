// Fehlertyp und Quelltextpositionen.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>

namespace cpp2c {

/// Position im Quelltext (1-basiert, Spalte in Zeichen). `file` ist der Index
/// der Datei im `SourceManager` (0 = Hauptdatei).
struct Span {
    int line = 0;
    int col = 0;
    int file = 0;
    bool operator==(const Span&) const = default;
};

/// Fehler aus einer beliebigen Compilerphase.
class CompileError : public std::runtime_error {
public:
    CompileError(std::string msg, Span span) : std::runtime_error(msg), msg_(std::move(msg)), span_(span) {}

    const std::string& msg() const { return msg_; }
    Span span() const { return span_; }

    /// Legt fest, aus welcher Datei der Fehler stammt (bei eingebundenen Dateien).
    void set_origin(std::string path, std::string text) { origin_ = Origin{std::move(path), std::move(text)}; }

    /// Darstellung mit Quelltextzeile und Markierung. `src`/`file` beschreiben
    /// die Hauptdatei; stammt der Fehler aus einer eingebundenen Datei, wird
    /// stattdessen diese gezeigt.
    std::string render(const std::string& src, const std::string& file) const;

private:
    struct Origin {
        std::string path, text;
    };
    std::string msg_;
    Span span_;
    std::optional<Origin> origin_;
};

[[noreturn]] inline void fail(std::string msg, Span span) { throw CompileError(std::move(msg), span); }

}  // namespace cpp2c
