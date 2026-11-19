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
#include <unordered_set>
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

// ─── substitute_defs ───────────────────────────────────────────────────────
// Replace #{NAME} and #NAME occurrences in a line with their def values.
// #{NAME} is always matched (braced form); #NAME is matched only when the
// character(s) after the name are non-alphanumeric/non-underscore (word boundary).
static std::string substitute_defs(std::string_view line,
                                   const std::unordered_map<std::string, const ShaderDefVal*>& defs) {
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
                    out += it->second->value_as_string();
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
                out += it->second->value_as_string();
                i = j;
                continue;
            }
        }
        out += line[i++];
    }
    return out;
}

struct ImportItem {
    std::string imported_name;
    std::string used_name;
};

struct ImportSpec {
    std::string module_name;
    std::string display_name;
    std::vector<ImportItem> items;
    bool whole_module = false;
};

static bool is_identifier_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

static bool is_identifier_continue(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

static std::string decoration_for_module(std::string_view module_name) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result = "__epix_import_";
    result.reserve(result.size() + module_name.size() * 2 + 1);
    for (const unsigned char c : module_name) {
        result.push_back(digits[c >> 4]);
        result.push_back(digits[c & 0x0f]);
    }
    result.push_back('_');
    return result;
}

static std::string display_module_name(std::string_view module_name) {
    std::string result(module_name);
    for (char& c : result) {
        if (c == '/') c = ':';
    }
    std::string expanded;
    expanded.reserve(result.size() + result.size() / 2);
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (result[i] == ':' && (i == 0 || result[i - 1] != ':')) expanded.push_back(':');
        expanded.push_back(result[i]);
    }
    return expanded;
}

static std::string_view trim_import_item(std::string_view value) {
    return trim_sv(value);
}

static std::vector<std::string_view> split_import_list(std::string_view value, bool& valid) {
    std::vector<std::string_view> result;
    std::size_t start = 0;
    int depth = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == '{') ++depth;
        if (c == '}') {
            --depth;
            if (depth < 0) {
                valid = false;
                return {};
            }
        }
        if (c == ',' && depth == 0) {
            const auto item = trim_import_item(value.substr(start, i - start));
            if (!item.empty()) result.push_back(item);
            start = i + 1;
        }
    }
    if (quoted || depth != 0) {
        valid = false;
        return {};
    }
    const auto item = trim_import_item(value.substr(start));
    if (!item.empty()) result.push_back(item);
    return result;
}

static std::optional<std::pair<std::string_view, std::string_view>> split_import_alias(std::string_view value) {
    int depth = 0;
    bool quoted = false;
    for (std::size_t i = 0; i + 1 < value.size(); ++i) {
        const char c = value[i];
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == '{') ++depth;
        if (c == '}') --depth;
        if (depth == 0 && std::isspace(static_cast<unsigned char>(c))) {
            auto rest = trim_sv(value.substr(i));
            if (rest.starts_with("as ")) {
                const auto alias = trim_sv(rest.substr(3));
                if (alias.empty() || alias.find_first_of(" \t\r\n") != std::string_view::npos) return std::nullopt;
                return std::pair{trim_sv(value.substr(0, i)), alias};
            }
        }
    }
    return std::nullopt;
}

static std::string import_provider_name(std::string_view context_name,
                                        std::string_view provider) {
    provider = trim_sv(provider);
    if (provider.starts_with('"')) return canonicalize_import_name(context_name, provider);
    return canonicalize_custom_module_name(provider);
}

static std::optional<std::pair<std::string_view, std::string_view>> split_group_import(std::string_view value) {
    bool quoted = false;
    int depth = 0;
    for (std::size_t i = 0; i + 1 < value.size(); ++i) {
        const char c = value[i];
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == ':' && value[i + 1] == ':' && i + 2 < value.size() && value[i + 2] == '{') {
            std::size_t end = i + 3;
            depth = 1;
            bool group_quoted = false;
            for (; end < value.size(); ++end) {
                if (value[end] == '"') group_quoted = !group_quoted;
                if (group_quoted) continue;
                if (value[end] == '{') ++depth;
                if (value[end] == '}' && --depth == 0) break;
            }
            if (depth != 0) return std::nullopt;
            if (!trim_sv(value.substr(end + 1)).empty()) return std::nullopt;
            return std::pair{trim_sv(value.substr(0, i)), value.substr(i + 3, end - i - 3)};
        }
    }
    return std::nullopt;
}

