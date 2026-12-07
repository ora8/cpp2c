// Error type and source positions.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cpp2c {

/// Position in the source (1-based, column in characters). `file` is the index
/// of the file in the `SourceManager` (0 = main file).
// Field	Meaning
// line	line, counted from 1 (as in the editor)
// col	column, counted from 1, in characters, not in bytes
// file	number of the file in the SourceManager: 0 is the main file, 1, 2 … are files from #include
struct Span {
    int line = 0;
    int col = 0;
    int file = 0;
    bool operator==(const Span&) const = default;
};

/// Error from any compiler phase.
class CompileError : public std::runtime_error {
public:
    CompileError(std::string msg, Span span) : std::runtime_error(msg), msg_(std::move(msg)), span_(span) {}
    CompileError(const CompileError&) = default;
    CompileError& operator=(const CompileError&) = default;
    ~CompileError() override = default;

    const std::string& msg() const { return msg_; }
    Span span() const { return span_; }

    /// Sets which file the error comes from (for included files).
    void set_origin(std::string path, std::string text) { origin_ = Origin{std::move(path), std::move(text)}; }

    /// Rendering with source line and marker. `src`/`file` describe
    /// the main file; if the error comes from an included file,
    /// that one is shown instead.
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

/// Several errors at once. Behaves to the outside like the first one (`msg()`,
/// `span()`), `all()` returns all of them in source order.
class CompileErrors : public CompileError {
public:
    explicit CompileErrors(std::vector<CompileError> list) : CompileError(list.at(0)), list_(std::move(list)) {}

    /// const and non-const in one: deducing `this` passes on the constness of the object.
    auto& all(this auto& self) { return self.list_; }

    /// All errors one after another, with a summary at the end if there are several.
    std::string render(const std::string& src, const std::string& file) const override;

private:
    std::vector<CompileError> list_;
};

/// Collects the errors of a phase instead of aborting at the first one.
class Diagnostics {
public:
    /// Maximum number of reported errors; after that the phase aborts.
    static constexpr size_t kLimit = 50;

    /// Signal "maximum reached". Deliberately not a `CompileError`, so that it passes
    /// through all `catch (const CompileError&)` up to the phase.
    struct LimitReached {};
    /// Signal "continuing is pointless", e.g. on endless recursion during instantiation.
    struct Fatal {};

    /// Records the error (the same message at the same position only once).
    /// Throws `LimitReached` when the maximum is reached.
    void add(const CompileError& e);

    bool empty() const { return list_.empty(); }
    size_t size() const { return list_.size(); }

    /// Throws `CompileErrors` with all collected errors, if there are any.
    void raise_if_any() const;

private:
    std::vector<CompileError> list_;
    bool limit_ = false;
};

}  // namespace cpp2c
