#include <spdlog/spdlog.h>

#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <epix/shader.hpp>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace epix::shader;

// ─── Helpers ───────────────────────────────────────────────────────────────

static std::string_view trim_sv(std::string_view sv) {
    std::size_t start = sv.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return {};
    std::size_t end = sv.find_last_not_of(" \t\r\n");
    return sv.substr(start, end - start + 1);
}

// naga_oil 0.20's conditional grammar reads identifiers and typed integer/bool
// values. Keep the unconsumed suffix for compact comparisons such as N>=2.
static std::string_view condition_word(std::string_view& text, bool value = false) {
    text = trim_sv(text);
    std::size_t size = 0;
    while (size < text.size()) {
        const auto c = static_cast<unsigned char>(text[size]);
        if (!std::isalnum(c) && c != '_' && c != '|' && c < 128 && !(value && c == '-')) break;
        ++size;
    }
    const auto result = text.substr(0, size);
    text = trim_sv(text.substr(size));
    return result;
}

struct DirectiveComments {
    std::size_t depth = 0;
    bool quoted = false;

    // Match directives against comment-free text while retaining original code
    // for output. Quotes protect source:// paths; block comments can nest.
    std::string mask(std::string_view line) {
        std::string result(line);
        for (std::size_t i = 0; i < line.size(); ++i) {
            const auto pair = line.substr(i, 2);
            if (depth) {
                if (pair == "/*") { ++depth; result[i] = result[i + 1] = ' '; ++i; }
                else if (pair == "*/") { --depth; result[i] = result[i + 1] = ' '; ++i; }
                else if (line[i] != '\n' && line[i] != '\r') result[i] = ' ';
            } else if (line[i] == '"') {
                quoted = !quoted;
            } else if (!quoted && pair == "/*") {
                ++depth; result[i] = result[i + 1] = ' '; ++i;
            } else if (!quoted && pair == "//") {
                for (; i < line.size(); ++i)
                    if (line[i] != '\n' && line[i] != '\r') result[i] = ' ';
            }
        }
        return result;
    }
};

static bool looks_like_asset_context(std::string_view name) {
    return name.find("://") != std::string_view::npos || name.find('/') != std::string_view::npos ||
           name.find('\\') != std::string_view::npos || name.ends_with(".wgsl") || name.ends_with(".slang") ||
           name.ends_with(".spv");
}

static std::optional<epix::assets::AssetPath> asset_path_from_context_name(std::string_view context_name) {
    if (context_name.size() >= 2 && context_name.front() == '"' && context_name.back() == '"') {
        context_name.remove_prefix(1);
        context_name.remove_suffix(1);
    }

    if (!looks_like_asset_context(context_name)) {
        return std::nullopt;
    }

    return epix::assets::AssetPath(std::string(context_name));
}

static std::string canonicalize_custom_module_name(std::string_view raw_import) {
    std::string normalized;
    normalized.reserve(raw_import.size());
    for (std::size_t i = 0; i < raw_import.size(); ++i) {
        const char current = raw_import[i];
        if (current == ':' && i + 1 < raw_import.size() && raw_import[i + 1] == ':') {
            if (normalized.empty() || normalized.back() != '/') normalized.push_back('/');
            ++i;
            continue;
        }
        if (current == '.' || current == '/' || current == '\\') {
            if (normalized.empty() || normalized.back() != '/') normalized.push_back('/');
            continue;
        }
        normalized.push_back(current);
    }

    auto path = std::filesystem::path(normalized).lexically_normal();
    if (path.extension() == ".slang") {
        path.replace_extension();
    }
    return path.generic_string();
}

static std::string canonicalize_import_name(std::string_view context_name, std::string_view raw_import) {
    std::string_view literal = raw_import;
    if (literal.starts_with('"')) {
        auto end_quote = literal.find('"', 1);
        literal        = end_quote == std::string_view::npos ? literal.substr(1) : literal.substr(1, end_quote - 1);
    }

    auto context_path = asset_path_from_context_name(context_name);
    if (!context_path.has_value()) {
        return '"' + std::string(literal) + '"';
    }

    epix::assets::AssetPath import_path{std::string(literal)};
    epix::assets::AssetPath resolved = import_path;
    if (import_path.source.is_default()) {
        if (import_path.path.has_root_directory()) {
            resolved =
                epix::assets::AssetPath(context_path->source, import_path.path.relative_path(), import_path.label);
        } else {
            resolved = context_path->resolve(import_path);
        }
    }

    return epix::shader::ShaderImport::asset_path(std::move(resolved)).module_name();
}

using ParsedDefineValue = std::variant<bool, std::int32_t, std::uint32_t>;

