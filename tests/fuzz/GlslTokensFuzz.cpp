// libFuzzer harness for the GLSL lexer (src/gl/GlslTokens.hpp).
//
// The fuzz bytes are lexed verbatim by the real hyprimate::gl::Lexer in
// every combination of its two splice options (joining splices inside
// tokens and skipping splices between tokens), plus a token/line mixing
// pass and direct helper-API checks. The harness requires the observable
// safety invariants of the documented contract: every token is a
// non-empty view inside the source range, token ranges and lines are
// monotonic and non-overlapping, lexer progress (remaining input and
// line counter) never goes backwards, token_equals matches the
// de-spliced token text exactly, and error state is self-consistent.
// Both clean termination and the unterminated-comment error are fine.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "gl/GlslTokens.hpp"

namespace {
    namespace gl = hyprimate::gl;

    constexpr std::size_t K_MAX_INPUT_BYTES = 16384;

    [[noreturn]] void invariant_failed() {
        std::abort();
    }
    void require(bool condition) {
        if (!condition) invariant_failed();
    }

    // Offset of a view into the owned source, or abort if it escapes.
    std::size_t offset_of(std::string_view source, std::string_view view) {
        // consume_line() resets the remainder to an empty sentinel at EOF.
        if (view.empty() && !view.data()) return source.size();
        const auto base = reinterpret_cast<std::uintptr_t>(source.data());
        const auto address = reinterpret_cast<std::uintptr_t>(view.data());
        require(address >= base);
        const auto offset = address - base;
        require(offset <= source.size());
        require(view.size() <= source.size() - offset);
        return offset;
    }

    std::string desplice(std::string_view token) {
        std::string out;
        out.reserve(token.size());
        for (std::size_t i = 0; i < token.size();) {
            if (const std::size_t n = gl::splice_length(token.substr(i)); n) {
                i += n;
                continue;
            }
            out += token[i++];
        }
        return out;
    }

    // Token-range monotonicity plus the splice-aware text helpers.
    std::size_t check_token(
        std::string_view source, const gl::Token &token, std::size_t previous_end) {
        require(!token.empty());
        const std::size_t begin = offset_of(source, token.text);
        const std::size_t end = begin + token.text.size();
        require(begin >= previous_end);
        require(end <= source.size());
        const auto literal = desplice(token.text);
        require(gl::token_equals(token.text, literal));
        require(token.equals(literal));
        (void)gl::is_identifier(literal);
        for (std::size_t i = 0; i < token.text.size(); ++i) {
            const std::size_t n = gl::splice_length(token.text.substr(i));
            if (n) {
                require(token.text[i] == '\\');
                require(n <= token.text.size() - i);
            }
            const char c = token.text[i];
            require(gl::is_word_char(c) == (gl::is_letter(c) || gl::is_digit(c)));
            require(gl::is_newline_char(c) == (c == '\r' || c == '\n'));
        }
        return end;
    }

    void check_lexer_state(std::string_view source, const gl::Lexer &lexer) {
        require(lexer.line() >= 1);
        if (lexer.has_comment_splice()) {
            require(lexer.comment_splice_line() >= 1);
            require(lexer.comment_splice_line() <= lexer.line());
        }
        if (lexer.error() != gl::Lexer::Error::None) {
            require(!lexer.valid());
            require(!lexer.error_text().empty());
            require(lexer.error_line() >= 1);
            require(lexer.error_line() <= lexer.line());
        } else {
            require(lexer.valid());
            require(lexer.error_text().empty());
            require(offset_of(source, lexer.remaining()) <= source.size());
        }
    }

    void run_lexer(std::string_view source, gl::Lexer::Options options) {
        gl::Lexer lexer(source, options);
        std::size_t previous_end = 0;
        unsigned previous_line = 1;
        const std::size_t budget = source.size() + 2;
        bool terminated = false;
        for (std::size_t step = 0; step < budget; ++step) {
            const gl::Token token = lexer.next();
            check_lexer_state(source, lexer);
            if (token.empty()) {
                terminated = true;
                break;
            }
            require(token.line >= 1);
            require(token.line >= previous_line);
            previous_line = token.line;
            previous_end = check_token(source, token, previous_end);
            require(offset_of(source, lexer.remaining()) >= previous_end);
        }
        require(terminated);  // Monotonic progress must end the lexing.
        if (lexer.error() != gl::Lexer::Error::None) {
            require(lexer.next().empty());  // Errors stay latched.
        } else {
            require(lexer.remaining().empty());
        }
    }

