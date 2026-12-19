#include "reshade_library.h"
#include "reshade_fx.h"
#include "diag.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace mhgu {
namespace reshade {
namespace {

constexpr size_t MAX_LIBRARY_FILES = 30000;
constexpr size_t MAX_EFFECTS = 4096;
constexpr size_t MAX_SCAN_DEPTH = 12;
constexpr size_t MAX_DEPENDENCY_DEPTH = 16;
constexpr size_t MAX_DEPENDENCY_FILES = 128;
constexpr size_t MAX_SOURCE_BYTES = 8u * 1024u * 1024u;

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string trim(std::string value) {
    const size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool has_extension(const std::filesystem::path &path, const char *extension) {
    return lower(path.extension().string()) == extension;
}

bool is_texture(const std::filesystem::path &path) {
    const std::string ext = lower(path.extension().string());
    return ext == ".png" || ext == ".dds" || ext == ".jpg" || ext == ".jpeg" ||
           ext == ".bmp" || ext == ".tga" || ext == ".hdr" || ext == ".tif" || ext == ".tiff";
}

bool is_include_file(const std::filesystem::path &path) {
    const std::string ext = lower(path.extension().string());
    return ext == ".fxh" || ext == ".h" || ext == ".hpp" ||
           ext == ".inc" || ext == ".hlsl" || ext == ".glslinc";
}

bool read_source(const std::filesystem::path &path, std::string &text) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > MAX_SOURCE_BYTES) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return text.size() == size;
}

bool within(const std::filesystem::path &root, const std::filesystem::path &candidate) {
    const auto relative = candidate.lexically_normal().lexically_relative(root.lexically_normal());
    if (relative.empty()) return candidate.lexically_normal() == root.lexically_normal();
    for (const auto &part : relative)
        if (part == "..") return false;
    return !relative.is_absolute();
}

bool canonical_within(const std::filesystem::path &root, const std::filesystem::path &candidate) {
    std::error_code root_error, candidate_error;
    const auto canonical_root = std::filesystem::weakly_canonical(root, root_error);
    const auto canonical_candidate = std::filesystem::weakly_canonical(candidate, candidate_error);
    if (root_error || candidate_error) return false;
    return within(canonical_root, canonical_candidate);
}

bool has_child_directory_ci(const std::filesystem::path &parent, const std::string &wanted) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_error;
        if (it->is_directory(type_error) && !type_error &&
            lower(it->path().filename().string()) == wanted) return true;
    }
    return false;
}

std::filesystem::path package_root_for(const std::filesystem::path &effect,
                                       const std::filesystem::path &shader_root) {
    std::filesystem::path cursor = effect.parent_path();
    for (size_t i = 0; i < MAX_SCAN_DEPTH && !cursor.empty(); ++i) {
        if (cursor.lexically_normal() == shader_root.lexically_normal())
            return shader_root.lexically_normal();
        const std::string directory = lower(cursor.filename().string());
        if (directory == "shaders" || directory == "textures" || directory == "computeshaders")
            return cursor.parent_path().lexically_normal();
        // GShade keeps ComputeShaders beside Shaders and Textures rather than below Shaders.
        if (has_child_directory_ci(cursor, "shaders") && has_child_directory_ci(cursor, "textures"))
            return cursor.lexically_normal();
        if (cursor == shader_root || cursor == cursor.parent_path()) break;
        cursor = cursor.parent_path();
    }
    return effect.parent_path().lexically_normal();
}

// Resolve path components case-insensitively, as many community shader packs were authored
// on case-insensitive filesystems. No candidate may escape its package root.
bool resolve_case_path(const std::filesystem::path &base,
                       const std::filesystem::path &relative,
                       const std::filesystem::path &package_root,
                       std::filesystem::path &resolved) {
    if (relative.is_absolute()) return false;
    std::filesystem::path current = base;
    for (const auto &part : relative.lexically_normal()) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            current = current.parent_path();
        } else {
            std::error_code ec;
            if (!std::filesystem::is_directory(current, ec) || ec ||
                !canonical_within(package_root, current)) return false;
            std::filesystem::path match;
            const std::string wanted = lower(part.string());
            for (std::filesystem::directory_iterator it(current, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code link_error;
                if (it->is_symlink(link_error) || link_error) continue;
                if (lower(it->path().filename().string()) == wanted) {
                    if (!match.empty()) return false; // Ambiguous case-folded name.
                    match = it->path();
                }
            }
            if (ec || match.empty()) return false;
            current = match;
        }
        if (!within(package_root, current) || !canonical_within(package_root, current)) return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(current, ec) || ec ||
        !canonical_within(package_root, current)) return false;
    resolved = current.lexically_normal();
    return true;
}

