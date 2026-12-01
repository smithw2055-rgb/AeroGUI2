#include "aero/asset/AeroPackageManifest.hpp"

#include "aero/compiler/AeroAssemblyAbi.h"
#include "aero/core/StringUtils.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace aero {
namespace {

[[nodiscard]] int CompareSemVer(const AeroSemVer& a, const AeroSemVer& b) noexcept {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    return 0;
}

[[nodiscard]] bool ParseUintPart(std::string_view sv, std::uint32_t& outVal) noexcept {
    sv = str::Trim(sv);
    if (sv.empty()) return false;
    std::uint64_t acc = 0u;
    for (char ch : sv) {
        if (ch < '0' || ch > '9') return false;
        acc = acc * 10u + static_cast<std::uint64_t>(ch - '0');
        if (acc > 0xFFFFFFFFull) return false;
    }
    outVal = static_cast<std::uint32_t>(acc);
    return true;
}

class MiniJsonCursor final {
public:
    explicit MiniJsonCursor(std::string_view src) noexcept : src_(src) {}

    void SkipWs() noexcept {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
                continue;
            }
            if (c == '/' && pos_ + 1u < src_.size() && src_[pos_ + 1u] == '/') {
                pos_ += 2u;
                while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
                continue;
            }
            break;
        }
    }

    [[nodiscard]] bool Eof() noexcept {
        SkipWs();
        return pos_ >= src_.size();
    }

    [[nodiscard]] char Peek() noexcept {
        SkipWs();
        return pos_ < src_.size() ? src_[pos_] : '\0';
    }

    bool Consume(char expected) noexcept {
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool ParseString(std::string& out) {
        out.clear();
        SkipWs();
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                const char esc = src_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool SkipValue() {
        const char c = Peek();
        if (c == '"') {
            std::string dummy;
            return ParseString(dummy);
        }
        if (c == '{') {
            (void)Consume('{');
            if (Consume('}')) return true;
            for (;;) {
                std::string k;
                if (!ParseString(k) || !Consume(':') || !SkipValue()) return false;
                if (Consume(',')) continue;
                return Consume('}');
            }
        }
        if (c == '[') {
            (void)Consume('[');
            if (Consume(']')) return true;
            for (;;) {
                if (!SkipValue()) return false;
                if (Consume(',')) continue;
                return Consume(']');
            }
        }
        if (c == '\0') return false;
        while (pos_ < src_.size()) {
            const char ch = src_[pos_];
            if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                break;
            }
            ++pos_;
        }
        return true;
    }

    bool ParseStringArray(std::vector<std::string>& outList) {
        outList.clear();
        if (!Consume('[')) return false;
        if (Consume(']')) return true;
        for (;;) {
            std::string item;
            if (!ParseString(item)) return false;
            outList.push_back(std::move(item));
            if (Consume(',')) continue;
            return Consume(']');
        }
    }

private:
    std::string_view src_;
    std::size_t pos_ = 0u;
};

void ParseDependencyShorthand(std::string_view raw, AeroPackageDependency& outDep) {
    raw = str::Trim(raw);
    outDep = AeroPackageDependency{};
    if (const std::size_t at = raw.find('@'); at != std::string_view::npos) {
        outDep.name = std::string(str::Trim(raw.substr(0u, at)));
        outDep.versionConstraint = std::string(str::Trim(raw.substr(at + 1u)));
        return;
    }
    for (std::size_t i = 0u; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '^' || c == '~' || c == '>' || c == '<' || c == '=') {
            outDep.name = std::string(str::Trim(raw.substr(0u, i)));
            outDep.versionConstraint = std::string(str::Trim(raw.substr(i)));
            return;
        }
    }
    outDep.name = std::string(raw);
}

} // namespace

