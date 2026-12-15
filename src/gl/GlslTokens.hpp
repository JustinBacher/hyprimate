#pragma once

#include <cstddef>
#include <string_view>

namespace hyprimate::gl {

    constexpr bool is_digit(char c) noexcept {
        return c >= '0' && c <= '9';
    }
    constexpr bool is_letter(char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }
    constexpr bool is_word_char(char c) noexcept {
        return is_letter(c) || is_digit(c);
    }
    constexpr bool is_newline_char(char c) noexcept {
        return c == '\r' || c == '\n';
    }

    inline bool is_identifier(std::string_view token) noexcept {
        if (token.empty() || !is_letter(token.front())) return false;
        for (char c : token)
            if (!is_word_char(c)) return false;
        return true;
    }

    // Length of a line splice ("\\\n" or "\\\r\n") at the start of s, or 0.
    constexpr std::size_t splice_length(std::string_view s) noexcept {
        if (s.size() >= 2 && s[0] == '\\' && s[1] == '\n') return 2;
        if (s.size() >= 3 && s[0] == '\\' && s[1] == '\r' && s[2] == '\n') return 3;
        return 0;
    }

    // Compares token text with a literal, ignoring line splices in the token.
    inline bool token_equals(std::string_view token, std::string_view literal) noexcept {
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < token.size()) {
            if (const auto n = splice_length(token.substr(i)); n) {
                i += n;
                continue;
            }
            if (j >= literal.size() || token[i] != literal[j]) return false;
            ++i;
            ++j;
        }
        return j == literal.size();
    }

    struct Token {
        std::string_view text{};
        unsigned line = 1;
        bool line_start = false;
        bool empty() const noexcept {
            return text.empty();
        }
        bool equals(std::string_view literal) const noexcept {
            return token_equals(text, literal);
        }
    };

    // Allocation-free GLSL scanner shared by shader-package validation, GLES
    // profile checks, and portable compute kernels. Tokens are views into the
    // source. Whitespace and comments are skipped; CR, LF, and CRLF each count
    // as one logical line. Line splices are only joined or skipped when the
    // caller opts in, so strict callers still see backslashes as tokens and can
    // diagnose them. A splice inside a comment is recorded (not fatal here) so
    // strict callers can reject it; an unterminated block comment is fatal.
    class Lexer {
      public:
        struct Options {
            bool join_splices_in_tokens = false;
            bool skip_splices_between_tokens = false;
        };
        enum class Error { None, UnterminatedComment };

        Lexer() = default;
        explicit Lexer(std::string_view source) : Lexer(source, Options{}) {
        }
        Lexer(std::string_view source, Options options) : source_(source), options_(options) {
        }

        Token next() {
            if (error_ != Error::None) return {};
            while (!source_.empty()) {
                if (options_.skip_splices_between_tokens) {
                    if (const auto n = splice_length(source_); n) {
                        source_.remove_prefix(n);
                        ++line_;
                        continue;
                    }
                }
                const char c = source_.front();
                if (c == ' ' || c == '\t' || c == '\v' || c == '\f') {
                    source_.remove_prefix(1);
                    continue;
                }
                if (is_newline_char(c)) {
                    consume_logical_newline();
                    continue;
                }
                if (source_.starts_with("//")) {
                    const unsigned start_line = line_;
                    const auto end = source_.find_first_of("\r\n");
                    const auto comment =
                        end == std::string_view::npos ? source_ : source_.substr(0, end);
                    if (!comment.empty() && comment.back() == '\\')
                        record_comment_splice(start_line);
                    source_.remove_prefix(end == std::string_view::npos ? source_.size() : end);
                    continue;
                }
                if (source_.starts_with("/*")) {
                    const unsigned start_line = line_;
                    const unsigned splice_before = comment_splice_line_;
                    source_.remove_prefix(2);
                    bool closed = false;
                    while (!source_.empty()) {
                        if (source_.starts_with("*/")) {
                            source_.remove_prefix(2);
                            closed = true;
                            break;
                        }
                        if (comment_splice_at(source_)) record_comment_splice(line_);
                        if (is_newline_char(source_.front()))
                            consume_logical_newline();
                        else
                            source_.remove_prefix(1);
                    }
                    if (!closed) {
                        comment_splice_line_ = splice_before;
                        error_ = Error::UnterminatedComment;
                        error_line_ = start_line;
                        source_ = {};
                        return {};
                    }
                    continue;
                }
                break;
            }
            if (source_.empty()) return {};
            const unsigned token_line = line_;
            const bool token_line_start = line_start_;
            std::size_t length = 1;
            unsigned extra_lines = 0;
            if (is_word_char(source_.front())) {
                length = 1;
                while (length < source_.size()) {
                    if (options_.join_splices_in_tokens) {
                        if (const auto n = splice_length(source_.substr(length)); n) {
                            ++extra_lines;
                            length += n;
                            continue;
                        }
                    }
                    if (!is_word_char(source_[length])) break;
                    ++length;
                }
            }
            const auto text = source_.substr(0, length);
            source_.remove_prefix(length);
            line_ += extra_lines;
            line_start_ = false;
            return Token{text, token_line, token_line_start};
        }

        // Returns the rest of the current line and advances past its newline.
        std::string_view consume_line() {
            if (error_ != Error::None || source_.empty()) return {};
            const auto end = source_.find_first_of("\r\n");
            if (end == std::string_view::npos) {
                const auto text = source_;
                source_ = {};
                return text;
            }
            const auto text = source_.substr(0, end);
            source_.remove_prefix(end);
            consume_logical_newline();
            return text;
        }

        bool valid() const noexcept {
            return error_ == Error::None;
        }
        Error error() const noexcept {
            return error_;
        }
        unsigned error_line() const noexcept {
            return error_line_;
        }
        // Description of error_; empty when valid().
        constexpr std::string_view error_text() const noexcept {
            switch (error_) {
                case Error::None:
                    return {};
                case Error::UnterminatedComment:
                    return "unterminated comment";
            }
            return {};
        }
        bool has_comment_splice() const noexcept {
            return comment_splice_line_ != 0;
        }
        unsigned comment_splice_line() const noexcept {
            return comment_splice_line_;
        }
        unsigned line() const noexcept {
            return line_;
        }
        std::string_view remaining() const noexcept {
            return source_;
        }

      private:
        static std::size_t logical_newline_length(std::string_view s) noexcept {
            if (s.size() >= 2 && is_newline_char(s[1]) && s[1] != s[0]) return 2;
            return 1;
        }
        static bool comment_splice_at(std::string_view s) noexcept {
            return s.size() >= 2 && s[0] == '\\' && is_newline_char(s[1]);
        }
        void consume_logical_newline() {
            source_.remove_prefix(logical_newline_length(source_));
            ++line_;
            line_start_ = true;
        }
        void record_comment_splice(unsigned at) noexcept {
            if (comment_splice_line_ == 0) comment_splice_line_ = at;
        }

        std::string_view source_{};
        Options options_{};
        unsigned line_ = 1;
        bool line_start_ = true;
        Error error_ = Error::None;
        unsigned error_line_ = 1;
        unsigned comment_splice_line_ = 0;
    };

}  // namespace hyprimate::gl