std::filesystem::path resolve_dependency(const std::filesystem::path &effect_path,
                                         const std::string &dependency,
                                         const std::filesystem::path &package_root) {
    std::string portable = dependency;
    std::replace(portable.begin(), portable.end(), '\\', '/');
    while (portable.rfind("./", 0) == 0) portable.erase(0, 2);
    const std::filesystem::path relative = std::filesystem::u8path(portable).lexically_normal();
    if (relative.empty() || relative.is_absolute()) return {};

    std::vector<std::filesystem::path> bases = {
        effect_path.parent_path(), package_root,
        package_root / "Shaders", package_root / "Textures", package_root / "Include"
    };
    std::set<std::string> seen;
    for (const auto &base : bases) {
        const std::string key = base.lexically_normal().generic_string();
        if (!seen.insert(key).second) continue;
        std::filesystem::path candidate;
        if (resolve_case_path(base, relative, package_root, candidate)) return candidate;
    }

    // Basename fallback is allowed only when it is unique inside this package. It avoids
    // silently binding one of several same-named files in the same pack.
    const std::string wanted = lower(relative.filename().string());
    std::filesystem::path match;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(
        package_root, std::filesystem::directory_options::skip_permission_denied, ec), end;
    while (!ec && it != end) {
        if (it.depth() > static_cast<int>(MAX_SCAN_DEPTH)) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        std::error_code file_ec;
        if (it->is_regular_file(file_ec) && !file_ec &&
            lower(it->path().filename().string()) == wanted &&
            canonical_within(package_root, it->path())) {
            if (!match.empty()) return {};
            match = it->path();
        }
        it.increment(ec);
    }
    return !ec ? match : std::filesystem::path{};
}

std::string relative_string(const std::filesystem::path &root,
                            const std::filesystem::path &path) {
    std::error_code ec;
    const auto relative = std::filesystem::relative(path, root, ec);
    return (ec ? path.lexically_normal() : relative.lexically_normal()).generic_string();
}

void package_labels(const std::filesystem::path &shader_root,
                    const std::filesystem::path &package_root,
                    std::string &source_archive, std::string &package, std::string &version) {
    const auto library_root = (shader_root / "library").lexically_normal();
    if (within(library_root, package_root)) {
        const std::string library_relative = relative_string(library_root, package_root);
        const std::filesystem::path relative = std::filesystem::u8path(library_relative);
        auto it = relative.begin();
        if (it != relative.end()) {
            source_archive = it->string();
            ++it;
            std::filesystem::path rest;
            for (; it != relative.end(); ++it) rest /= *it;
            package = rest.empty() ? source_archive : rest.generic_string();
        }
    } else {
        source_archive = "user-imported";
        package = relative_string(shader_root, package_root);
        if (package.empty() || package == ".") package = "root";
    }
    version = "unknown";
    std::filesystem::path p = std::filesystem::u8path(package);
    for (const auto &part : p) {
        const std::string label = part.string();
        const std::string folded = lower(label);
        if (folded.size() > 1 && folded[0] == 'v' &&
            std::isdigit(static_cast<unsigned char>(folded[1]))) {
            version = label;
            break;
        }
    }
}

std::string source_code_only(const std::string &source) {
    std::string code;
    code.reserve(source.size());
    bool line_comment = false, block_comment = false, string_literal = false;
    char quote = 0;
    for (size_t i = 0; i < source.size(); ++i) {
        const char c = source[i], next = i + 1 < source.size() ? source[i + 1] : 0;
        if (line_comment) {
            if (c == '\n') { line_comment = false; code.push_back('\n'); }
            else code.push_back(' ');
            continue;
        }
        if (block_comment) {
            if (c == '*' && next == '/') { code += "  "; ++i; block_comment = false; }
            else code.push_back(c == '\n' ? '\n' : ' ');
            continue;
        }
        if (string_literal) {
            if (c == '\\' && next) { code += "  "; ++i; continue; }
            if (c == quote) string_literal = false;
            code.push_back(' ');
            continue;
        }
        if (c == '/' && next == '/') { code += "  "; ++i; line_comment = true; continue; }
        if (c == '/' && next == '*') { code += "  "; ++i; block_comment = true; continue; }
        if (c == '"' || c == '\'') { quote = c; string_literal = true; code.push_back(' '); continue; }
        code.push_back(c);
    }
    return code;
}