bool ParseAeroSemVer(std::string_view text, AeroSemVer& outVer) noexcept {
    text = str::Trim(text);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1u);
    }
    if (const std::size_t dash = text.find('-'); dash != std::string_view::npos) {
        text = text.substr(0u, dash);
    }
    if (const std::size_t plus = text.find('+'); plus != std::string_view::npos) {
        text = text.substr(0u, plus);
    }
    const std::size_t d1 = text.find('.');
    if (d1 == std::string_view::npos) {
        std::uint32_t maj = 0u;
        if (!ParseUintPart(text, maj)) return false;
        outVer = AeroSemVer{maj, 0u, 0u};
        return true;
    }
    const std::size_t d2 = text.find('.', d1 + 1u);
    std::uint32_t maj = 0u, min = 0u, pat = 0u;
    if (!ParseUintPart(text.substr(0u, d1), maj)) return false;
    if (d2 == std::string_view::npos) {
        if (!ParseUintPart(text.substr(d1 + 1u), min)) return false;
    } else {
        if (!ParseUintPart(text.substr(d1 + 1u, d2 - (d1 + 1u)), min)) return false;
        if (!ParseUintPart(text.substr(d2 + 1u), pat)) return false;
    }
    outVer = AeroSemVer{maj, min, pat};
    return true;
}

std::string FormatAeroSemVer(const AeroSemVer& ver) {
    return std::to_string(ver.major) + "." + std::to_string(ver.minor) + "." + std::to_string(ver.patch);
}

bool SatisfiesAeroSemVerConstraint(const AeroSemVer& actual, std::string_view constraint) noexcept {
    constraint = str::Trim(constraint);
    if (constraint.empty() || constraint == "*") {
        return true;
    }
    if (constraint.front() == '^') {
        AeroSemVer req{};
        if (!ParseAeroSemVer(constraint.substr(1u), req)) return false;
        if (actual.major != req.major) return false;
        if (req.major == 0u && actual.minor != req.minor) return false;
        return CompareSemVer(actual, req) >= 0;
    }
    if (constraint.front() == '~') {
        AeroSemVer req{};
        if (!ParseAeroSemVer(constraint.substr(1u), req)) return false;
        return actual.major == req.major && actual.minor == req.minor && actual.patch >= req.patch;
    }
    if (str::StartsWith(constraint, ">=")) {
        AeroSemVer req{};
        return ParseAeroSemVer(constraint.substr(2u), req) && CompareSemVer(actual, req) >= 0;
    }
    if (str::StartsWith(constraint, "<=")) {
        AeroSemVer req{};
        return ParseAeroSemVer(constraint.substr(2u), req) && CompareSemVer(actual, req) <= 0;
    }
    if (constraint.front() == '>') {
        AeroSemVer req{};
        return ParseAeroSemVer(constraint.substr(1u), req) && CompareSemVer(actual, req) > 0;
    }
    if (constraint.front() == '<') {
        AeroSemVer req{};
        return ParseAeroSemVer(constraint.substr(1u), req) && CompareSemVer(actual, req) < 0;
    }
    if (constraint.front() == '=') {
        constraint.remove_prefix(1u);
    }
    AeroSemVer req{};
    return ParseAeroSemVer(constraint, req) && CompareSemVer(actual, req) == 0;
}

std::string EncodePackageDependenciesCsv(const std::vector<AeroPackageDependency>& deps) {
    std::string out;
    for (const auto& d : deps) {
        if (d.name.empty()) continue;
        if (!out.empty()) out.push_back(',');
        out.append(d.name);
        if (!d.versionConstraint.empty() && d.versionConstraint != "*") {
            out.push_back('@');
            out.append(d.versionConstraint);
        }
    }
    return out;
}

void DecodePackageDependenciesCsv(std::string_view csv, std::vector<AeroPackageDependency>& outDeps) {
    outDeps.clear();
    std::size_t pos = 0u;
    while (pos < csv.size()) {
        const std::size_t comma = csv.find(',', pos);
        const std::string_view item = str::Trim(
            comma == std::string_view::npos ? csv.substr(pos) : csv.substr(pos, comma - pos));
        if (!item.empty()) {
            AeroPackageDependency dep;
            ParseDependencyShorthand(item, dep);
            if (!dep.name.empty()) {
                outDeps.push_back(std::move(dep));
            }
        }
        if (comma == std::string_view::npos) break;
        pos = comma + 1u;
    }
}