static std::expected<std::vector<ImportSpec>, std::string> parse_import_specs(std::string_view context_name,
                                                                                std::string_view value) {
    bool valid = true;
    const auto parts = split_import_list(value, valid);
    if (!valid || parts.empty()) return std::unexpected("invalid import list");

    std::vector<ImportSpec> result;
    for (const auto part : parts) {
        const auto group = split_group_import(part);
        if (group) {
            ImportSpec spec{.module_name = import_provider_name(context_name, group->first),
                            .display_name = std::string(group->first),
                            .whole_module = false};
            bool group_valid = true;
            for (const auto item_part : split_import_list(group->second, group_valid)) {
                const auto alias = split_import_alias(item_part);
                const auto imported = alias ? alias->first : trim_import_item(item_part);
                const auto used = alias ? alias->second :
                    (imported.rfind("::") == std::string_view::npos ? imported : imported.substr(imported.rfind("::") + 2));
                if (imported.empty() || used.empty()) return std::unexpected("invalid grouped import item");
                spec.items.push_back({std::string(imported), std::string(used)});
            }
            if (!group_valid || spec.items.empty()) return std::unexpected("invalid grouped import");
            result.push_back(std::move(spec));
            continue;
        }

        const auto alias = split_import_alias(part);
        const auto provider = alias ? alias->first : part;
        ImportSpec spec{.module_name = import_provider_name(context_name, provider),
                        .display_name = std::string(alias ? alias->second : provider),
                        .whole_module = true};
        if (alias) spec.items.push_back({"", std::string(alias->second)});
        result.push_back(std::move(spec));
    }
    return result;
}

static std::unordered_set<std::string> top_level_declarations(std::string_view source) {
    std::unordered_set<std::string> result;
    std::size_t depth = 0;
    std::size_t i = 0;
    while (i < source.size()) {
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '/') {
            i = source.find('\n', i + 2);
            if (i == std::string_view::npos) break;
            continue;
        }
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '*') {
            const auto end = source.find("*/", i + 2);
            i = end == std::string_view::npos ? source.size() : end + 2;
            continue;
        }
        if (source[i] == '"') {
            ++i;
            while (i < source.size()) {
                if (source[i] == '\\') i += 2;
                else if (source[i++] == '"') break;
            }
            continue;
        }
        if (source[i] == '{') { ++depth; ++i; continue; }
        if (source[i] == '}') { if (depth) --depth; ++i; continue; }
        if (depth != 0 || !is_identifier_start(source[i])) { ++i; continue; }
        const auto keyword_start = i;
        while (i < source.size() && is_identifier_continue(source[i])) ++i;
        const std::string_view keyword = source.substr(keyword_start, i - keyword_start);
        if (keyword != "fn" && keyword != "struct" && keyword != "const" && keyword != "var" &&
            keyword != "override" && keyword != "alias" && keyword != "type" && keyword != "let") continue;
        while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i]))) ++i;
        if (keyword == "var" && i < source.size() && source[i] == '<') {
            std::size_t generic_depth = 1;
            ++i;
            while (i < source.size() && generic_depth) {
                if (source[i] == '<') ++generic_depth;
                if (source[i] == '>') --generic_depth;
                ++i;
            }
            while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i]))) ++i;
        }
        if (i < source.size() && is_identifier_start(source[i])) {
            const auto name_start = i++;
            while (i < source.size() && is_identifier_continue(source[i])) ++i;
            result.emplace(source.substr(name_start, i - name_start));
        }
    }
    return result;
}

struct TopLevelDeclaration {
    std::string name;
    std::size_t start = 0;
    std::size_t end = 0;
};

