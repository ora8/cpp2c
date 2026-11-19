// Fehlertyp und Quelltextpositionen.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cpp2c {

/// Position im Quelltext (1-basiert, Spalte in Zeichen). `file` ist der Index
/// der Datei im `SourceManager` (0 = Hauptdatei).
// Feld	Bedeutung
// line	Zeile, ab 1 gezählt (wie im Editor)
// col	Spalte, ab 1 gezählt, in Zeichen, nicht in Bytes
// file	Nummer der Datei im SourceManager: 0 ist die Hauptdatei, 1, 2 … sind Dateien aus #include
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
    CompileError(const CompileError&) = default;
    CompileError& operator=(const CompileError&) = default;
    ~CompileError() override = default;

    const std::string& msg() const { return msg_; }
    Span span() const { return span_; }

    /// Legt fest, aus welcher Datei der Fehler stammt (bei eingebundenen Dateien).
    void set_origin(std::string path, std::string text) { origin_ = Origin{std::move(path), std::move(text)}; }

    /// Darstellung mit Quelltextzeile und Markierung. `src`/`file` beschreiben
    /// die Hauptdatei; stammt der Fehler aus einer eingebundenen Datei, wird
    /// stattdessen diese gezeigt.
    virtual std::string render(const std::string& src, const std::string& file) const;

private:
    struct Origin {
        std::string path, text;
    };
    std::string msg_;
    Span span_;
    std::optional<Origin> origin_;
};

[[noreturn]] inline void fail(std::string msg, Span span) { throw CompileError(std::move(msg), span); }

/// Mehrere Fehler auf einmal. Verhält sich nach aussen wie der erste (`msg()`,
/// `span()`), `all()` liefert alle in der Reihenfolge des Quelltexts.
class CompileErrors : public CompileError {
public:
    explicit CompileErrors(std::vector<CompileError> list) : CompileError(list.at(0)), list_(std::move(list)) {}

    const std::vector<CompileError>& all() const { return list_; }
    std::vector<CompileError>& all() { return list_; }

    /// Alle Fehler nacheinander, bei mehreren mit Zusammenfassung am Schluss.
    std::string render(const std::string& src, const std::string& file) const override;

private:
    std::vector<CompileError> list_;
};

/// Sammelt Fehler einer Phase, statt beim ersten abzubrechen.
class Diagnostics {
public:
    /// Höchstzahl gemeldeter Fehler; danach bricht die Phase ab.
    static constexpr size_t kLimit = 50;

    /// Signal „Höchstzahl erreicht“. Bewusst kein `CompileError`, damit es durch
    /// alle `catch (const CompileError&)` hindurch bis zur Phase gelangt.
    struct LimitReached {};
    /// Signal „weitermachen ist sinnlos“, z. B. bei Endlosrekursion der Instanziierung.
    struct Fatal {};

    /// Merkt sich den Fehler (gleiche Meldung an gleicher Stelle nur einmal).
    /// Wirft `LimitReached`, wenn die Höchstzahl erreicht ist.
    void add(const CompileError& e);

    bool empty() const { return list_.empty(); }
    size_t size() const { return list_.size(); }

    /// Wirft `CompileErrors` mit allen gesammelten Fehlern, falls es welche gibt.
    void raise_if_any() const;

private:
    std::vector<CompileError> list_;
    bool limit_ = false;
};

}  // namespace cpp2c
