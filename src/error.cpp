#include "error.hpp"

#include <algorithm>
#include <sstream>
#include <tuple>

namespace cpp2c {

std::string CompileError::render(const std::string& main_src, const std::string& main_file) const {
    const std::string& src = origin_ ? origin_->text : main_src;
    const std::string& file = origin_ ? origin_->path : main_file;
    // Zeile heraussuchen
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
    // Markierung: so viele Zeichen (nicht Bytes) wie bis zur Spalte
    std::string marker;
    int chars = 0;
    for (unsigned char c : line_text) {
        if (chars >= span_.col - 1) break;
        if ((c & 0xC0) == 0x80) continue;  // UTF-8-Folgebyte
        marker += (c == '\t') ? '\t' : ' ';
        ++chars;
    }
    std::string num = std::to_string(span_.line);
    std::string pad(num.size(), ' ');
    std::ostringstream os;
    os << "fehler: " << msg_ << "\n"
       << pad << "--> " << file << ":" << span_.line << ":" << span_.col << "\n"
       << pad << " |\n"
       << num << " | " << line_text << "\n"
       << pad << " | " << marker << "^\n";
    return os.str();
}

std::string CompileErrors::render(const std::string& main_src, const std::string& main_file) const {
    std::string out;
    for (size_t i = 0; i < list_.size(); ++i) {
        if (i) out += "\n";
        out += list_[i].render(main_src, main_file);
    }
    if (list_.size() > 1) out += "\n" + std::to_string(list_.size()) + " Fehler gefunden.\n";
    return out;
}

void Diagnostics::add(const CompileError& e) {
    if (limit_) throw LimitReached{};
    for (const auto& x : list_)
        if (x.span() == e.span() && x.msg() == e.msg()) return;
    list_.push_back(e);
    if (list_.size() >= kLimit) {
        limit_ = true;
        throw LimitReached{};
    }
}

void Diagnostics::raise_if_any() const {
    if (list_.empty()) return;
    // In Quelltext-Reihenfolge (Hauptdatei zuerst, dann eingebundene Dateien)
    std::vector<CompileError> all = list_;
    std::stable_sort(all.begin(), all.end(), [](const CompileError& a, const CompileError& b) {
        auto key = [](const Span& s) { return std::tuple(s.file, s.line, s.col); };
        return key(a.span()) < key(b.span());
    });
    if (limit_) all.emplace_back("zu viele Fehler, Übersetzung abgebrochen", all.back().span());
    if (all.size() == 1) throw all.front();
    throw CompileErrors(std::move(all));
}

}  // namespace cpp2c
