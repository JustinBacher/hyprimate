#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_set>
#include <utility>
#include <variant>

#include <GLES3/gl3.h>

#include "compute/Gles2Compute.hpp"
#include "gl/Gles2Capabilities.hpp"
#include "gl/GlslTokens.hpp"
#include "shader/Gles2SidecarLoader.hpp"

namespace hyprimate::compute {
    namespace {
        // ---- fixed-point RGBA8 codec (host side) -------------------------------------
        // One texel stores one scalar: |s| < 2^23 as little-endian digits in R, G, B
        // and the sign in A (0 = non-negative, 1 = negative). A = 3 marks the
        // executor's clear sentinel for texels the kernel discarded.

        [[nodiscard]] bool fixed_from_float(float value, long long &scaled) noexcept {
            const double exact = static_cast<double>(value) * kGles2FixedScale;
            if (!std::isfinite(exact) || exact != std::floor(exact) ||
                std::fabs(exact) >= kGles2FixedLimit)
                return false;
            scaled = static_cast<long long>(exact);
            return true;
        }

        void fixed_to_bytes(long long scaled, std::byte *texel) noexcept {
            const auto magnitude = scaled < 0 ? -scaled : scaled;
            texel[0] = static_cast<std::byte>(magnitude & 0xff);
            texel[1] = static_cast<std::byte>((magnitude >> 8) & 0xff);
            texel[2] = static_cast<std::byte>((magnitude >> 16) & 0xff);
            texel[3] = static_cast<std::byte>(scaled < 0 ? 1 : 0);
        }

        [[nodiscard]] bool fixed_from_texel(const std::byte *texel, long long &scaled) noexcept {
            const auto byte_at = [&](unsigned index) {
                return static_cast<unsigned>(std::to_integer<std::uint8_t>(texel[index]));
            };
            const auto sign = byte_at(3);
            if (sign > 1) return false;
            const auto magnitude = static_cast<long long>(byte_at(0)) |
                                   (static_cast<long long>(byte_at(1)) << 8) |
                                   (static_cast<long long>(byte_at(2)) << 16);
            scaled = sign == 1 ? -magnitude : magnitude;
            return true;
        }

        [[nodiscard]] float fixed_to_float(long long scaled) noexcept {
            return static_cast<float>(static_cast<double>(scaled) / kGles2FixedScale);
        }

        // Texel offset of element `index`, lane `lane`, in a grid that is
        // `row_stride` bytes per row (layout.width * lanes * 4).
        [[nodiscard]] std::size_t texel_offset(
            unsigned index, unsigned lane, unsigned width, std::size_t row_stride) noexcept {
            const auto row = index / width;
            const auto column = lane * width + index % width;
            return row * row_stride + column * 4;
        }

        // floor(a / d) is exact in highp float for every a < 2^23 when d is 1;
        // for d >= 4 the quotient stays below 2^21, where the rounding error of
        // a / d is below 1/d; for d of 2 or 3 the quotient must stay small.
        [[nodiscard]] bool exact_divisor(unsigned divisor, std::uint64_t elements) noexcept {
            if (divisor == 1) return true;
            if (divisor >= 4) return elements <= static_cast<std::uint64_t>(kGles2FixedLimit);
            return elements / divisor < 65536;
        }

        [[nodiscard]] std::string zero_literal(Type type) {
            switch (type.lanes) {
                case 1:
                    return "0.0";
                case 2:
                    return "vec2(0.0)";
                case 3:
                    return "vec3(0.0)";
                default:
                    return "vec4(0.0)";
            }
        }

        [[nodiscard]] std::string float_literal(unsigned value) {
            return std::to_string(value) + ".0";
        }

        // ES 3.0-only spellings that ESSL 1.00 does not know. validate_kernel
        // already rejects most ES 3.0 surface (texture*, sampler types, gl_*,
        // image*, discard, layout, ...); this set covers the gaps that pass
        // kernel validation but have no ESSL 1.00 equivalent.
        // Fail-closed token sets. The float path declines every ES 3.0-only
        // spelling (unsigned integers have no ESSL 1.00 equivalent); the typed
        // uint path compiles its generated ESSL 300 es source through the
        // sidecar, so uint/uvec spellings and unsigned literal suffixes are
        // legal input, while signed integer vectors stay declined (ESSL 1.00
        // has none and the sidecar does not lower them).
        [[nodiscard]] bool declined_token(std::string_view token, bool unsigned_path) noexcept {
            if (!unsigned_path) {
                constexpr std::array words{"uint",
                    "uvec2",
                    "uvec3",
                    "uvec4",
                    "floatBitsToUint",
                    "uintBitsToFloat",
                    "intBitsToFloat",
                    "floatBitsToInt",
                    "uintBitsToInt",
                    "intBitsToUint",
                    "switch",
                    "do",
                    "flat",
                    "smooth",
                    "subroutine",
                    "precise"};
                return std::ranges::find(words, token) != words.end();
            }
            constexpr std::array words{"floatBitsToUint",
                "uintBitsToFloat",
                "intBitsToFloat",
                "floatBitsToInt",
                "uintBitsToInt",
                "intBitsToUint",
                "ivec2",
                "ivec3",
                "ivec4",
                "switch",
                "do",
                "flat",
                "smooth",
                "subroutine",
                "precise"};
            return std::ranges::find(words, token) != words.end();
        }

