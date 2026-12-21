#include <algorithm>
#include <unordered_set>

#include "KernelSource.hpp"
#include "gl/GlslTokens.hpp"

namespace hyprimate::compute {
    namespace {
        constexpr std::array names{"float",
            "vec2",
            "vec3",
            "vec4",
            "int",
            "ivec2",
            "ivec3",
            "ivec4",
            "uint",
            "uvec2",
            "uvec3",
            "uvec4"};
        bool identifier(std::string_view s) {
            return gl::is_identifier(s);
        }
        bool blocked(std::string_view s) {
            constexpr std::array words{"main",
                "layout",
                "uniform",
                "buffer",
                "shared",
                "attribute",
                "varying",
                "precision",
                "coherent",
                "volatile",
                "restrict",
                "readonly",
                "writeonly",
                "discard",
                "barrier",
                "groupMemoryBarrier",
                "dFdx",
                "dFdy",
                "fwidth",
                "interpolateAtCentroid",
                "interpolateAtSample",
                "interpolateAtOffset",
                "texelFetch",
                "texelFetchOffset",
                "isampler2D",
                "usampler2D"};
            // Prefixes cover all sampler/image/atomic families and texture operations, including
            // extension variants.
            constexpr std::array prefixes{"gl_",
                "GL_",
                "hypr_",
                "sampler",
                "isampler",
                "usampler",
                "image",
                "iimage",
                "uimage",
                "atomic",
                "memoryBarrier",
                "texture",
                "dFdx",
                "dFdy",
                "fwidth"};
            return std::ranges::find(words, s) != words.end() ||
                   std::ranges::any_of(prefixes, [s](auto p) { return s.starts_with(p); });
        }
        bool frame_parameter(std::string_view s) {
            constexpr std::array names{"hypr_delta",
                "hypr_elapsed",
                "hypr_progress",
                "hypr_iteration",
                "hypr_iterations",
                "hypr_seed"};
            return std::ranges::find(names, s) != names.end();
        }
        bool binding(std::string_view s) {
            return identifier(s) && !s.starts_with("hc_") && !s.contains("__") &&
                   (!blocked(s) || frame_parameter(s)) && s != "kernel";
        }
        std::string raw_prefix(Type type) {
            return type.scalar == Element::Int ? "i" : "u";
        }
        std::string raw_type(Type type) {
            return raw_prefix(type) + "vec4";
        }
        std::string raw_format(Type type) {
            return std::string(type.lanes == 1 ? "r32" : "rgba32") +
                   (type.scalar == Element::Int ? "i" : "ui");
        }
        constexpr std::array selectors{"", ".x", ".xy", ".xyz", ""};
        std::string zero(Type type) {
            return std::string(type_name(type)) + "(0)";
        }
        std::string encoded(Type type, const std::string &name) {
            std::string value =
                type.scalar == Element::Float ? "floatBitsToUint(" + name + ")" : name;
            if (type.lanes == 4) return value;
            return raw_type(type) + "(" + value +
                   (type.lanes <= 1      ? ",0,0,0)"
                       : type.lanes == 2 ? ",0,0)"
                                         : ",0)");
        }
    }  // namespace