static std::vector<TopLevelDeclaration> find_top_level_declarations(std::string_view source) {
    std::vector<TopLevelDeclaration> result;
    std::size_t depth = 0;
    std::size_t i = 0;
    while (i < source.size()) {
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '/') {
            i = source.find('\n', i + 2);
            if (i == std::string_view::npos) break;
            continue;
        }
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '*') {
            const auto end = source.find("*/", i + 2);
            i = end == std::string_view::npos ? source.size() : end + 2;
            continue;
        }
        if (source[i] == '"') {
            ++i;
            while (i < source.size()) {
                if (source[i] == '\\') i += 2;
                else if (source[i++] == '"') break;
            }
            continue;
        }
        if (source[i] == '{') { ++depth; ++i; continue; }
        if (source[i] == '}') { if (depth) --depth; ++i; continue; }
        if (depth != 0 || !is_identifier_start(source[i])) { ++i; continue; }

        const auto keyword_start = i;
        while (i < source.size() && is_identifier_continue(source[i])) ++i;
        const auto keyword = source.substr(keyword_start, i - keyword_start);
        if (keyword != "fn" && keyword != "struct" && keyword != "const" && keyword != "var" &&
            keyword != "override" && keyword != "alias" && keyword != "type" && keyword != "let") continue;

        while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i]))) ++i;
        if (keyword == "var" && i < source.size() && source[i] == '<') {
            std::size_t generic_depth = 1;
            ++i;
            while (i < source.size() && generic_depth) {
                if (source[i] == '<') ++generic_depth;
                if (source[i] == '>') --generic_depth;
                ++i;
            }
            while (i < source.size() && std::isspace(static_cast<unsigned char>(source[i]))) ++i;
        }
        if (i >= source.size() || !is_identifier_start(source[i])) continue;
        const auto name_start = i++;
        while (i < source.size() && is_identifier_continue(source[i])) ++i;

        std::size_t end = i;
        std::size_t brace_depth = 0;
        bool quoted = false;
        for (; end < source.size(); ++end) {
            if (source[end] == '"') quoted = !quoted;
            if (quoted) continue;
            if (source[end] == '{') ++brace_depth;
            else if (source[end] == '}') {
                if (brace_depth == 0) break;
                if (--brace_depth == 0) { ++end; break; }
            } else if (source[end] == ';' && brace_depth == 0) {
                ++end;
                break;
            }
        }
        std::size_t start = source.rfind('\n', keyword_start);
        start = start == std::string_view::npos ? 0 : start + 1;
        result.push_back({std::string(source.substr(name_start, i - name_start)), start, end});
        i = end;
    }
    return result;
}

static std::unordered_set<std::string> all_identifiers(std::string_view source) {
    std::unordered_set<std::string> result;
    std::size_t i = 0;
    while (i < source.size()) {
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '/') {
            i = source.find('\n', i + 2);
            if (i == std::string_view::npos) break;
            continue;
        }
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '*') {
            const auto end = source.find("*/", i + 2);
            i = end == std::string_view::npos ? source.size() : end + 2;
            continue;
        }
        if (source[i] == '"') {
            ++i;
            while (i < source.size()) {
                if (source[i] == '\\') i += 2;
                else if (source[i++] == '"') break;
            }
            continue;
        }
        if (!is_identifier_start(source[i])) { ++i; continue; }
        const auto start = i++;
        while (i < source.size() && is_identifier_continue(source[i])) ++i;
        result.emplace(source.substr(start, i - start));
    }
    return result;
}

static std::expected<std::string, std::string> select_module_declarations(
    std::string_view source, const std::vector<std::string>& roots) {
    const auto declarations = find_top_level_declarations(source);
    std::unordered_map<std::string, std::size_t> by_name;
    for (std::size_t index = 0; index < declarations.size(); ++index)
        by_name.emplace(declarations[index].name, index);

    std::vector<bool> selected(declarations.size(), false);
    std::vector<std::size_t> pending;
    for (const auto& root : roots) {
        const auto found = by_name.find(root);
        if (found == by_name.end()) return std::unexpected("imported item '" + root + "' was not found");
        pending.push_back(found->second);
    }
    while (!pending.empty()) {
        const auto index = pending.back();
        pending.pop_back();
        if (selected[index]) continue;
        selected[index] = true;
        const auto& declaration = declarations[index];
        for (const auto& identifier : all_identifiers(source.substr(declaration.start, declaration.end - declaration.start))) {
            if (const auto found = by_name.find(identifier); found != by_name.end() && !selected[found->second])
                pending.push_back(found->second);
        }
    }

    std::string result;
    for (std::size_t index = 0; index < declarations.size(); ++index) {
        if (!selected[index]) continue;
        result.append(source.substr(declarations[index].start, declarations[index].end - declarations[index].start));
        result.push_back('\n');
    }
    return result;
}