std::string compact_code(std::string code) {
    code = lower(std::move(code));
    code.erase(std::remove_if(code.begin(), code.end(),
                              [](unsigned char c) { return std::isspace(c) != 0; }),
               code.end());
    return code;
}

bool contains_true_state(const std::string &code, const char *state) {
    const std::string key = std::string(state) + "=true";
    if (code.find(key) != std::string::npos) return true;
    const std::string indexed = std::string(state) + "[";
    size_t pos = 0;
    while ((pos = code.find(indexed, pos)) != std::string::npos) {
        const size_t equal = code.find("=true", pos + indexed.size());
        const size_t close = code.find(']', pos + indexed.size());
        if (equal != std::string::npos && close != std::string::npos && equal > close)
            return true;
        pos += indexed.size();
    }
    return false;
}

std::vector<std::string> declared_techniques(const std::string &source) {
    const std::string code = source_code_only(source);
    std::vector<std::string> names;
    const std::string folded = lower(code);
    size_t pos = 0;
    while ((pos = folded.find("technique", pos)) != std::string::npos) {
        const bool left_ok = pos == 0 || !(std::isalnum(static_cast<unsigned char>(folded[pos - 1])) || folded[pos - 1] == '_');
        size_t at = pos + 9;
        const bool right_ok = at >= folded.size() || !(std::isalnum(static_cast<unsigned char>(folded[at])) || folded[at] == '_');
        if (!left_ok || !right_ok) { pos = at; continue; }
        while (at < code.size() && std::isspace(static_cast<unsigned char>(code[at]))) ++at;
        const size_t first = at;
        while (at < code.size() && (std::isalnum(static_cast<unsigned char>(code[at])) || code[at] == '_')) ++at;
        if (at > first) {
            const std::string name = code.substr(first, at - first);
            if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        }
        pos = at > pos ? at : pos + 9;
    }
    return names;
}

bool uses_scene_depth(const std::string &source) {
    const std::string code = lower(source_code_only(source));
    return code.find("reshade_depth_input") != std::string::npos ||
           code.find("depthbuffer") != std::string::npos ||
           code.find("depthtex") != std::string::npos ||
           code.find("getlinearizeddepth(") != std::string::npos ||
           code.find("getlineardepth(") != std::string::npos ||
           code.find("sampledepth(") != std::string::npos;
}

void inspect_source_features(const std::string &source, ShaderLibraryEffect &effect) {
    const std::string code = compact_code(source_code_only(source));
    effect.declares_compute = code.find("computeshader=") != std::string::npos;
    effect.declares_stencil = contains_true_state(code, "stencilenable");
    effect.declares_blend = contains_true_state(code, "blendenable");
    effect.declares_srgb_write = contains_true_state(code, "srgbwriteenable");
    for (unsigned target = 1; target < MHGU_RESHADEFX_RENDER_TARGETS; ++target) {
        if (code.find("rendertarget" + std::to_string(target) + "=") != std::string::npos) {
            effect.declares_mrt = true;
            break;
        }
    }
}

struct DependencyWalk {
    const std::filesystem::path &shader_root;
    const std::filesystem::path &package_root;
    std::set<std::string> visited;
    std::set<std::string> includes;
    std::set<std::string> textures;
    std::set<std::string> missing;
    std::set<std::string> optional_missing;
    bool exceeded = false;