    std::string_view type_name(Type type) noexcept {
        const auto element = static_cast<unsigned>(type.scalar);
        if (element >= 3 || type.lanes < 1 || type.lanes > 4) return {};
        return names[element * 4 + type.lanes - 1];
    }
    Result<Type> parse_type(std::string_view name) {
        const auto it = std::ranges::find(names, name);
        if (it == names.end())
            return std::unexpected("unsupported compute type: " + std::string(name));
        const auto n = static_cast<unsigned>(it - names.begin());
        return Type{static_cast<Element>(n / 4), n % 4 + 1};
    }
    Result<Backend> parse_backend(std::string_view name) {
        if (name == "auto") return Backend::Auto;
        if (name == "native") return Backend::Native;
        if (name == "slibs") return Backend::Slibs;
        return std::unexpected("HYPRIMATE_COMPUTE_BACKEND must be auto, native or slibs; got '" +
                               std::string(name) + "'");
    }
    Result<Layout> field_layout(
        FieldDesc desc, unsigned width, unsigned height, std::size_t budget) {
        const auto [x, y, z] = desc.domain;
        if (!x || !y || !z || type_name(desc.type).empty())
            return std::unexpected("invalid field type or zero domain axis");
        width = std::min(width, MAX_EXTENT);
        height = std::min(height, MAX_EXTENT);
        if (!width || !height) return std::unexpected("no usable physical field extent");
        const std::uint64_t yz = std::uint64_t{y} * z;
        if (yz > MAX_PIXELS / x) return std::unexpected("field domain exceeds the element limit");
        const auto elements = yz * x;
        const auto w = x <= width && yz <= height ? x : std::min<std::uint64_t>(elements, width);
        const auto h = (elements + w - 1) / w;
        const auto texels = w * h;
        const auto bytes = texels * (desc.type.lanes == 1 ? 4 : 16);
        if (h > height || texels > MAX_PIXELS || bytes > budget)
            return std::unexpected("padded field exceeds physical extent or storage budget");
        return Layout{static_cast<unsigned>(w),
            static_cast<unsigned>(h),
            static_cast<unsigned>(elements),
            static_cast<std::size_t>(elements * desc.type.lanes * 4),
            static_cast<std::size_t>(bytes)};
    }
    Result<void> validate_kernel(const KernelDesc &desc) {
        auto fail = [&](std::string reason) -> Result<void> {
            return std::unexpected("kernel '" + desc.name + "': " + std::move(reason));
        };
        if (desc.name.empty() || desc.outputs.empty())
            return fail("name and at least one output are required");
        std::unordered_set<std::string_view> bound;
        std::unordered_set<std::string> helpers{"hc_domain",
            "hc_index",
            "hypr_delta",
            "hypr_elapsed",
            "hypr_progress",
            "hypr_iteration",
            "hypr_iterations",
            "hypr_seed"};
        for (const auto *slots : {&desc.inputs, &desc.outputs, &desc.parameters}) {
            for (const auto &slot : *slots) {
                if (!binding(slot.name) || type_name(slot.type).empty())
                    return fail("invalid binding '" + slot.name + "'");
                if (!bound.insert(slot.name).second)
                    return fail("duplicate binding '" + slot.name + "'");
                if (slots == &desc.inputs) {
                    helpers.insert("hc_read_" + slot.name);
                    helpers.insert(detail::size_name(slot.name));
                }
            }
        }
        if (desc.loop) {
            const auto &loop = *desc.loop;
            if (loop.count < 2 || loop.feedback.size() != desc.outputs.size() ||
                loop.counter >= desc.parameters.size() ||
                desc.parameters[loop.counter].type != Type{Element::Int, 1})
                return fail(
                    "loop needs two or more iterations, a scalar int counter and one "
                    "feedback input per output");
            std::vector<bool> inputs(desc.inputs.size()), outputs(desc.outputs.size());
            for (const auto &pair : loop.feedback) {
                if (pair.input >= inputs.size() || pair.output >= outputs.size() ||
                    inputs[pair.input] || outputs[pair.output] ||
                    desc.inputs[pair.input].type != desc.outputs[pair.output].type)
                    return fail("invalid loop feedback pair");
                inputs[pair.input] = outputs[pair.output] = true;
            }
        }
        // Phase 1: lexical scan, preserving the original tokenize()
        // diagnostics and their precedence over semantic validation.
        {
            gl::Lexer lex(desc.source);
            for (auto tok = lex.next();; tok = lex.next()) {
                if (lex.has_comment_splice())
                    return fail("line " + std::to_string(lex.comment_splice_line()) +
                                ": unsupported token line continuation");
                if (lex.error() == gl::Lexer::Error::UnterminatedComment)
                    return fail("line " + std::to_string(lex.error_line()) +
                                ": unsupported token unterminated comment");
                if (tok.empty()) break;
                const char bad_char = tok.text.front();
                if (tok.text.size() == 1 &&
                    (bad_char == '#' || bad_char == '\\' || bad_char == '\0')) {
                    const std::string bad = bad_char == '\0' ? "NUL" : std::string(tok.text);
                    return fail("line " + std::to_string(tok.line) + ": unsupported token " + bad);
                }
            }
        }
        // Phase 2: streaming semantic validation over the same scanner.
        gl::Lexer lex(desc.source);
        unsigned depth = 0, parentheses = 0, definitions = 0;
        std::string_view previous{};
        bool have_previous = false;
        for (auto tok = lex.next(); !tok.empty(); tok = lex.next()) {
            const auto s = tok.text;
            const auto line = tok.line;
            auto bad = [&](std::string_view reason) {
                return fail("line " + std::to_string(line) + ": " + std::string(reason) + " '" +
                            std::string(s) + "'");
            };
            if ((blocked(s) && !helpers.contains(std::string(s))) ||
                (s.starts_with("hc_") && !helpers.contains(std::string(s))) ||
                (identifier(s) && s.contains("__")))
                return bad("unsupported token");
            if (!depth && !parentheses && (s == "in" || s == "out" || s == "inout"))
                return bad("stage qualifier outside function signature");
            if (s == "kernel") {
                enum class Phase { Entry, Output, Closing };
                auto phase = Phase::Entry;
                bool valid_signature = true;
                if (depth || parentheses) {
                    valid_signature = false;
                } else if (definitions++) {
                    valid_signature = false;
                } else if (!have_previous || previous != "void") {
                    valid_signature = false;
                } else {
                    auto text = lex.next().text;
                    if (text != "(") {
                        valid_signature = false;
                    } else if ((text = lex.next().text) != "ivec3") {
                        valid_signature = false;
                    } else if (!binding(text = lex.next().text)) {
                        valid_signature = false;
                    } else {
                        phase = Phase::Output;
                        for (const auto &output : desc.outputs) {
                            if ((text = lex.next().text) != "," ||
                                (text = lex.next().text) != "inout" ||
                                (text = lex.next().text) != type_name(output.type) ||
                                !binding(text = lex.next().text)) {
                                valid_signature = false;
                                break;
                            }
                        }
                        if (valid_signature) {
                            phase = Phase::Closing;
                            if ((text = lex.next().text) != ")" || (text = lex.next().text) != "{")
                                valid_signature = false;
                        }
                    }
                }
                if (!valid_signature) {
                    return bad(phase == Phase::Entry
                                   ? "expected one void kernel(ivec3 id, inout …) definition at"
                               : phase == Phase::Output
                                   ? "output signature does not match descriptor at"
                                   : "invalid entry signature at");
                }
                ++depth;
                previous = "{";
                have_previous = true;
                continue;
            } else if (s == "(") {
                ++parentheses;
            } else if (s == ")" && parentheses) {
                --parentheses;
            }
            if (s == "{") ++depth;
            if (s == "}" && depth) --depth;
            previous = s;
            have_previous = true;
        }
        if (definitions != 1) return fail("missing void kernel entry");
        return {};
    }