static std::expected<ParsedDefineValue, std::string> parse_define_literal(std::string_view name, std::string_view text) {
    if (text == "true") return true;
    if (text == "false") return false;
    if (text.size() >= 2 && (text.back() == 'u' || text.back() == 'U') && !text.starts_with('-')) {
        const auto digits = text.substr(0, text.size() - 1);
        std::uint32_t u = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), u);
        if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size()) return u;
        return std::unexpected("invalid shader definition value for " + std::string(name) + ": " + std::string(text));
    }
    auto digits = text;
    if (digits.size() >= 2 && (digits.back() == 'i' || digits.back() == 'I')) {
        digits.remove_suffix(1);
    }
    std::int32_t i = 0;
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), i);
    if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size()) return i;
    return std::unexpected("invalid shader definition value for " + std::string(name) + ": " + std::string(text));
}

// ─── substitute_defs ───────────────────────────────────────────────────────
// Replace #{NAME} and #NAME occurrences in a line with their def values.
// #{NAME} is always matched (braced form); #NAME is matched only when the
// character(s) after the name are non-alphanumeric/non-underscore (word boundary).
static std::string substitute_defs(std::string_view line,
                                   const std::unordered_map<std::string, const ShaderSpecialization*>& defs) {
    std::string out;
    out.reserve(line.size());
    std::size_t i = 0;
    while (i < line.size()) {
        if (line[i] != '#') {
            out += line[i++];
            continue;
        }
        // Try braced form: #{NAME}
        if (i + 1 < line.size() && line[i + 1] == '{') {
            auto close = line.find('}', i + 2);
            if (close != std::string_view::npos) {
                std::string name(line.substr(i + 2, close - i - 2));
                auto it = defs.find(name);
                if (it != defs.end()) {
                    out += it->second->text();
                    i = close + 1;
                    continue;
                }
            }
        }
        // Try bare form: #NAME (only at word boundary, not a directive keyword)
        if (i + 1 < line.size() && (std::isalpha(static_cast<unsigned char>(line[i + 1])) || line[i + 1] == '_')) {
            std::size_t j = i + 1;
            while (j < line.size() && (std::isalnum(static_cast<unsigned char>(line[j])) || line[j] == '_')) ++j;
            std::string name(line.substr(i + 1, j - i - 1));
            // Only substitute if the name is a known def (avoids clobbering #ifdef etc.)
            auto it = defs.find(name);
            if (it != defs.end()) {
                out += it->second->text();
                i = j;
                continue;
            }
        }
        out += line[i++];
    }
    return out;
}

// ─── ShaderComposer member implementations ────────────────────────────────

std::expected<void, ComposeError> ShaderComposer::add_module(const std::string& module_name,
                                                             std::string_view source,
                                                             const ShaderSpecializations::Parameters& defs) {
    auto normalized_name = module_name;
    if (!looks_like_asset_context(normalized_name) &&
        !(normalized_name.size() >= 2 && normalized_name.front() == '"' && normalized_name.back() == '"')) {
        normalized_name = canonicalize_custom_module_name(module_name);
    }

    if (normalized_name.empty()) {
        return std::unexpected(ComposeError{ComposeError::ParseError{module_name, "empty module name"}});
    }
    for (const auto& [name, spec] : defs) {
        if (spec.kind() != ShaderSpecialization::Kind::Define) {
            return std::unexpected(
                ComposeError{ComposeError::ParseError{normalized_name, "invalid shader definition kind for " + name}});
        }
    }
    modules_[normalized_name] = ModuleEntry{std::string(source), defs};
    spdlog::trace("[shader.composer] Registered module '{}'.", normalized_name);
    return {};
}

void ShaderComposer::remove_module(const std::string& module_name) {
    if (!looks_like_asset_context(module_name) &&
        !(module_name.size() >= 2 && module_name.front() == '"' && module_name.back() == '"')) {
        modules_.erase(canonicalize_custom_module_name(module_name));
        return;
    }
    modules_.erase(module_name);
}

bool ShaderComposer::contains_module(const std::string& module_name) const {
    if (!looks_like_asset_context(module_name) &&
        !(module_name.size() >= 2 && module_name.front() == '"' && module_name.back() == '"')) {
        return modules_.contains(canonicalize_custom_module_name(module_name));
    }
    return modules_.contains(module_name);
}

// ─── build_def_map ─────────────────────────────────────────────────────────
std::unordered_map<std::string, const ShaderSpecialization*> ShaderComposer::build_def_map(
    const ShaderSpecializations::Parameters& a, const ShaderSpecializations::Parameters& b) {
    std::unordered_map<std::string, const ShaderSpecialization*> map;
    for (const auto& [name, val] : a) map[name] = &val;
    for (const auto& [name, val] : b) map[name] = &val;  // b wins on collision
    return map;
}