bool ParseAeroPackageManifestJson(
    std::string_view jsonText,
    const std::filesystem::path& packageRootDir,
    AeroPackageManifest& outManifest,
    std::string* outError) {
    outManifest = AeroPackageManifest{};
    outManifest.packageRootDir = packageRootDir;

    if (jsonText.size() >= 3u &&
        static_cast<unsigned char>(jsonText[0]) == 0xEFu &&
        static_cast<unsigned char>(jsonText[1]) == 0xBBu &&
        static_cast<unsigned char>(jsonText[2]) == 0xBFu) {
        jsonText.remove_prefix(3u);
    }

    MiniJsonCursor cur(jsonText);
    if (!cur.Consume('{')) {
        if (outError) *outError = "aero-package.json must contain a root JSON object";
        return false;
    }

    if (!cur.Consume('}')) {
        for (;;) {
            std::string key;
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                if (outError) *outError = "Invalid key/value syntax in aero-package.json";
                return false;
            }
            if (key == "name") {
                if (!cur.ParseString(outManifest.name)) {
                    if (outError) *outError = "'name' in aero-package.json must be a string";
                    return false;
                }
            } else if (key == "version") {
                std::string verStr;
                if (!cur.ParseString(verStr) || !ParseAeroSemVer(verStr, outManifest.version)) {
                    if (outError) *outError = "Invalid semantic 'version' in aero-package.json";
                    return false;
                }
            } else if (key == "description") {
                if (!cur.ParseString(outManifest.description)) {
                    if (outError) *outError = "'description' in aero-package.json must be a string";
                    return false;
                }
            } else if (key == "resources") {
                if (!cur.ParseString(outManifest.resourceDir)) {
                    if (outError) *outError = "'resources' in aero-package.json must be a string";
                    return false;
                }
            } else if (key == "sources") {
                if (cur.Peek() == '"') {
                    std::string single;
                    if (!cur.ParseString(single)) return false;
                    outManifest.sources.push_back(std::move(single));
                } else if (!cur.ParseStringArray(outManifest.sources)) {
                    if (outError) *outError = "'sources' in aero-package.json must be an array of paths";
                    return false;
                }
            } else if (key == "xaml") {
                if (cur.Peek() == '"') {
                    std::string single;
                    if (!cur.ParseString(single)) return false;
                    outManifest.xamlSources.push_back(std::move(single));
                } else if (!cur.ParseStringArray(outManifest.xamlSources)) {
                    if (outError) *outError = "'xaml' in aero-package.json must be an array of paths";
                    return false;
                }
            } else if (key == "dependencies") {
                if (cur.Peek() == '[') {
                    (void)cur.Consume('[');
                    if (!cur.Consume(']')) {
                        for (;;) {
                            if (cur.Peek() == '"') {
                                std::string spec;
                                if (!cur.ParseString(spec)) return false;
                                AeroPackageDependency dep;
                                ParseDependencyShorthand(spec, dep);
                                if (!dep.name.empty()) outManifest.dependencies.push_back(std::move(dep));
                            } else if (cur.Consume('{')) {
                                AeroPackageDependency dep;
                                if (!cur.Consume('}')) {
                                    for (;;) {
                                        std::string dk;
                                        if (!cur.ParseString(dk) || !cur.Consume(':')) return false;
                                        if (dk == "name") {
                                            if (!cur.ParseString(dep.name)) return false;
                                        } else if (dk == "version") {
                                            if (!cur.ParseString(dep.versionConstraint)) return false;
                                        } else if (!cur.SkipValue()) {
                                            return false;
                                        }
                                        if (cur.Consume(',')) continue;
                                        if (!cur.Consume('}')) return false;
                                        break;
                                    }
                                }
                                if (!dep.name.empty()) outManifest.dependencies.push_back(std::move(dep));
                            } else {
                                if (outError) *outError = "Invalid entry in 'dependencies' array";
                                return false;
                            }
                            if (cur.Consume(',')) continue;
                            if (!cur.Consume(']')) return false;
                            break;
                        }
                    }
                } else if (cur.Consume('{')) {
                    if (!cur.Consume('}')) {
                        for (;;) {
                            AeroPackageDependency dep;
                            if (!cur.ParseString(dep.name) || !cur.Consume(':') ||
                                !cur.ParseString(dep.versionConstraint)) {
                                if (outError) *outError = "Invalid 'dependencies' map in aero-package.json";
                                return false;
                            }
                            if (!dep.name.empty()) outManifest.dependencies.push_back(std::move(dep));
                            if (cur.Consume(',')) continue;
                            if (!cur.Consume('}')) return false;
                            break;
                        }
                    }
                } else {
                    if (outError) *outError = "'dependencies' must be an array or object";
                    return false;
                }
            } else {
                if (!cur.SkipValue()) {
                    if (outError) *outError = "Malformed JSON value for key '" + key + "'";
                    return false;
                }
            }
            if (cur.Consume(',')) continue;
            if (cur.Consume('}')) break;
            if (outError) *outError = "Expected ',' or '}' in aero-package.json";
            return false;
        }
    }

    if (outManifest.name.empty()) {
        if (outError) *outError = "aero-package.json requires a non-empty 'name'";
        return false;
    }
    return true;
}