static std::string rewrite_import_identifiers(std::string_view source,
                                              const std::unordered_map<std::string, std::string>& replacements) {
    std::string output;
    output.reserve(source.size());
    std::size_t i = 0;
    char previous_significant = 0;
    while (i < source.size()) {
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '/') {
            const auto end = source.find('\n', i + 2);
            output.append(source.substr(i, end == std::string_view::npos ? source.size() - i : end - i));
            i = end == std::string_view::npos ? source.size() : end;
            continue;
        }
        if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '*') {
            const auto end = source.find("*/", i + 2);
            const auto count = end == std::string_view::npos ? source.size() - i : end + 2 - i;
            output.append(source.substr(i, count));
            i += count;
            continue;
        }
        if (source[i] == '"') {
            const auto start = i++;
            while (i < source.size()) {
                if (source[i] == '\\') i += 2;
                else if (source[i++] == '"') break;
            }
            output.append(source.substr(start, i - start));
            previous_significant = '"';
            continue;
        }
        if (!is_identifier_start(source[i])) {
            if (!std::isspace(static_cast<unsigned char>(source[i]))) previous_significant = source[i];
            output.push_back(source[i++]);
            continue;
        }
        const auto start = i++;
        while (i < source.size() && is_identifier_continue(source[i])) ++i;
        const auto identifier = source.substr(start, i - start);
        std::size_t path_end = i;
        while (path_end + 2 < source.size() && source[path_end] == ':' && source[path_end + 1] == ':' &&
               is_identifier_start(source[path_end + 2])) {
            path_end += 2;
            ++path_end;
            while (path_end < source.size() && is_identifier_continue(source[path_end])) ++path_end;
        }
        const auto path = source.substr(start, path_end - start);
        const bool substitution_position = previous_significant != '.' && previous_significant != '@';
        if (substitution_position) {
            if (const auto found = replacements.find(std::string(path)); found != replacements.end()) {
                output += found->second;
                i = path_end;
                previous_significant = '_';
                continue;
            }
            if (const auto found = replacements.find(std::string(identifier)); found != replacements.end()) {
                output += found->second;
                previous_significant = '_';
                continue;
            }
        }
        output.append(source.substr(start, i - start));
        previous_significant = '_';
    }
    return output;
}

static std::string decorate_module_source(std::string_view source, std::string_view module_name) {
    const auto decoration = decoration_for_module(module_name);
    std::unordered_map<std::string, std::string> replacements;
    for (const auto& name : top_level_declarations(source)) replacements.emplace(name, name + decoration);
    return rewrite_import_identifiers(source, replacements);
}

// ─── ShaderComposer member implementations ────────────────────────────────