// ─── eval_condition ────────────────────────────────────────────────────────
// directive: "ifdef" | "ifndef" | "if"
// expr: the rest of the line after the directive keyword
std::expected<bool, std::string> ShaderComposer::eval_condition(
    std::string_view directive, std::string_view expr,
    const std::unordered_map<std::string, const ShaderSpecialization*>& defs) {
    const auto name = condition_word(expr);
    if (name.empty()) return std::unexpected("expected shader definition name");
    const auto found = defs.find(std::string(name));
    if (directive == "ifdef") return found != defs.end();
    if (directive == "ifndef") return found == defs.end();

    std::size_t operator_size = 0;
    while (operator_size < expr.size() && std::string_view("=!<>").find(expr[operator_size]) != std::string_view::npos)
        ++operator_size;
    const auto op = expr.substr(0, operator_size);
    expr = trim_sv(expr.substr(operator_size));
    const auto value = condition_word(expr, true);
    if (op.empty() || value.empty()) return std::unexpected("expected typed shader definition comparison");
    if (found == defs.end()) return std::unexpected("unknown shader definition: " + std::string(name));
    if (found->second->kind() != ShaderSpecialization::Kind::Define)
        return std::unexpected("invalid shader definition kind for " + std::string(name));

    const auto parsed_actual = parse_define_literal(name, found->second->text());
    if (!parsed_actual) return std::unexpected(parsed_actual.error());

    return std::visit([&](const auto& actual) -> std::expected<bool, std::string> {
        using T = std::remove_cvref_t<decltype(actual)>;
        T expected{};
        if constexpr (std::is_same_v<T, bool>) {
            if (value == "true") expected = true;
            else if (value == "false") expected = false;
            else return std::unexpected("invalid shader definition value for bool: " + std::string(value));
        } else if constexpr (std::is_same_v<T, std::uint32_t>) {
            auto digits = value;
            if (digits.size() >= 2 && (digits.back() == 'u' || digits.back() == 'U')) digits.remove_suffix(1);
            if (digits.starts_with('-')) {
                return std::unexpected("invalid shader definition value for " + std::string(name) + ": " +
                                       std::string(value));
            }
            const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), expected);
            if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) {
                return std::unexpected("invalid shader definition value for " + std::string(name) + ": " +
                                       std::string(value));
            }
        } else {
            auto digits = value;
            if (digits.size() >= 2 && (digits.back() == 'i' || digits.back() == 'I')) digits.remove_suffix(1);
            const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), expected);
            if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) {
                return std::unexpected("invalid shader definition value for " + std::string(name) + ": " +
                                       std::string(value));
            }
        }
        if (op == "==") return actual == expected;
        if (op == "!=") return actual != expected;
        if (op == "<") return actual < expected;
        if (op == "<=") return actual <= expected;
        if (op == ">") return actual > expected;
        if (op == ">=") return actual >= expected;
        return std::unexpected("unknown shader definition operator: " + std::string(op));
    }, *parsed_actual);
}