bool LoadAeroPackageManifest(
    const std::filesystem::path& dirOrManifestFile,
    AeroPackageManifest& outManifest,
    std::string* outError) {
    std::error_code ec;
    std::filesystem::path manifestPath = dirOrManifestFile;
    if (std::filesystem::is_directory(dirOrManifestFile, ec)) {
        manifestPath = dirOrManifestFile / "aero-package.json";
    }
    if (!std::filesystem::is_regular_file(manifestPath, ec)) {
        if (outError) {
            *outError = "Package manifest not found: " + manifestPath.generic_string();
        }
        return false;
    }
    std::ifstream in(manifestPath, std::ios::binary);
    if (!in.is_open()) {
        if (outError) *outError = "Unable to open package manifest: " + manifestPath.generic_string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (!ParseAeroPackageManifestJson(ss.str(), manifestPath.parent_path(), outManifest, outError)) {
        return false;
    }
    outManifest.manifestFilePath = manifestPath.lexically_normal();
    return true;
}

[[nodiscard]] bool WildcardMatchPath(std::string_view pattern, std::string_view candidate) noexcept {
    std::size_t pi = 0u;
    std::size_t ci = 0u;
    std::size_t starPi = std::string_view::npos;
    std::size_t starCi = 0u;
    bool starCrossSlash = false;

    auto normChar = [](char c) noexcept -> char {
        if (c == '\\') return '/';
        if (c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
        return c;
    };

    while (ci < candidate.size()) {
        if (pi < pattern.size() && pattern[pi] == '*') {
            const bool doubleStar = (pi + 1u < pattern.size() && pattern[pi + 1u] == '*');
            starPi = doubleStar ? (pi + 2u) : (pi + 1u);
            if (doubleStar && starPi < pattern.size() && (pattern[starPi] == '/' || pattern[starPi] == '\\')) {
                ++starPi;
            }
            pi = starPi;
            starCi = ci;
            starCrossSlash = doubleStar;
            continue;
        }
        if (pi < pattern.size() && (pattern[pi] == '?' || normChar(pattern[pi]) == normChar(candidate[ci]))) {
            if (pattern[pi] == '?' && normChar(candidate[ci]) == '/') {
                if (starPi == std::string_view::npos) return false;
            } else {
                ++pi;
                ++ci;
                continue;
            }
        }
        if (starPi != std::string_view::npos) {
            if (!starCrossSlash && normChar(candidate[starCi]) == '/') {
                return false;
            }
            ++starCi;
            ci = starCi;
            pi = starPi;
            continue;
        }
        return false;
    }
    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

void CollectAeroPackageManifestInputs(
    const AeroPackageManifest& manifest,
    std::vector<std::string>& outScriptFiles,
    std::vector<std::string>& outXamlFiles,
    std::string& outResourceDir) {
    outScriptFiles.clear();
    outXamlFiles.clear();
    outResourceDir.clear();

    const std::filesystem::path root = manifest.packageRootDir;

    std::unordered_set<std::string> seenRs;
    auto collectByRelSpec = [&](std::string_view relSpec, bool wantXaml, std::vector<std::string>& outVec, std::unordered_set<std::string>& seenSet) {
        if (relSpec.find('*') != std::string_view::npos || relSpec.find('?') != std::string_view::npos) {
            std::error_code dirEc;
            if (!std::filesystem::is_directory(root, dirEc)) return;
            std::vector<std::filesystem::path> matched;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(root, dirEc)) {
                std::error_code fEc;
                if (!entry.is_regular_file(fEc)) continue;
                const std::string ext = entry.path().extension().string();
                const bool extOk = wantXaml
                    ? (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml"))
                    : (str::EqualsIgnoreCase(ext, ".rs") || str::EqualsIgnoreCase(ext, ".cs"));
                if (!extOk) continue;
                std::error_code relEc;
                const std::string relStr = entry.path().lexically_relative(root).generic_string();
                if (WildcardMatchPath(relSpec, relStr)) {
                    matched.push_back(entry.path().lexically_normal());
                }
            }
            std::sort(matched.begin(), matched.end());
            for (const auto& f : matched) {
                const std::string norm = f.generic_string();
                if (seenSet.insert(norm).second) outVec.push_back(norm);
            }
            return;
        }
        const std::filesystem::path p = (root / relSpec).lexically_normal();
        std::error_code fEc;
        if (std::filesystem::is_regular_file(p, fEc)) {
            const std::string ext = p.extension().string();
            const bool extOk = wantXaml
                ? (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml"))
                : (str::EqualsIgnoreCase(ext, ".rs") || str::EqualsIgnoreCase(ext, ".cs"));
            if (extOk) {
                const std::string norm = p.generic_string();
                if (seenSet.insert(norm).second) outVec.push_back(norm);
            }
            return;
        }
        std::error_code dEc;
        if (std::filesystem::is_directory(p, dEc)) {
            std::vector<std::filesystem::path> found;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(p, dEc)) {
                std::error_code itemEc;
                if (!entry.is_regular_file(itemEc)) continue;
                const std::string ext = entry.path().extension().string();
                const bool extOk = wantXaml
                    ? (str::EqualsIgnoreCase(ext, ".xaml") || str::EqualsIgnoreCase(ext, ".axaml"))
                    : (str::EqualsIgnoreCase(ext, ".rs") || str::EqualsIgnoreCase(ext, ".cs"));
                if (extOk) {
                    found.push_back(entry.path().lexically_normal());
                }
            }
            std::sort(found.begin(), found.end());
            for (const auto& f : found) {
                const std::string norm = f.generic_string();
                if (seenSet.insert(norm).second) outVec.push_back(norm);
            }
        }
    };

    std::error_code probeEc;
    if (!manifest.sources.empty()) {
        for (const auto& rel : manifest.sources) {
            collectByRelSpec(rel, false, outScriptFiles, seenRs);
        }
    } else if (std::filesystem::is_directory(root / "src", probeEc)) {
        collectByRelSpec("src", false, outScriptFiles, seenRs);
    } else {
        std::error_code topEc;
        std::vector<std::filesystem::path> topRs;
        for (const auto& entry : std::filesystem::directory_iterator(root, topEc)) {
            std::error_code itemEc;
            if (!entry.is_regular_file(itemEc)) continue;
            const std::string ext = entry.path().extension().string();
            if (str::EqualsIgnoreCase(ext, ".rs") || str::EqualsIgnoreCase(ext, ".cs")) {
                topRs.push_back(entry.path().lexically_normal());
            }
        }
        std::sort(topRs.begin(), topRs.end());
        for (const auto& f : topRs) {
            const std::string norm = f.generic_string();
            if (seenRs.insert(norm).second) outScriptFiles.push_back(norm);
        }
    }

    std::unordered_set<std::string> seenXaml;
    for (const auto& xmRel : manifest.xamlSources) {
        collectByRelSpec(xmRel, true, outXamlFiles, seenXaml);
    }

    std::error_code resEc;
    if (!manifest.resourceDir.empty()) {
        const std::filesystem::path rp = (root / manifest.resourceDir).lexically_normal();
        if (std::filesystem::is_directory(rp, resEc)) {
            outResourceDir = rp.generic_string();
        }
    } else if (std::filesystem::is_directory(root / "Resources", resEc)) {
        outResourceDir = (root / "Resources").lexically_normal().generic_string();
    }
}

std::uint64_t ComputeAeroPackageHeaderChecksum64(const void* headerBytes192) noexcept {
    if (!headerBytes192) return 0u;
    AeroPackageFileHeader copy{};
    std::memcpy(&copy, headerBytes192, sizeof(copy));
    copy.headerChecksum64 = 0u;
    std::uint64_t h = 14695981039346656037ull;
    const auto* p = reinterpret_cast<const std::uint8_t*>(&copy);
    for (std::size_t i = 0u; i < sizeof(copy); ++i) {
        h ^= static_cast<std::uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

void BuildAeroPackageBinary(
    const AeroPackageBinarySpec& spec,
    std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    outBytes.resize(sizeof(AeroPackageFileHeader), 0u);

    auto align64 = [&]() {
        const std::size_t aligned = (outBytes.size() + 63u) & ~std::size_t{63u};
        outBytes.resize(aligned, 0u);
    };
    auto appendStr = [&](std::string_view sv, std::uint32_t& outOff, std::uint32_t& outLen) {
        outOff = static_cast<std::uint32_t>(outBytes.size());
        outLen = static_cast<std::uint32_t>(sv.size());
        if (!sv.empty()) {
            const auto* p = reinterpret_cast<const std::uint8_t*>(sv.data());
            outBytes.insert(outBytes.end(), p, p + sv.size());
        }
        outBytes.push_back(0u);
    };
    auto appendAlignedBlob = [&](const std::uint8_t* data, std::size_t sz, std::uint64_t& outOff) {
        if (!data || sz == 0u) {
            outOff = 0u;
            return;
        }
        align64();
        outOff = static_cast<std::uint64_t>(outBytes.size());
        outBytes.insert(outBytes.end(), data, data + sz);
    };

    AeroPackageFileHeader hdr{};
    hdr.magic = AERO_PACKAGE_FILE_MAGIC;
    hdr.abiVersion = AERO_PACKAGE_FILE_VERSION;
    hdr.headerSize = static_cast<std::uint32_t>(sizeof(AeroPackageFileHeader));
    hdr.flags = spec.flags;
    hdr.realscriptSdkCompatVersion = spec.realscriptSdkCompatVersion;
    hdr.assemblyVersionMajor = spec.version.major;
    hdr.assemblyVersionMinor = spec.version.minor;
    hdr.assemblyVersionPatch = spec.version.patch;
    hdr.hostFfiSignatureHash64 = spec.hostFfiSignatureHash64;

    appendStr(spec.assemblyName, hdr.assemblyNameOffset, hdr.assemblyNameLen);
    appendStr(spec.dependencyAssembliesCsv, hdr.dependencyCsvOffset, hdr.dependencyCsvLen);
    appendStr(spec.moduleListCsv, hdr.moduleListCsvOffset, hdr.moduleListCsvLen);
    appendStr(spec.xamlXmlnsMapCsv, hdr.xmlnsMapCsvOffset, hdr.xmlnsMapCsvLen);

    appendAlignedBlob(spec.frontendPackBytes, spec.frontendPackSize, hdr.frontendPackOffset);
    hdr.frontendPackSize = spec.frontendPackSize;
    hdr.frontendPackChecksum = spec.frontendPackChecksum;

    appendAlignedBlob(spec.bytecodeBytes, spec.bytecodeSize, hdr.bytecodeOffset);
    hdr.bytecodeSize = spec.bytecodeSize;
    hdr.bytecodeChecksum = spec.bytecodeChecksum;

    appendAlignedBlob(spec.resourcePackBytes, spec.resourcePackSize, hdr.resourcePackOffset);
    hdr.resourcePackSize = spec.resourcePackSize;
    hdr.resourcePackChecksum = spec.resourcePackChecksum;

    align64();
    hdr.headerChecksum64 = ComputeAeroPackageHeaderChecksum64(&hdr);
    std::memcpy(outBytes.data(), &hdr, sizeof(hdr));
}

} // namespace aero