    Result<std::string> sample_source(std::string_view alias, Type type) {
        if (!binding(alias) || type_name(type).empty())
            return std::unexpected("invalid sampled field alias or type: " + std::string(alias));
        const auto sampler = detail::sampler_name(alias), size = detail::size_name(alias);
        const auto read = "hc_read_" + std::string(alias);
        const std::string t(type_name(type));
        auto value = "texelFetch(" + sampler + ",ivec2(i%w,i/w),0)" + selectors[type.lanes];
        if (type.scalar == Element::Float) value = "uintBitsToFloat(" + value + ")";
        return "\nuniform highp " + raw_prefix(type) + "sampler2D " + sampler +
               ";\nuniform highp ivec3 " + size + ";\nhighp " + t + " " + read +
               "(highp int i){ if(i<0 || i>=" + size + ".x*" + size + ".y*" + size + ".z) return " +
               zero(type) + "; highp int w=textureSize(" + sampler + ",0).x; return " + value +
               "; }\nhighp " + t + " " + read +
               "(highp ivec3 p){ if(any(lessThan(p,ivec3(0))) || any(greaterThanEqual(p," + size +
               "))) return " + zero(type) + "; return " + read + "(p.x+" + size + ".x*(p.y+" +
               size + ".y*p.z)); }\n";
    }

