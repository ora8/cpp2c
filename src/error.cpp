#include "error.hpp"

#include <algorithm>
#include <format>
#include <tuple>

namespace cpp2c {

std::string CompileError::render(const std::string& main_src, const std::string& main_file) const {
    const std::string& src = origin_ ? origin_->text : main_src;
    const std::string& file = origin_ ? origin_->path : main_file;
    // find the line
    std::string line_text;
    int line = 1;
    size_t start = 0;
    for (size_t i = 0; i <= src.size(); ++i) {
        if (i == src.size() || src[i] == '\n') {
            if (line == span_.line) {
                line_text = src.substr(start, i - start);
                break;
            }
            ++line;
            start = i + 1;
        }
    }
    // marker: as many characters (not bytes) as up to the column
    std::string marker;
    int chars = 0;
    for (unsigned char c : line_text) {
        if (chars >= span_.col - 1) break;
        if ((c & 0xC0) == 0x80) continue;  // UTF-8 continuation byte
        marker += (c == '\t') ? '\t' : ' ';
        ++chars;
    }
    std::string num = std::to_string(span_.line);
    std::string pad(num.size(), ' ');
    return std::format(
        "error: {0}\n"
        "{1}--> {2}:{3}:{4}\n"
        "{1} |\n"
        "{5} | {6}\n"
        "{1} | {7}^\n",
        msg_, pad, file, span_.line, span_.col, num, line_text, marker);
}

std::string CompileErrors::render(const std::string& main_src, const std::string& main_file) const {
    std::string out;
    for (size_t i = 0; i < list_.size(); ++i) {
        if (i) out += "\n";
        out += list_[i].render(main_src, main_file);
    }
    if (list_.size() > 1) out += std::format("\n{} errors found.\n", list_.size());
    return out;
}

void Diagnostics::add(const CompileError& e) {
    if (limit_) throw LimitReached{};
    if (std::ranges::any_of(
            list_, [&](const CompileError& x) { return x.span() == e.span() && x.msg() == e.msg(); }))
        return;
    list_.push_back(e);
    if (list_.size() >= kLimit) {
        limit_ = true;
        throw LimitReached{};
    }
}

void Diagnostics::raise_if_any() const {
    if (list_.empty()) return;
    // in source order (main file first, then included files)
    std::vector<CompileError> all = list_;
    std::ranges::stable_sort(all, {}, [](const CompileError& e) {
        Span s = e.span();
        return std::tuple(s.file, s.line, s.col);
    });
    if (limit_) all.emplace_back("too many errors, translation aborted", all.back().span());
    if (all.size() == 1) throw all.front();
    throw CompileErrors(std::move(all));
}

}  // namespace cpp2c