    // Interleave next() with consume_line(), as directive handling does,
    // and require a single monotonic sweep over the source.
    void run_mixed(std::string_view source, gl::Lexer::Options options) {
        gl::Lexer lexer(source, options);
        std::size_t previous_end = 0;
        unsigned previous_line = 1;
        const std::size_t budget = source.size() + 2;
        bool terminated = false;
        for (std::size_t step = 0; step < budget; ++step) {
            check_lexer_state(source, lexer);
            const gl::Token token = lexer.next();
            if (token.empty()) {
                terminated = true;
                break;
            }
            require(token.line >= previous_line);
            previous_line = token.line;
            previous_end = check_token(source, token, previous_end);
            const std::string_view rest = lexer.consume_line();
            if (!rest.empty()) {
                const std::size_t begin = offset_of(source, rest);
                require(begin >= previous_end);
                require(begin + rest.size() <= source.size());
                previous_end = begin + rest.size();
            }
            require(lexer.line() >= previous_line);
            previous_line = lexer.line();
        }
        require(terminated);
    }

    void run_line_sweep(std::string_view source) {
        gl::Lexer lexer(source);
        std::size_t previous_end = 0;
        unsigned previous_line = 1;
        const std::size_t budget = source.size() + 2;
        std::size_t steps = 0;
        while (!lexer.remaining().empty()) {
            require(steps++ < budget);
            const std::string_view line = lexer.consume_line();
            if (!line.empty()) {
                const std::size_t begin = offset_of(source, line);
                require(begin >= previous_end);
                require(begin + line.size() <= source.size());
                previous_end = begin + line.size();
            }
            require(lexer.line() >= previous_line);
            previous_line = lexer.line();
        }
        require(lexer.valid());
    }

    // Direct helper contracts over every byte and splice position.
    void run_helpers(std::string_view source) {
        require(gl::Token{}.empty());
        require(gl::token_equals({}, {}));
        require(!gl::token_equals({}, "x"));
        require(!gl::token_equals("x", {}));
        for (std::size_t i = 0; i < source.size(); ++i) {
            const char c = source[i];
            require(gl::is_word_char(c) == (gl::is_letter(c) || gl::is_digit(c)));
            require(gl::is_newline_char(c) == (c == '\r' || c == '\n'));
            require(gl::is_identifier(source.substr(i, 1)) == gl::is_letter(c));
            const std::string_view rest = source.substr(i);
            const std::size_t n = gl::splice_length(rest);
            if (i + 1 < source.size() && source[i] == '\\' && source[i + 1] == '\n')
                require(n == 2);
            if (i + 2 < source.size() && source[i] == '\\' && source[i + 1] == '\r' &&
                source[i + 2] == '\n')
                require(n == 3);
            if (n) {
                require(source[i] == '\\');
                require(n == 2 || n == 3);
                require(n <= rest.size());
            }
        }
    }
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!data || size == 0 || size > K_MAX_INPUT_BYTES) return 0;
    const std::string source(reinterpret_cast<const char *>(data), size);
    const std::string_view view(source);
    // Both splice settings, each on and off: plain lexing sees splices as
    // token text, joining keeps them inside word tokens, and skipping
    // removes them between tokens.
    constexpr std::array kOptions{gl::Lexer::Options{false, false},
        gl::Lexer::Options{true, false},
        gl::Lexer::Options{false, true},
        gl::Lexer::Options{true, true}};
    for (const gl::Lexer::Options options : kOptions) {
        run_lexer(view, options);
        run_mixed(view, options);
    }
    run_line_sweep(view);
    run_helpers(view);
    return 0;
}