        [[nodiscard]] bool literal_with_suffix(std::string_view token) noexcept {
            if (token.size() < 2) return false;
            const char front = token.front();
            const char back = token.back();
            if ((back != 'u' && back != 'U' && back != 'f' && back != 'F') ||
                !(front == '.' || (front >= '0' && front <= '9')))
                return false;
            // ESSL 1.00 has no letter suffixes, so a trailing u/U/f/F on a decimal
            // or fractional constant is an ES 3.0-only literal. A trailing
            // hexadecimal digit of a 0x-prefixed constant is part of the value, not
            // a suffix (u/U on a hex constant is still an ES 3.0 unsigned literal).
            const bool hex =
                token.size() >= 3 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X');
            if (hex && (back == 'f' || back == 'F')) return false;
            for (std::size_t k = 0; k + 1 < token.size(); ++k) {
                const char c = token[k];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') ||
                        c == 'x' || c == 'X' || c == '.'))
                    return false;
            }
            return true;
        }

        [[nodiscard]] bool swizzle_token(std::string_view token) noexcept {
            return !token.empty() && token.size() <= 4 &&
                   token.find_first_not_of("xyzw") == std::string_view::npos;
        }

        // ---- kernel body extraction --------------------------------------------------
        struct BodyRange {
            std::string_view text;
        };

        [[nodiscard]] Result<BodyRange> extract_kernel_body(const KernelDesc &desc) {
            enum class Stage { Scan, Signature, Body };
            auto stage = Stage::Scan;
            unsigned depth = 0, parentheses = 0;
            std::string_view previous{};
            std::size_t open = 0;
            gl::Lexer lex(desc.source);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
                const auto s = tok.text;
                if (stage == Stage::Scan) {
                    if (s == "{")
                        ++depth;
                    else if (s == "}") {
                        if (depth) --depth;
                    } else if (!depth && previous == "void" && s == "kernel")
                        stage = Stage::Signature;
                } else if (stage == Stage::Signature) {
                    if (s == "(")
                        ++parentheses;
                    else if (s == ")")
                        --parentheses;
                    else if (s == "{" && !parentheses) {
                        open = static_cast<std::size_t>(tok.text.data() - desc.source.data()) + 1;
                        stage = Stage::Body;
                        depth = 1;
                    }
                } else {
                    if (s == "{")
                        ++depth;
                    else if (s == "}" && !--depth)
                        return BodyRange{std::string_view{desc.source}.substr(open,
                            static_cast<std::size_t>(tok.text.data() - desc.source.data()) - open)};
                }
                previous = s;
            }
            return std::unexpected("kernel body could not be extracted");
        }

        // Line number in the original source of the token at `offset`.
        [[nodiscard]] unsigned source_line(std::string_view source, std::size_t offset) noexcept {
            unsigned line = 1;
            for (std::size_t i = 0; i < offset && i < source.size(); ++i)
                if (source[i] == '\n') ++line;
            return line;
        }

        [[nodiscard]] Result<void> scan_kernel_body(const KernelDesc &desc,
            const BodyRange &body,
            const std::unordered_set<std::string> &allowed_helpers,
            bool unsigned_path = false) {
            auto fail = [&](unsigned line, std::string reason) -> Result<void> {
                return std::unexpected("kernel '" + desc.name + "': line " + std::to_string(line) +
                                       ": " + std::move(reason));
            };
            std::vector<std::pair<std::string_view, std::size_t>> tokens;
            gl::Lexer lex(body.text);
            for (auto tok = lex.next(); !tok.empty(); tok = lex.next())
                tokens.emplace_back(
                    tok.text, static_cast<std::size_t>(tok.text.data() - desc.source.data()));
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                const auto [token, offset] = tokens[i];
                const unsigned line = source_line(desc.source, offset);
                const auto next = i + 1 < tokens.size() ? tokens[i + 1].first : std::string_view{};
                if (declined_token(token, unsigned_path)) {
                    std::string reason;
                    if (token.starts_with("floatBitsTo") || token.starts_with("uintBitsTo") ||
                        token.starts_with("intBitsTo"))
                        reason = "'" + std::string(token) + "' is an ES 3.0 bit-cast builtin";
                    else if (token.starts_with("ivec"))
                        reason = "'" + std::string(token) +
                                 "' is a signed integer vector; the typed GLES 2.0 uint path "
                                 "declines signed integer vectors";
                    else if (token == "switch" || token == "do")
                        reason = "'" + std::string(token) + "' is not an ESSL 1.00 statement";
                    else if (token == "flat" || token == "smooth" || token == "subroutine" ||
                             token == "precise")
                        reason = "'" + std::string(token) + "' is not an ESSL 1.00 qualifier";
                    else if (unsigned_path)
                        reason = "'" + std::string(token) + "' has no typed uint equivalent";
                    else
                        reason = "'" + std::string(token) +
                                 "' has no ESSL 1.00 equivalent (unsigned integers are ES 3.0)";
                    return fail(line, std::move(reason));
                }
                if (!unsigned_path && literal_with_suffix(token)) {
                    const char back = token.back();
                    const std::string reason =
                        (back == 'u' || back == 'U')
                            ? "literal '" + std::string(token) +
                                  "' uses an unsigned suffix; ESSL 1.00 has no unsigned literals"
                            : "literal '" + std::string(token) +
                                  "' uses a float suffix; ESSL 1.00 wants a plain decimal constant";
                    return fail(line, reason);
                }
                if (token.starts_with("hc_") && !allowed_helpers.contains(std::string(token)))
                    return fail(line,
                        "reserved scaffolding name '" + std::string(token) + "' in kernel body");
                if (token == "id") {
                    bool acceptable =
                        next == "." || next == ")" || next == "," || next == ";" || next == "}";
                    if (next == ".")
                        acceptable = i + 2 < tokens.size() && swizzle_token(tokens[i + 2].first);
                    if (!acceptable)
                        return fail(line,
                            "'id' must be used bare or with an .x/.y/.z/.w swizzle in the "
                            "GLES 2.0 subset");
                }
            }
            return {};
        }

        // ---- generated ESSL 1.00 scaffolding -----------------------------------------
        [[nodiscard]] std::string input_helpers(const KernelDesc &desc) {
            std::string result;
            for (const auto &slot : desc.inputs) {
                const auto lanes = slot.type.lanes;
                const auto type = std::string(type_name(slot.type));
                result += "highp float hc_texel_" + slot.name +
                          "(highp float i, highp float lane) {\n"
                          "    highp float w = hc_w_" +
                          slot.name + ";\n    highp float h = hc_h_" + slot.name +
                          ";\n    highp float py = floor(i / w);\n"
                          "    highp float px = i - w * py;\n"
                          "    return hc_decode(texture2D(hc_tex_" +
                          slot.name + ", vec2((lane * w + px + 0.5) / (w * " +
                          float_literal(lanes) + "), (py + 0.5) / h)));\n}\n";
                result += "highp " + type + " hc_read_" + slot.name + "(highp float i) {\n";
                result += "    highp float n = hc_dm_" + slot.name + ".x * hc_dm_" + slot.name +
                          ".y * " + "hc_dm_" + slot.name + ".z;\n";
                result += "    if (i < 0.0 || i >= n) return " + zero_literal(slot.type) + ";\n";
                if (lanes == 1) {
                    result += "    return hc_texel_" + slot.name + "(i, 0.0);\n";
                } else {
                    result += "    return vec" + std::to_string(lanes) + "(";
                    for (unsigned lane = 0; lane < lanes; ++lane) {
                        if (lane) result += ", ";
                        result += "hc_texel_" + slot.name + "(i, " + float_literal(lane) + ")";
                    }
                    result += ");\n";
                }
                result += "}\n";
                result += "highp " + type + " hc_read_" + slot.name +
                          "(highp int i) { return hc_read_" + slot.name + "(float(i)); }\n";
                result += "highp " + type + " hc_read_" + slot.name + "(highp vec3 p) {\n";
                result += "    if (any(lessThan(p, vec3(0.0))) || any(greaterThanEqual(p, hc_dm_" +
                          slot.name + "))) return " + zero_literal(slot.type) + ";\n";
                result += "    return hc_read_" + slot.name + "(p.x + hc_dm_" + slot.name +
                          ".x * (p.y + hc_dm_" + slot.name + ".y * p.z));\n}\n";
            }
            return result;
        }

        [[nodiscard]] std::string pass_source(const KernelDesc &desc,
            const BodyRange &body,
            const std::vector<Layout> &output_layouts,
            std::size_t pass) {
            const auto &output = desc.outputs[pass];
            const auto &layout = output_layouts[pass];
            const auto lanes = output.type.lanes;
            std::string result = "// hyprimate GLES 2.0 compute lowering: kernel '" + desc.name +
                                 "', pass " + std::to_string(pass) + " of " +
                                 std::to_string(desc.outputs.size()) + " (output '" + output.name +
                                 "').\nprecision highp float;\nprecision highp int;\n" +
                                 "uniform vec3 hc_domain;\nuniform float hc_width;\n";
            for (const auto &slot : desc.inputs)
                result += "uniform sampler2D hc_tex_" + slot.name + ";\nuniform vec3 hc_dm_" +
                          slot.name + ";\nuniform float hc_w_" + slot.name +
                          ";\nuniform float hc_h_" + slot.name + ";\n";
            for (const auto &slot : desc.parameters)
                result += "uniform " + std::string(type_name(slot.type)) + " " + slot.name + ";\n";
            result +=
                "highp float hc_decode(highp vec4 t) {\n"
                "    highp float b0 = floor(t.r * 255.0 + 0.5);\n"
                "    highp float b1 = floor(t.g * 255.0 + 0.5);\n"
                "    highp float b2 = floor(t.b * 255.0 + 0.5);\n"
                "    highp float b3 = floor(t.a * 255.0 + 0.5);\n"
                "    highp float m = b0 + b1 * 256.0 + b2 * 65536.0;\n"
                "    return (b3 >= 0.5 ? -m : m) * 0.0000152587890625;\n"
                "}\n";
            result += input_helpers(desc);
            result +=
                "highp float hc_index(highp vec3 p) { return p.x + hc_domain.x * (p.y + "
                "hc_domain.y * p.z); }\n";
            result += "void kernel(highp vec3 id";
            for (const auto &slot : desc.outputs)
                result += ", inout " + std::string(type_name(slot.type)) + " " + slot.name;
            result += ") {\n";
            result += body.text;
            result += "}\nvoid main() {\n";
            result += "    highp float px = floor(gl_FragCoord.x);\n";
            result += "    highp float py = floor(gl_FragCoord.y);\n";
            result += "    highp float lane = floor(px / hc_width);\n";
            result += "    highp float ex = px - hc_width * lane;\n";
            result += "    highp float i = ex + hc_width * py;\n";
            result += "    if (i >= hc_domain.x * hc_domain.y * hc_domain.z) discard;\n";
            result += "    highp float yz = floor(i / hc_domain.x);\n";
            result += "    highp float ix = i - hc_domain.x * yz;\n";
            result += "    highp float iy = yz - hc_domain.y * floor(yz / hc_domain.y);\n";
            result += "    highp float iz = floor(yz / hc_domain.y);\n";
            result += "    highp vec3 hc_id = vec3(ix, iy, iz);\n";
            for (std::size_t n = 0; n < desc.outputs.size(); ++n)
                result += "    highp " + std::string(type_name(desc.outputs[n].type)) +
                          " hc_value" + std::to_string(n) + " = " +
                          zero_literal(desc.outputs[n].type) + ";\n";
            result += "    kernel(hc_id";
            for (std::size_t n = 0; n < desc.outputs.size(); ++n)
                result += ", hc_value" + std::to_string(n);
            result += ");\n";
            constexpr std::array components{"x", "y", "z", "w"};
            if (lanes == 1) {
                result += "    highp float s = hc_value" + std::to_string(pass) + ";\n";
            } else {
                result += "    highp float s;\n";
                for (unsigned lane = 0; lane < lanes; ++lane) {
                    result += lane == 0 ? "    if (lane < 0.5) "
                                        : (lane + 1 == lanes ? "    else "
                                                             : "    else if (lane < " +
                                                                   float_literal(lane + 1) + ") ");
                    result +=
                        "s = hc_value" + std::to_string(pass) + "." + components[lane] + ";\n";
                }
            }
            result += "    s = s * 65536.0;\n";
            result += "    if (s != floor(s) || abs(s) >= 8388608.0) discard;\n";
            result += "    highp float m = abs(s);\n";
            result += "    highp float d0 = m - 256.0 * floor(m / 256.0);\n";
            result += "    highp float d1 = floor(m / 256.0) - 256.0 * floor(m / 65536.0);\n";
            result += "    highp float d2 = floor(m / 65536.0);\n";
            result +=
                "    gl_FragColor = vec4(d0 / 255.0, d1 / 255.0, d2 / 255.0, "
                "(s < 0.0 ? 1.0 : 0.0) / 255.0);\n";
            result += "}\n";
            (void)layout;
            return result;
        }

        // ---- typed uint path: generated ESSL 300 es scaffolding -------------------------
        // The kernel body is authored for the ES 3.x path (ivec3 id, uint/uvec
        // values). The typed scaffolding generates ESSL 300 es that the sidecar
        // lowers to proven ESSL 1.00: plain texture() sampling, byte
        // reconstruction of each lane (R = bits 0-7 ... A = bits 24-31), and
        // uint assembly. Every value crosses the RGBA8 grid exactly, so there
        // is no sentinel and no range decline.

        [[nodiscard]] std::string uint_zero_literal(Type type) {
            if (type.lanes == 1) return "0u";
            return "uvec" + std::to_string(type.lanes) + "(0u)";
        }

        [[nodiscard]] std::string uint_input_helpers(const KernelDesc &desc) {
            std::string result;
            for (const auto &slot : desc.inputs) {
                const auto lanes = slot.type.lanes;
                const auto type = std::string(type_name(slot.type));
                result += "highp uint hc_texel_" + slot.name +
                          "(highp float i, highp float lane) {\n"
                          "    highp float w = hc_w_" +
                          slot.name + ";\n    highp float h = hc_h_" + slot.name +
                          ";\n    highp float py = floor(i / w);\n"
                          "    highp float px = i - w * py;\n"
                          "    highp vec4 t = texture(hc_tex_" +
                          slot.name + ", vec2((lane * w + px + 0.5) / (w * " +
                          float_literal(lanes) +
                          "), (py + 0.5) / h));\n"
                          "    return hc_u8(t.r) | (hc_u8(t.g) << 8u) | (hc_u8(t.b) << 16u) | "
                          "(hc_u8(t.a) << 24u);\n}\n";
                result += "highp " + type + " hc_read_" + slot.name + "(highp float i) {\n";
                result += "    highp float n = hc_dm_" + slot.name + ".x * hc_dm_" + slot.name +
                          ".y * " + "hc_dm_" + slot.name + ".z;\n";
                result +=
                    "    if (i < 0.0 || i >= n) return " + uint_zero_literal(slot.type) + ";\n";
                if (lanes == 1) {
                    result += "    return hc_texel_" + slot.name + "(i, 0.0);\n";
                } else {
                    result += "    return uvec" + std::to_string(lanes) + "(";
                    for (unsigned lane = 0; lane < lanes; ++lane) {
                        if (lane) result += ", ";
                        result += "hc_texel_" + slot.name + "(i, " + float_literal(lane) + ")";
                    }
                    result += ");\n";
                }
                result += "}\n";
                result += "highp " + type + " hc_read_" + slot.name +
                          "(highp int i) { return hc_read_" + slot.name + "(float(i)); }\n";
                result += "highp " + type + " hc_read_" + slot.name + "(highp vec3 p) {\n";
                result += "    if (any(lessThan(p, vec3(0.0))) || any(greaterThanEqual(p, hc_dm_" +
                          slot.name + "))) return " + uint_zero_literal(slot.type) + ";\n";
                result += "    return hc_read_" + slot.name + "(p.x + hc_dm_" + slot.name +
                          ".x * (p.y + hc_dm_" + slot.name + ".y * p.z));\n}\n";
            }
            return result;
        }

        [[nodiscard]] std::string typed_vertex_source() {
            return "#version 300 es\nin vec4 hc_position;\n"
                   "void main() { gl_Position = hc_position; }\n";
        }

        [[nodiscard]] std::string uint_pass_source(
            const KernelDesc &desc, const BodyRange &body, std::size_t pass) {
            const auto &output = desc.outputs[pass];
            const auto lanes = output.type.lanes;
            std::string result = "#version 300 es\n";
            result += "// hyprimate GLES 2.0 compute lowering (typed uint path): kernel '" +
                      desc.name + "', pass " + std::to_string(pass) + " of " +
                      std::to_string(desc.outputs.size()) + " (output '" + output.name +
                      "').\nprecision highp float;\nprecision highp int;\n"
                      "uniform vec3 hc_domain;\nuniform float hc_width;\n";
            for (const auto &slot : desc.inputs)
                result += "uniform sampler2D hc_tex_" + slot.name + ";\nuniform vec3 hc_dm_" +
                          slot.name + ";\nuniform float hc_w_" + slot.name +
                          ";\nuniform float hc_h_" + slot.name + ";\n";
            for (const auto &slot : desc.parameters)
                result += "uniform " + std::string(type_name(slot.type)) + " " + slot.name + ";\n";
            result +=
                "highp uint hc_u8(highp float t) {\n"
                "    return uint(floor(t * 255.0 + 0.5));\n}\n";
            result += uint_input_helpers(desc);
            result +=
                "highp float hc_index(highp vec3 p) { return p.x + hc_domain.x * (p.y + "
                "hc_domain.y * p.z); }\n";
            result += "void kernel(highp vec3 id";
            for (const auto &slot : desc.outputs)
                result += ", inout " + std::string(type_name(slot.type)) + " " + slot.name;
            result += ") {\n";
            result += body.text;
            result += "}\nout vec4 hc_out;\n";
            result += "void main() {\n";
            result += "    highp float px = floor(gl_FragCoord.x);\n";
            result += "    highp float py = floor(gl_FragCoord.y);\n";
            result += "    highp float lane = floor(px / hc_width);\n";
            result += "    highp float ex = px - hc_width * lane;\n";
            result += "    highp float i = ex + hc_width * py;\n";
            result += "    if (i >= hc_domain.x * hc_domain.y * hc_domain.z) discard;\n";
            result += "    highp float yz = floor(i / hc_domain.x);\n";
            result += "    highp float ix = i - hc_domain.x * yz;\n";
            result += "    highp float iy = yz - hc_domain.y * floor(yz / hc_domain.y);\n";
            result += "    highp float iz = floor(yz / hc_domain.y);\n";
            result += "    highp vec3 hc_id = vec3(ix, iy, iz);\n";
            for (std::size_t n = 0; n < desc.outputs.size(); ++n)
                result += "    highp " + std::string(type_name(desc.outputs[n].type)) +
                          " hc_value" + std::to_string(n) + " = " +
                          uint_zero_literal(desc.outputs[n].type) + ";\n";
            result += "    kernel(hc_id";
            for (std::size_t n = 0; n < desc.outputs.size(); ++n)
                result += ", hc_value" + std::to_string(n);
            result += ");\n";
            constexpr std::array components{"x", "y", "z", "w"};
            if (lanes == 1) {
                result += "    highp uint s = hc_value" + std::to_string(pass) + ";\n";
            } else {
                result += "    highp uint s;\n";
                for (unsigned lane = 0; lane < lanes; ++lane) {
                    result += lane == 0 ? "    if (lane < 0.5) "
                                        : (lane + 1 == lanes ? "    else "
                                                             : "    else if (lane < " +
                                                                   float_literal(lane + 1) + ") ");
                    result +=
                        "s = hc_value" + std::to_string(pass) + "." + components[lane] + ";\n";
                }
            }
            result +=
                "    hc_out = vec4(float(s & 255u) / 255.0, float((s >> 8u) & 255u) / 255.0, "
                "float((s >> 16u) & 255u) / 255.0, float(s >> 24u) / 255.0);\n";
            result += "}\n";
            return result;
        }

        // ---- program building ----------------------------------------------------------
        [[nodiscard]] Result<GLuint> compile_shader(GLenum kind, const std::string &source) {
            const GLuint shader = glCreateShader(kind);
            if (!shader) return std::unexpected("glCreateShader failed");
            const char *text = source.c_str();
            const GLint length = static_cast<GLint>(source.size());
            glShaderSource(shader, 1, &text, &length);
            glCompileShader(shader);
            GLint compiled = GL_FALSE;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_FALSE) {
                std::array<char, 2048> log{};
                glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr, log.data());
                glDeleteShader(shader);
                return std::unexpected(std::string("ESSL 1.00 compilation failed: ") + log.data());
            }
            return shader;
        }
    }  // namespace

    struct Gles2ComputeExecutor::State {
        struct Pass {
            GLuint program = 0;
            unsigned texel_width = 0, texel_height = 0;
            FieldDesc output;
            Layout layout;
            std::vector<GLint> parameter_locations;
            std::vector<unsigned> parameter_lanes;
        };
        std::vector<GLuint> input_textures;
        std::vector<GLuint> output_textures;
        std::vector<GLuint> programs;
        GLuint framebuffer = 0;
        GLuint vertex_buffer = 0;
        std::size_t parameter_count = 0;
        std::vector<Pass> passes;
        bool typed_uint = false;
    };

    Result<Gles2ComputePlan> gles2_compute_plan(
        const KernelDesc &desc, Domain domain, unsigned width, unsigned height) {
        auto fail = [&](std::string reason) -> Result<Gles2ComputePlan> {
            return std::unexpected("kernel '" + desc.name + "': " + std::move(reason));
        };
        if (auto validated = validate_kernel(desc); !validated)
            return std::unexpected(validated.error());
        bool typed_uint = false;
        for (const auto *slots : {&desc.inputs, &desc.outputs, &desc.parameters})
            for (const auto &slot : *slots) {
                if (slot.type.scalar == Element::Uint) {
                    if (slots == &desc.parameters)
                        return fail("parameter '" + slot.name + "' is " +
                                    std::string(type_name(slot.type)) +
                                    ": uint parameters need the lowered-uniform binding the "
                                    "typed GLES 2.0 path does not provide");
                    typed_uint = true;
                } else if (slot.type.scalar != Element::Float) {
                    return fail("binding '" + slot.name + "' is " +
                                std::string(type_name(slot.type)) +
                                ": signed integer bindings need 32-bit integer render targets "
                                "and samplers (ES 3.0 features)");
                }
            }
        if (typed_uint)
            for (const auto *slots : {&desc.inputs, &desc.outputs})
                for (const auto &slot : *slots)
                    if (slot.type.scalar == Element::Float)
                        return fail("binding '" + slot.name +
                                    "' is float-family: the typed GLES 2.0 uint path requires "
                                    "every input and output to be unsigned; a pure float-family "
                                    "plan is supported without the sidecar");
        std::vector<Slot> inputs;
        std::vector<Layout> input_layouts;
        for (const auto &slot : desc.inputs) {
            const FieldDesc field{slot.type, domain};
            if (width < slot.type.lanes)
                return fail("field '" + slot.name + "': packed texel width cannot fit one element");
            auto layout = field_layout(field, width / slot.type.lanes, height);
            if (!layout) return std::unexpected(layout.error());
            if (layout->elements > static_cast<std::uint64_t>(kGles2FixedLimit))
                return fail("field '" + slot.name + "': " + std::to_string(layout->elements) +
                            " elements exceeds the GLES 2.0 fixed-point index limit of 2^23");
            if (!exact_divisor(layout->width, layout->elements))
                return fail("field '" + slot.name + "': physical row width " +
                            std::to_string(layout->width) +
                            " cannot serve as an exact highp-float index divisor");
            inputs.push_back(slot);
            input_layouts.push_back(*layout);
        }
        std::vector<Layout> output_layouts;
        for (const auto &slot : desc.outputs) {
            const FieldDesc field{slot.type, domain};
            if (width < slot.type.lanes)
                return fail("field '" + slot.name + "': packed texel width cannot fit one element");
            auto layout = field_layout(field, width / slot.type.lanes, height);
            if (!layout) return std::unexpected(layout.error());
            if (layout->elements > static_cast<std::uint64_t>(kGles2FixedLimit))
                return fail("field '" + slot.name + "': " + std::to_string(layout->elements) +
                            " elements exceeds the GLES 2.0 fixed-point index limit of 2^23");
            for (const auto &[axis, value] : {std::pair{"row width", layout->width},
                     std::pair{"domain.x", domain.x},
                     std::pair{"domain.y", domain.y}})
                if (!exact_divisor(value, layout->elements))
                    return fail("field '" + slot.name + "': " + std::string(axis) + " = " +
                                std::to_string(value) +
                                " cannot serve as an exact highp-float index divisor");
            output_layouts.push_back(*layout);
        }
        std::unordered_set<std::string> allowed_helpers{"hc_domain", "hc_index"};
        for (const auto &slot : desc.inputs) {
            allowed_helpers.insert("hc_read_" + slot.name);
            allowed_helpers.insert("hc_size_" + slot.name);
        }
        auto body = extract_kernel_body(desc);
        if (!body) return std::unexpected(body.error());
        if (auto scanned = scan_kernel_body(desc, *body, allowed_helpers, typed_uint); !scanned)
            return std::unexpected(scanned.error());
        std::vector<Gles2ComputePass> passes;
        const std::string typed_vertex = typed_uint ? typed_vertex_source() : std::string{};
        for (std::size_t p = 0; p < desc.outputs.size(); ++p) {
            const auto &slot = desc.outputs[p];
            const auto &layout = output_layouts[p];
            std::string source;
            if (typed_uint) {
                // The generated ESSL 300 es pair is lowered through the sidecar;
                // its uint32 pair emulation is the proven ESSL 1.00 arithmetic.
                const std::string vertex_label = desc.name + ".vert";
                const std::string fragment_label =
                    desc.name + ".pass" + std::to_string(p) + ".frag";
                shader::Gles2SidecarSourceRequest request;
                const std::string fragment = uint_pass_source(desc, *body, p);
                request.vertex_source = typed_vertex;
                request.fragment_source = fragment;
                request.pass = desc.name;
                request.vertex_label = vertex_label;
                request.fragment_label = fragment_label;
                request.is_es = true;
                request.major_version = 2;
                request.minor_version = 0;
                request.fragment_highp_float = true;
                request.standard_derivatives_available = false;
                request.shader_texture_lod_available = false;
                request.draw_buffers_available = false;
                // The typed translation claims fragment uint32 prelude support;
                // the executor rejects a real context without the qualified
                // uint32 floor before executing. The trivial vertex emits no
                // unsigned operations, so it requests no uint prelude.
                request.fragment_uint32_prelude_supported = true;
                auto [vertex_out, fragment_out] =
                    shader::default_gles2_sidecar_loader().translate_sources(request);
                if (!fragment_out.admitted()) {
                    if (fragment_out.status == shader::Gles2SidecarStatus::Declined)
                        return fail(
                            "typed uint pass " + std::to_string(p) +
                            " was declined by the GLES 2.0 sidecar: " + fragment_out.reason);
                    return fail("the GLES 2.0 sidecar is unavailable for pass " +
                                std::to_string(p) + ": " + fragment_out.reason);
                }
                if (!fragment_out.required_extensions.empty()) {
                    std::string extensions;
                    for (const auto &extension : fragment_out.required_extensions) {
                        if (!extensions.empty()) extensions += ", ";
                        extensions += extension;
                    }
                    return fail(
                        "typed uint pass " + std::to_string(p) +
                        " requires GLES extensions outside the compute subset: " + extensions);
                }
                source = std::move(fragment_out.source);
            } else {
                source = pass_source(desc, *body, output_layouts, p);
            }
            passes.push_back(Gles2ComputePass{.source = std::move(source),
                .output = FieldDesc{slot.type, domain},
                .layout = layout,
                .lanes = slot.type.lanes,
                .texel_width = layout.width * slot.type.lanes,
                .texel_height = layout.height});
        }
        return Gles2ComputePlan{.passes = std::move(passes),
            .domain = domain,
            .inputs = std::move(inputs),
            .input_layouts = std::move(input_layouts),
            .parameters = desc.parameters};
    }

    Result<std::vector<std::byte>> gles2_pack_input(
        const FieldDesc &desc, const Layout &layout, std::span<const std::byte> logical) {
        if (logical.size() != layout.logical_bytes)
            return std::unexpected("packed input size does not match the field's logical bytes");
        const auto lanes = desc.type.lanes;
        const auto row_stride = std::size_t{layout.width} * lanes * 4;
        std::vector<std::byte> texels(row_stride * layout.height);
        for (std::size_t i = 0; i < layout.elements; ++i)
            for (unsigned lane = 0; lane < lanes; ++lane) {
                if (desc.type.scalar == Element::Uint) {
                    // Typed uint encoding: the uint32 crosses the RGBA8 texel
                    // as four little-endian bytes; every value is representable.
                    std::uint32_t value;
                    std::memcpy(&value, logical.data() + i * lanes * 4 + lane * 4, sizeof(value));
                    auto *texel = texels.data() + texel_offset(i, lane, layout.width, row_stride);
                    texel[0] = static_cast<std::byte>(value & 0xff);
                    texel[1] = static_cast<std::byte>((value >> 8) & 0xff);
                    texel[2] = static_cast<std::byte>((value >> 16) & 0xff);
                    texel[3] = static_cast<std::byte>((value >> 24) & 0xff);
                    continue;
                }
                float value;
                std::memcpy(&value, logical.data() + i * lanes * 4 + lane * 4, sizeof(value));
                long long scaled;
                if (!fixed_from_float(value, scaled))
                    return std::unexpected("sample " + std::to_string(i) + " lane " +
                                           std::to_string(lane) + " = " + std::to_string(value) +
                                           ": the GLES 2.0 fixed-point encoding requires an "
                                           "exact multiple of 2^-16 within +/-128");
                fixed_to_bytes(
                    scaled, texels.data() + texel_offset(i, lane, layout.width, row_stride));
            }
        return texels;
    }

    Result<std::vector<std::byte>> gles2_unpack_output(
        const FieldDesc &desc, const Layout &layout, std::span<const std::byte> texels) {
        const auto lanes = desc.type.lanes;
        const auto row_stride = std::size_t{layout.width} * lanes * 4;
        if (texels.size() != row_stride * layout.height)
            return std::unexpected("output texel size does not match the pass geometry");
        std::vector<std::byte> logical(layout.logical_bytes);
        for (std::size_t i = 0; i < layout.elements; ++i)
            for (unsigned lane = 0; lane < lanes; ++lane) {
                const auto *texel = texels.data() + texel_offset(i, lane, layout.width, row_stride);
                if (desc.type.scalar == Element::Uint) {
                    // Typed uint decoding: the four texel bytes are the uint32
                    // little-endian; A = 3 is data, never a sentinel.
                    const auto byte_at = [&](unsigned index) {
                        return static_cast<std::uint32_t>(
                            std::to_integer<std::uint8_t>(texel[index]));
                    };
                    const std::uint32_t value =
                        byte_at(0) | (byte_at(1) << 8) | (byte_at(2) << 16) | (byte_at(3) << 24);
                    std::memcpy(logical.data() + i * lanes * 4 + lane * 4, &value, sizeof(value));
                    continue;
                }
                long long scaled;
                if (!fixed_from_texel(texel, scaled))
                    return std::unexpected("output sample " + std::to_string(i) + " lane " +
                                           std::to_string(lane) +
                                           " was discarded by the kernel: "
                                           "the value is outside the GLES 2.0 fixed-point range");
                const auto value = fixed_to_float(scaled);
                std::memcpy(logical.data() + i * lanes * 4 + lane * 4, &value, sizeof(value));
            }
        return logical;
    }

    Gles2ComputeExecutor::~Gles2ComputeExecutor() {
        auto &state = state_;
        if (!state) return;
        for (const auto texture : state->input_textures) glDeleteTextures(1, &texture);
        for (const auto texture : state->output_textures) glDeleteTextures(1, &texture);
        for (const auto program : state->programs) glDeleteProgram(program);
        if (state->framebuffer) glDeleteFramebuffers(1, &state->framebuffer);
        if (state->vertex_buffer) glDeleteBuffers(1, &state->vertex_buffer);
    }

    Result<void> Gles2ComputeExecutor::initialize(
        const Gles2ComputePlan &plan, std::span<const Gles2ComputeBinding> bindings) {
        if (state_) return std::unexpected("executor is already initialized");
        // highp is optional in ES 2.0 fragments and its minimum float precision
        // cannot represent all of the fixed-point codec's intermediates.
        std::array<GLint, 2> float_range{}, int_range{};
        GLint precision = 0, int_precision = 0;
        glGetShaderPrecisionFormat(
            GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, float_range.data(), &precision);
        if (precision < 23 || float_range[0] < 23 || float_range[1] < 24)
            return std::unexpected(
                "GLES 2.0 compute requires at least 23 bits of fragment highp float precision "
                "and an exponent range covering -23 through 24");
        const bool typed_uint = plan.passes[0].output.type.scalar == Element::Uint;
        glGetShaderPrecisionFormat(
            GL_FRAGMENT_SHADER, GL_HIGH_INT, int_range.data(), &int_precision);
        if (int_range[0] < 31 || int_range[1] < 30)
            return std::unexpected("GLES 2.0 compute requires signed 32-bit fragment highp int");
        if (typed_uint &&
            !gl::gles2_detail::supports_uint32_prelude(precision, float_range, int_range))
            return std::unexpected(
                "packed uint compute requires the qualified GLES 2.0 uint32 precision profile");
        if (bindings.size() != plan.inputs.size())
            return std::unexpected("one binding per planned input is required");
        for (std::size_t i = 0; i < plan.inputs.size(); ++i) {
            const auto lanes = plan.inputs[i].type.lanes;
            const auto &layout = plan.input_layouts[i];
            const auto &binding = bindings[i];
            if (binding.width != layout.width * lanes || binding.height != layout.height ||
                binding.texels.size() != std::size_t{binding.width} * binding.height * 4)
                return std::unexpected("binding " + std::to_string(i) +
                                       " does not match the planned input texel grid");
        }
        state_ = std::make_shared<State>();
        auto &state = *state_;
        state.typed_uint = typed_uint;
        state.input_textures.resize(plan.inputs.size());
        for (std::size_t i = 0; i < plan.inputs.size(); ++i) {
            glGenTextures(1, &state.input_textures[i]);
            glBindTexture(GL_TEXTURE_2D, state.input_textures[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                static_cast<GLsizei>(bindings[i].width),
                static_cast<GLsizei>(bindings[i].height),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                bindings[i].texels.data());
        }
        auto vertex = compile_shader(GL_VERTEX_SHADER,
            "attribute vec4 hc_position;\nvoid main() { gl_Position = hc_position; }\n");
        if (!vertex) return std::unexpected(vertex.error());
        glGenBuffers(1, &state.vertex_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, state.vertex_buffer);
        constexpr std::array<GLfloat, 24> vertices{-1.0F,
            -1.0F,
            0.0F,
            1.0F,
            1.0F,
            -1.0F,
            0.0F,
            1.0F,
            -1.0F,
            1.0F,
            0.0F,
            1.0F,
            1.0F,
            -1.0F,
            0.0F,
            1.0F,
            1.0F,
            1.0F,
            0.0F,
            1.0F,
            -1.0F,
            1.0F,
            0.0F,
            1.0F};
        glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices.data(), GL_STATIC_DRAW);
        glGenFramebuffers(1, &state.framebuffer);
        state.parameter_count = plan.parameters.size();
        state.passes.resize(plan.passes.size());
        state.output_textures.resize(plan.passes.size());
        for (std::size_t p = 0; p < plan.passes.size(); ++p) {
            auto &pass = state.passes[p];
            const auto &planned = plan.passes[p];
            pass.output = planned.output;
            pass.layout = planned.layout;
            pass.texel_width = planned.texel_width;
            pass.texel_height = planned.texel_height;
            auto fragment = compile_shader(GL_FRAGMENT_SHADER, planned.source);
            if (!fragment) return std::unexpected(fragment.error());
            const GLuint program = glCreateProgram();
            if (!program) {
                glDeleteShader(*fragment);
                return std::unexpected("glCreateProgram failed");
            }
            glBindAttribLocation(program, 0, "hc_position");
            glAttachShader(program, *fragment);
            glAttachShader(program, *vertex);
            glLinkProgram(program);
            glDeleteShader(*fragment);
            GLint linked = GL_FALSE;
            glGetProgramiv(program, GL_LINK_STATUS, &linked);
            if (linked == GL_FALSE) {
                std::array<char, 2048> log{};
                glGetProgramInfoLog(program, static_cast<GLsizei>(log.size()), nullptr, log.data());
                glDeleteProgram(program);
                return std::unexpected(
                    "GLES 2.0 pass " + std::to_string(p) + " link failed: " + log.data());
            }
            state.programs.push_back(program);
            pass.program = program;
            glUseProgram(program);
            for (std::size_t i = 0; i < plan.inputs.size(); ++i) {
                const auto &slot = plan.inputs[i];
                const auto &layout = plan.input_layouts[i];
                const auto sampler = glGetUniformLocation(program, ("hc_tex_" + slot.name).c_str());
                if (sampler >= 0) glUniform1i(sampler, static_cast<GLint>(i));
                const auto domain = glGetUniformLocation(program, ("hc_dm_" + slot.name).c_str());
                if (domain >= 0)
                    glUniform3f(domain,
                        static_cast<GLfloat>(plan.domain.x),
                        static_cast<GLfloat>(plan.domain.y),
                        static_cast<GLfloat>(plan.domain.z));
                const auto width = glGetUniformLocation(program, ("hc_w_" + slot.name).c_str());
                if (width >= 0) glUniform1f(width, static_cast<GLfloat>(layout.width));
                const auto height = glGetUniformLocation(program, ("hc_h_" + slot.name).c_str());
                if (height >= 0) glUniform1f(height, static_cast<GLfloat>(layout.height));
            }
            const auto domain = glGetUniformLocation(program, "hc_domain");
            if (domain >= 0)
                glUniform3f(domain,
                    static_cast<GLfloat>(planned.output.domain.x),
                    static_cast<GLfloat>(planned.output.domain.y),
                    static_cast<GLfloat>(planned.output.domain.z));
            const auto width = glGetUniformLocation(program, "hc_width");
            if (width >= 0) glUniform1f(width, static_cast<GLfloat>(planned.layout.width));
            pass.parameter_locations.resize(plan.parameters.size(), -1);
            pass.parameter_lanes.reserve(plan.parameters.size());
            for (std::size_t k = 0; k < plan.parameters.size(); ++k) {
                pass.parameter_lanes.push_back(plan.parameters[k].type.lanes);
                pass.parameter_locations[k] =
                    glGetUniformLocation(program, plan.parameters[k].name.c_str());
            }
            glGenTextures(1, &state.output_textures[p]);
            glBindTexture(GL_TEXTURE_2D, state.output_textures[p]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA,
                static_cast<GLsizei>(planned.texel_width),
                static_cast<GLsizei>(planned.texel_height),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                nullptr);
        }
        glDeleteShader(*vertex);
        return {};
    }

    Result<void> Gles2ComputeExecutor::issue_pass(
        std::size_t pass_index, std::span<const ParameterValue> parameters) {
        auto &state = *state_;
        const auto &pass = state.passes[pass_index];
        glUseProgram(pass.program);
        for (std::size_t k = 0; k < parameters.size(); ++k) {
            const auto &value = parameters[k];
            if (value.type() != Type{Element::Float, pass.parameter_lanes[k]})
                return std::unexpected("parameter " + std::to_string(k) +
                                       " does not match the planned parameter type");
            const auto location = pass.parameter_locations[k];
            if (location < 0) continue;
            const auto &data = std::get<0>(value.data);
            switch (pass.parameter_lanes[k]) {
                case 1:
                    glUniform1f(location, data[0]);
                    break;
                case 2:
                    glUniform2f(location, data[0], data[1]);
                    break;
                case 3:
                    glUniform3f(location, data[0], data[1], data[2]);
                    break;
                default:
                    glUniform4f(location, data[0], data[1], data[2], data[3]);
                    break;
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, state.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER,
            GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D,
            state.output_textures[pass_index],
            0);
        glViewport(0, 0, pass.texel_width, pass.texel_height);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(1.0F, 1.0F, 1.0F, 3.0F / 255.0F);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindBuffer(GL_ARRAY_BUFFER, state.vertex_buffer);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        return {};
    }

    Result<void> Gles2ComputeExecutor::run_gpu(std::span<const ParameterValue> parameters) {
        if (!state_) return std::unexpected("executor is not initialized");
        auto &state = *state_;
        if (parameters.size() != state.parameter_count)
            return std::unexpected("wrong parameter arity for the planned kernel");
        for (std::size_t i = 0; i < state.input_textures.size(); ++i) {
            glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
            glBindTexture(GL_TEXTURE_2D, state.input_textures[i]);
        }
        // No synchronization and no readback: issuance into the nonaliased
        // output textures is ordered by the GL command stream.
        for (std::size_t p = 0; p < state.passes.size(); ++p)
            if (auto issued = issue_pass(p, parameters); !issued)
                return std::unexpected(issued.error());
        if (const GLenum error = glGetError(); error != GL_NO_ERROR)
            return std::unexpected("GLES error " + std::to_string(error) + " during pass issuance");
        return {};
    }

    Result<std::vector<std::byte>> Gles2ComputeExecutor::readback_output(std::size_t pass_index) {
        if (!state_) return std::unexpected("executor is not initialized");
        auto &state = *state_;
        if (pass_index >= state.passes.size())
            return std::unexpected("pass index " + std::to_string(pass_index) + " is out of range");
        const auto &pass = state.passes[pass_index];
        glBindFramebuffer(GL_FRAMEBUFFER, state.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER,
            GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D,
            state.output_textures[pass_index],
            0);
        std::vector<std::byte> texels(std::size_t{pass.texel_width} * pass.texel_height * 4);
        // glReadPixels is the synchronization point; no glFinish precedes it.
        glReadPixels(0,
            0,
            static_cast<GLsizei>(pass.texel_width),
            static_cast<GLsizei>(pass.texel_height),
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            texels.data());
        if (const GLenum error = glGetError(); error != GL_NO_ERROR)
            return std::unexpected("GLES error " + std::to_string(error) +
                                   " during readback of pass " + std::to_string(pass_index));
        return gles2_unpack_output(pass.output, pass.layout, texels);
    }

    std::uint32_t Gles2ComputeExecutor::output_texture(std::size_t pass) const {
        if (!state_ || pass >= state_->passes.size()) return 0;
        return static_cast<std::uint32_t>(state_->output_textures[pass]);
    }

    Result<std::vector<std::vector<std::byte>>> Gles2ComputeExecutor::run(
        std::span<const ParameterValue> parameters) {
        if (!state_) return std::unexpected("executor is not initialized");
        auto &state = *state_;
        if (parameters.size() != state.parameter_count)
            return std::unexpected("wrong parameter arity for the planned kernel");
        std::vector<std::vector<std::byte>> results;
        results.reserve(state.passes.size());
        if (state.typed_uint) {
            // GPU-resident issuance, then the explicit verification transfer
            // per pass. The shared queried precision floor was required at
            // initialize, before any mutation.
            if (auto issued = run_gpu(parameters); !issued) return std::unexpected(issued.error());
            for (std::size_t p = 0; p < state.passes.size(); ++p) {
                auto decoded = readback_output(p);
                if (!decoded) return std::unexpected(decoded.error());
                results.push_back(std::move(*decoded));
            }
            return results;
        }
        for (std::size_t i = 0; i < state.input_textures.size(); ++i) {
            glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
            glBindTexture(GL_TEXTURE_2D, state.input_textures[i]);
        }
        for (std::size_t p = 0; p < state.passes.size(); ++p) {
            const auto &pass = state.passes[p];
            if (auto issued = issue_pass(p, parameters); !issued)
                return std::unexpected(issued.error());
            // GLES 2.0 has no barriers: the explicit finish orders this pass
            // against the next one and against the readback below.
            glFinish();
            if (const GLenum error = glGetError(); error != GL_NO_ERROR)
                return std::unexpected(
                    "GLES error " + std::to_string(error) + " during pass " + std::to_string(p));
            std::vector<std::byte> texels(std::size_t{pass.texel_width} * pass.texel_height * 4);
            glReadPixels(0,
                0,
                static_cast<GLsizei>(pass.texel_width),
                static_cast<GLsizei>(pass.texel_height),
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                texels.data());
            auto decoded = gles2_unpack_output(pass.output, pass.layout, texels);
            if (!decoded) return std::unexpected(decoded.error());
            results.push_back(std::move(*decoded));
        }
        return results;
    }
}  // namespace hyprimate::compute