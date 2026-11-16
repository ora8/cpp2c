#include "error.hpp"

#include <sstream>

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

}  // namespace cpp2c