// ─── compose_internal ──────────────────────────────────────────────────────
std::expected<std::string, ComposeError> ShaderComposer::compose_internal(
    std::string_view source,
    std::string_view context_name,
    const std::unordered_map<std::string, const ShaderSpecialization*>& defs,
    std::vector<std::string>& visiting) {
    std::string output;
    output.reserve(source.size());

    // Match naga_oil's Scope: a matched branch remains PreviouslyActive for
    // every later else in its chain. Each nested scope records parent activity.
    enum class ScopeLevel { Active, PreviouslyActive, NotActive };
    std::vector<ScopeLevel> cond_stack{ScopeLevel::Active};
    DirectiveComments comments;
    const auto is_active = [&] { return cond_stack.back() == ScopeLevel::Active; };
    const auto parse_error = [&](std::string message, std::size_t offset) {
        return ComposeError{ComposeError::ParseError{
            std::string(context_name), std::move(message) + " at byte " + std::to_string(offset)}};
    };

    // Parse source line by line
    std::size_t pos = 0;
    while (pos <= source.size()) {
        const auto line_offset = pos;
        std::size_t nl = source.find('\n', pos);
        std::string_view line_raw =
            (nl == std::string_view::npos) ? source.substr(pos) : source.substr(pos, nl - pos + 1);
        pos = (nl == std::string_view::npos) ? source.size() + 1 : nl + 1;

        const auto masked = comments.mask(line_raw);
        std::string_view line_trimmed = trim_sv(masked);

        // ── preprocessor directives ───────────────────────────────────────
        if (line_trimmed.starts_with('#')) {
            auto rest = trim_sv(line_trimmed.substr(1));
            const auto directive = condition_word(rest);
            auto condition_directive = directive;
            const bool is_else = directive == "else";
            if (is_else) {
                auto suffix = rest;
                const auto keyword = condition_word(suffix);
                if (keyword == "ifdef" || keyword == "ifndef" || keyword == "if") {
                    condition_directive = keyword;
                    rest = suffix;
                }
            }
            const bool conditional = condition_directive == "ifdef" || condition_directive == "ifndef" ||
                                     condition_directive == "if";
            if (conditional || is_else) {
                // Native preprocessing diagnoses invalid comparisons even when
                // a parent or an earlier branch prevents their code executing.
                const auto condition = conditional ? eval_condition(condition_directive, rest, defs) :
                                                     std::expected<bool, std::string>{true};
                if (!condition) return std::unexpected(parse_error(condition.error(), line_offset));
                if (is_else) {
                    if (cond_stack.size() == 1)
                        return std::unexpected(parse_error("else without condition", line_offset));
                    auto& previous = cond_stack.back();
                    const bool parent_active = cond_stack[cond_stack.size() - 2] == ScopeLevel::Active;
                    if (!parent_active) previous = ScopeLevel::NotActive;
                    else if (previous != ScopeLevel::NotActive) previous = ScopeLevel::PreviouslyActive;
                    else previous = *condition ? ScopeLevel::Active : ScopeLevel::NotActive;
                } else {
                    cond_stack.push_back(is_active() && *condition ? ScopeLevel::Active : ScopeLevel::NotActive);
                }
                continue;
            }
            if (directive == "endif") {
                if (cond_stack.size() == 1)
                    return std::unexpected(parse_error("too many #endif", line_offset));
                cond_stack.pop_back();
                continue;
            }
            if (directive == "define_import_path") {
                // Strip this directive from output (it's metadata)
                continue;
            }
            if (directive == "import") {
                if (!is_active()) continue;
                // Determine module name from rest
                std::string import_name;
                std::string_view r = trim_sv(rest);
                if (r.starts_with('"')) {
                    import_name = canonicalize_import_name(context_name, r);
                } else {
                    // custom name (possibly "name as alias" - take first token)
                    auto sp2    = r.find_first_of(" \t");
                    import_name = canonicalize_custom_module_name(sp2 == std::string_view::npos ? r : r.substr(0, sp2));
                }

                // Cycle detection
                for (const auto& v : visiting) {
                    if (v == import_name) {
                        std::vector<std::string> cycle(visiting.begin(), visiting.end());
                        cycle.push_back(import_name);
                        return std::unexpected(ComposeError{ComposeError::CircularImport{std::move(cycle)}});
                    }
                }

                // Look up registered module
                auto it = modules_.find(import_name);
                if (it == modules_.end()) {
                    spdlog::warn("[shader.composer] Import '{}' not found (from '{}').", import_name, context_name);
                    return std::unexpected(ComposeError{ComposeError::ImportNotFound{import_name}});
                }

                // Merge base defs of the imported module with current defs
                auto merged = defs;
                for (const auto& [def_name, def_val] : it->second.base_defs) merged.emplace(def_name, &def_val);

                visiting.push_back(import_name);
                auto inlined = compose_internal(it->second.source, import_name, merged, visiting);
                visiting.pop_back();

                if (!inlined) return std::unexpected(inlined.error());
                output += inlined.value();
                output += '\n';
                continue;
            }
            // Any other # directive (e.g. #define) - pass through if active
            if (is_active()) {
                output += substitute_defs(line_raw, defs);
            }
            continue;
        }

        // ── regular code line ─────────────────────────────────────────────
        if (is_active()) {
            output += substitute_defs(line_raw, defs);
        }
    }

    if (cond_stack.size() != 1)
        return std::unexpected(parse_error("not enough #endif", source.size()));
    return output;
}

// ─── compose (public) ──────────────────────────────────────────────────────
std::expected<std::string, ComposeError> ShaderComposer::compose(std::string_view source,
                                                                 std::string_view file_path,
                                                                 const ShaderSpecializations::Parameters& additional_defs) {
    for (const auto& [name, spec] : additional_defs) {
        if (spec.kind() != ShaderSpecialization::Kind::Define) {
            return std::unexpected(
                ComposeError{ComposeError::ParseError{std::string(file_path), "invalid shader definition kind for " + name}});
        }
    }
    auto defs = build_def_map(additional_defs);
    std::vector<std::string> visiting;
    visiting.push_back(std::string(file_path));
    return compose_internal(source, file_path, defs, visiting);
}