    void visit(const std::filesystem::path &path, size_t depth) {
        const std::string key = path.lexically_normal().generic_string();
        if (visited.count(key)) return;
        if (depth > MAX_DEPENDENCY_DEPTH || visited.size() >= MAX_DEPENDENCY_FILES) {
            exceeded = true;
            return;
        }
        visited.insert(key);

        std::string source;
        if (!read_source(path, source)) {
            missing.insert("unreadable:" + relative_string(shader_root, path));
            return;
        }
        std::istringstream lines(source);
        std::string line;
        std::vector<bool> optional_conditions;
        while (std::getline(lines, line)) {
            const std::string folded = lower(line);
            const size_t first_non_space = line.find_first_not_of(" \\t");
            const bool directive_line = first_non_space != std::string::npos && line[first_non_space] == '#';
            const std::string directive = directive_line ? trim(folded.substr(first_non_space + 1)) : std::string();
            if (directive.rfind("if", 0) == 0 &&
                (directive.size() == 2 || std::isspace(static_cast<unsigned char>(directive[2])))) {
                optional_conditions.push_back(directive.find("exists") != std::string::npos);
            } else if ((directive.rfind("else", 0) == 0 || directive.rfind("elif", 0) == 0) &&
                       !optional_conditions.empty()) {
                optional_conditions.back() = false;
            } else if (directive.rfind("endif", 0) == 0 && !optional_conditions.empty()) {
                optional_conditions.pop_back();
            }
            const bool optional_include = std::find(optional_conditions.begin(), optional_conditions.end(), true) != optional_conditions.end();
            const size_t include = directive.rfind("include", 0) == 0 ? first_non_space + 1 +
                directive.find("include") : std::string::npos;
            if (include != std::string::npos) {
                const size_t first = line.find_first_of("\"<", include + 8);
                if (first != std::string::npos) {
                    const char close = line[first] == '<' ? '>' : '"';
                    const size_t last = line.find(close, first + 1);
                    if (last != std::string::npos) {
                        const std::string dependency = trim(line.substr(first + 1, last - first - 1));
                        auto resolved = resolve_dependency(path, dependency, package_root);
                        if (resolved.empty()) {
                            (optional_include ? optional_missing : missing).insert("include:" + dependency);
                        } else {
                            const std::string rel = relative_string(shader_root, resolved);
                            includes.insert(rel);
                            visit(resolved, depth + 1);
                        }
                    }
                }
            }
            const size_t first_text = line.find_first_not_of(" \\t");
            const bool comment_line = first_text == std::string::npos ||
                line.compare(first_text, 2, "//") == 0 || line.compare(first_text, 2, "/*") == 0 ||
                line.compare(first_text, 1, "*") == 0;
            const size_t source_key = comment_line ? std::string::npos : folded.find("source");
            const size_t source_equal = source_key == std::string::npos ? std::string::npos : folded.find('=', source_key + 6);
            if (source_equal != std::string::npos) {
                for (size_t quote = line.find('"', source_equal + 1); quote != std::string::npos;) {
                    const size_t end = line.find('"', quote + 1);
                    if (end == std::string::npos) break;
                    const std::string dependency = trim(line.substr(quote + 1, end - quote - 1));
                    if (is_texture(std::filesystem::u8path(dependency))) {
                        auto resolved = resolve_dependency(path, dependency, package_root);
                        if (resolved.empty()) missing.insert("texture:" + dependency);
                        else textures.insert(relative_string(shader_root, resolved));
                    }
                    quote = line.find('"', end + 1);
                }
            }
        }
    }
};

std::string json_escape(const std::string &value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    const char hex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 15]);
                } else out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

void json_string(std::ostringstream &out, const std::string &value) {
    out << '"' << json_escape(value) << '"';
}

void json_array(std::ostringstream &out, const std::vector<std::string> &values) {
    out << '[';
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        json_string(out, values[i]);
    }
    out << ']';
}

} // namespace

