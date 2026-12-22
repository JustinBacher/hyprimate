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
        for (const char c : token)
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
        Lexer(std::string_view source, Options options) : m_source(source), m_options(options) {
        }

        Token next() {
            if (m_error != Error::None) return {};
            while (!m_source.empty()) {
                if (m_options.skip_splices_between_tokens) {
                    if (const auto n = splice_length(m_source); n) {
                        m_source.remove_prefix(n);
                        ++m_line_value2;
                        continue;
                    }
                }
                const char c = m_source.front();
                if (c == ' ' || c == '\t' || c == '\v' || c == '\f') {
                    m_source.remove_prefix(1);
                    continue;
                }
                if (is_newline_char(c)) {
                    consume_logical_newline();
                    continue;
                }
                if (m_source.starts_with("//")) {
                    const unsigned startLine = m_line_value2;
                    const auto end = m_source.find_first_of("\r\n");
                    const auto comment =
                        end == std::string_view::npos ? m_source : m_source.substr(0, end);
                    if (!comment.empty() && comment.back() == '\\')
                        record_comment_splice(startLine);
                    m_source.remove_prefix(end == std::string_view::npos ? m_source.size() : end);
                    continue;
                }
                if (m_source.starts_with("/*")) {
                    const unsigned startLine = m_line_value2;
                    const unsigned spliceBefore = m_comment_splice_line;
                    m_source.remove_prefix(2);
                    bool closed = false;
                    while (!m_source.empty()) {
                        if (m_source.starts_with("*/")) {
                            m_source.remove_prefix(2);
                            closed = true;
                            break;
                        }
                        if (comment_splice_at(m_source)) record_comment_splice(m_line_value2);
                        if (is_newline_char(m_source.front()))
                            consume_logical_newline();
                        else
                            m_source.remove_prefix(1);
                    }
                    if (!closed) {
                        m_comment_splice_line = spliceBefore;
                        m_error = Error::UnterminatedComment;
                        m_error_line = startLine;
                        m_source = {};
                        return {};
                    }
                    continue;
                }
                break;
            }
            if (m_source.empty()) return {};
            const unsigned tokenLine = m_line_value2;
            const bool tokenLineStart = m_line_start;
            std::size_t length = 1;
            unsigned extra_lines = 0;
            if (is_word_char(m_source.front())) {
                length = 1;
                while (length < m_source.size()) {
                    if (m_options.join_splices_in_tokens) {
                        if (const auto n = splice_length(m_source.substr(length)); n) {
                            ++extra_lines;
                            length += n;
                            continue;
                        }
                    }
                    if (!is_word_char(m_source[length])) break;
                    ++length;
                }
            }
            const auto text = m_source.substr(0, length);
            m_source.remove_prefix(length);
            m_line_value2 += extra_lines;
            m_line_start = false;
            return Token{text, tokenLine, tokenLineStart};
        }

        // Returns the rest of the current line and advances past its newline.
        std::string_view consume_line() {
            if (m_error != Error::None || m_source.empty()) return {};
            const auto end = m_source.find_first_of("\r\n");
            if (end == std::string_view::npos) {
                const auto text = m_source;
                m_source = {};
                return text;
            }
            const auto text = m_source.substr(0, end);
            m_source.remove_prefix(end);
            consume_logical_newline();
            return text;
        }

        bool valid() const noexcept {
            return m_error == Error::None;
        }
        Error error() const noexcept {
            return m_error;
        }
        unsigned error_line() const noexcept {
            return m_error_line;
        }
        // Description of m_error; empty when valid().
        constexpr std::string_view error_text() const noexcept {
            switch (m_error) {
                case Error::None:
                    return {};
                case Error::UnterminatedComment:
                    return "unterminated comment";
            }
            return {};
        }
        bool has_comment_splice() const noexcept {
            return m_comment_splice_line != 0;
        }
        unsigned comment_splice_line() const noexcept {
            return m_comment_splice_line;
        }
        unsigned line() const noexcept {
            return m_line_value2;
        }
        std::string_view remaining() const noexcept {
            return m_source;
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
            m_source.remove_prefix(logical_newline_length(m_source));
            ++m_line_value2;
            m_line_start = true;
        }
        void record_comment_splice(unsigned at) noexcept {
            if (m_comment_splice_line == 0) m_comment_splice_line = at;
        }

        std::string_view m_source{};
        Options m_options{};
        unsigned m_line_value2 = 1;
        bool m_line_start = true;
        Error m_error = Error::None;
        unsigned m_error_line = 1;
        unsigned m_comment_splice_line = 0;
    };

}  // namespace hyprimate::gl