    namespace detail {
        std::string sampler_name(std::string_view alias) {
            return std::string(SAMPLER_PREFIX) + std::string(alias);
        }
        std::string size_name(std::string_view alias) {
            return std::string(SIZE_PREFIX) + std::string(alias);
        }
        std::string_view slibs_vertex_source() noexcept {
            return R"glsl(#version 300 es
precision highp float;
precision highp int;
void main() {
    highp vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";
        }
        std::string fused_source(const KernelDesc &desc, unsigned local_size) {
            const auto &loop = *desc.loop;
            const auto stride = std::to_string(local_size);
            std::string result =
                "#version 310 es\nprecision highp float;\nprecision highp int;\nuniform highp "
                "ivec3 hc_domain;\nuniform highp int hc_width;\n"
                "highp int hc_index(highp ivec3 p){return "
                "p.x+hc_domain.x*(p.y+hc_domain.y*p.z);}\n"
                "highp int hc_parity;\n";
            const auto image =
                [](Type type, unsigned binding, const char *access, const std::string &name) {
                    return "layout(binding=" + std::to_string(binding) + "," + raw_format(type) +
                           ") coherent " + access + " uniform highp " + raw_prefix(type) +
                           "image2D " + name + ";\n";
                };
            for (std::size_t i = 0; i < desc.inputs.size(); ++i) {
                const auto &slot = desc.inputs[i];
                const auto pair = std::ranges::find(loop.feedback, i, &KernelLoop::Feedback::input);
                if (pair == loop.feedback.end()) {
                    result += *sample_source(slot.name, slot.type);
                    continue;
                }
                // Feedback inputs are read through coherent images: both sides change
                // during the dispatch, and texture fetches would not observe the writes.
                const auto k = static_cast<unsigned>(pair - loop.feedback.begin());
                const auto a = "hc_ra" + std::to_string(k), b = "hc_rb" + std::to_string(k);
                const auto size = detail::size_name(slot.name);
                const auto read = "hc_read_" + slot.name;
                const std::string t(type_name(slot.type));
                std::string value = std::string("hc_v") + selectors[slot.type.lanes];
                if (slot.type.scalar == Element::Float) value = "uintBitsToFloat(" + value + ")";
                result += image(slot.type, 4 * k, "readonly", a) +
                          image(slot.type, 4 * k + 1, "readonly", b) + "uniform highp ivec3 " +
                          size + ";\nhighp " + t + " " + read +
                          "(highp int i){ if(i<0 || i>=" + size + ".x*" + size + ".y*" + size +
                          ".z) return " + zero(slot.type) + "; highp int w=imageSize(" + a +
                          ").x; highp ivec2 q=ivec2(i%w,i/w); "
                          "highp " +
                          raw_type(slot.type) + " hc_v; if(hc_parity==0) hc_v=imageLoad(" + a +
                          ",q); else hc_v=imageLoad(" + b + ",q); return " + value + "; }\nhighp " +
                          t + " " + read +
                          "(highp ivec3 p){ if(any(lessThan(p,ivec3(0))) || "
                          "any(greaterThanEqual(p," +
                          size + "))) return " + zero(slot.type) + "; return " + read + "(p.x+" +
                          size + ".x*(p.y+" + size + ".y*p.z)); }\n";
            }
            for (std::size_t i = 0; i < desc.parameters.size(); ++i) {
                const auto &slot = desc.parameters[i];
                result += i == loop.counter
                              ? "uniform highp int hc_loop_base;\nhighp int " + slot.name + ";\n"
                              : "uniform highp " + std::string(type_name(slot.type)) + " " +
                                    slot.name + ";\n";
            }
            result += "#line 1 1\n" + desc.source + "\n#line 1 2\n";
            result += "layout(local_size_x=" + stride + ",local_size_y=1,local_size_z=1) in;\n";
            std::string stores;
            for (std::size_t o = 0; o < desc.outputs.size(); ++o) {
                const auto type = desc.outputs[o].type;
                const auto k = static_cast<unsigned>(
                    std::ranges::find(loop.feedback, o, &KernelLoop::Feedback::output) -
                    loop.feedback.begin());
                const auto a = "hc_wa" + std::to_string(k), b = "hc_wb" + std::to_string(k);
                result +=
                    image(type, 4 * k + 2, "writeonly", a) + image(type, 4 * k + 3, "writeonly", b);
                // Even iterations read the input side and write the output side.
                const auto value = encoded(type, "hc_value" + std::to_string(o));
                stores += "if(hc_parity==0) imageStore(" + b + ",hc_p," + value +
                          "); else imageStore(" + a + ",hc_p," + value + ");\n";
            }
            result +=
                "void hc_step(){\nhighp int hc_n=hc_domain.x*hc_domain.y*hc_domain.z;\n"
                "for(highp int hc_i=int(gl_LocalInvocationIndex);hc_i<hc_n;hc_i+=" +
                stride +
                "){\nhighp ivec2 hc_p=ivec2(hc_i%hc_width,hc_i/hc_width);\n"
                "highp int hc_yz=hc_i/hc_domain.x;\n"
                "highp ivec3 hc_id=ivec3(hc_i%hc_domain.x,hc_yz%hc_domain.y,hc_yz/hc_domain.y);\n";
            std::string call = "kernel(hc_id";
            for (std::size_t o = 0; o < desc.outputs.size(); ++o) {
                const auto var = "hc_value" + std::to_string(o);
                result += "highp " + std::string(type_name(desc.outputs[o].type)) + " " + var +
                          "=" + zero(desc.outputs[o].type) + ";\n";
                call += "," + var;
            }
            result += call + ");\n" + stores + "}\n}\n";
            // ES 3.10 forbids barrier() inside control flow, so the iterations are unrolled.
            result += "void main(){\n";
            const auto &counter = desc.parameters[loop.counter].name;
            for (unsigned k = 0; k < loop.count; ++k) {
                result += "hc_parity=" + std::to_string(k & 1U) + ";" + counter + "=hc_loop_base+" +
                          std::to_string(k) + ";hc_step();";
                result += k + 1 < loop.count ? "memoryBarrierImage();barrier();\n" : "\n";
            }
            return result + "}\n";
        }
        std::string kernel_source(const KernelDesc &desc, Backend backend, bool validation_only) {
            const bool native = backend == Backend::Native;
            std::string result = native ? "#version 310 es\n" : "#version 300 es\n";
            result +=
                "precision highp float;\nprecision highp int;\nuniform highp ivec3 "
                "hc_domain;\nuniform highp int hc_width;\n"
                "highp int hc_index(highp ivec3 p){return "
                "p.x+hc_domain.x*(p.y+hc_domain.y*p.z);}\n";
            for (const auto &slot : desc.inputs) result += *sample_source(slot.name, slot.type);
            for (const auto &slot : desc.parameters)
                result +=
                    "uniform highp " + std::string(type_name(slot.type)) + " " + slot.name + ";\n";
            result += "#line 1 1\n" + desc.source + "\n#line 1 2\n";
            if (validation_only) return result + "void main() {}\n";
            if (native) result += "layout(local_size_x=8,local_size_y=8,local_size_z=1) in;\n";
            for (std::size_t i = 0; i < desc.outputs.size(); ++i) {
                const auto type = desc.outputs[i].type;
                const auto n = std::to_string(i);
                result += native ? "layout(binding=" + n + "," + raw_format(type) +
                                       ") writeonly uniform highp " + raw_prefix(type) +
                                       "image2D hc_out" + n + ";\n"
                                 : "layout(location=" + n + ") out highp " + raw_type(type) +
                                       " hc_out" + n + ";\n";
            }
            result += native ? "void main(){highp ivec2 hc_p=ivec2(gl_GlobalInvocationID.xy);\n"
                             : "void main(){highp ivec2 hc_p=ivec2(gl_FragCoord.xy);\n";
            result +=
                "highp int hc_i=hc_p.x+hc_width*hc_p.y;\n"
                "if(hc_p.x>=hc_width || hc_i>=hc_domain.x*hc_domain.y*hc_domain.z)";
            result += native ? " return;\n" : " discard;\n";
            result +=
                "highp int hc_yz=hc_i/hc_domain.x;\n"
                "highp ivec3 hc_id=ivec3(hc_i%hc_domain.x,hc_yz%hc_domain.y,hc_yz/hc_domain.y);\n";
            std::string call = "kernel(hc_id";
            for (std::size_t i = 0; i < desc.outputs.size(); ++i) {
                const auto type = desc.outputs[i].type;
                const auto var = "hc_value" + std::to_string(i);
                result +=
                    "highp " + std::string(type_name(type)) + " " + var + "=" + zero(type) + ";\n";
                call += "," + var;
            }
            result += call + ");\n";
            for (std::size_t i = 0; i < desc.outputs.size(); ++i) {
                const auto n = std::to_string(i);
                const auto value = encoded(desc.outputs[i].type, "hc_value" + n);
                result += native ? "imageStore(hc_out" + n + ",hc_p," + value + ");\n"
                                 : "hc_out" + n + "=" + value + ";\n";
            }
            return result + "}\n";
        }
    }  // namespace detail
}  // namespace hyprimate::compute