bool scan_shader_library(const std::filesystem::path &shader_root,
                         ShaderLibraryManifest &out,
                         std::string &error) {
    out = {};
    error.clear();
    const auto scan_started = std::chrono::steady_clock::now();
    diag_log_detail("[shader][reshade][detail] scanner begin shader_root=%s library_root=%s\n",
                    shader_root.lexically_normal().string().c_str(),
                    (shader_root / "library").lexically_normal().string().c_str());
    std::error_code ec;
    const auto library_root = shader_root / "library";
    std::filesystem::create_directories(library_root, ec);
    if (ec) {
        error = "cannot create ReShade library folder: " + library_root.string() + " (" + ec.message() + ")";
        diag_log_detail("[shader][reshade][detail] scanner rejected library_root=%s reason=%s\n",
                        library_root.string().c_str(), error.c_str());
        return false;
    }
    ec.clear();
    if (!std::filesystem::is_directory(shader_root, ec) || ec) {
        error = "shader library folder is not available: " + shader_root.string() +
                (ec ? " (" + ec.message() + ")" : "");
        diag_log_detail("[shader][reshade][detail] scanner rejected root=%s reason=%s\n",
                        shader_root.string().c_str(), error.c_str());
        return false;
    }

    std::vector<std::filesystem::path> files;
    std::set<std::string> seen;
    std::filesystem::recursive_directory_iterator it(
        shader_root, std::filesystem::directory_options::skip_permission_denied, ec), end;
    while (!ec && it != end && files.size() < MAX_LIBRARY_FILES) {
        const std::string directory_name = it->path().filename().string();
        std::error_code directory_error;
        if (it->is_directory(directory_error) && !directory_error && !directory_name.empty() &&
            directory_name[0] == '.' &&
            (directory_name.find(".importing-") != std::string::npos ||
             directory_name.find(".previous") != std::string::npos ||
             directory_name == ".nested-archives")) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        if (it.depth() > static_cast<int>(MAX_SCAN_DEPTH)) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        if (it->is_symlink(ec)) {
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        std::error_code file_ec;
        if (it->is_regular_file(file_ec) && !file_ec) {
            const auto path = it->path().lexically_normal();
            const std::string key = lower(path.generic_string());
            const auto ext = lower(path.extension().string());
            if ((ext == ".fx" || is_include_file(path) || is_texture(path)) && seen.insert(key).second)
                files.push_back(path);
        }
        it.increment(ec);
    }
    if (ec) {
        error = "shader library scan failed: " + ec.message();
        return false;
    }
    std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
        return lower(a.generic_string()) < lower(b.generic_string());
    });

    std::map<std::string, std::set<std::string>> duplicate_names;
    std::map<std::string, std::set<std::string>> duplicate_asset_names;
    std::map<std::string, std::set<std::string>> duplicate_techniques;
    for (const auto &path : files) {
        const auto root_relative = relative_string(shader_root, path);
        const auto package_root = package_root_for(path, shader_root);
        std::string source_archive, package, version;
        package_labels(shader_root, package_root, source_archive, package, version);
        const auto ext = lower(path.extension().string());
        duplicate_asset_names[lower(path.filename().string())].insert(root_relative);
        std::error_code size_error;
        const uintmax_t size = std::filesystem::file_size(path, size_error);
        if (size_error) continue;

        if (ext == ".fx") {
            if (out.effects.size() >= MAX_EFFECTS) {
                error = "shader library exceeds the effect inventory limit";
                return false;
            }
            ShaderLibraryEffect effect;
            effect.source_path = path;
            effect.path = root_relative;
            effect.package = package;
            effect.source_archive = source_archive;
            effect.version = version;

            std::string source;
            if (read_source(path, source)) {
                effect.techniques = declared_techniques(source);
                effect.needs_depth = uses_scene_depth(source);
                inspect_source_features(source, effect);
                if (effect.declares_compute) ++out.compute_effect_count;
                if (effect.declares_stencil) ++out.stencil_effect_count;
                if (effect.declares_blend) ++out.blend_effect_count;
                if (effect.declares_srgb_write) ++out.srgb_effect_count;
                if (effect.declares_mrt) ++out.mrt_effect_count;
            } else {
                effect.missing_dependencies.push_back("unreadable:" + root_relative);
            }

            DependencyWalk walk{shader_root, package_root};
            walk.visit(path, 0);
            effect.includes.assign(walk.includes.begin(), walk.includes.end());
            effect.textures.assign(walk.textures.begin(), walk.textures.end());
            effect.missing_dependencies.insert(effect.missing_dependencies.end(),
                                                 walk.missing.begin(), walk.missing.end());
            effect.optional_missing_dependencies.assign(walk.optional_missing.begin(), walk.optional_missing.end());
            if (walk.exceeded) effect.missing_dependencies.push_back("scan-limit:dependency graph");
            out.missing_dependency_count += effect.missing_dependencies.size();
            out.optional_missing_dependency_count += effect.optional_missing_dependencies.size();
            if (effect.needs_depth) ++out.depth_effect_count;
            duplicate_names[lower(path.filename().string())].insert(root_relative);
            for (const auto &name : effect.techniques)
                duplicate_techniques[lower(name)].insert(root_relative);
            out.effects.push_back(std::move(effect));
        } else {
            ShaderLibraryAsset asset;
            asset.path = root_relative;
            asset.package = package;
            asset.source_archive = source_archive;
            asset.kind = is_include_file(path) ? "include" : "texture";
            asset.size = size;
            out.assets.push_back(std::move(asset));
        }
    }

    for (const auto &entry : duplicate_names)
        if (entry.second.size() > 1) ++out.duplicate_effect_filename_groups;
    for (const auto &entry : duplicate_asset_names)
        if (entry.second.size() > 1) ++out.duplicate_asset_filename_groups;
    for (const auto &entry : duplicate_techniques)
        if (entry.second.size() > 1) ++out.duplicate_technique_groups;

    const double scan_elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - scan_started).count();
    diag_log_detail("[shader][reshade][detail] library inventory root=%s discovered_files=%zu fx=%zu include_texture_assets=%zu duplicate_fx_filename_groups=%zu duplicate_asset_filename_groups=%zu duplicate_technique_groups=%zu missing_dependencies=%zu optional_missing_dependencies=%zu depth_effects=%zu source_compute=%zu source_stencil=%zu source_blend=%zu source_srgb=%zu source_mrt=%zu file_limit_hit=%u elapsed_ms=%.2f\n",
                    shader_root.string().c_str(), files.size(), out.effects.size(), out.assets.size(),
                    out.duplicate_effect_filename_groups, out.duplicate_asset_filename_groups,
                    out.duplicate_technique_groups, out.missing_dependency_count,
                    out.optional_missing_dependency_count, out.depth_effect_count,
                    out.compute_effect_count, out.stencil_effect_count, out.blend_effect_count,
                    out.srgb_effect_count, out.mrt_effect_count,
                    (unsigned)(files.size() >= MAX_LIBRARY_FILES), scan_elapsed_ms);
    size_t noted_effects = 0;
    size_t noted_dependencies = 0;
    constexpr size_t MAX_DETAIL_DEPENDENCY_LINES = 512;
    for (const auto &effect : out.effects) {
        if ((!effect.needs_depth && effect.missing_dependencies.empty() &&
             effect.optional_missing_dependencies.empty() && !effect.declares_compute &&
             !effect.declares_stencil && !effect.declares_blend &&
             !effect.declares_srgb_write && !effect.declares_mrt) || noted_effects >= 128)
            continue;
        diag_log_detail("[shader][reshade][detail] library effect path=%s package=%s archive=%s version=%s techniques=%zu includes=%zu textures=%zu missing=%zu optional_missing=%zu depth=%u source_compute=%u source_stencil=%u source_blend=%u source_srgb=%u source_mrt=%u\n",
                        effect.path.c_str(), effect.package.c_str(), effect.source_archive.c_str(),
                        effect.version.c_str(), effect.techniques.size(), effect.includes.size(),
                        effect.textures.size(), effect.missing_dependencies.size(),
                        effect.optional_missing_dependencies.size(), (unsigned)effect.needs_depth,
                        (unsigned)effect.declares_compute, (unsigned)effect.declares_stencil,
                        (unsigned)effect.declares_blend, (unsigned)effect.declares_srgb_write,
                        (unsigned)effect.declares_mrt);
        for (const auto &dependency : effect.missing_dependencies) {
            if (noted_dependencies >= MAX_DETAIL_DEPENDENCY_LINES) break;
            diag_log_detail("[shader][reshade][detail] library dependency status=missing effect=%s dependency=%s\n",
                            effect.path.c_str(), dependency.c_str());
            ++noted_dependencies;
        }
        for (const auto &dependency : effect.optional_missing_dependencies) {
            if (noted_dependencies >= MAX_DETAIL_DEPENDENCY_LINES) break;
            diag_log_detail("[shader][reshade][detail] library dependency status=optional-missing effect=%s dependency=%s\n",
                            effect.path.c_str(), dependency.c_str());
            ++noted_dependencies;
        }
        ++noted_effects;
        if (noted_dependencies >= MAX_DETAIL_DEPENDENCY_LINES) break;
    }
    if (noted_effects >= 128)
        diag_log_detail("[shader][reshade][detail] library effect diagnostic list capped at 128 noteworthy effects\n");
    if (noted_dependencies >= MAX_DETAIL_DEPENDENCY_LINES)
        diag_log_detail("[shader][reshade][detail] library dependency detail capped at %zu entries\n",
                        MAX_DETAIL_DEPENDENCY_LINES);
    return true;
}