std::expected<void, ComposeError> ShaderComposer::add_module(const std::string& module_name,
                                                             std::string_view source,
                                                             std::span<const ShaderDefVal> defs) {
    auto normalized_name = module_name;
    if (!looks_like_asset_context(normalized_name) &&
        !(normalized_name.size() >= 2 && normalized_name.front() == '"' && normalized_name.back() == '"')) {
        normalized_name = canonicalize_custom_module_name(module_name);
    }

    if (normalized_name.empty()) {
        return std::unexpected(ComposeError{ComposeError::ParseError{module_name, "empty module name"}});
    }
    modules_[normalized_name] = ModuleEntry{
        std::string(source),
        std::vector<ShaderDefVal>(defs.begin(), defs.end()),
    };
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
std::unordered_map<std::string, const ShaderDefVal*> ShaderComposer::build_def_map(std::span<const ShaderDefVal> a,
                                                                                   std::span<const ShaderDefVal> b) {
    std::unordered_map<std::string, const ShaderDefVal*> map;
    for (const auto& d : a) map[d.name] = &d;
    for (const auto& d : b) map[d.name] = &d;  // b wins on collision
    return map;
}

// ─── eval_condition ────────────────────────────────────────────────────────
// directive: "ifdef" | "ifndef" | "if"
// expr: the rest of the line after the directive keyword
std::expected<bool, std::string> ShaderComposer::eval_condition(
    std::string_view directive, std::string_view expr,
    const std::unordered_map<std::string, const ShaderDefVal*>& defs) {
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

    return std::visit([&](const auto& actual) -> std::expected<bool, std::string> {
        using T = std::remove_cvref_t<decltype(actual)>;
        T expected{};
        if constexpr (std::is_same_v<T, bool>) {
            if (value == "true") expected = true;
            else if (value == "false") expected = false;
            else return std::unexpected("invalid shader definition value for bool: " + std::string(value));
        } else {
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), expected);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                return std::unexpected("invalid shader definition value for " + std::string(name) + ": " + std::string(value));
        }
        if (op == "==") return actual == expected;
        if (op == "!=") return actual != expected;
        if (op == "<") return actual < expected;
        if (op == "<=") return actual <= expected;
        if (op == ">") return actual > expected;
        if (op == ">=") return actual >= expected;
        return std::unexpected("unknown shader definition operator: " + std::string(op));
    }, found->second->value);
}

// ─── compose_internal ──────────────────────────────────────────────────────
std::expected<std::string, ComposeError> ShaderComposer::compose_internal(
    std::string_view source,
    std::string_view context_name,
    const std::unordered_map<std::string, const ShaderDefVal*>& defs,
    std::vector<std::string>& visiting) {
    std::string output;
    output.reserve(source.size());

    // Match naga_oil's Scope: a matched branch remains PreviouslyActive for
    // every later else in its chain. Each nested scope records parent activity.
    enum class ScopeLevel { Active, PreviouslyActive, NotActive };
    std::vector<ScopeLevel> cond_stack{ScopeLevel::Active};
    DirectiveComments comments;
    std::unordered_map<std::string, std::string> imported_identifiers;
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
                std::string import_text(trim_sv(rest));
                int brace_depth = 0;
                for (const char c : import_text) {
                    if (c == '{') ++brace_depth;
                    else if (c == '}') --brace_depth;
                }
                while (brace_depth > 0 && pos <= source.size()) {
                    const auto continuation_start = pos;
                    const auto continuation_nl = source.find('\n', pos);
                    const auto continuation = continuation_nl == std::string_view::npos
                                                  ? source.substr(pos)
                                                  : source.substr(pos, continuation_nl - pos + 1);
                    pos = continuation_nl == std::string_view::npos ? source.size() + 1 : continuation_nl + 1;
                    const auto continuation_masked = comments.mask(continuation);
                    import_text.push_back(' ');
                    import_text.append(trim_sv(continuation_masked));
                    for (const char c : trim_sv(continuation_masked)) {
                        if (c == '{') ++brace_depth;
                        else if (c == '}') --brace_depth;
                    }
                }
                if (brace_depth != 0) return std::unexpected(parse_error("unclosed import group", line_offset));
                if (!is_active()) continue;

                const auto specs = parse_import_specs(context_name, import_text);
                if (!specs) return std::unexpected(parse_error(specs.error(), line_offset));
                for (auto spec : *specs) {
                    // Naga-oil accepts both `#import module::item` and
                    // `#import module` where a module name itself contains
                    // `::`. Resolve the latter first, then fall back to the
                    // deprecated item form only when no complete module is
                    // registered.
                    if (spec.whole_module && spec.items.empty() &&
                        !modules_.contains(spec.module_name) && !spec.display_name.starts_with('"')) {
                        const auto separator = spec.display_name.rfind("::");
                        if (separator != std::string::npos) {
                            const auto provider = spec.display_name.substr(0, separator);
                            const auto item = spec.display_name.substr(separator + 2);
                            spec.module_name = import_provider_name(context_name, provider);
                            spec.display_name = provider;
                            spec.whole_module = false;
                            spec.items.push_back({item, item});
                        }
                    }
                    const auto& import_name = spec.module_name;
                    for (const auto& v : visiting) {
                        if (v == import_name) {
                            std::vector<std::string> cycle(visiting.begin(), visiting.end());
                            cycle.push_back(import_name);
                            return std::unexpected(ComposeError{ComposeError::CircularImport{std::move(cycle)}});
                        }
                    }

                    const auto it = modules_.find(import_name);
                    if (it == modules_.end()) {
                        spdlog::warn("[shader.composer] Import '{}' not found (from '{}').", import_name, context_name);
                        return std::unexpected(ComposeError{ComposeError::ImportNotFound{import_name}});
                    }

                    auto merged = defs;
                    for (const auto& d : it->second.base_defs) merged.emplace(d.name, &d);

                    visiting.push_back(import_name);
                    auto inlined = compose_internal(it->second.source, import_name, merged, visiting);
                    visiting.pop_back();
                    if (!inlined) return std::unexpected(inlined.error());

                    std::string provider_source = *inlined;
                    if (!spec.whole_module) {
                        std::vector<std::string> roots;
                        roots.reserve(spec.items.size());
                        for (const auto& item : spec.items) {
                            const auto separator = item.imported_name.rfind("::");
                            roots.push_back(separator == std::string::npos
                                                ? item.imported_name
                                                : item.imported_name.substr(separator + 2));
                        }
                        const auto selected = select_module_declarations(provider_source, roots);
                        if (!selected) return std::unexpected(parse_error(selected.error(), line_offset));
                        provider_source = *selected;
                    }
                    const auto declaration_names = top_level_declarations(provider_source);
                    const bool decorate_provider = !spec.display_name.starts_with('"');
                    const auto decoration = decorate_provider ? decoration_for_module(import_name) : std::string{};
                    const auto decorated = decorate_provider ? decorate_module_source(provider_source, import_name)
                                                              : provider_source;
                    output += decorated;
                    output += '\n';

                    const auto add_replacement = [&](std::string key, std::string value) -> std::expected<void, std::string> {
                        if (const auto found = imported_identifiers.find(key); found != imported_identifiers.end() &&
                            found->second != value)
                            return std::unexpected("ambiguous imported identifier '" + key + "'");
                        imported_identifiers.insert_or_assign(std::move(key), std::move(value));
                        return {};
                    };
                    if (spec.whole_module && decorate_provider) {
                        const auto prefix = spec.display_name.starts_with('"')
                                                ? std::string{}
                                                : (spec.items.empty() ? spec.display_name : spec.items.front().used_name);
                        if (!prefix.empty()) {
                            for (const auto& name : declaration_names) {
                                if (auto added = add_replacement(prefix + "::" + name, name + decoration); !added)
                                    return std::unexpected(parse_error(added.error(), line_offset));
                            }
                        }
                    } else if (!spec.whole_module) {
                        for (const auto& item : spec.items) {
                            const auto separator = item.imported_name.rfind("::");
                            const auto leaf = separator == std::string::npos
                                                  ? item.imported_name
                                                  : item.imported_name.substr(separator + 2);
                            if (!declaration_names.contains(leaf)) {
                                return std::unexpected(parse_error(
                                    "imported item '" + item.imported_name + "' was not found in '" + import_name + "'",
                                    line_offset));
                            }
                            if (auto added = add_replacement(item.used_name, leaf + decoration); !added)
                                return std::unexpected(parse_error(added.error(), line_offset));
                        }
                    }
                }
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
            output += rewrite_import_identifiers(substitute_defs(line_raw, defs), imported_identifiers);
        }
    }

    if (cond_stack.size() != 1)
        return std::unexpected(parse_error("not enough #endif", source.size()));
    return output;
}

// ─── compose (public) ──────────────────────────────────────────────────────
std::expected<std::string, ComposeError> ShaderComposer::compose(std::string_view source,
                                                                 std::string_view file_path,
                                                                 std::span<const ShaderDefVal> additional_defs) {
    auto defs = build_def_map(additional_defs);
    std::vector<std::string> visiting;
    visiting.push_back(std::string(file_path));
    return compose_internal(source, file_path, defs, visiting);
}