bool write_shader_library_manifest(const std::filesystem::path &manifest_path,
                                   const ShaderLibraryManifest &manifest,
                                   std::string &error) {
    error.clear();
    std::ostringstream out;
    out << "{\"schema_version\":2,\"generated_by\":\"MHGU Recomp Android ReShade Library\",";
    out << "\"summary\":{\"effects\":" << manifest.effects.size()
        << ",\"include_and_texture_assets\":" << manifest.assets.size()
        << ",\"duplicate_effect_filename_groups\":" << manifest.duplicate_effect_filename_groups
        << ",\"duplicate_asset_filename_groups\":" << manifest.duplicate_asset_filename_groups
        << ",\"duplicate_technique_groups\":" << manifest.duplicate_technique_groups
        << ",\"missing_dependency_count\":" << manifest.missing_dependency_count
        << ",\"depth_effects\":" << manifest.depth_effect_count
        << ",\"source_compute_effects\":" << manifest.compute_effect_count
        << ",\"source_stencil_effects\":" << manifest.stencil_effect_count
        << ",\"source_blend_effects\":" << manifest.blend_effect_count
        << ",\"source_srgb_effects\":" << manifest.srgb_effect_count
        << ",\"source_mrt_effects\":" << manifest.mrt_effect_count << "},";
    out << "\"effects\":[";
    for (size_t i = 0; i < manifest.effects.size(); ++i) {
        if (i) out << ',';
        const auto &effect = manifest.effects[i];
        out << "{\"path\":"; json_string(out, effect.path);
        out << ",\"source_archive\":"; json_string(out, effect.source_archive);
        out << ",\"package\":"; json_string(out, effect.package);
        out << ",\"version\":"; json_string(out, effect.version);
        out << ",\"techniques\":"; json_array(out, effect.techniques);
        out << ",\"includes\":"; json_array(out, effect.includes);
        out << ",\"textures\":"; json_array(out, effect.textures);
        out << ",\"missing_dependencies\":"; json_array(out, effect.missing_dependencies);
        out << ",\"optional_missing_dependencies\":"; json_array(out, effect.optional_missing_dependencies);
        out << ",\"needs_depth\":" << (effect.needs_depth ? "true" : "false")
            << ",\"declares_compute\":" << (effect.declares_compute ? "true" : "false")
            << ",\"declares_stencil\":" << (effect.declares_stencil ? "true" : "false")
            << ",\"declares_blend\":" << (effect.declares_blend ? "true" : "false")
            << ",\"declares_srgb_write\":" << (effect.declares_srgb_write ? "true" : "false")
            << ",\"declares_mrt\":" << (effect.declares_mrt ? "true" : "false") << '}';
    }
    out << "],\"assets\":[";
    for (size_t i = 0; i < manifest.assets.size(); ++i) {
        if (i) out << ',';
        const auto &asset = manifest.assets[i];
        out << "{\"path\":"; json_string(out, asset.path);
        out << ",\"source_archive\":"; json_string(out, asset.source_archive);
        out << ",\"package\":"; json_string(out, asset.package);
        out << ",\"kind\":"; json_string(out, asset.kind);
        out << ",\"size_bytes\":" << asset.size << '}';
    }
    out << "]}";

    const auto parent = manifest_path.parent_path();
    std::error_code ec;
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) {
        error = "cannot create shader manifest folder: " + ec.message();
        return false;
    }
    auto temporary = manifest_path;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            error = "cannot create shader library manifest";
            return false;
        }
        const std::string data = out.str();
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.flush();
        if (!file) {
            error = "could not write complete shader library manifest";
            file.close();
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    std::filesystem::rename(temporary, manifest_path, ec);
    if (ec) {
        std::filesystem::remove(manifest_path, ec);
        ec.clear();
        std::filesystem::rename(temporary, manifest_path, ec);
    }
    if (ec) {
        error = "could not replace shader library manifest: " + ec.message();
        std::filesystem::remove(temporary, ec);
        return false;
    }
    return true;
}

} // namespace reshade
} // namespace mhgu
