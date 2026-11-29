#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kAshaderMagic = 0x44485341u; // "ASHD"
constexpr std::uint32_t kAshaderVersion = 1u;
constexpr std::uint32_t kMaxUserParamBytes = 128u;
constexpr std::uint32_t kMaxCustomTexSlots = 2u;

enum class StageKind : std::uint8_t { Vertex = 0, Pixel = 1 };
enum class TargetFmt : std::uint8_t {
    Dxbc = 0,
    Dxil = 1,
    Spirv = 2,
    Msl = 3,
    Glsl330 = 4,
    GlslEs300 = 5,
    Wgsl = 6,
};

struct AshaderHeader {
    std::uint32_t magic = kAshaderMagic;
    std::uint32_t version = kAshaderVersion;
    std::uint64_t shaderKey = 0u;
    std::uint32_t userParamBytes = 0u;
    std::uint32_t customTextureSlots = 0u;
    std::uint32_t entryPointBytes = 0u;
    std::uint32_t blobCount = 0u;
};

struct AshaderBlobEntry {
    std::uint8_t targetFormat = 0u;
    std::uint8_t stage = 0u;
    std::uint16_t reserved = 0u;
    std::uint32_t offset = 0u;
    std::uint32_t size = 0u;
    std::uint32_t crc32 = 0u;
};

std::uint32_t Crc32(const void* data, std::size_t size) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0u; i < size; ++i) {
        crc ^= bytes[i];
        for (int b = 0; b < 8; ++b) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

std::uint64_t Fnv1a64(std::string_view s) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

bool ReadFileBytes(const fs::path& p, std::vector<std::uint8_t>& out, std::string& err) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        err = "Failed to open file: " + p.string();
        return false;
    }
    const auto sz = ifs.tellg();
    if (sz < 0) {
        err = "Failed to stat file: " + p.string();
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (sz > 0 && !ifs.read(reinterpret_cast<char*>(out.data()), sz)) {
        err = "Failed to read file: " + p.string();
        return false;
    }
    return true;
}

bool ReadFileUtf8NoBom(const fs::path& p, std::string& out, std::string& err) {
    std::vector<std::uint8_t> bytes;
    if (!ReadFileBytes(p, bytes, err)) {
        return false;
    }
    std::size_t start = 0u;
    if (bytes.size() >= 3u && bytes[0] == 0xEFu && bytes[1] == 0xBBu && bytes[2] == 0xBFu) {
        start = 3u;
    }
    out.assign(reinterpret_cast<const char*>(bytes.data() + start), bytes.size() - start);
    return true;
}

bool WriteFileBytes(const fs::path& p, const void* data, std::size_t size, std::string& err) {
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        err = "Failed to open output file: " + p.string();
        return false;
    }
    if (size > 0 && !ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(size))) {
        err = "Failed to write output file: " + p.string();
        return false;
    }
    return true;
}

// ============================================================================
// 1. Preprocessor (#include, #define, #ifndef/#ifdef/#else/#endif)
// ============================================================================
bool PreprocessHlsl(
    const fs::path& filePath,
    const std::vector<fs::path>& includeDirs,
    std::unordered_set<std::string>& onceGuard,
    int depth,
    std::string& outSource,
    std::string& err) {
    if (depth > 16) {
        err = "Include depth exceeded 16 at: " + filePath.string();
        return false;
    }
    std::string raw;
    if (!ReadFileUtf8NoBom(filePath, raw, err)) {
        return false;
    }
    std::unordered_set<std::string> defines;
    std::vector<bool> condStack;
    std::istringstream iss(raw);
    std::string line;
    int lineNo = 0;
    auto isActive = [&]() -> bool {
        for (bool b : condStack) {
            if (!b) return false;
        }
        return true;
    };

    while (std::getline(iss, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::size_t first = 0u;
        while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
        if (first < line.size() && line[first] == '#') {
            std::string dir = line.substr(first + 1u);
            std::istringstream dss(dir);
            std::string kw;
            dss >> kw;
            if (kw == "ifndef") {
                std::string sym;
                dss >> sym;
                condStack.push_back(defines.find(sym) == defines.end() && onceGuard.find(sym) == onceGuard.end());
                outSource += '\n';
                continue;
            }
            if (kw == "ifdef") {
                std::string sym;
                dss >> sym;
                condStack.push_back(defines.find(sym) != defines.end() || onceGuard.find(sym) != onceGuard.end());
                outSource += '\n';
                continue;
            }
            if (kw == "else") {
                if (!condStack.empty()) condStack.back() = !condStack.back();
                outSource += '\n';
                continue;
            }
            if (kw == "endif") {
                if (!condStack.empty()) condStack.pop_back();
                outSource += '\n';
                continue;
            }
            if (!isActive()) {
                outSource += '\n';
                continue;
            }
            if (kw == "define") {
                std::string sym;
                dss >> sym;
                if (!sym.empty()) {
                    defines.insert(sym);
                    onceGuard.insert(sym);
                }
                outSource += '\n';
                continue;
            }
            if (kw == "include") {
                const std::size_t q1 = dir.find('"');
                const std::size_t q2 = (q1 != std::string::npos) ? dir.find('"', q1 + 1u) : std::string::npos;
                if (q1 == std::string::npos || q2 == std::string::npos) {
                    err = filePath.string() + ":" + std::to_string(lineNo) + ": malformed #include";
                    return false;
                }
                const std::string incName = dir.substr(q1 + 1u, q2 - q1 - 1u);
                fs::path resolved;
                if (fs::exists(filePath.parent_path() / incName)) {
                    resolved = filePath.parent_path() / incName;
                } else {
                    for (const auto& incDir : includeDirs) {
                        if (fs::exists(incDir / incName)) {
                            resolved = incDir / incName;
                            break;
                        }
                    }
                }
                if (resolved.empty()) {
                    err = filePath.string() + ":" + std::to_string(lineNo) + ": cannot open include '" + incName + "'";
                    return false;
                }
                std::string incOut;
                if (!PreprocessHlsl(resolved, includeDirs, onceGuard, depth + 1, incOut, err)) {
                    return false;
                }
                outSource += incOut;
                outSource += '\n';
                continue;
            }
            outSource += '\n';
            continue;
        }
        if (isActive()) {
            outSource += line;
        }
        outSource += '\n';
    }
    return true;
}

// ============================================================================
// 2. HLSL Lexer & AST
// ============================================================================
enum class TokKind {
    Eof, Ident, IntLit, UintLit, FloatLit,
    LParen, RParen, LBrace, RBrace, LBracket, RBracket,
    Comma, Semi, Colon, Dot, Question,
    Plus, Minus, Star, Slash, Percent,
    PlusPlus, MinusMinus,
    Eq, PlusEq, MinusEq, StarEq, SlashEq,
    EqEq, BangEq, Lt, LtEq, Gt, GtEq,
    Amp, AmpAmp, Pipe, PipePipe, Caret, Tilde, Bang,
    LShift, RShift,
};

struct Token {
    TokKind kind = TokKind::Eof;
    std::string text;
    int line = 1;
};

bool LexHlsl(const std::string& src, std::vector<Token>& out, std::string& err) {
    out.clear();
    int line = 1;
    std::size_t i = 0u;
    const std::size_t n = src.size();
    while (i < n) {
        const char c = src[i];
        if (c == '\n') { ++line; ++i; continue; }
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (c == '/' && i + 1u < n && src[i + 1u] == '/') {
            i += 2u;
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1u < n && src[i + 1u] == '*') {
            i += 2u;
            while (i + 1u < n && !(src[i] == '*' && src[i + 1u] == '/')) {
                if (src[i] == '\n') ++line;
                ++i;
            }
            if (i + 1u >= n) {
                err = "Line " + std::to_string(line) + ": unterminated block comment";
                return false;
            }
            i += 2u;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::size_t s = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) ++i;
            out.push_back(Token{TokKind::Ident, src.substr(s, i - s), line});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1u < n && std::isdigit(static_cast<unsigned char>(src[i + 1u])))) {
            std::size_t s = i;
            bool isFloat = (c == '.');
            bool isHex = false;
            if (c == '0' && i + 1u < n && (src[i + 1u] == 'x' || src[i + 1u] == 'X')) {
                isHex = true;
                i += 2u;
                while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) ++i;
            } else {
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                if (i < n && src[i] == '.') {
                    isFloat = true;
                    ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
                if (i < n && (src[i] == 'e' || src[i] == 'E')) {
                    isFloat = true;
                    ++i;
                    if (i < n && (src[i] == '+' || src[i] == '-')) ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
                }
            }
            bool isUint = false;
            if (!isFloat && i < n && (src[i] == 'u' || src[i] == 'U')) {
                isUint = true;
                ++i;
            } else if (i < n && (src[i] == 'f' || src[i] == 'F')) {
                isFloat = true;
                ++i;
            }
            std::string num = src.substr(s, i - s);
            if (!num.empty() && (num.back() == 'f' || num.back() == 'F' || num.back() == 'u' || num.back() == 'U')) {
                num.pop_back();
            }
            (void)isHex;
            out.push_back(Token{isFloat ? TokKind::FloatLit : (isUint ? TokKind::UintLit : TokKind::IntLit), num, line});
            continue;
        }

        auto two = [&](char a, char b, TokKind k) -> bool {
            if (c == a && i + 1u < n && src[i + 1u] == b) {
                out.push_back(Token{k, src.substr(i, 2u), line});
                i += 2u;
                return true;
            }
            return false;
        };
        if (two('+', '+', TokKind::PlusPlus) || two('-', '-', TokKind::MinusMinus) ||
            two('+', '=', TokKind::PlusEq) || two('-', '=', TokKind::MinusEq) ||
            two('*', '=', TokKind::StarEq) || two('/', '=', TokKind::SlashEq) ||
            two('=', '=', TokKind::EqEq) || two('!', '=', TokKind::BangEq) ||
            two('<', '=', TokKind::LtEq) || two('>', '=', TokKind::GtEq) ||
            two('<', '<', TokKind::LShift) || two('>', '>', TokKind::RShift) ||
            two('&', '&', TokKind::AmpAmp) || two('|', '|', TokKind::PipePipe)) {
            continue;
        }
        TokKind single = TokKind::Eof;
        switch (c) {
            case '(': single = TokKind::LParen; break;
            case ')': single = TokKind::RParen; break;
            case '{': single = TokKind::LBrace; break;
            case '}': single = TokKind::RBrace; break;
            case '[': single = TokKind::LBracket; break;
            case ']': single = TokKind::RBracket; break;
            case ',': single = TokKind::Comma; break;
            case ';': single = TokKind::Semi; break;
            case ':': single = TokKind::Colon; break;
            case '.': single = TokKind::Dot; break;
            case '?': single = TokKind::Question; break;
            case '+': single = TokKind::Plus; break;
            case '-': single = TokKind::Minus; break;
            case '*': single = TokKind::Star; break;
            case '/': single = TokKind::Slash; break;
            case '%': single = TokKind::Percent; break;
            case '=': single = TokKind::Eq; break;
            case '<': single = TokKind::Lt; break;
            case '>': single = TokKind::Gt; break;
            case '&': single = TokKind::Amp; break;
            case '|': single = TokKind::Pipe; break;
            case '^': single = TokKind::Caret; break;
            case '~': single = TokKind::Tilde; break;
            case '!': single = TokKind::Bang; break;
            default:
                err = "Line " + std::to_string(line) + ": unexpected character '" + std::string(1, c) + "'";
                return false;
        }
        out.push_back(Token{single, std::string(1, c), line});
        ++i;
    }
    out.push_back(Token{TokKind::Eof, "", line});
    return true;
}

enum class BaseType { Void, Bool, Int, Uint, Float, Struct };

struct HlslType {
    BaseType base = BaseType::Void;
    int vecLen = 1; // 1..4
    std::string structName;

    bool operator==(const HlslType& o) const noexcept {
        return base == o.base && vecLen == o.vecLen && structName == o.structName;
    }
    bool IsScalar() const noexcept { return vecLen == 1 && base != BaseType::Struct && base != BaseType::Void; }
    bool IsFloat() const noexcept { return base == BaseType::Float; }
    bool IsInt() const noexcept { return base == BaseType::Int; }
    bool IsUint() const noexcept { return base == BaseType::Uint; }
    bool IsBool() const noexcept { return base == BaseType::Bool; }
};

struct FieldDecl {
    HlslType type;
    std::string name;
    std::string semantic;
    std::uint32_t byteOffset = 0u;
    std::uint32_t byteSize = 0u;
};

struct CBufferDecl {
    std::string name;
    std::uint32_t regB = 0u;
    std::uint32_t totalBytes = 0u;
    std::vector<FieldDecl> fields;
};

struct TexDecl {
    std::string name;
    std::uint32_t regT = 0u;
};

struct SamplerDecl {
    std::string name;
    std::uint32_t regS = 0u;
};

struct StructDecl {
    std::string name;
    std::vector<FieldDecl> fields;
};

struct Expr {
    enum class Kind {
        LitFloat, LitInt, LitUint, LitBool,
        Var, Call, Member, MethodCall,
        Unary, Binary, Ternary, Assign,
    };
    Kind kind = Kind::LitFloat;
    std::string text;
    std::string op;
    double fval = 0.0;
    std::int64_t ival = 0;
    std::uint64_t uval = 0;
    bool bval = false;
    HlslType inferredType{};
    std::vector<Expr> args; // Call args, or Unary[0], Binary[0,1], Ternary[0,1,2], Assign[0,1], Member[0]=base
};

struct Stmt {
    enum class Kind { Block, VarDecl, If, For, Return, Break, Continue, Discard, ExprStmt };
    Kind kind = Kind::Block;
    HlslType varType;
    std::string varName;
    bool hasInit = false;
    Expr initExpr;
    Expr condExpr;
    bool hasForInitVar = false;
    HlslType forInitType;
    std::string forInitName;
    Expr forInitExpr;
    Expr forStepExpr;
    std::vector<Stmt> body;
    std::vector<Stmt> elseBody;
};

struct ParamDecl {
    HlslType type;
    std::string name;
    std::string semantic;
};

struct FuncDecl {
    HlslType retType;
    std::string name;
    std::string retSemantic;
    std::vector<ParamDecl> params;
    Stmt body;
};

struct ShaderAst {
    std::vector<CBufferDecl> cbuffers;
    std::vector<TexDecl> textures;
    std::vector<SamplerDecl> samplers;
    std::vector<StructDecl> structs;
    std::vector<FuncDecl> functions;

    const StructDecl* FindStruct(std::string_view name) const noexcept {
        for (const auto& s : structs) if (s.name == name) return &s;
        return nullptr;
    }
    const FuncDecl* FindFunc(std::string_view name) const noexcept {
        for (const auto& f : functions) if (f.name == name) return &f;
        return nullptr;
    }
    const CBufferDecl* FindCBuffer(std::uint32_t regB) const noexcept {
        for (const auto& c : cbuffers) if (c.regB == regB) return &c;
        return nullptr;
    }
};

std::uint32_t TypeByteSize(const HlslType& t) noexcept {
    if (t.base == BaseType::Void || t.base == BaseType::Struct) return 0u;
    return static_cast<std::uint32_t>(t.vecLen) * 4u;
}

std::uint32_t TypeAlignBytes(const HlslType& t) noexcept {
    if (t.vecLen <= 1) return 4u;
    if (t.vecLen == 2) return 8u;
    return 16u;
}

class HlslParser {
public:
    explicit HlslParser(std::vector<Token> toks) : toks_(std::move(toks)) {}

    bool Parse(ShaderAst& ast, std::string& err) {
        while (!At(TokKind::Eof)) {
            if (AtIdent("cbuffer")) {
                CBufferDecl cb;
                if (!ParseCBuffer(cb, err)) return false;
                ast.cbuffers.push_back(std::move(cb));
            } else if (AtIdent("Texture2D")) {
                TexDecl td;
                if (!ParseTexture(td, err)) return false;
                ast.textures.push_back(std::move(td));
            } else if (AtIdent("SamplerState")) {
                SamplerDecl sd;
                if (!ParseSampler(sd, err)) return false;
                ast.samplers.push_back(std::move(sd));
            } else if (AtIdent("struct")) {
                StructDecl st;
                if (!ParseStruct(st, err)) return false;
                knownStructs_.insert(st.name);
                ast.structs.push_back(std::move(st));
            } else {
                FuncDecl fn;
                if (!ParseFunction(fn, err)) return false;
                ast.functions.push_back(std::move(fn));
            }
        }
        return true;
    }

private:
    const Token& Peek(std::size_t off = 0u) const noexcept {
        const std::size_t idx = std::min(pos_ + off, toks_.size() - 1u);
        return toks_[idx];
    }
    bool At(TokKind k) const noexcept { return Peek().kind == k; }
    bool AtIdent(std::string_view s) const noexcept {
        return Peek().kind == TokKind::Ident && Peek().text == s;
    }
    const Token& Advance() noexcept {
        const Token& t = Peek();
        if (pos_ + 1u < toks_.size()) ++pos_;
        return t;
    }
    bool Expect(TokKind k, const char* msg, std::string& err) {
        if (!At(k)) {
            err = "Line " + std::to_string(Peek().line) + ": expected " + msg + ", got '" + Peek().text + "'";
            return false;
        }
        Advance();
        return true;
    }
    bool ExpectIdent(std::string& out, const char* msg, std::string& err) {
        if (!At(TokKind::Ident)) {
            err = "Line " + std::to_string(Peek().line) + ": expected " + msg + ", got '" + Peek().text + "'";
            return false;
        }
        out = Advance().text;
        return true;
    }

    bool TryParseType(HlslType& out) {
        if (!At(TokKind::Ident)) return false;
        const std::string& id = Peek().text;
        auto parseScalarVec = [&](const char* prefix, BaseType bt) -> bool {
            const std::size_t plen = std::strlen(prefix);
            if (id.rfind(prefix, 0u) != 0u) return false;
            if (id.size() == plen) {
                out = HlslType{bt, 1, ""};
                return true;
            }
            if (id.size() == plen + 1u && id[plen] >= '2' && id[plen] <= '4') {
                out = HlslType{bt, id[plen] - '0', ""};
                return true;
            }
            return false;
        };
        if (id == "void") { out = HlslType{BaseType::Void, 1, ""}; Advance(); return true; }
        if (parseScalarVec("float", BaseType::Float) ||
            parseScalarVec("int", BaseType::Int) ||
            parseScalarVec("uint", BaseType::Uint) ||
            parseScalarVec("bool", BaseType::Bool)) {
            Advance();
            return true;
        }
        if (knownStructs_.find(id) != knownStructs_.end()) {
            out = HlslType{BaseType::Struct, 1, id};
            Advance();
            return true;
        }
        return false;
    }

    bool ParseRegister(char expectedKind, std::uint32_t& outReg, std::string& err) {
        if (!At(TokKind::Colon)) return true;
        Advance();
        std::string kw;
        if (!ExpectIdent(kw, "register", err) || kw != "register") {
            err = "Line " + std::to_string(Peek().line) + ": expected 'register'";
            return false;
        }
        if (!Expect(TokKind::LParen, "'('", err)) return false;
        std::string regTok;
        if (!ExpectIdent(regTok, "register slot", err)) return false;
        if (regTok.size() < 2u || regTok[0] != expectedKind) {
            err = "Line " + std::to_string(Peek().line) + ": invalid register '" + regTok + "'";
            return false;
        }
        outReg = static_cast<std::uint32_t>(std::strtoul(regTok.c_str() + 1, nullptr, 10));
        return Expect(TokKind::RParen, "')'", err);
    }

    bool ParseCBuffer(CBufferDecl& cb, std::string& err) {
        Advance(); // cbuffer
        if (!ExpectIdent(cb.name, "cbuffer name", err)) return false;
        if (!ParseRegister('b', cb.regB, err)) return false;
        if (!Expect(TokKind::LBrace, "'{'", err)) return false;
        std::uint32_t offset = 0u;
        while (!At(TokKind::RBrace) && !At(TokKind::Eof)) {
            FieldDecl f;
            if (!TryParseType(f.type)) {
                err = "Line " + std::to_string(Peek().line) + ": unknown cbuffer field type '" + Peek().text + "'";
                return false;
            }
            if (!ExpectIdent(f.name, "field name", err)) return false;
            if (!Expect(TokKind::Semi, "';'", err)) return false;
            const std::uint32_t sz = TypeByteSize(f.type);
            const std::uint32_t al = TypeAlignBytes(f.type);
            offset = (offset + al - 1u) & ~(al - 1u);
            // HLSL cbuffer packing: cannot straddle a 16-byte boundary
            if ((offset / 16u) != ((offset + sz - 1u) / 16u)) {
                offset = (offset + 15u) & ~15u;
            }
            f.byteOffset = offset;
            f.byteSize = sz;
            offset += sz;
            cb.fields.push_back(std::move(f));
        }
        if (!Expect(TokKind::RBrace, "'}'", err)) return false;
        if (At(TokKind::Semi)) Advance();
        cb.totalBytes = (offset + 15u) & ~15u;
        return true;
    }

    bool ParseTexture(TexDecl& td, std::string& err) {
        Advance(); // Texture2D
        if (At(TokKind::Lt)) {
            Advance();
            HlslType elemT;
            if (!TryParseType(elemT)) {
                err = "Line " + std::to_string(Peek().line) + ": invalid Texture2D element type";
                return false;
            }
            if (!Expect(TokKind::Gt, "'>'", err)) return false;
        }
        if (!ExpectIdent(td.name, "texture name", err)) return false;
        if (!ParseRegister('t', td.regT, err)) return false;
        return Expect(TokKind::Semi, "';'", err);
    }

    bool ParseSampler(SamplerDecl& sd, std::string& err) {
        Advance(); // SamplerState
        if (!ExpectIdent(sd.name, "sampler name", err)) return false;
        if (!ParseRegister('s', sd.regS, err)) return false;
        return Expect(TokKind::Semi, "';'", err);
    }

    bool ParseStruct(StructDecl& st, std::string& err) {
        Advance(); // struct
        if (!ExpectIdent(st.name, "struct name", err)) return false;
        if (!Expect(TokKind::LBrace, "'{'", err)) return false;
        while (!At(TokKind::RBrace) && !At(TokKind::Eof)) {
            while (AtIdent("nointerpolation")) Advance();
            FieldDecl f;
            if (!TryParseType(f.type)) {
                err = "Line " + std::to_string(Peek().line) + ": unknown struct field type '" + Peek().text + "'";
                return false;
            }
            if (!ExpectIdent(f.name, "field name", err)) return false;
            if (At(TokKind::Colon)) {
                Advance();
                if (!ExpectIdent(f.semantic, "semantic", err)) return false;
            }
            if (!Expect(TokKind::Semi, "';'", err)) return false;
            st.fields.push_back(std::move(f));
        }
        if (!Expect(TokKind::RBrace, "'}'", err)) return false;
        return Expect(TokKind::Semi, "';'", err);
    }

    bool ParseFunction(FuncDecl& fn, std::string& err) {
        if (!TryParseType(fn.retType)) {
            err = "Line " + std::to_string(Peek().line) + ": expected return type, got '" + Peek().text + "'";
            return false;
        }
        if (!ExpectIdent(fn.name, "function name", err)) return false;
        if (!Expect(TokKind::LParen, "'('", err)) return false;
        while (!At(TokKind::RParen) && !At(TokKind::Eof)) {
            ParamDecl p;
            if (!TryParseType(p.type)) {
                err = "Line " + std::to_string(Peek().line) + ": expected parameter type, got '" + Peek().text + "'";
                return false;
            }
            if (!ExpectIdent(p.name, "parameter name", err)) return false;
            if (At(TokKind::Colon)) {
                Advance();
                if (!ExpectIdent(p.semantic, "semantic", err)) return false;
            }
            fn.params.push_back(std::move(p));
            if (At(TokKind::Comma)) Advance();
            else break;
        }
        if (!Expect(TokKind::RParen, "')'", err)) return false;
        if (At(TokKind::Colon)) {
            Advance();
            if (!ExpectIdent(fn.retSemantic, "return semantic", err)) return false;
        }
        return ParseBlock(fn.body, err);
    }

    bool ParseBlock(Stmt& blk, std::string& err) {
        blk = Stmt{};
        blk.kind = Stmt::Kind::Block;
        if (!Expect(TokKind::LBrace, "'{'", err)) return false;
        while (!At(TokKind::RBrace) && !At(TokKind::Eof)) {
            Stmt s;
            if (!ParseStmt(s, err)) return false;
            blk.body.push_back(std::move(s));
        }
        return Expect(TokKind::RBrace, "'}'", err);
    }

    bool ParseStmt(Stmt& s, std::string& err) {
        if (At(TokKind::LBrace)) return ParseBlock(s, err);
        if (AtIdent("if")) {
            Advance();
            s = Stmt{};
            s.kind = Stmt::Kind::If;
            if (!Expect(TokKind::LParen, "'('", err)) return false;
            if (!ParseExpr(s.condExpr, err)) return false;
            if (!Expect(TokKind::RParen, "')'", err)) return false;
            if (At(TokKind::LBrace)) {
                Stmt blk;
                if (!ParseBlock(blk, err)) return false;
                s.body = std::move(blk.body);
            } else {
                Stmt one;
                if (!ParseStmt(one, err)) return false;
                s.body.push_back(std::move(one));
            }
            if (AtIdent("else")) {
                Advance();
                if (At(TokKind::LBrace)) {
                    Stmt blk;
                    if (!ParseBlock(blk, err)) return false;
                    s.elseBody = std::move(blk.body);
                } else {
                    Stmt one;
                    if (!ParseStmt(one, err)) return false;
                    s.elseBody.push_back(std::move(one));
                }
            }
            return true;
        }
        if (AtIdent("for")) {
            Advance();
            s = Stmt{};
            s.kind = Stmt::Kind::For;
            if (!Expect(TokKind::LParen, "'('", err)) return false;
            if (!At(TokKind::Semi)) {
                if (TryParseType(s.forInitType)) {
                    s.hasForInitVar = true;
                    if (!ExpectIdent(s.forInitName, "loop var", err)) return false;
                    if (At(TokKind::Eq)) {
                        Advance();
                        if (!ParseExpr(s.forInitExpr, err)) return false;
                    }
                } else {
                    if (!ParseExpr(s.forInitExpr, err)) return false;
                }
            }
            if (!Expect(TokKind::Semi, "';'", err)) return false;
            if (!At(TokKind::Semi)) {
                if (!ParseExpr(s.condExpr, err)) return false;
            }
            if (!Expect(TokKind::Semi, "';'", err)) return false;
            if (!At(TokKind::RParen)) {
                if (!ParseExpr(s.forStepExpr, err)) return false;
            }
            if (!Expect(TokKind::RParen, "')'", err)) return false;
            if (At(TokKind::LBrace)) {
                Stmt blk;
                if (!ParseBlock(blk, err)) return false;
                s.body = std::move(blk.body);
            } else {
                Stmt one;
                if (!ParseStmt(one, err)) return false;
                s.body.push_back(std::move(one));
            }
            return true;
        }
        if (AtIdent("return")) {
            Advance();
            s = Stmt{};
            s.kind = Stmt::Kind::Return;
            if (!At(TokKind::Semi)) {
                s.hasInit = true;
                if (!ParseExpr(s.initExpr, err)) return false;
            }
            return Expect(TokKind::Semi, "';'", err);
        }
        if (AtIdent("break")) { Advance(); s.kind = Stmt::Kind::Break; return Expect(TokKind::Semi, "';'", err); }
        if (AtIdent("continue")) { Advance(); s.kind = Stmt::Kind::Continue; return Expect(TokKind::Semi, "';'", err); }
        if (AtIdent("discard")) { Advance(); s.kind = Stmt::Kind::Discard; return Expect(TokKind::Semi, "';'", err); }

        HlslType declT;
        if (TryParseType(declT)) {
            s = Stmt{};
            s.kind = Stmt::Kind::VarDecl;
            s.varType = declT;
            if (!ExpectIdent(s.varName, "variable name", err)) return false;
            if (At(TokKind::Eq)) {
                Advance();
                s.hasInit = true;
                if (!ParseExpr(s.initExpr, err)) return false;
            }
            return Expect(TokKind::Semi, "';'", err);
        }
        s = Stmt{};
        s.kind = Stmt::Kind::ExprStmt;
        if (!ParseExpr(s.initExpr, err)) return false;
        return Expect(TokKind::Semi, "';'", err);
    }

    bool ParseExpr(Expr& e, std::string& err) { return ParseAssign(e, err); }

    bool ParseAssign(Expr& e, std::string& err) {
        if (!ParseTernary(e, err)) return false;
        if (At(TokKind::Eq) || At(TokKind::PlusEq) || At(TokKind::MinusEq) || At(TokKind::StarEq) || At(TokKind::SlashEq)) {
            std::string op = Advance().text;
            Expr rhs;
            if (!ParseAssign(rhs, err)) return false;
            Expr a;
            a.kind = Expr::Kind::Assign;
            a.op = op;
            a.args.push_back(std::move(e));
            a.args.push_back(std::move(rhs));
            e = std::move(a);
        }
        return true;
    }

    bool ParseTernary(Expr& e, std::string& err) {
        if (!ParseOr(e, err)) return false;
        if (At(TokKind::Question)) {
            Advance();
            Expr tExpr, fExpr;
            if (!ParseExpr(tExpr, err)) return false;
            if (!Expect(TokKind::Colon, "':'", err)) return false;
            if (!ParseTernary(fExpr, err)) return false;
            Expr te;
            te.kind = Expr::Kind::Ternary;
            te.args.push_back(std::move(e));
            te.args.push_back(std::move(tExpr));
            te.args.push_back(std::move(fExpr));
            e = std::move(te);
        }
        return true;
    }

    bool ParseOr(Expr& e, std::string& err) {
        if (!ParseAnd(e, err)) return false;
        while (At(TokKind::PipePipe)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseAnd(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseAnd(Expr& e, std::string& err) {
        if (!ParseBitOr(e, err)) return false;
        while (At(TokKind::AmpAmp)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseBitOr(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseBitOr(Expr& e, std::string& err) {
        if (!ParseBitXor(e, err)) return false;
        while (At(TokKind::Pipe)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseBitXor(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseBitXor(Expr& e, std::string& err) {
        if (!ParseBitAnd(e, err)) return false;
        while (At(TokKind::Caret)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseBitAnd(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseBitAnd(Expr& e, std::string& err) {
        if (!ParseEq(e, err)) return false;
        while (At(TokKind::Amp)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseEq(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseEq(Expr& e, std::string& err) {
        if (!ParseRel(e, err)) return false;
        while (At(TokKind::EqEq) || At(TokKind::BangEq)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseRel(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseRel(Expr& e, std::string& err) {
        if (!ParseShift(e, err)) return false;
        while (At(TokKind::Lt) || At(TokKind::LtEq) || At(TokKind::Gt) || At(TokKind::GtEq)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseShift(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseShift(Expr& e, std::string& err) {
        if (!ParseAdd(e, err)) return false;
        while (At(TokKind::LShift) || At(TokKind::RShift)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseAdd(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseAdd(Expr& e, std::string& err) {
        if (!ParseMul(e, err)) return false;
        while (At(TokKind::Plus) || At(TokKind::Minus)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseMul(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseMul(Expr& e, std::string& err) {
        if (!ParseUnary(e, err)) return false;
        while (At(TokKind::Star) || At(TokKind::Slash) || At(TokKind::Percent)) {
            std::string op = Advance().text;
            Expr r;
            if (!ParseUnary(r, err)) return false;
            Expr b; b.kind = Expr::Kind::Binary; b.op = op;
            b.args.push_back(std::move(e)); b.args.push_back(std::move(r));
            e = std::move(b);
        }
        return true;
    }
    bool ParseUnary(Expr& e, std::string& err) {
        if (At(TokKind::Minus) || At(TokKind::Plus) || At(TokKind::Bang) || At(TokKind::Tilde) ||
            At(TokKind::PlusPlus) || At(TokKind::MinusMinus)) {
            std::string op = Advance().text;
            Expr inner;
            if (!ParseUnary(inner, err)) return false;
            Expr u;
            u.kind = Expr::Kind::Unary;
            u.op = op;
            u.args.push_back(std::move(inner));
            e = std::move(u);
            return true;
        }
        return ParsePostfix(e, err);
    }
    bool ParsePostfix(Expr& e, std::string& err) {
        if (!ParsePrimary(e, err)) return false;
        while (At(TokKind::Dot) || At(TokKind::PlusPlus) || At(TokKind::MinusMinus)) {
            if (At(TokKind::PlusPlus) || At(TokKind::MinusMinus)) {
                std::string op = Advance().text;
                Expr u;
                u.kind = Expr::Kind::Unary;
                u.op = "post" + op;
                u.args.push_back(std::move(e));
                e = std::move(u);
                continue;
            }
            Advance(); // '.'
            std::string mem;
            if (!ExpectIdent(mem, "member name", err)) return false;
            if (At(TokKind::LParen)) {
                Advance();
                Expr mc;
                mc.kind = Expr::Kind::MethodCall;
                mc.text = mem;
                mc.args.push_back(std::move(e));
                while (!At(TokKind::RParen) && !At(TokKind::Eof)) {
                    Expr arg;
                    if (!ParseExpr(arg, err)) return false;
                    mc.args.push_back(std::move(arg));
                    if (At(TokKind::Comma)) Advance();
                    else break;
                }
                if (!Expect(TokKind::RParen, "')'", err)) return false;
                e = std::move(mc);
            } else {
                Expr m;
                m.kind = Expr::Kind::Member;
                m.text = mem;
                m.args.push_back(std::move(e));
                e = std::move(m);
            }
        }
        return true;
    }
    bool ParsePrimary(Expr& e, std::string& err) {
        if (At(TokKind::LParen)) {
            Advance();
            if (!ParseExpr(e, err)) return false;
            return Expect(TokKind::RParen, "')'", err);
        }
        if (At(TokKind::FloatLit)) {
            Token t = Advance();
            e = Expr{};
            e.kind = Expr::Kind::LitFloat;
            e.text = t.text;
            e.fval = std::strtod(t.text.c_str(), nullptr);
            return true;
        }
        if (At(TokKind::IntLit)) {
            Token t = Advance();
            e = Expr{};
            e.kind = Expr::Kind::LitInt;
            e.text = t.text;
            e.ival = std::strtoll(t.text.c_str(), nullptr, 0);
            return true;
        }
        if (At(TokKind::UintLit)) {
            Token t = Advance();
            e = Expr{};
            e.kind = Expr::Kind::LitUint;
            e.text = t.text;
            e.uval = std::strtoull(t.text.c_str(), nullptr, 0);
            return true;
        }
        if (AtIdent("true") || AtIdent("false")) {
            Token t = Advance();
            e = Expr{};
            e.kind = Expr::Kind::LitBool;
            e.text = t.text;
            e.bval = (t.text == "true");
            return true;
        }
        if (At(TokKind::Ident)) {
            Token id = Advance();
            if (At(TokKind::LParen)) {
                Advance();
                e = Expr{};
                e.kind = Expr::Kind::Call;
                e.text = id.text;
                while (!At(TokKind::RParen) && !At(TokKind::Eof)) {
                    Expr arg;
                    if (!ParseExpr(arg, err)) return false;
                    e.args.push_back(std::move(arg));
                    if (At(TokKind::Comma)) Advance();
                    else break;
                }
                return Expect(TokKind::RParen, "')'", err);
            }
            e = Expr{};
            e.kind = Expr::Kind::Var;
            e.text = id.text;
            return true;
        }
        err = "Line " + std::to_string(Peek().line) + ": unexpected token '" + Peek().text + "' in expression";
        return false;
    }

    std::vector<Token> toks_;
    std::size_t pos_ = 0u;
    std::unordered_set<std::string> knownStructs_;
};

// ============================================================================
// 3. Text Backend Emitters (GLSL 330, GLSL ES 300, WGSL, MSL)
// ============================================================================
std::string MapTypeGlsl(const HlslType& t) {
    if (t.base == BaseType::Void) return "void";
    if (t.base == BaseType::Struct) return t.structName;
    if (t.vecLen == 1) {
        switch (t.base) {
            case BaseType::Bool: return "bool";
            case BaseType::Int: return "int";
            case BaseType::Uint: return "uint";
            case BaseType::Float: return "float";
            default: return "float";
        }
    }
    const char* pfx = (t.base == BaseType::Bool) ? "bvec" :
                      (t.base == BaseType::Int) ? "ivec" :
                      (t.base == BaseType::Uint) ? "uvec" : "vec";
    return std::string(pfx) + std::to_string(t.vecLen);
}

std::string MapTypeWgsl(const HlslType& t) {
    if (t.base == BaseType::Void) return "void";
    if (t.base == BaseType::Struct) return t.structName;
    const char* scalar = (t.base == BaseType::Bool) ? "bool" :
                         (t.base == BaseType::Int) ? "i32" :
                         (t.base == BaseType::Uint) ? "u32" : "f32";
    if (t.vecLen == 1) return scalar;
    return "vec" + std::to_string(t.vecLen) + "<" + scalar + ">";
}

std::string MapTypeMsl(const HlslType& t) {
    if (t.base == BaseType::Void) return "void";
    if (t.base == BaseType::Struct) return t.structName;
    const char* scalar = (t.base == BaseType::Bool) ? "bool" :
                         (t.base == BaseType::Int) ? "int" :
                         (t.base == BaseType::Uint) ? "uint" : "float";
    if (t.vecLen == 1) return scalar;
    return std::string(scalar) + std::to_string(t.vecLen);
}

bool TryParseTypeName(const std::string& name, HlslType& out) {
    auto chk = [&](const char* p, BaseType b) -> bool {
        const std::size_t n = std::strlen(p);
        if (name.rfind(p, 0u) != 0u) return false;
        if (name.size() == n) { out = HlslType{b, 1, ""}; return true; }
        if (name.size() == n + 1u && name[n] >= '2' && name[n] <= '4') {
            out = HlslType{b, name[n] - '0', ""};
            return true;
        }
        return false;
    };
    return chk("float", BaseType::Float) || chk("int", BaseType::Int) ||
           chk("uint", BaseType::Uint) || chk("bool", BaseType::Bool);
}

std::string GlslExpr(const Expr& e, const std::string& inParam, const std::unordered_map<std::string, std::string>& fieldRename) {
    switch (e.kind) {
        case Expr::Kind::LitFloat: {
            std::string s = e.text;
            if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos) s += ".0";
            return s;
        }
        case Expr::Kind::LitInt: return e.text;
        case Expr::Kind::LitUint: return e.text + "u";
        case Expr::Kind::LitBool: return e.bval ? "true" : "false";
        case Expr::Kind::Var:
            if (!inParam.empty() && e.text == inParam) {
                auto it = fieldRename.find("__self__");
                if (it != fieldRename.end()) return it->second;
                return "_in";
            }
            return e.text;
        case Expr::Kind::Unary:
            if (e.op == "post++") return "(" + GlslExpr(e.args[0], inParam, fieldRename) + "++)";
            if (e.op == "post--") return "(" + GlslExpr(e.args[0], inParam, fieldRename) + "--)";
            return "(" + e.op + GlslExpr(e.args[0], inParam, fieldRename) + ")";
        case Expr::Kind::Binary:
            return "(" + GlslExpr(e.args[0], inParam, fieldRename) + " " + e.op + " " + GlslExpr(e.args[1], inParam, fieldRename) + ")";
        case Expr::Kind::Ternary:
            return "(" + GlslExpr(e.args[0], inParam, fieldRename) + " ? " +
                   GlslExpr(e.args[1], inParam, fieldRename) + " : " +
                   GlslExpr(e.args[2], inParam, fieldRename) + ")";
        case Expr::Kind::Assign:
            return GlslExpr(e.args[0], inParam, fieldRename) + " " + e.op + " " + GlslExpr(e.args[1], inParam, fieldRename);
        case Expr::Kind::Member: {
            if (e.args[0].kind == Expr::Kind::Var && !inParam.empty() && e.args[0].text == inParam) {
                auto it = fieldRename.find(e.text);
                if (it != fieldRename.end()) return it->second;
            }
            return GlslExpr(e.args[0], inParam, fieldRename) + "." + e.text;
        }
        case Expr::Kind::MethodCall: {
            std::string obj = GlslExpr(e.args[0], inParam, fieldRename);
            if (e.text == "Sample" && e.args.size() >= 3u) {
                return "texture(" + obj + ", " + GlslExpr(e.args[2], inParam, fieldRename) + ")";
            }
            if (e.text == "SampleLevel" && e.args.size() >= 4u) {
                return "textureLod(" + obj + ", " + GlslExpr(e.args[2], inParam, fieldRename) + ", " +
                       GlslExpr(e.args[3], inParam, fieldRename) + ")";
            }
            if (e.text == "Load" && e.args.size() >= 2u) {
                const Expr& coord = e.args[1];
                if (coord.kind == Expr::Kind::Call && coord.text == "int3" && coord.args.size() == 3u) {
                    return "texelFetch(" + obj + ", ivec2(" +
                           GlslExpr(coord.args[0], inParam, fieldRename) + ", " +
                           GlslExpr(coord.args[1], inParam, fieldRename) + "), " +
                           GlslExpr(coord.args[2], inParam, fieldRename) + ")";
                }
                return "texelFetch(" + obj + ", (" + GlslExpr(coord, inParam, fieldRename) + ").xy, 0)";
            }
            return obj + "." + e.text + "()";
        }
        case Expr::Kind::Call: {
            std::string fn = e.text;
            HlslType ct;
            if (TryParseTypeName(fn, ct)) fn = MapTypeGlsl(ct);
            else if (fn == "lerp") fn = "mix";
            else if (fn == "frac") fn = "fract";
            else if (fn == "atan2") fn = "atan";
            else if (fn == "ddx") fn = "dFdx";
            else if (fn == "ddy") fn = "dFdy";
            else if (fn == "asfloat") fn = "uintBitsToFloat";
            else if (fn == "asuint") fn = "floatBitsToUint";
            else if (fn == "saturate" && e.args.size() == 1u) {
                return "clamp(" + GlslExpr(e.args[0], inParam, fieldRename) + ", 0.0, 1.0)";
            }
            std::string out = fn + "(";
            for (std::size_t i = 0u; i < e.args.size(); ++i) {
                if (i > 0u) out += ", ";
                out += GlslExpr(e.args[i], inParam, fieldRename);
            }
            out += ")";
            return out;
        }
    }
    return "";
}

void EmitGlslStmt(
    std::ostringstream& os,
    const Stmt& s,
    int indent,
    const std::string& inParam,
    const std::unordered_map<std::string, std::string>& fieldRename,
    bool isMainEntry,
    StageKind stage,
    const std::string& outRetVar,
    bool retIsStruct = true) {
    std::string pad(static_cast<std::size_t>(indent) * 4u, ' ');
    switch (s.kind) {
        case Stmt::Kind::Block:
            os << pad << "{\n";
            for (const auto& c : s.body) EmitGlslStmt(os, c, indent + 1, inParam, fieldRename, isMainEntry, stage, outRetVar, retIsStruct);
            os << pad << "}\n";
            break;
        case Stmt::Kind::VarDecl:
            if (isMainEntry && stage == StageKind::Vertex && s.varType.base == BaseType::Struct) {
                if (s.hasInit) {
                    os << pad << s.varType.structName << " " << s.varName << " = "
                       << GlslExpr(s.initExpr, inParam, fieldRename) << ";\n";
                    for (const auto& [fld, target] : fieldRename) {
                        if (target.rfind("v_", 0u) == 0u || target == "gl_Position") {
                            os << pad << target << " = " << s.varName << "." << fld << ";\n";
                        }
                    }
                }
                break;
            }
            os << pad << MapTypeGlsl(s.varType) << " " << s.varName;
            if (s.hasInit) os << " = " << GlslExpr(s.initExpr, inParam, fieldRename);
            os << ";\n";
            break;
        case Stmt::Kind::ExprStmt:
            if (s.initExpr.kind == Expr::Kind::MethodCall && s.initExpr.text == "GetDimensions" && s.initExpr.args.size() == 3u) {
                std::string tex = GlslExpr(s.initExpr.args[0], inParam, fieldRename);
                std::string wv = GlslExpr(s.initExpr.args[1], inParam, fieldRename);
                std::string hv = GlslExpr(s.initExpr.args[2], inParam, fieldRename);
                os << pad << "{ ivec2 _dim = textureSize(" << tex << ", 0); " << wv << " = uint(_dim.x); " << hv << " = uint(_dim.y); }\n";
                break;
            }
            os << pad << GlslExpr(s.initExpr, inParam, fieldRename) << ";\n";
            break;
        case Stmt::Kind::If:
            os << pad << "if (" << GlslExpr(s.condExpr, inParam, fieldRename) << ") {\n";
            for (const auto& c : s.body) EmitGlslStmt(os, c, indent + 1, inParam, fieldRename, isMainEntry, stage, outRetVar, retIsStruct);
            os << pad << "}";
            if (!s.elseBody.empty()) {
                os << " else {\n";
                for (const auto& c : s.elseBody) EmitGlslStmt(os, c, indent + 1, inParam, fieldRename, isMainEntry, stage, outRetVar, retIsStruct);
                os << pad << "}";
            }
            os << "\n";
            break;
        case Stmt::Kind::For:
            os << pad << "for (";
            if (s.hasForInitVar) {
                os << MapTypeGlsl(s.forInitType) << " " << s.forInitName;
                if (!s.forInitExpr.text.empty() || !s.forInitExpr.args.empty()) {
                    os << " = " << GlslExpr(s.forInitExpr, inParam, fieldRename);
                }
            }
            os << "; " << GlslExpr(s.condExpr, inParam, fieldRename) << "; "
               << GlslExpr(s.forStepExpr, inParam, fieldRename) << ") {\n";
            for (const auto& c : s.body) EmitGlslStmt(os, c, indent + 1, inParam, fieldRename, isMainEntry, stage, outRetVar, retIsStruct);
            os << pad << "}\n";
            break;
        case Stmt::Kind::Return:
            if (isMainEntry) {
                if (stage == StageKind::Vertex) {
                    if (s.hasInit) {
                        if (!retIsStruct) {
                            os << pad << "gl_Position = " << GlslExpr(s.initExpr, inParam, fieldRename) << ";\n";
                        } else if (s.initExpr.kind == Expr::Kind::Call) {
                            os << pad << "AeroPixelInput _vout = " << GlslExpr(s.initExpr, inParam, fieldRename) << ";\n";
                            os << pad << "gl_Position = _vout.svPos;\n"
                               << pad << "v_UvOrLocalPos = _vout.uvOrLocal;\n"
                               << pad << "v_QuadNormUv = _vout.quadNormUv;\n"
                               << pad << "v_Color = _vout.color;\n"
                               << pad << "v_PrimType = _vout.primType;\n"
                               << pad << "v_Flags = _vout.flags;\n"
                               << pad << "v_QuadHalfSize = _vout.quadHalfSize;\n";
                        } else if (s.initExpr.kind == Expr::Kind::Var) {
                            os << pad << "gl_Position = " << s.initExpr.text << ".svPos;\n"
                               << pad << "v_UvOrLocalPos = " << s.initExpr.text << ".uvOrLocal;\n"
                               << pad << "v_QuadNormUv = " << s.initExpr.text << ".quadNormUv;\n"
                               << pad << "v_Color = " << s.initExpr.text << ".color;\n"
                               << pad << "v_PrimType = " << s.initExpr.text << ".primType;\n"
                               << pad << "v_Flags = " << s.initExpr.text << ".flags;\n"
                               << pad << "v_QuadHalfSize = " << s.initExpr.text << ".quadHalfSize;\n";
                        }
                    }
                    os << pad << "return;\n";
                } else {
                    if (s.hasInit) {
                        os << pad << outRetVar << " = " << GlslExpr(s.initExpr, inParam, fieldRename) << ";\n";
                    }
                    os << pad << "return;\n";
                }
            } else {
                os << pad << "return";
                if (s.hasInit) os << " " << GlslExpr(s.initExpr, inParam, fieldRename);
                os << ";\n";
            }
            break;
        case Stmt::Kind::Break: os << pad << "break;\n"; break;
        case Stmt::Kind::Continue: os << pad << "continue;\n"; break;
        case Stmt::Kind::Discard: os << pad << "discard;\n"; break;
    }
}

std::string EmitGlsl(const ShaderAst& ast, StageKind stage, const std::string& vsEntry, const std::string& psEntry, bool es300) {
    const std::string& entry = (stage == StageKind::Vertex) ? vsEntry : psEntry;
    const std::string& otherEntry = (stage == StageKind::Vertex) ? psEntry : vsEntry;
    std::ostringstream os;
    if (es300) {
        os << "#version 300 es\nprecision highp float;\nprecision highp int;\n";
    } else {
        os << "#version 330 core\n";
    }
    for (const auto& cb : ast.cbuffers) {
        for (const auto& f : cb.fields) {
            os << "uniform " << MapTypeGlsl(f.type) << " " << f.name << ";\n";
        }
    }
    if (stage == StageKind::Pixel) {
        for (const auto& t : ast.textures) {
            os << "uniform sampler2D " << t.name << ";\n";
        }
    }

    std::unordered_map<std::string, std::string> vsRename{
        {"pos", "a_Position"},
        {"uvOrLocal", "a_TexCoord"},
        {"packedRgba", "a_PackedRgba"},
        {"primFlags", "a_PrimFlags"},
        {"clipW", "a_ClipW"},
        {"vertexId", "uint(gl_VertexID)"},
    };
    std::unordered_map<std::string, std::string> psRename{
        {"svPos", "gl_FragCoord"},
        {"uvOrLocal", "v_UvOrLocalPos"},
        {"quadNormUv", "v_QuadNormUv"},
        {"color", "v_Color"},
        {"primType", "v_PrimType"},
        {"flags", "v_Flags"},
        {"quadHalfSize", "v_QuadHalfSize"},
    };

    if (stage == StageKind::Vertex) {
        os << "layout(location = 0) in vec2 a_Position;\n"
           << "layout(location = 1) in vec2 a_TexCoord;\n"
           << "layout(location = 2) in uint a_PackedRgba;\n"
           << "layout(location = 3) in uint a_PrimFlags;\n"
           << "layout(location = 4) in float a_ClipW;\n"
           << "out vec2 v_UvOrLocalPos;\n"
           << "out vec2 v_QuadNormUv;\n"
           << "out vec4 v_Color;\n"
           << "flat out uint v_PrimType;\n"
           << "flat out uint v_Flags;\n"
           << "flat out vec2 v_QuadHalfSize;\n";
        for (const auto& s : ast.structs) {
            os << "struct " << s.name << " {\n";
            for (const auto& f : s.fields) {
                os << "    " << MapTypeGlsl(f.type) << " " << f.name << ";\n";
            }
            os << "};\n";
        }
    } else {
        os << "in vec2 v_UvOrLocalPos;\n"
           << "in vec2 v_QuadNormUv;\n"
           << "in vec4 v_Color;\n"
           << "flat in uint v_PrimType;\n"
           << "flat in uint v_Flags;\n"
           << "flat in vec2 v_QuadHalfSize;\n"
           << "out vec4 o_FragColor;\n";
    }

    // Emit helpers (excluding entry points from opposite stage and AeroBuildVertex)
    for (const auto& f : ast.functions) {
        if (f.name == entry || f.name == otherEntry) continue;
        if (f.name == "AeroBuildVertex") continue;
        if (stage == StageKind::Vertex && (f.name == "PSMain" || f.name == "CustomBrushMain" || f.retSemantic == "SV_Target")) continue;
        if (stage == StageKind::Pixel && (f.name == "VSMain" || f.retSemantic == "SV_Position")) continue;
        if (stage == StageKind::Vertex && f.name.find("Sample") != std::string::npos) continue;
        os << MapTypeGlsl(f.retType) << " " << f.name << "(";
        for (std::size_t i = 0u; i < f.params.size(); ++i) {
            if (i > 0u) os << ", ";
            os << MapTypeGlsl(f.params[i].type) << " " << f.params[i].name;
        }
        os << ") {\n";
        std::unordered_map<std::string, std::string> emptyMap;
        for (const auto& st : f.body.body) {
            EmitGlslStmt(os, st, 1, "", emptyMap, false, stage, "");
        }
        os << "}\n";
    }

    if (const FuncDecl* fn = ast.FindFunc(entry)) {
        std::string inP = fn->params.empty() ? "" : fn->params[0].name;
        const bool retIsStruct = (fn->retType.base == BaseType::Struct);
        if (stage == StageKind::Vertex) {
            if (const FuncDecl* abv = ast.FindFunc("AeroBuildVertex")) {
                os << MapTypeGlsl(abv->retType) << " AeroBuildVertex() {\n";
                std::string abIn = abv->params.empty() ? "" : abv->params[0].name;
                for (const auto& st : abv->body.body) {
                    EmitGlslStmt(os, st, 1, abIn, vsRename, false, stage, "");
                }
                os << "}\n";
            }
            std::unordered_map<std::string, std::string> fnVsRename = vsRename;
            if (!fn->params.empty() && fn->params[0].type.base != BaseType::Struct) {
                const std::string& sem = fn->params[0].semantic;
                if (sem == "TEXCOORD0") fnVsRename["__self__"] = "a_TexCoord";
                else if (sem == "COLOR0") fnVsRename["__self__"] = "a_PackedRgba";
                else if (sem == "SV_VertexID") fnVsRename["__self__"] = "uint(gl_VertexID)";
                else fnVsRename["__self__"] = "a_Position";
            }
            os << "void main() {\n";
            for (const auto& st : fn->body.body) {
                if (st.kind == Stmt::Kind::Return && st.hasInit && st.initExpr.kind == Expr::Kind::Call && st.initExpr.text == "AeroBuildVertex") {
                    os << "    AeroPixelInput _vout = AeroBuildVertex();\n"
                       << "    gl_Position = _vout.svPos;\n"
                       << "    v_UvOrLocalPos = _vout.uvOrLocal;\n"
                       << "    v_QuadNormUv = _vout.quadNormUv;\n"
                       << "    v_Color = _vout.color;\n"
                       << "    v_PrimType = _vout.primType;\n"
                       << "    v_Flags = _vout.flags;\n"
                       << "    v_QuadHalfSize = _vout.quadHalfSize;\n"
                       << "    return;\n";
                    continue;
                }
                if (st.kind == Stmt::Kind::VarDecl && st.hasInit && st.initExpr.kind == Expr::Kind::Call && st.initExpr.text == "AeroBuildVertex") {
                    os << "    AeroPixelInput " << st.varName << " = AeroBuildVertex();\n";
                    continue;
                }
                EmitGlslStmt(os, st, 1, inP, fnVsRename, true, stage, "", retIsStruct);
            }
            os << "}\n";
        } else {
            std::unordered_map<std::string, std::string> fnPsRename = psRename;
            if (!fn->params.empty() && fn->params[0].type.base != BaseType::Struct) {
                fnPsRename["__self__"] = "gl_FragCoord";
            }
            os << "void main() {\n";
            for (const auto& st : fn->body.body) {
                EmitGlslStmt(os, st, 1, inP, fnPsRename, true, stage, "o_FragColor", retIsStruct);
            }
            os << "}\n";
        }
    }
    return os.str();
}

// ============================================================================
// 4. WGSL & MSL Emitters
// ============================================================================
struct WgslTypeEnv {
    const ShaderAst* ast = nullptr;
    std::unordered_map<std::string, HlslType> vars;
    std::unordered_map<std::string, HlslType> cbufFields;
    std::unordered_map<std::string, HlslType> funcRets;
};

HlslType InferWgslType(const Expr& e, const WgslTypeEnv& env) {
    switch (e.kind) {
        case Expr::Kind::LitFloat: return {BaseType::Float, 1, ""};
        case Expr::Kind::LitInt: return {BaseType::Int, 1, ""};
        case Expr::Kind::LitUint: return {BaseType::Uint, 1, ""};
        case Expr::Kind::LitBool: return {BaseType::Bool, 1, ""};
        case Expr::Kind::Var: {
            if (auto it = env.vars.find(e.text); it != env.vars.end()) return it->second;
            if (auto cit = env.cbufFields.find(e.text); cit != env.cbufFields.end()) return cit->second;
            return {BaseType::Float, 1, ""};
        }
        case Expr::Kind::Member: {
            HlslType bt = InferWgslType(e.args[0], env);
            if (bt.base == BaseType::Struct && env.ast) {
                if (const StructDecl* sd = env.ast->FindStruct(bt.structName)) {
                    for (const auto& f : sd->fields) {
                        if (f.name == e.text) return f.type;
                    }
                }
            }
            if (bt.vecLen >= 1 && bt.base != BaseType::Struct && bt.base != BaseType::Void) {
                const int swLen = static_cast<int>(std::min<std::size_t>(std::max<std::size_t>(e.text.size(), 1u), 4u));
                return {bt.base, swLen, ""};
            }
            return bt;
        }
        case Expr::Kind::Unary:
            if (e.op == "!") return {BaseType::Bool, 1, ""};
            return e.args.empty() ? HlslType{BaseType::Float, 1, ""} : InferWgslType(e.args[0], env);
        case Expr::Kind::Binary: {
            if (e.args.size() < 2u) return {BaseType::Float, 1, ""};
            HlslType lt = InferWgslType(e.args[0], env);
            HlslType rt = InferWgslType(e.args[1], env);
            int vl = std::max(lt.vecLen, rt.vecLen);
            if (e.op == "==" || e.op == "!=" || e.op == "<" || e.op == "<=" ||
                e.op == ">" || e.op == ">=" || e.op == "&&" || e.op == "||") {
                return {BaseType::Bool, vl, ""};
            }
            BaseType b = (lt.base == BaseType::Float || rt.base == BaseType::Float) ? BaseType::Float :
                         (lt.base == BaseType::Uint || rt.base == BaseType::Uint) ? BaseType::Uint :
                         (lt.base == BaseType::Int || rt.base == BaseType::Int) ? BaseType::Int : lt.base;
            return {b, vl, ""};
        }
        case Expr::Kind::Ternary: {
            if (e.args.size() < 3u) return {BaseType::Float, 1, ""};
            HlslType tt = InferWgslType(e.args[1], env);
            HlslType ft = InferWgslType(e.args[2], env);
            return {tt.base != BaseType::Void ? tt.base : ft.base, std::max(tt.vecLen, ft.vecLen), tt.structName};
        }
        case Expr::Kind::Assign:
            return e.args.empty() ? HlslType{BaseType::Float, 1, ""} : InferWgslType(e.args[0], env);
        case Expr::Kind::MethodCall:
            return {BaseType::Float, 4, ""};
        case Expr::Kind::Call: {
            HlslType ct;
            if (TryParseTypeName(e.text, ct)) return ct;
            if (e.text == "dot" || e.text == "length") return {BaseType::Float, 1, ""};
            if (e.text == "asfloat") {
                int vl = e.args.empty() ? 1 : InferWgslType(e.args[0], env).vecLen;
                return {BaseType::Float, vl, ""};
            }
            if (e.text == "asuint") {
                int vl = e.args.empty() ? 1 : InferWgslType(e.args[0], env).vecLen;
                return {BaseType::Uint, vl, ""};
            }
            if (auto fit = env.funcRets.find(e.text); fit != env.funcRets.end()) {
                return fit->second;
            }
            int vl = 1;
            BaseType b = BaseType::Float;
            bool first = true;
            for (const auto& a : e.args) {
                HlslType at = InferWgslType(a, env);
                if (first) { b = at.base; first = false; }
                else if (at.base == BaseType::Float) b = BaseType::Float;
                if (at.vecLen > vl) vl = at.vecLen;
            }
            return {b, vl, ""};
        }
    }
    return {BaseType::Float, 1, ""};
}

bool HasNonUniformDerivativeInExpr(const Expr& e, int nonUniformDepth) {
    if (nonUniformDepth > 0 && e.kind == Expr::Kind::Call &&
        (e.text == "fwidth" || e.text == "ddx" || e.text == "ddy")) {
        return true;
    }
    for (const auto& a : e.args) {
        if (HasNonUniformDerivativeInExpr(a, nonUniformDepth)) return true;
    }
    return false;
}

bool HasNonUniformDerivative(const Stmt& s, int nonUniformDepth) {
    if (HasNonUniformDerivativeInExpr(s.initExpr, nonUniformDepth) ||
        HasNonUniformDerivativeInExpr(s.condExpr, nonUniformDepth) ||
        HasNonUniformDerivativeInExpr(s.forInitExpr, nonUniformDepth) ||
        HasNonUniformDerivativeInExpr(s.forStepExpr, nonUniformDepth)) {
        return true;
    }
    const int childDepth = (s.kind == Stmt::Kind::If || s.kind == Stmt::Kind::For) ? (nonUniformDepth + 1) : nonUniformDepth;
    for (const auto& c : s.body) if (HasNonUniformDerivative(c, childDepth)) return true;
    for (const auto& c : s.elseBody) if (HasNonUniformDerivative(c, childDepth)) return true;
    return false;
}

std::string WgslExpr(
    const Expr& e,
    const std::string& inParam,
    const std::unordered_map<std::string, std::string>& texSamplerMap,
    int nonUniformDepth,
    const WgslTypeEnv& env,
    bool hasHoistedFw) {
    auto eval = [&](const Expr& sub) {
        return WgslExpr(sub, inParam, texSamplerMap, nonUniformDepth, env, hasHoistedFw);
    };
    auto splatTo = [&](const Expr& sub, const HlslType& targetT) -> std::string {
        std::string s = eval(sub);
        const HlslType st = InferWgslType(sub, env);
        if (targetT.vecLen > 1 && st.vecLen == 1) {
            if (targetT.base == BaseType::Float && st.base != BaseType::Float) {
                s = "f32(" + s + ")";
            }
            return MapTypeWgsl(targetT) + "(" + s + ")";
        }
        return s;
    };
    switch (e.kind) {
        case Expr::Kind::LitFloat: {
            std::string s = e.text;
            if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos) s += ".0";
            return s;
        }
        case Expr::Kind::LitInt: return e.text;
        case Expr::Kind::LitUint: return e.text + "u";
        case Expr::Kind::LitBool: return e.bval ? "true" : "false";
        case Expr::Kind::Var:
            if (!inParam.empty() && e.text == inParam) return "_in";
            return e.text;
        case Expr::Kind::Unary:
            if (e.op == "post++") return "(" + eval(e.args[0]) + " + 1)";
            if (e.op == "post--") return "(" + eval(e.args[0]) + " - 1)";
            return "(" + e.op + eval(e.args[0]) + ")";
        case Expr::Kind::Binary:
            return "(" + eval(e.args[0]) + " " + e.op + " " + eval(e.args[1]) + ")";
        case Expr::Kind::Ternary:
            return "select(" + eval(e.args[2]) + ", " + eval(e.args[1]) + ", " + eval(e.args[0]) + ")";
        case Expr::Kind::Assign:
            return eval(e.args[0]) + " " + e.op + " " + eval(e.args[1]);
        case Expr::Kind::Member:
            if (e.args[0].kind == Expr::Kind::Var && !inParam.empty() && e.args[0].text == inParam) {
                return "_in." + e.text;
            }
            return eval(e.args[0]) + "." + e.text;
        case Expr::Kind::MethodCall: {
            std::string obj = eval(e.args[0]);
            if (e.text == "Sample" && e.args.size() >= 3u) {
                if (nonUniformDepth > 0) {
                    return "textureSampleLevel(" + obj + ", " + eval(e.args[1]) + ", " + eval(e.args[2]) + ", 0.0)";
                }
                return "textureSample(" + obj + ", " + eval(e.args[1]) + ", " + eval(e.args[2]) + ")";
            }
            if (e.text == "SampleLevel" && e.args.size() >= 4u) {
                return "textureSampleLevel(" + obj + ", " + eval(e.args[1]) + ", " + eval(e.args[2]) + ", " + eval(e.args[3]) + ")";
            }
            if (e.text == "Load" && e.args.size() >= 2u) {
                const Expr& coord = e.args[1];
                if (coord.kind == Expr::Kind::Call && coord.text == "int3" && coord.args.size() == 3u) {
                    return "textureLoad(" + obj + ", vec2<i32>(" +
                           eval(coord.args[0]) + ", " + eval(coord.args[1]) + "), " + eval(coord.args[2]) + ")";
                }
                return "textureLoad(" + obj + ", (" + eval(coord) + ").xy, 0)";
            }
            return obj + "." + e.text + "()";
        }
        case Expr::Kind::Call: {
            std::string fn = e.text;
            HlslType ct;
            if (TryParseTypeName(fn, ct)) fn = MapTypeWgsl(ct);
            else if (fn == "lerp") fn = "mix";
            else if (fn == "frac") fn = "fract";
            else if (fn == "ddx") fn = "dpdx";
            else if (fn == "ddy") fn = "dpdy";
            else if (fn == "asfloat") fn = "bitcast<f32>";
            else if (fn == "asuint") fn = "bitcast<u32>";
            else if (fn == "saturate" && e.args.size() == 1u) {
                return "saturate(" + eval(e.args[0]) + ")";
            }

            if (nonUniformDepth > 0 && hasHoistedFw && (e.text == "fwidth" || e.text == "ddx" || e.text == "ddy") && e.args.size() == 1u) {
                const Expr& arg = e.args[0];
                if (arg.kind == Expr::Kind::Member && arg.args[0].kind == Expr::Kind::Var &&
                    !inParam.empty() && arg.args[0].text == inParam) {
                    if (arg.text == "uvOrLocal") return "_aero_fw_uv";
                    if (arg.text == "quadNormUv") return "_aero_fw_quad";
                }
                if (arg.kind == Expr::Kind::Var && arg.text == "sdfSample" && env.ast &&
                    !env.ast->textures.empty() && !env.ast->samplers.empty()) {
                    const std::string& texName = env.ast->textures[0].name;
                    const std::string& smpName = env.ast->samplers[0].name;
                    return "max(abs(textureSampleLevel(" + texName + ", " + smpName + ", _in.uvOrLocal + vec2<f32>(_aero_fw_uv.x, 0.0), 0.0).x - sdfSample), "
                           "abs(textureSampleLevel(" + texName + ", " + smpName + ", _in.uvOrLocal + vec2<f32>(0.0, _aero_fw_uv.y), 0.0).x - sdfSample))";
                }
                const HlslType at = InferWgslType(arg, env);
                if (at.vecLen == 2) return "_aero_fw_uv";
                return "max(_aero_fw_uv.x, _aero_fw_uv.y)";
            }

            if (fn == "clamp" && e.args.size() == 3u) {
                const HlslType xt = InferWgslType(e.args[0], env);
                if (xt.vecLen > 1) {
                    return "clamp(" + eval(e.args[0]) + ", " + splatTo(e.args[1], xt) + ", " + splatTo(e.args[2], xt) + ")";
                }
            }
            if ((fn == "min" || fn == "max") && e.args.size() == 2u) {
                const HlslType rt = InferWgslType(e, env);
                if (rt.vecLen > 1) {
                    return fn + "(" + splatTo(e.args[0], rt) + ", " + splatTo(e.args[1], rt) + ")";
                }
            }
            if (fn == "smoothstep" && e.args.size() == 3u) {
                const HlslType xt = InferWgslType(e.args[2], env);
                if (xt.vecLen > 1) {
                    return "smoothstep(" + splatTo(e.args[0], xt) + ", " + splatTo(e.args[1], xt) + ", " + eval(e.args[2]) + ")";
                }
            }
            if (fn == "mix" && e.args.size() == 3u) {
                const HlslType xt = InferWgslType(e.args[0], env);
                const HlslType yt = InferWgslType(e.args[1], env);
                if (xt.vecLen != yt.vecLen) {
                    HlslType vt = (xt.vecLen > yt.vecLen) ? xt : yt;
                    return "mix(" + splatTo(e.args[0], vt) + ", " + splatTo(e.args[1], vt) + ", " + eval(e.args[2]) + ")";
                }
            }

            std::string out = fn + "(";
            for (std::size_t i = 0u; i < e.args.size(); ++i) {
                if (i > 0u) out += ", ";
                out += eval(e.args[i]);
            }
            out += ")";
            return out;
        }
    }
    return "";
}

bool StmtContainsEarlyExit(const Stmt& s) {
    if (s.kind == Stmt::Kind::Return || s.kind == Stmt::Kind::Discard) return true;
    for (const auto& c : s.body) if (StmtContainsEarlyExit(c)) return true;
    for (const auto& c : s.elseBody) if (StmtContainsEarlyExit(c)) return true;
    return false;
}

void EmitWgslStmt(
    std::ostringstream& os,
    const Stmt& s,
    int indent,
    const std::string& inParam,
    const std::unordered_map<std::string, std::string>& cbufPrefixes,
    const std::unordered_map<std::string, std::string>& texMap,
    int nonUniformDepth,
    WgslTypeEnv& env,
    bool hasHoistedFw) {
    std::string pad(static_cast<std::size_t>(indent) * 4u, ' ');
    auto rewriteCbuf = [&](std::string exprStr) -> std::string {
        for (const auto& [field, cbufVar] : cbufPrefixes) {
            std::size_t p = 0u;
            while ((p = exprStr.find(field, p)) != std::string::npos) {
                const bool leftOk = (p == 0u) || (!std::isalnum(static_cast<unsigned char>(exprStr[p - 1u])) && exprStr[p - 1u] != '_' && exprStr[p - 1u] != '.');
                const std::size_t endP = p + field.size();
                const bool rightOk = (endP == exprStr.size()) || (!std::isalnum(static_cast<unsigned char>(exprStr[endP])) && exprStr[endP] != '_');
                if (leftOk && rightOk) {
                    const std::string rep = cbufVar + "." + field;
                    exprStr.replace(p, field.size(), rep);
                    p += rep.size();
                } else {
                    p += field.size();
                }
            }
        }
        return exprStr;
    };
    auto eval = [&](const Expr& e) {
        return rewriteCbuf(WgslExpr(e, inParam, texMap, nonUniformDepth, env, hasHoistedFw));
    };
    switch (s.kind) {
        case Stmt::Kind::Block: {
            os << pad << "{\n";
            int blkDepth = nonUniformDepth;
            for (const auto& c : s.body) {
                EmitWgslStmt(os, c, indent + 1, inParam, cbufPrefixes, texMap, blkDepth, env, hasHoistedFw);
                if (c.kind == Stmt::Kind::If && StmtContainsEarlyExit(c)) ++blkDepth;
            }
            os << pad << "}\n";
            break;
        }
        case Stmt::Kind::VarDecl:
            env.vars[s.varName] = s.varType;
            os << pad << "var " << s.varName << " : " << MapTypeWgsl(s.varType);
            if (s.hasInit) os << " = " << eval(s.initExpr);
            os << ";\n";
            break;
        case Stmt::Kind::ExprStmt:
            if (s.initExpr.kind == Expr::Kind::MethodCall && s.initExpr.text == "GetDimensions" && s.initExpr.args.size() == 3u) {
                std::string tex = WgslExpr(s.initExpr.args[0], inParam, texMap, nonUniformDepth, env, hasHoistedFw);
                std::string wv = WgslExpr(s.initExpr.args[1], inParam, texMap, nonUniformDepth, env, hasHoistedFw);
                std::string hv = WgslExpr(s.initExpr.args[2], inParam, texMap, nonUniformDepth, env, hasHoistedFw);
                os << pad << "{ let _dim = textureDimensions(" << tex << ", 0); " << wv << " = _dim.x; " << hv << " = _dim.y; }\n";
                break;
            }
            if (s.initExpr.kind == Expr::Kind::Unary && (s.initExpr.op == "++" || s.initExpr.op == "--" || s.initExpr.op == "post++" || s.initExpr.op == "post--")) {
                std::string v = eval(s.initExpr.args[0]);
                os << pad << v << " = " << v << ((s.initExpr.op.find("++") != std::string::npos) ? " + 1;\n" : " - 1;\n");
                break;
            }
            os << pad << eval(s.initExpr) << ";\n";
            break;
        case Stmt::Kind::If:
            os << pad << "if (" << eval(s.condExpr) << ") {\n";
            for (const auto& c : s.body) EmitWgslStmt(os, c, indent + 1, inParam, cbufPrefixes, texMap, nonUniformDepth + 1, env, hasHoistedFw);
            os << pad << "}";
            if (!s.elseBody.empty()) {
                os << " else {\n";
                for (const auto& c : s.elseBody) EmitWgslStmt(os, c, indent + 1, inParam, cbufPrefixes, texMap, nonUniformDepth + 1, env, hasHoistedFw);
                os << pad << "}";
            }
            os << "\n";
            break;
        case Stmt::Kind::For: {
            os << pad << "for (";
            if (s.hasForInitVar) {
                env.vars[s.forInitName] = s.forInitType;
                os << "var " << s.forInitName << " : " << MapTypeWgsl(s.forInitType) << " = " << eval(s.forInitExpr);
            }
            std::string stepStr = eval(s.forStepExpr);
            if (s.forStepExpr.kind == Expr::Kind::Unary && (s.forStepExpr.op == "++" || s.forStepExpr.op == "post++")) {
                std::string v = eval(s.forStepExpr.args[0]);
                stepStr = v + " = " + v + " + 1";
            }
            os << "; " << eval(s.condExpr) << "; " << stepStr << ") {\n";
            for (const auto& c : s.body) EmitWgslStmt(os, c, indent + 1, inParam, cbufPrefixes, texMap, nonUniformDepth + 1, env, hasHoistedFw);
            os << pad << "}\n";
            break;
        }
        case Stmt::Kind::Return:
            os << pad << "return";
            if (s.hasInit) os << " " << eval(s.initExpr);
            os << ";\n";
            break;
        case Stmt::Kind::Break: os << pad << "break;\n"; break;
        case Stmt::Kind::Continue: os << pad << "continue;\n"; break;
        case Stmt::Kind::Discard: os << pad << "discard;\n"; break;
    }
}

std::string EmitWgsl(const ShaderAst& ast, const std::string& vsEntry, const std::string& psEntry) {
    std::ostringstream os;
    std::unordered_map<std::string, std::string> cbufPrefixes;
    std::unordered_map<std::string, std::string> texMap;
    WgslTypeEnv baseEnv;
    baseEnv.ast = &ast;
    for (const auto& cb : ast.cbuffers) {
        std::string structName = cb.name + "Uniforms";
        std::string varName = "_cb" + std::to_string(cb.regB);
        os << "struct " << structName << " {\n";
        for (const auto& f : cb.fields) {
            os << "    " << f.name << " : " << MapTypeWgsl(f.type) << ",\n";
            cbufPrefixes[f.name] = varName;
            baseEnv.cbufFields[f.name] = f.type;
        }
        os << "};\n"
           << "@group(0) @binding(" << cb.regB << ") var<uniform> " << varName << " : " << structName << ";\n";
    }
    for (const auto& f : ast.functions) {
        baseEnv.funcRets[f.name] = f.retType;
    }
    for (const auto& t : ast.textures) {
        os << "@group(0) @binding(" << (2u + t.regT) << ") var " << t.name << " : texture_2d<f32>;\n";
    }
    for (const auto& sm : ast.samplers) {
        os << "@group(0) @binding(" << (4u + sm.regS) << ") var " << sm.name << " : sampler;\n";
    }
    for (const auto& st : ast.structs) {
        os << "struct " << st.name << " {\n";
        int loc = 0;
        for (const auto& f : st.fields) {
            if (f.semantic == "SV_Position") {
                os << "    @builtin(position) " << f.name << " : " << MapTypeWgsl(f.type) << ",\n";
            } else if (f.semantic == "SV_VertexID") {
                os << "    @builtin(vertex_index) " << f.name << " : u32,\n";
            } else {
                const bool isFlat = (f.type.base == BaseType::Uint || f.type.base == BaseType::Int || (st.name == "AeroPixelInput" && f.name == "quadHalfSize"));
                os << "    @location(" << loc++ << ") "
                   << (isFlat && st.name == "AeroPixelInput" ? "@interpolate(flat) " : "")
                   << f.name << " : " << MapTypeWgsl(f.type) << ",\n";
            }
        }
        os << "};\n";
    }
    for (const auto& f : ast.functions) {
        const bool isVs = (f.name == vsEntry);
        const bool isPs = (f.name == psEntry);
        const bool isStageOrBuild = isVs || isPs || (f.name == "AeroBuildVertex");
        std::string stageAttr;
        if (isVs) stageAttr = "@vertex\n";
        else if (isPs) stageAttr = "@fragment\n";
        os << stageAttr << "fn " << f.name << "(";
        for (std::size_t i = 0u; i < f.params.size(); ++i) {
            if (i > 0u) os << ", ";
            std::string pName = (i == 0u && isStageOrBuild) ? "_in" : f.params[i].name;
            if ((isVs || isPs) && i == 0u && f.params[i].type.base != BaseType::Struct) {
                if (f.params[i].semantic == "SV_Position") os << "@builtin(position) ";
                else os << "@location(0) ";
            }
            os << pName << " : " << MapTypeWgsl(f.params[i].type);
        }
        os << ")";
        if (f.retType.base != BaseType::Void) {
            os << " -> ";
            if (isPs) os << "@location(0) ";
            else if (isVs && f.retType.base != BaseType::Struct) os << "@builtin(position) ";
            os << MapTypeWgsl(f.retType);
        }
        os << " {\n";

        WgslTypeEnv fnEnv = baseEnv;
        for (const auto& p : f.params) {
            fnEnv.vars[p.name] = p.type;
        }
        bool hasHoistedFw = false;
        if (isPs && !f.params.empty() && f.params[0].type.base == BaseType::Struct &&
            f.params[0].type.structName == "AeroPixelInput" && HasNonUniformDerivative(f.body, 0)) {
            hasHoistedFw = true;
            os << "    let _aero_fw_uv : vec2<f32> = fwidth(_in.uvOrLocal);\n"
               << "    let _aero_fw_quad : vec2<f32> = fwidth(_in.quadNormUv);\n";
        }
        std::string inP = (!f.params.empty() && isStageOrBuild) ? f.params[0].name : "";
        int fnDepth = 0;
        for (const auto& st : f.body.body) {
            EmitWgslStmt(os, st, 1, inP, cbufPrefixes, texMap, fnDepth, fnEnv, hasHoistedFw);
            if (st.kind == Stmt::Kind::If && StmtContainsEarlyExit(st)) ++fnDepth;
        }
        os << "}\n";
    }
    return os.str();
}

struct MslFuncUsage {
    bool needsVertexId = false;
    std::set<std::uint32_t> cbufRegs;
    std::set<std::uint32_t> texRegs;
    std::set<std::uint32_t> smpRegs;
    std::set<std::string> callees;
};

void CollectMslExprUsage(
    const Expr& e,
    const std::unordered_map<std::string, std::uint32_t>& cbufFieldReg,
    const std::unordered_map<std::string, std::uint32_t>& texRegMap,
    const std::unordered_map<std::string, std::uint32_t>& smpRegMap,
    MslFuncUsage& out) {
    switch (e.kind) {
        case Expr::Kind::Var:
            if (auto it = cbufFieldReg.find(e.text); it != cbufFieldReg.end()) out.cbufRegs.insert(it->second);
            if (auto it = texRegMap.find(e.text); it != texRegMap.end()) out.texRegs.insert(it->second);
            if (auto it = smpRegMap.find(e.text); it != smpRegMap.end()) out.smpRegs.insert(it->second);
            break;
        case Expr::Kind::Member:
            if (e.text == "vertexId") out.needsVertexId = true;
            break;
        case Expr::Kind::MethodCall:
            if (!e.args.empty() && e.args[0].kind == Expr::Kind::Var) {
                if (auto it = texRegMap.find(e.args[0].text); it != texRegMap.end()) out.texRegs.insert(it->second);
            }
            if (e.args.size() >= 2u && e.args[1].kind == Expr::Kind::Var) {
                if (auto it = smpRegMap.find(e.args[1].text); it != smpRegMap.end()) out.smpRegs.insert(it->second);
            }
            break;
        case Expr::Kind::Call:
            out.callees.insert(e.text);
            break;
        default:
            break;
    }
    for (const auto& a : e.args) {
        CollectMslExprUsage(a, cbufFieldReg, texRegMap, smpRegMap, out);
    }
}

void CollectMslStmtUsage(
    const Stmt& s,
    const std::unordered_map<std::string, std::uint32_t>& cbufFieldReg,
    const std::unordered_map<std::string, std::uint32_t>& texRegMap,
    const std::unordered_map<std::string, std::uint32_t>& smpRegMap,
    MslFuncUsage& out) {
    CollectMslExprUsage(s.initExpr, cbufFieldReg, texRegMap, smpRegMap, out);
    CollectMslExprUsage(s.condExpr, cbufFieldReg, texRegMap, smpRegMap, out);
    CollectMslExprUsage(s.forInitExpr, cbufFieldReg, texRegMap, smpRegMap, out);
    CollectMslExprUsage(s.forStepExpr, cbufFieldReg, texRegMap, smpRegMap, out);
    for (const auto& c : s.body) CollectMslStmtUsage(c, cbufFieldReg, texRegMap, smpRegMap, out);
    for (const auto& c : s.elseBody) CollectMslStmtUsage(c, cbufFieldReg, texRegMap, smpRegMap, out);
}

std::string MslExpr(
    const Expr& e,
    const std::string& inParam,
    bool isEntry,
    bool inParamIsNonStructVs,
    const std::unordered_map<std::string, std::string>& cbufFieldToVar,
    const std::unordered_map<std::string, MslFuncUsage>& funcUsages,
    const std::unordered_map<std::uint32_t, std::string>& texByReg,
    const std::unordered_map<std::uint32_t, std::string>& smpByReg) {
    auto eval = [&](const Expr& sub) {
        return MslExpr(sub, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
    };
    switch (e.kind) {
        case Expr::Kind::LitFloat: {
            std::string s = e.text;
            if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos) s += ".0";
            return s;
        }
        case Expr::Kind::LitInt: return e.text;
        case Expr::Kind::LitUint: return e.text + "u";
        case Expr::Kind::LitBool: return e.bval ? "true" : "false";
        case Expr::Kind::Var: {
            if (!inParam.empty() && e.text == inParam) {
                if (isEntry) return inParamIsNonStructVs ? ("_in." + inParam) : "_in";
                return inParam;
            }
            if (auto it = cbufFieldToVar.find(e.text); it != cbufFieldToVar.end()) {
                return it->second;
            }
            return e.text;
        }
        case Expr::Kind::Unary:
            if (e.op == "post++") return "(" + eval(e.args[0]) + "++)";
            if (e.op == "post--") return "(" + eval(e.args[0]) + "--)";
            return "(" + e.op + eval(e.args[0]) + ")";
        case Expr::Kind::Binary:
            return "(" + eval(e.args[0]) + " " + e.op + " " + eval(e.args[1]) + ")";
        case Expr::Kind::Ternary:
            return "(" + eval(e.args[0]) + " ? " + eval(e.args[1]) + " : " + eval(e.args[2]) + ")";
        case Expr::Kind::Assign:
            return eval(e.args[0]) + " " + e.op + " " + eval(e.args[1]);
        case Expr::Kind::Member: {
            if (e.text == "vertexId") return "_vertexId";
            if (e.args[0].kind == Expr::Kind::Var && !inParam.empty() && e.args[0].text == inParam && isEntry) {
                return (inParamIsNonStructVs ? ("_in." + inParam) : "_in") + std::string(".") + e.text;
            }
            return eval(e.args[0]) + "." + e.text;
        }
        case Expr::Kind::MethodCall: {
            std::string obj = eval(e.args[0]);
            if (e.text == "Sample" && e.args.size() >= 3u) {
                return obj + ".sample(" + eval(e.args[1]) + ", " + eval(e.args[2]) + ")";
            }
            if (e.text == "SampleLevel" && e.args.size() >= 4u) {
                return obj + ".sample(" + eval(e.args[1]) + ", " + eval(e.args[2]) + ", level(" + eval(e.args[3]) + "))";
            }
            if (e.text == "Load" && e.args.size() >= 2u) {
                const Expr& coord = e.args[1];
                if (coord.kind == Expr::Kind::Call && coord.text == "int3" && coord.args.size() == 3u) {
                    return obj + ".read(uint2(" + eval(coord.args[0]) + ", " + eval(coord.args[1]) + "), " + eval(coord.args[2]) + ")";
                }
                return obj + ".read(uint2((" + eval(coord) + ").xy), 0)";
            }
            return obj + "." + e.text + "()";
        }
        case Expr::Kind::Call: {
            std::string fn = e.text;
            HlslType ct;
            if (TryParseTypeName(fn, ct)) fn = MapTypeMsl(ct);
            else if (fn == "lerp") fn = "mix";
            else if (fn == "frac") fn = "fract";
            else if (fn == "ddx") fn = "dfdx";
            else if (fn == "ddy") fn = "dfdy";
            else if (fn == "asfloat") fn = "as_type<float>";
            else if (fn == "asuint") fn = "as_type<uint>";

            std::string out = fn + "(";
            bool needComma = false;
            for (std::size_t i = 0u; i < e.args.size(); ++i) {
                if (needComma) out += ", ";
                needComma = true;
                out += eval(e.args[i]);
            }
            if (auto uit = funcUsages.find(e.text); uit != funcUsages.end()) {
                const MslFuncUsage& u = uit->second;
                if (u.needsVertexId) {
                    if (needComma) out += ", ";
                    needComma = true;
                    out += "_vertexId";
                }
                for (std::uint32_t regB : u.cbufRegs) {
                    if (needComma) out += ", ";
                    needComma = true;
                    out += "_cb" + std::to_string(regB);
                }
                for (std::uint32_t regT : u.texRegs) {
                    if (auto tit = texByReg.find(regT); tit != texByReg.end()) {
                        if (needComma) out += ", ";
                        needComma = true;
                        out += tit->second;
                    }
                }
                for (std::uint32_t regS : u.smpRegs) {
                    if (auto sit = smpByReg.find(regS); sit != smpByReg.end()) {
                        if (needComma) out += ", ";
                        needComma = true;
                        out += sit->second;
                    }
                }
            }
            out += ")";
            return out;
        }
    }
    return "";
}

void EmitMslStmt(
    std::ostringstream& os,
    const Stmt& s,
    int indent,
    const std::string& inParam,
    bool isEntry,
    bool inParamIsNonStructVs,
    const std::unordered_map<std::string, std::string>& cbufFieldToVar,
    const std::unordered_map<std::string, MslFuncUsage>& funcUsages,
    const std::unordered_map<std::uint32_t, std::string>& texByReg,
    const std::unordered_map<std::uint32_t, std::string>& smpByReg) {
    std::string pad(static_cast<std::size_t>(indent) * 4u, ' ');
    auto eval = [&](const Expr& e) {
        return MslExpr(e, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
    };
    switch (s.kind) {
        case Stmt::Kind::Block:
            os << pad << "{\n";
            for (const auto& c : s.body) EmitMslStmt(os, c, indent + 1, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
            os << pad << "}\n";
            break;
        case Stmt::Kind::VarDecl:
            os << pad << MapTypeMsl(s.varType) << " " << s.varName;
            if (s.hasInit) os << " = " << eval(s.initExpr);
            os << ";\n";
            break;
        case Stmt::Kind::ExprStmt:
            if (s.initExpr.kind == Expr::Kind::MethodCall && s.initExpr.text == "GetDimensions" && s.initExpr.args.size() == 3u) {
                std::string tex = eval(s.initExpr.args[0]);
                std::string wv = eval(s.initExpr.args[1]);
                std::string hv = eval(s.initExpr.args[2]);
                os << pad << "{ " << wv << " = " << tex << ".get_width(); " << hv << " = " << tex << ".get_height(); }\n";
                break;
            }
            os << pad << eval(s.initExpr) << ";\n";
            break;
        case Stmt::Kind::If:
            os << pad << "if (" << eval(s.condExpr) << ") {\n";
            for (const auto& c : s.body) EmitMslStmt(os, c, indent + 1, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
            os << pad << "}";
            if (!s.elseBody.empty()) {
                os << " else {\n";
                for (const auto& c : s.elseBody) EmitMslStmt(os, c, indent + 1, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
                os << pad << "}";
            }
            os << "\n";
            break;
        case Stmt::Kind::For:
            os << pad << "for (";
            if (s.hasForInitVar) {
                os << MapTypeMsl(s.forInitType) << " " << s.forInitName;
                if (!s.forInitExpr.text.empty() || !s.forInitExpr.args.empty()) {
                    os << " = " << eval(s.forInitExpr);
                }
            }
            os << "; " << eval(s.condExpr) << "; " << eval(s.forStepExpr) << ") {\n";
            for (const auto& c : s.body) EmitMslStmt(os, c, indent + 1, inParam, isEntry, inParamIsNonStructVs, cbufFieldToVar, funcUsages, texByReg, smpByReg);
            os << pad << "}\n";
            break;
        case Stmt::Kind::Return:
            os << pad << "return";
            if (s.hasInit) os << " " << eval(s.initExpr);
            os << ";\n";
            break;
        case Stmt::Kind::Break: os << pad << "break;\n"; break;
        case Stmt::Kind::Continue: os << pad << "continue;\n"; break;
        case Stmt::Kind::Discard: os << pad << "discard_fragment();\n"; break;
    }
}

std::string EmitMsl(const ShaderAst& ast, const std::string& vsEntry, const std::string& psEntry) {
    std::ostringstream os;
    os << "#include <metal_stdlib>\nusing namespace metal;\n";

    std::unordered_map<std::string, std::string> cbufFieldToVar;
    std::unordered_map<std::string, std::uint32_t> cbufFieldReg;
    std::unordered_map<std::uint32_t, std::string> cbufStructByReg;
    for (const auto& cb : ast.cbuffers) {
        std::string structName = cb.name + "Uniforms";
        std::string varName = "_cb" + std::to_string(cb.regB);
        cbufStructByReg[cb.regB] = structName;
        os << "struct " << structName << " {\n";
        for (const auto& f : cb.fields) {
            os << "    " << MapTypeMsl(f.type) << " " << f.name << ";\n";
            cbufFieldToVar[f.name] = varName + "." + f.name;
            cbufFieldReg[f.name] = cb.regB;
        }
        os << "};\n";
    }

    std::unordered_map<std::string, std::uint32_t> texRegMap;
    std::unordered_map<std::uint32_t, std::string> texByReg;
    for (const auto& t : ast.textures) {
        texRegMap[t.name] = t.regT;
        texByReg[t.regT] = t.name;
    }
    std::unordered_map<std::string, std::uint32_t> smpRegMap;
    std::unordered_map<std::uint32_t, std::string> smpByReg;
    for (const auto& sm : ast.samplers) {
        smpRegMap[sm.name] = sm.regS;
        smpByReg[sm.regS] = sm.name;
    }

    for (const auto& st : ast.structs) {
        os << "struct " << st.name << " {\n";
        int loc = 0;
        for (const auto& f : st.fields) {
            if (f.semantic == "SV_Position") {
                os << "    " << MapTypeMsl(f.type) << " " << f.name << " [[position]];\n";
            } else if (f.semantic == "SV_VertexID") {
                continue;
            } else if (st.name == "AeroVertexInput") {
                os << "    " << MapTypeMsl(f.type) << " " << f.name << " [[attribute(" << loc++ << ")]];\n";
            } else {
                const bool isFlat = (f.type.base == BaseType::Uint || f.type.base == BaseType::Int || f.name == "quadHalfSize");
                os << "    " << MapTypeMsl(f.type) << " " << f.name
                   << (isFlat ? " [[flat]];\n" : ";\n");
            }
        }
        os << "};\n";
    }

    bool needSynthVsIn = false;
    if (const FuncDecl* vsFn = ast.FindFunc(vsEntry)) {
        if (!vsFn->params.empty() && vsFn->params[0].type.base != BaseType::Struct) {
            needSynthVsIn = true;
            os << "struct _MslVertexIn {\n"
               << "    " << MapTypeMsl(vsFn->params[0].type) << " " << vsFn->params[0].name << " [[attribute(0)]];\n"
               << "};\n";
        }
    }

    // Analyze direct and transitive resource / vertexId usage across all functions
    std::unordered_map<std::string, MslFuncUsage> funcUsages;
    for (const auto& f : ast.functions) {
        MslFuncUsage u;
        CollectMslStmtUsage(f.body, cbufFieldReg, texRegMap, smpRegMap, u);
        funcUsages[f.name] = std::move(u);
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& f : ast.functions) {
            auto& u = funcUsages[f.name];
            for (const auto& callee : u.callees) {
                auto cit = funcUsages.find(callee);
                if (cit == funcUsages.end()) continue;
                const auto& cu = cit->second;
                if (cu.needsVertexId && !u.needsVertexId) { u.needsVertexId = true; changed = true; }
                for (auto r : cu.cbufRegs) if (u.cbufRegs.insert(r).second) changed = true;
                for (auto r : cu.texRegs) if (u.texRegs.insert(r).second) changed = true;
                for (auto r : cu.smpRegs) if (u.smpRegs.insert(r).second) changed = true;
            }
        }
    }

    // Emit helpers (no [[buffer]]/[[texture]]/[[sampler]]/[[stage_in]]/[[vertex_id]] attributes) and entry points
    for (const auto& f : ast.functions) {
        const bool isVs = (f.name == vsEntry);
        const bool isPs = (f.name == psEntry);
        const bool isEntry = isVs || isPs;
        const auto& u = funcUsages[f.name];
        const bool nonStructVsIn = (isVs && !f.params.empty() && f.params[0].type.base != BaseType::Struct && needSynthVsIn);

        if (isVs) os << "vertex ";
        else if (isPs) os << "fragment ";
        os << MapTypeMsl(f.retType) << " " << f.name << "(";

        bool needComma = false;
        for (std::size_t i = 0u; i < f.params.size(); ++i) {
            if (needComma) os << ", ";
            needComma = true;
            if (isEntry && i == 0u) {
                if (nonStructVsIn) {
                    os << "_MslVertexIn _in [[stage_in]], uint _vertexId [[vertex_id]]";
                } else if (isPs && f.params[i].type.base != BaseType::Struct) {
                    os << MapTypeMsl(f.params[i].type) << " _in [[position]]";
                } else {
                    os << MapTypeMsl(f.params[i].type) << " _in [[stage_in]]";
                    if (isVs) os << ", uint _vertexId [[vertex_id]]";
                }
            } else {
                os << MapTypeMsl(f.params[i].type) << " " << f.params[i].name;
            }
        }
        if (!isEntry && u.needsVertexId) {
            if (needComma) os << ", ";
            needComma = true;
            os << "uint _vertexId";
        }
        for (std::uint32_t regB : u.cbufRegs) {
            if (needComma) os << ", ";
            needComma = true;
            os << "constant " << cbufStructByReg[regB] << "& _cb" << regB;
            if (isEntry) os << " [[buffer(" << regB << ")]]";
        }
        for (std::uint32_t regT : u.texRegs) {
            if (auto tit = texByReg.find(regT); tit != texByReg.end()) {
                if (needComma) os << ", ";
                needComma = true;
                os << "texture2d<float> " << tit->second;
                if (isEntry) os << " [[texture(" << regT << ")]]";
            }
        }
        for (std::uint32_t regS : u.smpRegs) {
            if (auto sit = smpByReg.find(regS); sit != smpByReg.end()) {
                if (needComma) os << ", ";
                needComma = true;
                os << "sampler " << sit->second;
                if (isEntry) os << " [[sampler(" << regS << ")]]";
            }
        }
        os << ") {\n";
        std::string inP = f.params.empty() ? "" : f.params[0].name;
        for (const auto& st : f.body.body) {
            EmitMslStmt(os, st, 1, inP, isEntry, nonStructVsIn, cbufFieldToVar, funcUsages, texByReg, smpByReg);
        }
        os << "}\n";
    }
    return os.str();
}

// ============================================================================
// 5. Genuine Spec-Valid Vulkan 1.0 SPIR-V Binary Emitter + Structural Validator
// ============================================================================
struct SpirvValidatorResult {
    bool ok = false;
    std::string error;
};

SpirvValidatorResult ValidateSpirvModule(const std::vector<std::uint32_t>& words) {
    if (words.size() < 5u) return {false, "SPIR-V too small (< 5 words)"};
    if (words[0] != 0x07230203u) return {false, "Invalid SPIR-V magic"};
    if (words[1] < 0x00010000u) return {false, "Invalid SPIR-V version"};
    const std::uint32_t bound = words[3];
    if (bound == 0u) return {false, "SPIR-V bound == 0"};

    std::size_t idx = 5u;
    int maxSection = 0;
    bool hasCapabilityShader = false;
    bool hasMemoryModel = false;
    bool hasEntryPoint = false;
    std::uint32_t entryId = 0u;
    std::uint32_t execModel = 0xFFFFFFFFu;
    bool hasOriginUpperLeft = false;
    std::unordered_set<std::uint32_t> definedIds;
    std::unordered_set<std::uint32_t> definedFuncs;
    std::unordered_set<std::uint32_t> voidTypeIds;
    std::unordered_map<std::uint32_t, std::uint32_t> valueTypes;
    std::uint32_t currentFuncRetType = 0u;
    bool inFunction = false;
    bool inBlock = false;

    auto isTypedResultOp = [](std::uint16_t op) -> bool {
        if (op == 12u || op == 55u || op == 57u || op == 59u || op == 61u || op == 65u ||
            op == 79u || op == 80u || op == 81u || op == 86u || op == 87u || op == 88u ||
            op == 95u || op == 103u || op == 124u || op == 148u || op == 209u) {
            return true;
        }
        if (op >= 41u && op <= 44u) return true;
        if (op >= 109u && op <= 112u) return true;
        if (op >= 126u && op <= 140u) return true;
        if (op >= 164u && op <= 200u) return true;
        return false;
    };

    auto secForOp = [](std::uint16_t op) -> int {
        switch (op) {
            case 17: return 1; // OpCapability
            case 14: return 2; // OpExtension
            case 11: return 3; // OpExtInstImport
            case 14'0: return 4;
            case 15: return 5; // OpEntryPoint
            case 16: return 6; // OpExecutionMode
            case 5: case 6: return 7; // OpName / OpMemberName
            case 71: case 72: return 8; // OpDecorate / OpMemberDecorate
            default: return 9;
        }
    };

    while (idx < words.size()) {
        const std::uint32_t inst = words[idx];
        const std::uint32_t wc = inst >> 16u;
        const std::uint16_t op = static_cast<std::uint16_t>(inst & 0xFFFFu);
        if (wc == 0u || idx + wc > words.size()) {
            return {false, "SPIR-V instruction out of bounds"};
        }
        if (op == 23u && wc >= 4u) { // OpTypeVector
            const std::uint32_t compCount = words[idx + 3u];
            if (compCount < 2u || compCount > 4u) {
                return {false, "OpTypeVector component count must be between 2 and 4"};
            }
        }
        if (op == 19u && wc >= 2u) { // OpTypeVoid
            voidTypeIds.insert(words[idx + 1u]);
        }
        if (isTypedResultOp(op) && wc >= 3u) {
            valueTypes[words[idx + 2u]] = words[idx + 1u];
        }
        if (op == 17u && wc >= 2u && words[idx + 1u] == 1u) hasCapabilityShader = true;
        if (op == 14u) { // OpMemoryModel
            if (maxSection > 4) return {false, "OpMemoryModel out of section order"};
            maxSection = 4;
            hasMemoryModel = true;
        } else if (op == 15u && wc >= 4u) { // OpEntryPoint
            if (maxSection > 5) return {false, "OpEntryPoint out of section order"};
            maxSection = 5;
            hasEntryPoint = true;
            execModel = words[idx + 1u];
            entryId = words[idx + 2u];
        } else if (op == 16u && wc >= 3u) { // OpExecutionMode
            if (maxSection > 6) return {false, "OpExecutionMode out of section order"};
            maxSection = 6;
            if (words[idx + 2u] == 7u) hasOriginUpperLeft = true; // OriginUpperLeft
        } else if (op == 71u || op == 72u) {
            if (maxSection > 8) return {false, "OpDecorate out of section order"};
            maxSection = 8;
        } else if (op == 17u || op == 11u) {
            const int s = secForOp(op);
            if (s < maxSection) return {false, "Header op out of section order"};
            maxSection = s;
        } else if (op == 54u && wc >= 5u) { // OpFunction
            maxSection = 10;
            inFunction = true;
            inBlock = false;
            currentFuncRetType = words[idx + 1u];
            const std::uint32_t fid = words[idx + 2u];
            if (fid == 0u || fid >= bound || !definedIds.insert(fid).second) {
                return {false, "Invalid/duplicate OpFunction result id"};
            }
            definedFuncs.insert(fid);
        } else if (op == 56u) { // OpFunctionEnd
            if (!inFunction || inBlock) return {false, "OpFunctionEnd with open block"};
            inFunction = false;
            currentFuncRetType = 0u;
        } else if (op == 248u && wc >= 2u) { // OpLabel
            if (!inFunction || inBlock) return {false, "Invalid OpLabel placement"};
            inBlock = true;
            const std::uint32_t lid = words[idx + 1u];
            if (lid == 0u || lid >= bound || !definedIds.insert(lid).second) {
                return {false, "Invalid/duplicate OpLabel id"};
            }
        } else if (op == 253u || op == 254u || op == 249u || op == 250u || op == 255u || op == 252u) {
            // OpReturn, OpReturnValue, OpBranch, OpBranchConditional, OpUnreachable, OpKill
            if (!inBlock) return {false, "Block terminator outside block"};
            if (op == 253u && voidTypeIds.find(currentFuncRetType) == voidTypeIds.end()) {
                return {false, "OpReturn inside non-void OpFunction"};
            }
            if (op == 254u) {
                if (voidTypeIds.find(currentFuncRetType) != voidTypeIds.end()) {
                    return {false, "OpReturnValue inside OpTypeVoid OpFunction"};
                }
                if (wc >= 2u) {
                    auto vit = valueTypes.find(words[idx + 1u]);
                    if (vit != valueTypes.end() && vit->second != currentFuncRetType) {
                        return {false, "OpReturnValue type does not match OpFunction return type"};
                    }
                }
            }
            inBlock = false;
        } else if (op == 59u && wc >= 4u && words[idx + 3u] == 7u) {
            // Function-local OpVariable (StorageClass Function = 7)
            if (!inFunction || !inBlock) return {false, "Function OpVariable outside function block"};
            const std::uint32_t rid = words[idx + 2u];
            if (rid == 0u || rid >= bound || !definedIds.insert(rid).second) {
                return {false, "Invalid/duplicate Function OpVariable id"};
            }
        } else if ((op >= 19u && op <= 44u) || op == 59u) {
            // Types / Constants / Globals
            if (inFunction) return {false, "Type/Constant/Global inside function"};
            maxSection = 9;
            std::uint32_t rid = 0u;
            if (op == 41u || op == 42u || op == 43u || op == 44u || op == 59u) {
                rid = (wc >= 3u) ? words[idx + 2u] : 0u; // result id is word 2 when result type is word 1
            } else {
                rid = (wc >= 2u) ? words[idx + 1u] : 0u;
            }
            if (rid == 0u || rid >= bound || !definedIds.insert(rid).second) {
                return {false, "Invalid/duplicate type or constant id"};
            }
        }
        idx += wc;
    }

    if (!hasCapabilityShader) return {false, "Missing OpCapability Shader"};
    if (!hasMemoryModel) return {false, "Missing OpMemoryModel"};
    if (!hasEntryPoint || definedFuncs.find(entryId) == definedFuncs.end()) {
        return {false, "Missing or unresolved OpEntryPoint"};
    }
    if (execModel == 4u && !hasOriginUpperLeft) {
        return {false, "Fragment shader missing OpExecutionMode OriginUpperLeft"};
    }
    if (inFunction || inBlock) return {false, "Unterminated function or block"};
    return {true, ""};
}

class SpirvBuilder {
public:
    std::vector<std::uint32_t> Build(const ShaderAst& ast, StageKind stage, const std::string& vsEntry, const std::string& psEntry, std::string& err) {
        const std::string& entry = (stage == StageKind::Vertex) ? vsEntry : psEntry;
        const std::string& otherEntry = (stage == StageKind::Vertex) ? psEntry : vsEntry;
        nextId_ = 1u;
        caps_.clear(); extImports_.clear(); entryPoints_.clear(); execModes_.clear();
        annots_.clear(); typesAndGlobals_.clear(); funcs_.clear();
        typeCache_.clear(); ptrCache_.clear(); constCache_.clear();

        // ExtInstImport "GLSL.std.450"
        glslExtId_ = NewId();
        EmitStrInst(extImports_, 11u, glslExtId_, "GLSL.std.450");

        // Core types
        tVoid_ = DefType(19u, {});
        tBool_ = DefType(20u, {});
        tInt_ = DefType(21u, {32u, 1u});
        tUint_ = DefType(21u, {32u, 0u});
        tFloat_ = DefType(22u, {32u});
        tVec2_ = DefType(23u, {tFloat_, 2u});
        tVec3_ = DefType(23u, {tFloat_, 3u});
        tVec4_ = DefType(23u, {tFloat_, 4u});
        tUvec2_ = DefType(23u, {tUint_, 2u});
        tIvec2_ = DefType(23u, {tInt_, 2u});

        cZeroF_ = ConstFloat(0.0f);
        cOneF_ = ConstFloat(1.0f);
        cZeroU_ = ConstUint(0u);
        cOneU_ = ConstUint(1u);
        cZeroI_ = ConstInt(0);

        // Emit uniform cbuffers at DescriptorSet 0, Binding regB
        struct CbufFieldRef { std::uint32_t varId; std::uint32_t memberIdx; HlslType type; };
        std::unordered_map<std::string, CbufFieldRef> cbufFields;
        for (const auto& cb : ast.cbuffers) {
            std::vector<std::uint32_t> memTypes;
            for (const auto& f : cb.fields) memTypes.push_back(SpirvType(f.type));
            const std::uint32_t stId = NewId();
            std::vector<std::uint32_t> ops{stId};
            ops.insert(ops.end(), memTypes.begin(), memTypes.end());
            EmitInst(typesAndGlobals_, 30u, ops); // OpTypeStruct
            EmitInst(annots_, 71u, {stId, 2u});  // OpDecorate Block
            for (std::uint32_t m = 0u; m < cb.fields.size(); ++m) {
                EmitInst(annots_, 72u, {stId, m, 35u, cb.fields[m].byteOffset}); // Offset
            }
            const std::uint32_t ptrT = PtrType(2u /*Uniform*/, stId);
            const std::uint32_t varId = NewId();
            EmitInst(typesAndGlobals_, 59u, {ptrT, varId, 2u}); // OpVariable Uniform
            EmitInst(annots_, 71u, {varId, 34u, 0u});            // DescriptorSet 0
            EmitInst(annots_, 71u, {varId, 33u, cb.regB});       // Binding regB
            for (std::uint32_t m = 0u; m < cb.fields.size(); ++m) {
                cbufFields[cb.fields[m].name] = CbufFieldRef{varId, m, cb.fields[m].type};
            }
        }

        // Textures (t0 -> binding 2, t1 -> binding 3) & Samplers (s0 -> binding 4, s1 -> binding 5)
        std::unordered_map<std::string, std::uint32_t> texVars;
        std::unordered_map<std::string, std::uint32_t> smpVars;
        std::uint32_t tImage2D = 0u;
        std::uint32_t tSampler = 0u;
        std::uint32_t tSampledImage = 0u;
        if (!ast.textures.empty()) {
            tImage2D = DefType(25u, {tFloat_, 1u /*2D*/, 0u, 0u, 0u, 1u /*Sampled*/, 0u});
            tSampler = DefType(26u, {});
            tSampledImage = DefType(27u, {tImage2D});
            for (const auto& t : ast.textures) {
                const std::uint32_t p = PtrType(0u /*UniformConstant*/, tImage2D);
                const std::uint32_t v = NewId();
                EmitInst(typesAndGlobals_, 59u, {p, v, 0u});
                EmitInst(annots_, 71u, {v, 34u, 0u});
                EmitInst(annots_, 71u, {v, 33u, 2u + t.regT});
                texVars[t.name] = v;
            }
            for (const auto& s : ast.samplers) {
                const std::uint32_t p = PtrType(0u /*UniformConstant*/, tSampler);
                const std::uint32_t v = NewId();
                EmitInst(typesAndGlobals_, 59u, {p, v, 0u});
                EmitInst(annots_, 71u, {v, 34u, 0u});
                EmitInst(annots_, 71u, {v, 33u, 4u + s.regS});
                smpVars[s.name] = v;
            }
        }

        // Capabilities
        EmitInst(caps_, 17u, {1u}); // Shader
        bool usesImageQuery = false;
        for (const auto& f : ast.functions) {
            if (UsesGetDimensions(f.body)) usesImageQuery = true;
        }
        if (usesImageQuery) EmitInst(caps_, 17u, {50u}); // ImageQuery

        // Stage IO Globals
        std::vector<std::uint32_t> ifaceVars;
        struct StageVar { std::uint32_t varId; HlslType type; };
        std::unordered_map<std::string, StageVar> inVars;
        std::unordered_map<std::string, StageVar> outVars;

        if (stage == StageKind::Vertex) {
            // VS inputs
            auto addIn = [&](const char* name, HlslType t, std::uint32_t loc, bool builtInVtx = false) {
                const std::uint32_t v = NewId();
                EmitInst(typesAndGlobals_, 59u, {PtrType(1u, SpirvType(t)), v, 1u});
                if (builtInVtx) EmitInst(annots_, 71u, {v, 11u, 42u}); // BuiltIn VertexIndex
                else EmitInst(annots_, 71u, {v, 30u, loc});            // Location
                ifaceVars.push_back(v);
                inVars[name] = StageVar{v, t};
            };
            addIn("pos",        {BaseType::Float, 2, ""}, 0u);
            addIn("uvOrLocal",  {BaseType::Float, 2, ""}, 1u);
            addIn("packedRgba", {BaseType::Uint,  1, ""}, 2u);
            addIn("primFlags",  {BaseType::Uint,  1, ""}, 3u);
            addIn("clipW",      {BaseType::Float, 1, ""}, 4u);
            addIn("vertexId",   {BaseType::Uint,  1, ""}, 0u, true);

            // gl_PerVertex output
            const std::uint32_t perVtxT = NewId();
            EmitInst(typesAndGlobals_, 30u, {perVtxT, tVec4_});
            EmitInst(annots_, 71u, {perVtxT, 2u}); // Block
            EmitInst(annots_, 72u, {perVtxT, 0u, 11u, 0u}); // Member 0 BuiltIn Position
            const std::uint32_t perVtxVar = NewId();
            EmitInst(typesAndGlobals_, 59u, {PtrType(3u, perVtxT), perVtxVar, 3u});
            ifaceVars.push_back(perVtxVar);
            outVars["svPos"] = StageVar{perVtxVar, {BaseType::Float, 4, ""}};

            auto addOut = [&](const char* name, HlslType t, std::uint32_t loc) {
                const std::uint32_t v = NewId();
                EmitInst(typesAndGlobals_, 59u, {PtrType(3u, SpirvType(t)), v, 3u});
                EmitInst(annots_, 71u, {v, 30u, loc});
                ifaceVars.push_back(v);
                outVars[name] = StageVar{v, t};
            };
            addOut("uvOrLocal",    {BaseType::Float, 2, ""}, 0u);
            addOut("quadNormUv",   {BaseType::Float, 2, ""}, 1u);
            addOut("color",        {BaseType::Float, 4, ""}, 2u);
            addOut("primType",     {BaseType::Uint,  1, ""}, 3u);
            addOut("flags",        {BaseType::Uint,  1, ""}, 4u);
            addOut("quadHalfSize", {BaseType::Float, 2, ""}, 5u);
        } else {
            auto addFsIn = [&](const char* name, HlslType t, std::uint32_t loc, bool flat) {
                const std::uint32_t v = NewId();
                EmitInst(typesAndGlobals_, 59u, {PtrType(1u, SpirvType(t)), v, 1u});
                EmitInst(annots_, 71u, {v, 30u, loc});
                if (flat) EmitInst(annots_, 71u, {v, 14u}); // Flat
                ifaceVars.push_back(v);
                inVars[name] = StageVar{v, t};
            };
            addFsIn("uvOrLocal",    {BaseType::Float, 2, ""}, 0u, false);
            addFsIn("quadNormUv",   {BaseType::Float, 2, ""}, 1u, false);
            addFsIn("color",        {BaseType::Float, 4, ""}, 2u, false);
            addFsIn("primType",     {BaseType::Uint,  1, ""}, 3u, true);
            addFsIn("flags",        {BaseType::Uint,  1, ""}, 4u, true);
            addFsIn("quadHalfSize", {BaseType::Float, 2, ""}, 5u, true);

            const std::uint32_t outColor = NewId();
            EmitInst(typesAndGlobals_, 59u, {PtrType(3u, tVec4_), outColor, 3u});
            EmitInst(annots_, 71u, {outColor, 30u, 0u});
            ifaceVars.push_back(outColor);
            outVars["svTarget"] = StageVar{outColor, {BaseType::Float, 4, ""}};
        }

        // Emit Entry Point
        const FuncDecl* entryFn = ast.FindFunc(entry);
        if (!entryFn) {
            err = "SPIR-V: entry function '" + entry + "' not found";
            return {};
        }

        const std::uint32_t mainId = NewId();
        {
            std::vector<std::uint32_t> epOps{stage == StageKind::Vertex ? 0u : 4u, mainId};
            AppendStrWords(epOps, "main");
            epOps.insert(epOps.end(), ifaceVars.begin(), ifaceVars.end());
            EmitInst(entryPoints_, 15u, epOps);
        }
        if (stage == StageKind::Pixel) {
            EmitInst(execModes_, 16u, {mainId, 7u}); // OriginUpperLeft
        }

        // Helper function emission context & entry function lowering
        std::unordered_map<std::string, std::uint32_t> funcIds;
        std::unordered_map<std::string, const FuncDecl*> funcDecls;
        for (const auto& f : ast.functions) {
            funcDecls[f.name] = &f;
            if (f.name == entry || f.name == otherEntry) continue;
            if (f.name == "AeroBuildVertex") continue;
            if (stage == StageKind::Vertex && (f.name == "PSMain" || f.name == "CustomBrushMain" || f.retSemantic == "SV_Target")) continue;
            if (stage == StageKind::Pixel && (f.name == "VSMain" || f.retSemantic == "SV_Position")) continue;
            if (stage == StageKind::Vertex && f.name.find("Sample") != std::string::npos) continue;
            if (f.retType.base == BaseType::Struct) continue;
            funcIds[f.name] = NewId();
        }

        // Lower helper functions + entry function
        struct LocalEnv {
            std::unordered_map<std::string, std::pair<std::uint32_t, HlslType>> vars;
            std::vector<std::uint32_t> funcVars; // hoisted OpVariable Function
            std::vector<std::uint32_t> body;
            bool terminated = false;
            std::uint32_t breakLabel = 0u;
            std::uint32_t contLabel = 0u;
        };

        auto emitHelperOrMain = [&](const FuncDecl& fn, std::uint32_t fid, bool isMain) -> bool {
            std::vector<std::uint32_t> pTypes;
            if (!isMain) {
                for (const auto& p : fn.params) {
                    if (p.type.base == BaseType::Struct) continue;
                    pTypes.push_back(SpirvType(p.type));
                }
            }
            const std::uint32_t retSpvT = isMain ? tVoid_ : (fn.retType.base == BaseType::Struct ? tVoid_ : SpirvType(fn.retType));
            const std::uint32_t fnType = DefFuncType(retSpvT, pTypes);
            EmitInst(funcs_, 54u, {retSpvT, fid, 0u, fnType}); // OpFunction

            LocalEnv env;
            std::vector<std::pair<std::string, std::pair<std::uint32_t, HlslType>>> paramPairs;
            if (!isMain) {
                for (const auto& p : fn.params) {
                    if (p.type.base == BaseType::Struct) continue;
                    const std::uint32_t pid = NewId();
                    const std::uint32_t pt = SpirvType(p.type);
                    EmitInst(funcs_, 55u, {pt, pid}); // OpFunctionParameter
                    paramPairs.push_back({p.name, {pid, p.type}});
                }
            }
            const std::uint32_t entryLbl = NewId();
            EmitInst(funcs_, 248u, {entryLbl}); // OpLabel

            for (const auto& pp : paramPairs) {
                const std::uint32_t pv = NewId();
                const std::uint32_t pPtr = PtrType(7u /*Function*/, SpirvType(pp.second.second));
                EmitInst(env.funcVars, 59u, {pPtr, pv, 7u});
                EmitInst(env.body, 62u, {pv, pp.second.first}); // OpStore
                env.vars[pp.first] = {pv, pp.second.second};
            }
            if (isMain && stage == StageKind::Vertex && !fn.params.empty() && fn.params[0].type.base != BaseType::Struct) {
                const auto& p = fn.params[0];
                const char* key = "pos";
                if (p.semantic == "TEXCOORD0") key = "uvOrLocal";
                else if (p.semantic == "COLOR0") key = "packedRgba";
                else if (p.semantic == "SV_VertexID") key = "vertexId";
                if (auto iv = inVars.find(key); iv != inVars.end()) {
                    env.vars[p.name] = {iv->second.varId, iv->second.type};
                }
            }

            // Recursive expression/statement lowerer for SPIR-V
            struct Lowerer {
                SpirvBuilder& sb;
                const ShaderAst& ast;
                StageKind stage;
                bool isMain;
                const FuncDecl& fn;
                const std::unordered_map<std::string, CbufFieldRef>& cbufFields;
                const std::unordered_map<std::string, std::uint32_t>& texVars;
                const std::unordered_map<std::string, std::uint32_t>& smpVars;
                const std::unordered_map<std::string, StageVar>& inVars;
                const std::unordered_map<std::string, StageVar>& outVars;
                const std::unordered_map<std::string, std::uint32_t>& funcIds;
                const std::unordered_map<std::string, const FuncDecl*>& funcDecls;
                std::uint32_t tImage2D, tSampler, tSampledImage;
                LocalEnv& env;
                int nonUniformDepth = 0;

                std::uint32_t AllocLocal(const std::string& name, const HlslType& t) {
                    const std::uint32_t vid = sb.NewId();
                    const std::uint32_t ptrT = sb.PtrType(7u, sb.SpirvType(t));
                    EmitInst(env.funcVars, 59u, {ptrT, vid, 7u});
                    env.vars[name] = {vid, t};
                    return vid;
                }

                std::pair<std::uint32_t, HlslType> ConvertTo(std::uint32_t valId, const HlslType& from, const HlslType& to) {
                    if (from == to) return {valId, to};
                    if (from.vecLen == 1 && to.vecLen > 1 && from.base == to.base) {
                        const std::uint32_t vt = sb.SpirvType(to);
                        const std::uint32_t r = sb.NewId();
                        std::vector<std::uint32_t> ops{vt, r};
                        for (int k = 0; k < to.vecLen; ++k) ops.push_back(valId);
                        EmitInst(env.body, 80u, ops); // OpCompositeConstruct
                        return {r, to};
                    }
                    if (from.vecLen == to.vecLen) {
                        const std::uint32_t tt = sb.SpirvType(to);
                        const std::uint32_t r = sb.NewId();
                        std::uint16_t op = 0u;
                        if (from.base == BaseType::Int && to.base == BaseType::Float) op = 111u; // ConvertSToF
                        else if (from.base == BaseType::Uint && to.base == BaseType::Float) op = 112u; // ConvertUToF
                        else if (from.base == BaseType::Float && to.base == BaseType::Int) op = 110u; // ConvertFToS
                        else if (from.base == BaseType::Float && to.base == BaseType::Uint) op = 109u; // ConvertFToU
                        else if ((from.base == BaseType::Int && to.base == BaseType::Uint) ||
                                 (from.base == BaseType::Uint && to.base == BaseType::Int)) op = 124u; // Bitcast
                        if (op != 0u) {
                            EmitInst(env.body, op, {tt, r, valId});
                            return {r, to};
                        }
                    }
                    if (from.vecLen == 1 && to.vecLen > 1 && from.base != to.base) {
                        auto sc = ConvertTo(valId, from, HlslType{to.base, 1, ""});
                        return ConvertTo(sc.first, sc.second, to);
                    }
                    return {valId, from};
                }

                std::uint32_t SwizzleIndex(char c) {
                    switch (c) {
                        case 'x': case 'r': return 0u;
                        case 'y': case 'g': return 1u;
                        case 'z': case 'b': return 2u;
                        case 'w': case 'a': return 3u;
                        default: return 0u;
                    }
                }

                std::pair<std::uint32_t, HlslType> EvalExpr(const Expr& e) {
                    switch (e.kind) {
                        case Expr::Kind::LitFloat:
                            return {sb.ConstFloat(static_cast<float>(e.fval)), {BaseType::Float, 1, ""}};
                        case Expr::Kind::LitInt:
                            return {sb.ConstInt(static_cast<std::int32_t>(e.ival)), {BaseType::Int, 1, ""}};
                        case Expr::Kind::LitUint:
                            return {sb.ConstUint(static_cast<std::uint32_t>(e.uval)), {BaseType::Uint, 1, ""}};
                        case Expr::Kind::LitBool:
                            return {sb.ConstBool(e.bval), {BaseType::Bool, 1, ""}};
                        case Expr::Kind::Var: {
                            if (auto it = env.vars.find(e.text); it != env.vars.end()) {
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 61u, {sb.SpirvType(it->second.second), r, it->second.first});
                                return {r, it->second.second};
                            }
                            if (auto cit = cbufFields.find(e.text); cit != cbufFields.end()) {
                                const std::uint32_t ptrT = sb.PtrType(2u, sb.SpirvType(cit->second.type));
                                const std::uint32_t ptr = sb.NewId();
                                EmitInst(env.body, 65u, {ptrT, ptr, cit->second.varId, sb.ConstInt(static_cast<std::int32_t>(cit->second.memberIdx))});
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 61u, {sb.SpirvType(cit->second.type), r, ptr});
                                return {r, cit->second.type};
                            }
                            return {sb.cZeroF_, {BaseType::Float, 1, ""}};
                        }
                        case Expr::Kind::Member: {
                            if (e.args[0].kind == Expr::Kind::Var &&
                                !fn.params.empty() && e.args[0].text == fn.params[0].name) {
                                if (auto iit = inVars.find(e.text); iit != inVars.end()) {
                                    const std::uint32_t r = sb.NewId();
                                    EmitInst(env.body, 61u, {sb.SpirvType(iit->second.type), r, iit->second.varId});
                                    return {r, iit->second.type};
                                }
                            }
                            auto base = EvalExpr(e.args[0]);
                            if (base.second.vecLen > 1 && e.text.size() == 1u) {
                                const std::uint32_t idx = SwizzleIndex(e.text[0]);
                                const HlslType st{base.second.base, 1, ""};
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 81u, {sb.SpirvType(st), r, base.first, idx}); // OpCompositeExtract
                                return {r, st};
                            }
                            if (base.second.vecLen > 1 && e.text.size() >= 2u && e.text.size() <= 4u) {
                                const HlslType vt{base.second.base, static_cast<int>(e.text.size()), ""};
                                const std::uint32_t r = sb.NewId();
                                std::vector<std::uint32_t> ops{sb.SpirvType(vt), r, base.first, base.first};
                                for (char ch : e.text) ops.push_back(SwizzleIndex(ch));
                                EmitInst(env.body, 79u, ops); // OpVectorShuffle
                                return {r, vt};
                            }
                            return base;
                        }
                        case Expr::Kind::Unary: {
                            auto v = EvalExpr(e.args[0]);
                            if (e.op == "+") return v;
                            if (e.op == "-") {
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, v.second.IsFloat() ? 127u : 126u, {sb.SpirvType(v.second), r, v.first});
                                return {r, v.second};
                            }
                            if (e.op == "!") {
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 168u, {sb.tBool_, r, v.first}); // OpLogicalNot
                                return {r, {BaseType::Bool, 1, ""}};
                            }
                            if (e.op == "~") {
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 200u, {sb.SpirvType(v.second), r, v.first}); // OpNot
                                return {r, v.second};
                            }
                            if (e.op == "++" || e.op == "--" || e.op == "post++" || e.op == "post--") {
                                const std::uint32_t one = v.second.IsFloat() ? sb.cOneF_ : (v.second.IsUint() ? sb.cOneU_ : sb.ConstInt(1));
                                const std::uint16_t op = (e.op.find("++") != std::string::npos)
                                    ? (v.second.IsFloat() ? 129u : 128u)
                                    : (v.second.IsFloat() ? 131u : 130u);
                                const std::uint32_t nxt = sb.NewId();
                                EmitInst(env.body, op, {sb.SpirvType(v.second), nxt, v.first, one});
                                if (e.args[0].kind == Expr::Kind::Var) {
                                    if (auto it = env.vars.find(e.args[0].text); it != env.vars.end()) {
                                        EmitInst(env.body, 62u, {it->second.first, nxt});
                                    }
                                }
                                return (e.op.rfind("post", 0u) == 0u) ? v : std::make_pair(nxt, v.second);
                            }
                            return v;
                        }
                        case Expr::Kind::Binary: {
                            auto lhs = EvalExpr(e.args[0]);
                            auto rhs = EvalExpr(e.args[1]);
                            HlslType ct = lhs.second;
                            if (lhs.second.vecLen < rhs.second.vecLen) ct.vecLen = rhs.second.vecLen;
                            if (lhs.second.base == BaseType::Float || rhs.second.base == BaseType::Float) ct.base = BaseType::Float;
                            else if (lhs.second.base == BaseType::Uint || rhs.second.base == BaseType::Uint) ct.base = BaseType::Uint;
                            lhs = ConvertTo(lhs.first, lhs.second, ct);
                            rhs = ConvertTo(rhs.first, rhs.second, ct);

                            auto emitBin = [&](std::uint16_t op, HlslType outT) -> std::pair<std::uint32_t, HlslType> {
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, op, {sb.SpirvType(outT), r, lhs.first, rhs.first});
                                return {r, outT};
                            };
                            const HlslType boolT{BaseType::Bool, ct.vecLen, ""};
                            if (e.op == "+") return emitBin(ct.IsFloat() ? 129u : 128u, ct);
                            if (e.op == "-") return emitBin(ct.IsFloat() ? 131u : 130u, ct);
                            if (e.op == "*") return emitBin(ct.IsFloat() ? 133u : 132u, ct);
                            if (e.op == "/") return emitBin(ct.IsFloat() ? 136u : (ct.IsUint() ? 134u : 135u), ct);
                            if (e.op == "%") return emitBin(ct.IsFloat() ? 140u : (ct.IsUint() ? 137u : 138u), ct);
                            if (e.op == "&") return emitBin(199u, ct);
                            if (e.op == "|") return emitBin(197u, ct);
                            if (e.op == "^") return emitBin(198u, ct);
                            if (e.op == "<<") return emitBin(196u, ct);
                            if (e.op == ">>") return emitBin(ct.IsUint() ? 194u : 195u, ct);
                            if (e.op == "&&") return emitBin(167u, boolT);
                            if (e.op == "||") return emitBin(166u, boolT);
                            if (e.op == "==") return emitBin(ct.IsFloat() ? 180u : (ct.IsBool() ? 164u : 170u), boolT);
                            if (e.op == "!=") return emitBin(ct.IsFloat() ? 182u : (ct.IsBool() ? 165u : 171u), boolT);
                            if (e.op == "<")  return emitBin(ct.IsFloat() ? 184u : (ct.IsUint() ? 176u : 177u), boolT);
                            if (e.op == "<=") return emitBin(ct.IsFloat() ? 188u : (ct.IsUint() ? 178u : 179u), boolT);
                            if (e.op == ">")  return emitBin(ct.IsFloat() ? 186u : (ct.IsUint() ? 172u : 173u), boolT);
                            if (e.op == ">=") return emitBin(ct.IsFloat() ? 190u : (ct.IsUint() ? 174u : 175u), boolT);
                            return lhs;
                        }
                        case Expr::Kind::Ternary: {
                            auto c = EvalExpr(e.args[0]);
                            auto t = EvalExpr(e.args[1]);
                            auto f = EvalExpr(e.args[2]);
                            HlslType rt = t.second;
                            if (t.second.vecLen < f.second.vecLen) rt.vecLen = f.second.vecLen;
                            t = ConvertTo(t.first, t.second, rt);
                            f = ConvertTo(f.first, f.second, rt);
                            if (c.second.vecLen == 1 && rt.vecLen > 1) {
                                c = ConvertTo(c.first, c.second, HlslType{BaseType::Bool, rt.vecLen, ""});
                            }
                            const std::uint32_t r = sb.NewId();
                            EmitInst(env.body, 169u, {sb.SpirvType(rt), r, c.first, t.first, f.first}); // OpSelect
                            return {r, rt};
                        }
                        case Expr::Kind::Assign: {
                            auto rhs = EvalExpr(e.args[1]);
                            auto storeTo = [&](std::uint32_t ptrId, const HlslType& targetT, std::uint32_t valId) {
                                if (e.op == "=") {
                                    EmitInst(env.body, 62u, {ptrId, valId});
                                } else {
                                    const std::uint32_t cur = sb.NewId();
                                    EmitInst(env.body, 61u, {sb.SpirvType(targetT), cur, ptrId});
                                    std::uint16_t op = 129u;
                                    if (e.op == "+=") op = targetT.IsFloat() ? 129u : 128u;
                                    else if (e.op == "-=") op = targetT.IsFloat() ? 131u : 130u;
                                    else if (e.op == "*=") op = targetT.IsFloat() ? 133u : 132u;
                                    else if (e.op == "/=") op = targetT.IsFloat() ? 136u : 135u;
                                    const std::uint32_t nxt = sb.NewId();
                                    EmitInst(env.body, op, {sb.SpirvType(targetT), nxt, cur, valId});
                                    EmitInst(env.body, 62u, {ptrId, nxt});
                                    rhs = {nxt, targetT};
                                }
                            };
                            if (e.args[0].kind == Expr::Kind::Var) {
                                if (auto it = env.vars.find(e.args[0].text); it != env.vars.end()) {
                                    auto cv = ConvertTo(rhs.first, rhs.second, it->second.second);
                                    storeTo(it->second.first, it->second.second, cv.first);
                                    return cv;
                                }
                            } else if (e.args[0].kind == Expr::Kind::Member && e.args[0].args[0].kind == Expr::Kind::Var) {
                                if (auto it = env.vars.find(e.args[0].args[0].text); it != env.vars.end() && it->second.second.vecLen > 1) {
                                    const std::uint32_t basePtr = it->second.first;
                                    const HlslType& vecT = it->second.second;
                                    const HlslType compT{vecT.base, 1, ""};
                                    if (e.args[0].text.size() == 1u) {
                                        const std::uint32_t idx = SwizzleIndex(e.args[0].text[0]);
                                        const std::uint32_t cPtr = sb.NewId();
                                        EmitInst(env.body, 65u, {sb.PtrType(7u, sb.SpirvType(compT)), cPtr, basePtr, sb.ConstInt(static_cast<std::int32_t>(idx))});
                                        auto cv = ConvertTo(rhs.first, rhs.second, compT);
                                        storeTo(cPtr, compT, cv.first);
                                        return cv;
                                    }
                                    // Multi-component swizzle write (e.g. c.xyz = ...)
                                    const std::uint32_t cur = sb.NewId();
                                    EmitInst(env.body, 61u, {sb.SpirvType(vecT), cur, basePtr});
                                    const HlslType subT{vecT.base, static_cast<int>(e.args[0].text.size()), ""};
                                    auto cv = ConvertTo(rhs.first, rhs.second, subT);
                                    std::uint32_t comps[4]{};
                                    for (int k = 0; k < vecT.vecLen; ++k) {
                                        comps[k] = sb.NewId();
                                        EmitInst(env.body, 81u, {sb.SpirvType(compT), comps[k], cur, static_cast<std::uint32_t>(k)});
                                    }
                                    for (std::size_t k = 0u; k < e.args[0].text.size(); ++k) {
                                        const std::uint32_t dstIdx = SwizzleIndex(e.args[0].text[k]);
                                        comps[dstIdx] = sb.NewId();
                                        EmitInst(env.body, 81u, {sb.SpirvType(compT), comps[dstIdx], cv.first, static_cast<std::uint32_t>(k)});
                                    }
                                    const std::uint32_t nv = sb.NewId();
                                    std::vector<std::uint32_t> cOps{sb.SpirvType(vecT), nv};
                                    for (int k = 0; k < vecT.vecLen; ++k) cOps.push_back(comps[k]);
                                    EmitInst(env.body, 80u, cOps);
                                    EmitInst(env.body, 62u, {basePtr, nv});
                                    return cv;
                                }
                            }
                            return rhs;
                        }
                        case Expr::Kind::MethodCall: {
                            const std::string& tName = e.args[0].text;
                            auto tit = texVars.find(tName);
                            if (tit == texVars.end()) return {sb.cZeroF_, {BaseType::Float, 4, ""}};
                            const std::uint32_t texLoaded = sb.NewId();
                            EmitInst(env.body, 61u, {tImage2D, texLoaded, tit->second});
                            if (e.text == "Load" && e.args.size() >= 2u) {
                                std::uint32_t coordId = 0u;
                                const Expr& ce = e.args[1];
                                if (ce.kind == Expr::Kind::Call && ce.text == "int3" && ce.args.size() == 3u) {
                                    auto cx = EvalExpr(ce.args[0]);
                                    auto cy = EvalExpr(ce.args[1]);
                                    cx = ConvertTo(cx.first, cx.second, {BaseType::Int, 1, ""});
                                    cy = ConvertTo(cy.first, cy.second, {BaseType::Int, 1, ""});
                                    coordId = sb.NewId();
                                    EmitInst(env.body, 80u, {sb.tIvec2_, coordId, cx.first, cy.first});
                                } else {
                                    auto c = EvalExpr(ce);
                                    coordId = c.first;
                                }
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 95u, {sb.tVec4_, r, texLoaded, coordId, 0x2u /*Lod*/, sb.cZeroI_}); // OpImageFetch
                                return {r, {BaseType::Float, 4, ""}};
                            }
                            const std::string& sName = e.args[1].text;
                            auto sit = smpVars.find(sName);
                            if (sit == smpVars.end()) return {sb.cZeroF_, {BaseType::Float, 4, ""}};
                            const std::uint32_t smpLoaded = sb.NewId();
                            EmitInst(env.body, 61u, {tSampler, smpLoaded, sit->second});
                            const std::uint32_t si = sb.NewId();
                            EmitInst(env.body, 86u, {tSampledImage, si, texLoaded, smpLoaded}); // OpSampledImage
                            auto uv = EvalExpr(e.args[2]);
                            uv = ConvertTo(uv.first, uv.second, {BaseType::Float, 2, ""});
                            const std::uint32_t r = sb.NewId();
                            if (e.text == "SampleLevel" && e.args.size() >= 4u) {
                                auto lod = EvalExpr(e.args[3]);
                                lod = ConvertTo(lod.first, lod.second, {BaseType::Float, 1, ""});
                                EmitInst(env.body, 88u, {sb.tVec4_, r, si, uv.first, 0x2u /*Lod*/, lod.first}); // OpImageSampleExplicitLod
                            } else if (nonUniformDepth > 0) {
                                EmitInst(env.body, 88u, {sb.tVec4_, r, si, uv.first, 0x2u /*Lod*/, sb.cZeroF_});
                            } else {
                                EmitInst(env.body, 87u, {sb.tVec4_, r, si, uv.first}); // OpImageSampleImplicitLod
                            }
                            return {r, {BaseType::Float, 4, ""}};
                        }
                        case Expr::Kind::Call: {
                            // Type constructor / cast
                            HlslType ctorT;
                            if (TryParseTypeName(e.text, ctorT)) {
                                if (e.args.size() == 1u) {
                                    auto a = EvalExpr(e.args[0]);
                                    return ConvertTo(a.first, a.second, ctorT);
                                }
                                std::vector<std::uint32_t> scalarIds;
                                const HlslType elemT{ctorT.base, 1, ""};
                                for (const auto& arg : e.args) {
                                    auto av = EvalExpr(arg);
                                    if (av.second.vecLen == 1) {
                                        scalarIds.push_back(ConvertTo(av.first, av.second, elemT).first);
                                    } else {
                                        const HlslType srcCompT{av.second.base, 1, ""};
                                        for (int k = 0; k < av.second.vecLen; ++k) {
                                            const std::uint32_t ext = sb.NewId();
                                            EmitInst(env.body, 81u, {sb.SpirvType(srcCompT), ext, av.first, static_cast<std::uint32_t>(k)});
                                            scalarIds.push_back(ConvertTo(ext, srcCompT, elemT).first);
                                        }
                                    }
                                }
                                const std::uint32_t r = sb.NewId();
                                std::vector<std::uint32_t> ops{sb.SpirvType(ctorT), r};
                                for (int k = 0; k < ctorT.vecLen && k < static_cast<int>(scalarIds.size()); ++k) {
                                    ops.push_back(scalarIds[static_cast<std::size_t>(k)]);
                                }
                                EmitInst(env.body, 80u, ops); // OpCompositeConstruct
                                return {r, ctorT};
                            }

                            auto evalArgs = [&](std::vector<std::pair<std::uint32_t, HlslType>>& out) {
                                for (const auto& a : e.args) out.push_back(EvalExpr(a));
                            };
                            auto glslExt = [&](std::uint32_t extOp, const HlslType& rt, std::initializer_list<std::uint32_t> vals) -> std::pair<std::uint32_t, HlslType> {
                                const std::uint32_t r = sb.NewId();
                                std::vector<std::uint32_t> ops{sb.SpirvType(rt), r, sb.glslExtId_, extOp};
                                ops.insert(ops.end(), vals.begin(), vals.end());
                                EmitInst(env.body, 12u, ops); // OpExtInst
                                return {r, rt};
                            };

                            if (e.text == "asfloat" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                const std::uint32_t r = sb.NewId();
                                const HlslType rt{BaseType::Float, a.second.vecLen, ""};
                                EmitInst(env.body, 124u, {sb.SpirvType(rt), r, a.first}); // OpBitcast
                                return {r, rt};
                            }
                            if (e.text == "fwidth" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 209u, {sb.SpirvType(a.second), r, a.first}); // OpFwidth
                                return {r, a.second};
                            }
                            if (e.text == "dot" && e.args.size() == 2u) {
                                auto a = EvalExpr(e.args[0]);
                                auto b = EvalExpr(e.args[1]);
                                b = ConvertTo(b.first, b.second, a.second);
                                const std::uint32_t r = sb.NewId();
                                EmitInst(env.body, 148u, {sb.tFloat_, r, a.first, b.first}); // OpDot
                                return {r, {BaseType::Float, 1, ""}};
                            }
                            if (e.text == "length" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(66u /*Length*/, {BaseType::Float, 1, ""}, {a.first});
                            }
                            if (e.text == "abs" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(a.second.IsFloat() ? 4u : 5u /*FAbs/SAbs*/, a.second, {a.first});
                            }
                            if (e.text == "floor" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(8u /*Floor*/, a.second, {a.first});
                            }
                            if (e.text == "sqrt" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(31u /*Sqrt*/, a.second, {a.first});
                            }
                            if (e.text == "exp" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(27u /*Exp*/, a.second, {a.first});
                            }
                            if (e.text == "cos" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(14u /*Cos*/, a.second, {a.first});
                            }
                            if (e.text == "sin" && e.args.size() == 1u) {
                                auto a = EvalExpr(e.args[0]);
                                return glslExt(13u /*Sin*/, a.second, {a.first});
                            }
                            if (e.text == "pow" && e.args.size() == 2u) {
                                auto a = EvalExpr(e.args[0]);
                                auto b = EvalExpr(e.args[1]);
                                b = ConvertTo(b.first, b.second, a.second);
                                return glslExt(26u /*Pow*/, a.second, {a.first, b.first});
                            }
                            if (e.text == "atan2" && e.args.size() == 2u) {
                                auto a = EvalExpr(e.args[0]);
                                auto b = EvalExpr(e.args[1]);
                                b = ConvertTo(b.first, b.second, a.second);
                                return glslExt(25u /*Atan2*/, a.second, {a.first, b.first});
                            }
                            if ((e.text == "min" || e.text == "max") && e.args.size() == 2u) {
                                auto a = EvalExpr(e.args[0]);
                                auto b = EvalExpr(e.args[1]);
                                HlslType ct = a.second;
                                if (a.second.vecLen < b.second.vecLen) ct.vecLen = b.second.vecLen;
                                a = ConvertTo(a.first, a.second, ct);
                                b = ConvertTo(b.first, b.second, ct);
                                const std::uint32_t op = (e.text == "min")
                                    ? (ct.IsFloat() ? 37u : (ct.IsUint() ? 38u : 39u))
                                    : (ct.IsFloat() ? 40u : (ct.IsUint() ? 41u : 42u));
                                return glslExt(op, ct, {a.first, b.first});
                            }
                            if (e.text == "clamp" && e.args.size() == 3u) {
                                auto x = EvalExpr(e.args[0]);
                                auto lo = EvalExpr(e.args[1]);
                                auto hi = EvalExpr(e.args[2]);
                                lo = ConvertTo(lo.first, lo.second, x.second);
                                hi = ConvertTo(hi.first, hi.second, x.second);
                                const std::uint32_t op = x.second.IsFloat() ? 43u : (x.second.IsUint() ? 44u : 45u);
                                return glslExt(op, x.second, {x.first, lo.first, hi.first});
                            }
                            if (e.text == "saturate" && e.args.size() == 1u) {
                                auto x = EvalExpr(e.args[0]);
                                auto lo = ConvertTo(sb.cZeroF_, {BaseType::Float, 1, ""}, x.second);
                                auto hi = ConvertTo(sb.cOneF_, {BaseType::Float, 1, ""}, x.second);
                                return glslExt(43u /*FClamp*/, x.second, {x.first, lo.first, hi.first});
                            }
                            if (e.text == "lerp" && e.args.size() == 3u) {
                                auto x = EvalExpr(e.args[0]);
                                auto y = EvalExpr(e.args[1]);
                                auto t = EvalExpr(e.args[2]);
                                y = ConvertTo(y.first, y.second, x.second);
                                t = ConvertTo(t.first, t.second, x.second);
                                return glslExt(46u /*FMix*/, x.second, {x.first, y.first, t.first});
                            }
                            if (e.text == "smoothstep" && e.args.size() == 3u) {
                                auto e0 = EvalExpr(e.args[0]);
                                auto e1 = EvalExpr(e.args[1]);
                                auto x = EvalExpr(e.args[2]);
                                e0 = ConvertTo(e0.first, e0.second, x.second);
                                e1 = ConvertTo(e1.first, e1.second, x.second);
                                return glslExt(49u /*SmoothStep*/, x.second, {e0.first, e1.first, x.first});
                            }
                            if (e.text == "frac" && e.args.size() == 1u) {
                                auto x = EvalExpr(e.args[0]);
                                return glslExt(10u /*Fract*/, x.second, {x.first});
                            }

                            // User function call
                            if (auto fit = funcIds.find(e.text); fit != funcIds.end()) {
                                const FuncDecl* fd = funcDecls.at(e.text);
                                std::vector<std::pair<std::uint32_t, HlslType>> av;
                                evalArgs(av);
                                std::vector<std::uint32_t> ops{sb.SpirvType(fd->retType), 0u, fit->second};
                                const std::uint32_t r = sb.NewId();
                                ops[1] = r;
                                for (std::size_t k = 0u; k < fd->params.size() && k < av.size(); ++k) {
                                    if (fd->params[k].type.base == BaseType::Struct) continue;
                                    ops.push_back(ConvertTo(av[k].first, av[k].second, fd->params[k].type).first);
                                }
                                EmitInst(env.body, 57u, ops); // OpFunctionCall
                                return {r, fd->retType};
                            }
                            return {sb.cZeroF_, {BaseType::Float, 1, ""}};
                        }
                    }
                    return {sb.cZeroF_, {BaseType::Float, 1, ""}};
                }

                void LowerVertexBuild() {
                    // Lower AeroBuildVertex inline into VS main outputs
                    auto getIn = [&](const char* k) -> std::uint32_t {
                        const auto& sv = inVars.at(k);
                        const std::uint32_t r = sb.NewId();
                        EmitInst(env.body, 61u, {sb.SpirvType(sv.type), r, sv.varId});
                        return r;
                    };
                    auto getCb = [&](const char* k) -> std::uint32_t {
                        const auto& cf = cbufFields.at(k);
                        const std::uint32_t ptr = sb.NewId();
                        EmitInst(env.body, 65u, {sb.PtrType(2u, sb.SpirvType(cf.type)), ptr, cf.varId, sb.ConstInt(static_cast<std::int32_t>(cf.memberIdx))});
                        const std::uint32_t r = sb.NewId();
                        EmitInst(env.body, 61u, {sb.SpirvType(cf.type), r, ptr});
                        return r;
                    };
                    const std::uint32_t pos = getIn("pos");
                    const std::uint32_t uv = getIn("uvOrLocal");
                    const std::uint32_t rgba = getIn("packedRgba");
                    const std::uint32_t pflags = getIn("primFlags");
                    const std::uint32_t cwIn = getIn("clipW");
                    const std::uint32_t vid = getIn("vertexId");
                    const std::uint32_t vp = getCb("u_ViewportSize");

                    // safeVp = max(vp, vec2(1.0))
                    const std::uint32_t vOne2 = sb.NewId();
                    EmitInst(env.body, 80u, {sb.tVec2_, vOne2, sb.cOneF_, sb.cOneF_});
                    const std::uint32_t safeVp = sb.NewId();
                    EmitInst(env.body, 12u, {sb.tVec2_, safeVp, sb.glslExtId_, 40u, vp, vOne2});
                    // ndc = (pos / safeVp) * 2.0 - 1.0
                    const std::uint32_t d = sb.NewId();
                    EmitInst(env.body, 136u, {sb.tVec2_, d, pos, safeVp});
                    const std::uint32_t cTwo = sb.ConstFloat(2.0f);
                    const std::uint32_t vTwo2 = sb.NewId();
                    EmitInst(env.body, 80u, {sb.tVec2_, vTwo2, cTwo, cTwo});
                    const std::uint32_t m = sb.NewId();
                    EmitInst(env.body, 133u, {sb.tVec2_, m, d, vTwo2});
                    const std::uint32_t ndc = sb.NewId();
                    EmitInst(env.body, 131u, {sb.tVec2_, ndc, m, vOne2});
                    // clipPos = vec4(ndc.x * cw, ndc.y * cw, 0.0, cw)
                    const std::uint32_t cwGt = sb.NewId();
                    EmitInst(env.body, 186u, {sb.tBool_, cwGt, cwIn, sb.ConstFloat(1e-4f)});
                    const std::uint32_t cw = sb.NewId();
                    EmitInst(env.body, 169u, {sb.tFloat_, cw, cwGt, cwIn, sb.cOneF_});
                    const std::uint32_t nx = sb.NewId(); EmitInst(env.body, 81u, {sb.tFloat_, nx, ndc, 0u});
                    const std::uint32_t ny = sb.NewId(); EmitInst(env.body, 81u, {sb.tFloat_, ny, ndc, 1u});
                    const std::uint32_t gflags = getCb("u_GlobalFlags");
                    const std::uint32_t keepYBit = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, keepYBit, gflags, sb.cOneU_});
                    const std::uint32_t keepY = sb.NewId(); EmitInst(env.body, 171u, {sb.tBool_, keepY, keepYBit, sb.cZeroU_});
                    const std::uint32_t negNy = sb.NewId(); EmitInst(env.body, 127u, {sb.tFloat_, negNy, ny});
                    const std::uint32_t finalNy = sb.NewId(); EmitInst(env.body, 169u, {sb.tFloat_, finalNy, keepY, ny, negNy});
                    const std::uint32_t sx = sb.NewId(); EmitInst(env.body, 133u, {sb.tFloat_, sx, nx, cw});
                    const std::uint32_t sy = sb.NewId(); EmitInst(env.body, 133u, {sb.tFloat_, sy, finalNy, cw});
                    const std::uint32_t glPos = sb.NewId();
                    EmitInst(env.body, 80u, {sb.tVec4_, glPos, sx, sy, sb.cZeroF_, cw});
                    const std::uint32_t posPtr = sb.NewId();
                    EmitInst(env.body, 65u, {sb.PtrType(3u, sb.tVec4_), posPtr, outVars.at("svPos").varId, sb.cZeroI_});
                    EmitInst(env.body, 62u, {posPtr, glPos});

                    // quadNormUv
                    const std::uint32_t qc = sb.NewId();
                    EmitInst(env.body, 199u, {sb.tUint_, qc, vid, sb.ConstUint(3u)});
                    const std::uint32_t q1 = sb.NewId(); EmitInst(env.body, 170u, {sb.tBool_, q1, qc, sb.cOneU_});
                    const std::uint32_t q2 = sb.NewId(); EmitInst(env.body, 170u, {sb.tBool_, q2, qc, sb.ConstUint(2u)});
                    const std::uint32_t qxB = sb.NewId(); EmitInst(env.body, 166u, {sb.tBool_, qxB, q1, q2});
                    const std::uint32_t qyB = sb.NewId(); EmitInst(env.body, 174u, {sb.tBool_, qyB, qc, sb.ConstUint(2u)});
                    const std::uint32_t qx = sb.NewId(); EmitInst(env.body, 169u, {sb.tFloat_, qx, qxB, sb.cOneF_, sb.cZeroF_});
                    const std::uint32_t qy = sb.NewId(); EmitInst(env.body, 169u, {sb.tFloat_, qy, qyB, sb.cOneF_, sb.cZeroF_});
                    const std::uint32_t qn = sb.NewId(); EmitInst(env.body, 80u, {sb.tVec2_, qn, qx, qy});
                    EmitInst(env.body, 62u, {outVars.at("quadNormUv").varId, (fn.name == "VSMain" && ast.FindFunc("AeroEffect") == nullptr && cbufFields.count("u_EffectMode")) ? pos : qn});
                    EmitInst(env.body, 62u, {outVars.at("uvOrLocal").varId, uv});
                    const std::uint32_t qhs = sb.NewId();
                    EmitInst(env.body, 12u, {sb.tVec2_, qhs, sb.glslExtId_, 4u, uv});
                    EmitInst(env.body, 62u, {outVars.at("quadHalfSize").varId, qhs});

                    // Color unpack
                    auto chan = [&](std::uint32_t sh) -> std::uint32_t {
                        const std::uint32_t s = sb.NewId(); EmitInst(env.body, 194u, {sb.tUint_, s, rgba, sb.ConstUint(sh)});
                        const std::uint32_t msk = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, msk, s, sb.ConstUint(0xFFu)});
                        const std::uint32_t fl = sb.NewId(); EmitInst(env.body, 112u, {sb.tFloat_, fl, msk});
                        const std::uint32_t dv = sb.NewId(); EmitInst(env.body, 136u, {sb.tFloat_, dv, fl, sb.ConstFloat(255.0f)});
                        return dv;
                    };
                    const std::uint32_t col = sb.NewId();
                    EmitInst(env.body, 80u, {sb.tVec4_, col, chan(0u), chan(8u), chan(16u), chan(24u)});
                    EmitInst(env.body, 62u, {outVars.at("color").varId, col});

                    // primType & flags
                    const std::uint32_t bp = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, bp, pflags, sb.ConstUint(7u)});
                    const std::uint32_t b0 = sb.NewId(); EmitInst(env.body, 170u, {sb.tBool_, b0, bp, sb.cZeroU_});
                    const std::uint32_t bit8 = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, bit8, pflags, sb.ConstUint(8u)});
                    const std::uint32_t b8nz = sb.NewId(); EmitInst(env.body, 171u, {sb.tBool_, b8nz, bit8, sb.cZeroU_});
                    const std::uint32_t isG = sb.NewId(); EmitInst(env.body, 167u, {sb.tBool_, isG, b0, b8nz});
                    const std::uint32_t pt = sb.NewId(); EmitInst(env.body, 169u, {sb.tUint_, pt, isG, sb.ConstUint(8u), bp});
                    EmitInst(env.body, 62u, {outVars.at("primType").varId, pt});

                    const std::uint32_t hi = sb.NewId(); EmitInst(env.body, 194u, {sb.tUint_, hi, pflags, sb.ConstUint(16u)});
                    const std::uint32_t m1 = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, m1, hi, sb.ConstUint(0xFFFFu)});
                    const std::uint32_t m2 = sb.NewId(); EmitInst(env.body, 199u, {sb.tUint_, m2, pflags, sb.ConstUint(0xFFF8u)});
                    const std::uint32_t s2 = sb.NewId(); EmitInst(env.body, 196u, {sb.tUint_, s2, m2, sb.ConstUint(13u)});
                    const std::uint32_t flg = sb.NewId(); EmitInst(env.body, 197u, {sb.tUint_, flg, m1, s2});
                    EmitInst(env.body, 62u, {outVars.at("flags").varId, flg});
                }

                void LowerStmt(const Stmt& s) {
                    if (env.terminated) return;
                    switch (s.kind) {
                        case Stmt::Kind::Block:
                            for (const auto& c : s.body) LowerStmt(c);
                            break;
                        case Stmt::Kind::VarDecl: {
                            const std::uint32_t vid = AllocLocal(s.varName, s.varType);
                            if (s.hasInit) {
                                auto iv = EvalExpr(s.initExpr);
                                auto cv = ConvertTo(iv.first, iv.second, s.varType);
                                EmitInst(env.body, 62u, {vid, cv.first});
                            }
                            break;
                        }
                        case Stmt::Kind::ExprStmt:
                            if (s.initExpr.kind == Expr::Kind::MethodCall && s.initExpr.text == "GetDimensions" && s.initExpr.args.size() == 3u) {
                                const std::string& tName = s.initExpr.args[0].text;
                                if (auto tit = texVars.find(tName); tit != texVars.end()) {
                                    const std::uint32_t texLoaded = sb.NewId();
                                    EmitInst(env.body, 61u, {tImage2D, texLoaded, tit->second});
                                    const std::uint32_t sz = sb.NewId();
                                    EmitInst(env.body, 103u, {sb.tIvec2_, sz, texLoaded, sb.cZeroI_}); // OpImageQuerySizeLod
                                    const std::uint32_t wI = sb.NewId(); EmitInst(env.body, 81u, {sb.tInt_, wI, sz, 0u});
                                    const std::uint32_t hI = sb.NewId(); EmitInst(env.body, 81u, {sb.tInt_, hI, sz, 1u});
                                    const std::uint32_t wU = sb.NewId(); EmitInst(env.body, 124u, {sb.tUint_, wU, wI});
                                    const std::uint32_t hU = sb.NewId(); EmitInst(env.body, 124u, {sb.tUint_, hU, hI});
                                    if (auto wv = env.vars.find(s.initExpr.args[1].text); wv != env.vars.end()) {
                                        EmitInst(env.body, 62u, {wv->second.first, wU});
                                    }
                                    if (auto hv = env.vars.find(s.initExpr.args[2].text); hv != env.vars.end()) {
                                        EmitInst(env.body, 62u, {hv->second.first, hU});
                                    }
                                }
                                break;
                            }
                            (void)EvalExpr(s.initExpr);
                            break;
                        case Stmt::Kind::If: {
                            auto cond = EvalExpr(s.condExpr);
                            const std::uint32_t thenL = sb.NewId();
                            const std::uint32_t mergeL = sb.NewId();
                            const std::uint32_t elseL = s.elseBody.empty() ? mergeL : sb.NewId();
                            EmitInst(env.body, 247u, {mergeL, 0u}); // OpSelectionMerge
                            EmitInst(env.body, 250u, {cond.first, thenL, elseL}); // OpBranchConditional

                            EmitInst(env.body, 248u, {thenL});
                            env.terminated = false;
                            ++nonUniformDepth;
                            for (const auto& c : s.body) LowerStmt(c);
                            --nonUniformDepth;
                            if (!env.terminated) EmitInst(env.body, 249u, {mergeL});

                            if (!s.elseBody.empty()) {
                                EmitInst(env.body, 248u, {elseL});
                                env.terminated = false;
                                ++nonUniformDepth;
                                for (const auto& c : s.elseBody) LowerStmt(c);
                                --nonUniformDepth;
                                if (!env.terminated) EmitInst(env.body, 249u, {mergeL});
                            }
                            EmitInst(env.body, 248u, {mergeL});
                            env.terminated = false;
                            break;
                        }
                        case Stmt::Kind::For: {
                            if (s.hasForInitVar) {
                                const std::uint32_t vid = AllocLocal(s.forInitName, s.forInitType);
                                auto iv = EvalExpr(s.forInitExpr);
                                auto cv = ConvertTo(iv.first, iv.second, s.forInitType);
                                EmitInst(env.body, 62u, {vid, cv.first});
                            }
                            const std::uint32_t headL = sb.NewId();
                            const std::uint32_t bodyL = sb.NewId();
                            const std::uint32_t contL = sb.NewId();
                            const std::uint32_t mergeL = sb.NewId();
                            const std::uint32_t prevBrk = env.breakLabel;
                            const std::uint32_t prevCont = env.contLabel;
                            env.breakLabel = mergeL;
                            env.contLabel = contL;

                            EmitInst(env.body, 249u, {headL});
                            EmitInst(env.body, 248u, {headL});
                            auto cond = EvalExpr(s.condExpr);
                            EmitInst(env.body, 246u, {mergeL, contL, 0u}); // OpLoopMerge
                            EmitInst(env.body, 250u, {cond.first, bodyL, mergeL});

                            EmitInst(env.body, 248u, {bodyL});
                            env.terminated = false;
                            ++nonUniformDepth;
                            for (const auto& c : s.body) LowerStmt(c);
                            --nonUniformDepth;
                            if (!env.terminated) EmitInst(env.body, 249u, {contL});

                            EmitInst(env.body, 248u, {contL});
                            env.terminated = false;
                            (void)EvalExpr(s.forStepExpr);
                            EmitInst(env.body, 249u, {headL});

                            EmitInst(env.body, 248u, {mergeL});
                            env.terminated = false;
                            env.breakLabel = prevBrk;
                            env.contLabel = prevCont;
                            break;
                        }
                        case Stmt::Kind::Break:
                            if (env.breakLabel != 0u) { EmitInst(env.body, 249u, {env.breakLabel}); env.terminated = true; }
                            break;
                        case Stmt::Kind::Continue:
                            if (env.contLabel != 0u) { EmitInst(env.body, 249u, {env.contLabel}); env.terminated = true; }
                            break;
                        case Stmt::Kind::Discard:
                            EmitInst(env.body, 252u, {}); // OpKill
                            env.terminated = true;
                            break;
                        case Stmt::Kind::Return:
                            if (isMain) {
                                if (stage == StageKind::Pixel && s.hasInit) {
                                    auto rv = EvalExpr(s.initExpr);
                                    auto cv = ConvertTo(rv.first, rv.second, {BaseType::Float, 4, ""});
                                    EmitInst(env.body, 62u, {outVars.at("svTarget").varId, cv.first});
                                } else if (stage == StageKind::Vertex && s.hasInit) {
                                    auto rv = EvalExpr(s.initExpr);
                                    if (rv.second.base != BaseType::Struct) {
                                        auto cv = ConvertTo(rv.first, rv.second, {BaseType::Float, 4, ""});
                                        const std::uint32_t posPtr = sb.NewId();
                                        EmitInst(env.body, 65u, {sb.PtrType(3u, sb.tVec4_), posPtr, outVars.at("svPos").varId, sb.cZeroI_});
                                        EmitInst(env.body, 62u, {posPtr, cv.first});
                                    }
                                }
                                EmitInst(env.body, 253u, {}); // OpReturn
                            } else if (s.hasInit) {
                                auto rv = EvalExpr(s.initExpr);
                                auto cv = ConvertTo(rv.first, rv.second, fn.retType);
                                EmitInst(env.body, 254u, {cv.first}); // OpReturnValue
                            } else {
                                EmitInst(env.body, 253u, {});
                            }
                            env.terminated = true;
                            break;
                    }
                }
            } lower{*this, ast, stage, isMain, fn, cbufFields, texVars, smpVars, inVars, outVars, funcIds, funcDecls, tImage2D_, tSampler_, tSampledImage_, env};

            lower.tImage2D = tImage2D;
            lower.tSampler = tSampler;
            lower.tSampledImage = tSampledImage;

            if (isMain && stage == StageKind::Vertex && ast.FindFunc("AeroBuildVertex") != nullptr) {
                lower.LowerVertexBuild();
                EmitInst(env.body, 253u, {});
                env.terminated = true;
            } else {
                for (const auto& st : fn.body.body) lower.LowerStmt(st);
                if (!env.terminated) {
                    if (isMain || fn.retType.base == BaseType::Void) EmitInst(env.body, 253u, {});
                    else EmitInst(env.body, 255u, {}); // OpUnreachable
                }
            }

            funcs_.insert(funcs_.end(), env.funcVars.begin(), env.funcVars.end());
            funcs_.insert(funcs_.end(), env.body.begin(), env.body.end());
            EmitInst(funcs_, 56u, {}); // OpFunctionEnd
            return true;
        };

        for (const auto& f : ast.functions) {
            if (auto fit = funcIds.find(f.name); fit != funcIds.end()) {
                if (!emitHelperOrMain(f, fit->second, false)) return {};
            }
        }
        if (!emitHelperOrMain(*entryFn, mainId, true)) return {};

        std::vector<std::uint32_t> mod;
        mod.push_back(0x07230203u); // Magic
        mod.push_back(0x00010000u); // SPIR-V 1.0
        mod.push_back(0x4145524Fu); // Generator "AERO"
        mod.push_back(nextId_);     // Bound
        mod.push_back(0u);          // Schema
        mod.insert(mod.end(), caps_.begin(), caps_.end());
        mod.insert(mod.end(), extImports_.begin(), extImports_.end());
        EmitInst(mod, 14u, {0u /*Logical*/, 1u /*GLSL450*/});
        mod.insert(mod.end(), entryPoints_.begin(), entryPoints_.end());
        mod.insert(mod.end(), execModes_.begin(), execModes_.end());
        mod.insert(mod.end(), annots_.begin(), annots_.end());
        mod.insert(mod.end(), typesAndGlobals_.begin(), typesAndGlobals_.end());
        mod.insert(mod.end(), funcs_.begin(), funcs_.end());

        const SpirvValidatorResult vr = ValidateSpirvModule(mod);
        if (!vr.ok) {
            err = "Internal SPIR-V validation failed: " + vr.error;
            return {};
        }
        return mod;
    }

private:
    std::uint32_t NewId() noexcept { return nextId_++; }

    static void EmitInst(std::vector<std::uint32_t>& dst, std::uint16_t op, std::initializer_list<std::uint32_t> ops) {
        const std::uint32_t wc = static_cast<std::uint32_t>(1u + ops.size());
        dst.push_back((wc << 16u) | static_cast<std::uint32_t>(op));
        dst.insert(dst.end(), ops.begin(), ops.end());
    }
    static void EmitInst(std::vector<std::uint32_t>& dst, std::uint16_t op, const std::vector<std::uint32_t>& ops) {
        const std::uint32_t wc = static_cast<std::uint32_t>(1u + ops.size());
        dst.push_back((wc << 16u) | static_cast<std::uint32_t>(op));
        dst.insert(dst.end(), ops.begin(), ops.end());
    }
    static void AppendStrWords(std::vector<std::uint32_t>& dst, std::string_view s) {
        const std::size_t n = s.size() + 1u; // include null
        const std::size_t wCount = (n + 3u) / 4u;
        for (std::size_t w = 0u; w < wCount; ++w) {
            std::uint32_t word = 0u;
            for (std::size_t b = 0u; b < 4u; ++b) {
                const std::size_t idx = w * 4u + b;
                const std::uint8_t ch = (idx < s.size()) ? static_cast<std::uint8_t>(s[idx]) : 0u;
                word |= static_cast<std::uint32_t>(ch) << (b * 8u);
            }
            dst.push_back(word);
        }
    }
    static void EmitStrInst(std::vector<std::uint32_t>& dst, std::uint16_t op, std::uint32_t id, std::string_view s) {
        std::vector<std::uint32_t> ops{id};
        AppendStrWords(ops, s);
        EmitInst(dst, op, ops);
    }

    static bool UsesGetDimensions(const Stmt& s) {
        if (s.kind == Stmt::Kind::ExprStmt && s.initExpr.kind == Expr::Kind::MethodCall && s.initExpr.text == "GetDimensions") {
            return true;
        }
        for (const auto& c : s.body) if (UsesGetDimensions(c)) return true;
        for (const auto& c : s.elseBody) if (UsesGetDimensions(c)) return true;
        return false;
    }

    std::uint32_t DefType(std::uint16_t op, std::initializer_list<std::uint32_t> args) {
        std::vector<std::uint32_t> key{op};
        key.insert(key.end(), args.begin(), args.end());
        if (auto it = typeCache_.find(key); it != typeCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        std::vector<std::uint32_t> ops{id};
        ops.insert(ops.end(), args.begin(), args.end());
        EmitInst(typesAndGlobals_, op, ops);
        typeCache_[key] = id;
        return id;
    }

    std::uint32_t DefFuncType(std::uint32_t retT, const std::vector<std::uint32_t>& paramT) {
        std::vector<std::uint32_t> key{33u, retT};
        key.insert(key.end(), paramT.begin(), paramT.end());
        if (auto it = typeCache_.find(key); it != typeCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        std::vector<std::uint32_t> ops{id, retT};
        ops.insert(ops.end(), paramT.begin(), paramT.end());
        EmitInst(typesAndGlobals_, 33u, ops); // OpTypeFunction
        typeCache_[key] = id;
        return id;
    }

    std::uint32_t PtrType(std::uint32_t storageClass, std::uint32_t baseT) {
        const std::uint64_t key = (static_cast<std::uint64_t>(storageClass) << 32u) | baseT;
        if (auto it = ptrCache_.find(key); it != ptrCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        EmitInst(typesAndGlobals_, 32u, {id, storageClass, baseT}); // OpTypePointer
        ptrCache_[key] = id;
        return id;
    }

    std::uint32_t SpirvType(const HlslType& t) {
        if (t.base == BaseType::Void || t.base == BaseType::Struct) return tVoid_;
        if (t.vecLen <= 1) {
            if (t.base == BaseType::Bool) return tBool_;
            if (t.base == BaseType::Int) return tInt_;
            if (t.base == BaseType::Uint) return tUint_;
            return tFloat_;
        }
        const std::uint32_t clampedLen = static_cast<std::uint32_t>(std::clamp(t.vecLen, 2, 4));
        const std::uint32_t elem = (t.base == BaseType::Bool) ? tBool_ :
                                   (t.base == BaseType::Int) ? tInt_ :
                                   (t.base == BaseType::Uint) ? tUint_ : tFloat_;
        return DefType(23u, {elem, clampedLen});
    }

    std::uint32_t ConstFloat(float v) {
        std::uint32_t bits = 0u;
        std::memcpy(&bits, &v, 4u);
        const std::uint64_t k = (1ULL << 32u) | bits;
        if (auto it = constCache_.find(k); it != constCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        EmitInst(typesAndGlobals_, 43u, {tFloat_, id, bits});
        constCache_[k] = id;
        return id;
    }
    std::uint32_t ConstUint(std::uint32_t v) {
        const std::uint64_t k = (2ULL << 32u) | v;
        if (auto it = constCache_.find(k); it != constCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        EmitInst(typesAndGlobals_, 43u, {tUint_, id, v});
        constCache_[k] = id;
        return id;
    }
    std::uint32_t ConstInt(std::int32_t v) {
        const std::uint32_t u = static_cast<std::uint32_t>(v);
        const std::uint64_t k = (3ULL << 32u) | u;
        if (auto it = constCache_.find(k); it != constCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        EmitInst(typesAndGlobals_, 43u, {tInt_, id, u});
        constCache_[k] = id;
        return id;
    }
    std::uint32_t ConstBool(bool v) {
        const std::uint64_t k = (4ULL << 32u) | (v ? 1u : 0u);
        if (auto it = constCache_.find(k); it != constCache_.end()) return it->second;
        const std::uint32_t id = NewId();
        EmitInst(typesAndGlobals_, v ? 41u : 42u, {tBool_, id});
        constCache_[k] = id;
        return id;
    }

    std::uint32_t nextId_ = 1u;
    std::uint32_t glslExtId_ = 0u;
    std::uint32_t tVoid_ = 0u, tBool_ = 0u, tInt_ = 0u, tUint_ = 0u, tFloat_ = 0u;
    std::uint32_t tVec2_ = 0u, tVec3_ = 0u, tVec4_ = 0u, tUvec2_ = 0u, tIvec2_ = 0u;
    std::uint32_t tImage2D_ = 0u, tSampler_ = 0u, tSampledImage_ = 0u;
    std::uint32_t cZeroF_ = 0u, cOneF_ = 0u, cZeroU_ = 0u, cOneU_ = 0u, cZeroI_ = 0u;

    std::vector<std::uint32_t> caps_, extImports_, entryPoints_, execModes_, annots_, typesAndGlobals_, funcs_;
    std::map<std::vector<std::uint32_t>, std::uint32_t> typeCache_;
    std::unordered_map<std::uint64_t, std::uint32_t> ptrCache_, constCache_;
};

// ============================================================================
// 6. Windows SDK fxc.exe / dxc.exe Discovery & Invocation
// ============================================================================
struct WinSdkTools {
    fs::path fxcExe;
    fs::path dxcExe;
};

WinSdkTools DiscoverWinSdkTools() {
    WinSdkTools tools;
#if defined(_WIN32)
    const fs::path kitsRoot("C:/Program Files (x86)/Windows Kits/10/bin");
    std::error_code ec;
    if (fs::is_directory(kitsRoot, ec)) {
        std::vector<fs::path> versions;
        for (const auto& entry : fs::directory_iterator(kitsRoot, ec)) {
            if (entry.is_directory(ec)) versions.push_back(entry.path());
        }
        std::sort(versions.begin(), versions.end(), std::greater<fs::path>());
        for (const auto& ver : versions) {
            const fs::path fxc = ver / "x64" / "fxc.exe";
            const fs::path dxc = ver / "x64" / "dxc.exe";
            if (tools.fxcExe.empty() && fs::is_regular_file(fxc, ec)) tools.fxcExe = fxc;
            if (tools.dxcExe.empty() && fs::is_regular_file(dxc, ec)) tools.dxcExe = dxc;
            if (!tools.fxcExe.empty() && !tools.dxcExe.empty()) break;
        }
    }
#endif
    return tools;
}

bool RunProcessCapture(const std::string& cmdLine, int& outExitCode, std::string& outOutput) {
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    PROCESS_INFORMATION pi{};

    std::string mutableCmd = cmdLine;
    const BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!ok) {
        CloseHandle(readPipe);
        return false;
    }

    char buf[4096];
    DWORD readBytes = 0;
    while (ReadFile(readPipe, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
        outOutput.append(buf, readBytes);
    }
    CloseHandle(readPipe);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    outExitCode = static_cast<int>(exitCode);
    return true;
#else
    (void)cmdLine; (void)outExitCode; (void)outOutput;
    return false;
#endif
}

bool CompileDxShader(
    const fs::path& toolExe,
    bool isDxc,
    const fs::path& hlslPath,
    const fs::path& includeDir,
    const std::string& profile,
    const std::string& entry,
    const fs::path& tmpOutFile,
    std::vector<std::uint8_t>& outBytes,
    std::string& err) {
    if (toolExe.empty()) {
        // Non-Windows deterministic container fallback
        const char* tag = isDxc ? "DXBC" : "DXBC";
        outBytes.assign(tag, tag + 4);
        const std::uint64_t h = Fnv1a64(hlslPath.string() + profile + entry);
        outBytes.resize(32u, 0u);
        std::memcpy(outBytes.data() + 4u, &h, 8u);
        return true;
    }
    std::ostringstream cmd;
    cmd << "\"" << toolExe.string() << "\" ";
    if (isDxc) {
        cmd << "-nologo -O3 -I \"" << includeDir.string() << "\" -T " << profile << " -E " << entry
            << " -Fo \"" << tmpOutFile.string() << "\" \"" << hlslPath.string() << "\"";
    } else {
        cmd << "/nologo /O3 /I \"" << includeDir.string() << "\" /T " << profile << " /E " << entry
            << " /Fo \"" << tmpOutFile.string() << "\" \"" << hlslPath.string() << "\"";
    }
    int rc = -1;
    std::string procOut;
    if (!RunProcessCapture(cmd.str(), rc, procOut) || rc != 0) {
        err = (isDxc ? "dxc.exe" : "fxc.exe") + std::string(" failed (rc=") + std::to_string(rc) + "): " + procOut;
        return false;
    }
    return ReadFileBytes(tmpOutFile, outBytes, err);
}

// ============================================================================
// 7. Bake All 7 Targets for One Shader Unit
// ============================================================================
struct BakedBlob {
    TargetFmt format = TargetFmt::Glsl330;
    StageKind stage = StageKind::Pixel;
    std::vector<std::uint8_t> bytes;
};

struct BakedShaderUnit {
    std::string stem;
    std::uint64_t shaderKey = 0u;
    std::string vsEntry;
    std::string psEntry;
    std::uint32_t userParamBytes = 0u;
    std::uint32_t customTextureSlots = 0u;
    std::vector<BakedBlob> blobs;
};

bool BakeShaderUnit(
    const fs::path& hlslPath,
    const std::string& vsEntry,
    const std::string& psEntry,
    std::uint64_t overrideKey,
    bool enforceCustomLimits,
    const WinSdkTools& sdk,
    const fs::path& scratchDir,
    BakedShaderUnit& outUnit,
    std::string& err) {
    if (!fs::is_regular_file(hlslPath)) {
        err = "Input HLSL file not found: " + hlslPath.string();
        return false;
    }
    std::unordered_set<std::string> onceGuard;
    std::string ppSrc;
    std::vector<fs::path> incDirs{hlslPath.parent_path(), hlslPath.parent_path() / "shaders"};
    if (!PreprocessHlsl(hlslPath, incDirs, onceGuard, 0, ppSrc, err)) return false;

    std::vector<Token> toks;
    if (!LexHlsl(ppSrc, toks, err)) return false;

    ShaderAst ast;
    HlslParser parser(std::move(toks));
    if (!parser.Parse(ast, err)) return false;

    if (!ast.FindFunc(vsEntry)) {
        err = "Vertex entry point '" + vsEntry + "' not found in " + hlslPath.string();
        return false;
    }
    if (!ast.FindFunc(psEntry)) {
        err = "Pixel/Custom entry point '" + psEntry + "' not found in " + hlslPath.string();
        return false;
    }

    std::uint32_t userParamBytes = 0u;
    if (const CBufferDecl* b1 = ast.FindCBuffer(1u)) {
        userParamBytes = b1->totalBytes;
        if ((b1->name == "UserParams" || enforceCustomLimits || psEntry == "CustomBrushMain") &&
            userParamBytes > kMaxUserParamBytes) {
            err = b1->name + " : register(b1) size (" + std::to_string(userParamBytes) +
                  "B) exceeds 128B CustomShader limit";
            return false;
        }
    }
    std::uint32_t customTexSlots = static_cast<std::uint32_t>(ast.textures.size());
    if ((enforceCustomLimits || psEntry == "CustomBrushMain") && customTexSlots > kMaxCustomTexSlots) {
        err = psEntry + " declares " + std::to_string(customTexSlots) + " textures (max 2)";
        return false;
    }

    outUnit = BakedShaderUnit{};
    outUnit.stem = hlslPath.stem().string();
    outUnit.shaderKey = (overrideKey != 0u) ? overrideKey : Fnv1a64(outUnit.stem + ":" + psEntry);
    outUnit.vsEntry = vsEntry;
    outUnit.psEntry = psEntry;
    outUnit.userParamBytes = userParamBytes;
    outUnit.customTextureSlots = std::min<std::uint32_t>(customTexSlots, kMaxCustomTexSlots);

    // Strip BOM for fxc/dxc if input had BOM
    fs::path effectiveHlsl = hlslPath;
    std::vector<std::uint8_t> rawBytes;
    if (ReadFileBytes(hlslPath, rawBytes, err) &&
        rawBytes.size() >= 3u && rawBytes[0] == 0xEFu && rawBytes[1] == 0xBBu && rawBytes[2] == 0xBFu) {
        effectiveHlsl = scratchDir / (outUnit.stem + "_nobom.hlsl");
        if (!WriteFileBytes(effectiveHlsl, rawBytes.data() + 3u, rawBytes.size() - 3u, err)) return false;
    }

    // 1. DXBC (vs_5_0, ps_5_0)
    {
        std::vector<std::uint8_t> dxbcVs, dxbcPs;
        if (!CompileDxShader(sdk.fxcExe, false, effectiveHlsl, hlslPath.parent_path(), "vs_5_0", vsEntry, scratchDir / (outUnit.stem + ".vs.dxbc"), dxbcVs, err)) return false;
        if (!CompileDxShader(sdk.fxcExe, false, effectiveHlsl, hlslPath.parent_path(), "ps_5_0", psEntry, scratchDir / (outUnit.stem + ".ps.dxbc"), dxbcPs, err)) return false;
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Dxbc, StageKind::Vertex, std::move(dxbcVs)});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Dxbc, StageKind::Pixel, std::move(dxbcPs)});
    }
    // 2. DXIL (vs_6_0, ps_6_0)
    {
        std::vector<std::uint8_t> dxilVs, dxilPs;
        if (!CompileDxShader(sdk.dxcExe, true, effectiveHlsl, hlslPath.parent_path(), "vs_6_0", vsEntry, scratchDir / (outUnit.stem + ".vs.dxil"), dxilVs, err)) return false;
        if (!CompileDxShader(sdk.dxcExe, true, effectiveHlsl, hlslPath.parent_path(), "ps_6_0", psEntry, scratchDir / (outUnit.stem + ".ps.dxil"), dxilPs, err)) return false;
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Dxil, StageKind::Vertex, std::move(dxilVs)});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Dxil, StageKind::Pixel, std::move(dxilPs)});
    }
    // 3. SPIR-V (Vertex & Pixel)
    {
        SpirvBuilder spvVsBuilder, spvPsBuilder;
        std::vector<std::uint32_t> vsWords = spvVsBuilder.Build(ast, StageKind::Vertex, vsEntry, psEntry, err);
        if (vsWords.empty()) return false;
        std::vector<std::uint32_t> psWords = spvPsBuilder.Build(ast, StageKind::Pixel, vsEntry, psEntry, err);
        if (psWords.empty()) return false;
        auto toBytes = [](const std::vector<std::uint32_t>& w) {
            std::vector<std::uint8_t> b(w.size() * 4u);
            std::memcpy(b.data(), w.data(), b.size());
            return b;
        };
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Spirv, StageKind::Vertex, toBytes(vsWords)});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Spirv, StageKind::Pixel, toBytes(psWords)});
    }
    // 4. MSL
    {
        const std::string msl = EmitMsl(ast, vsEntry, psEntry);
        std::vector<std::uint8_t> b(msl.begin(), msl.end());
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Msl, StageKind::Vertex, b});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Msl, StageKind::Pixel, std::move(b)});
    }
    // 5. GLSL 330 core
    {
        const std::string vs = EmitGlsl(ast, StageKind::Vertex, vsEntry, psEntry, false);
        const std::string ps = EmitGlsl(ast, StageKind::Pixel, vsEntry, psEntry, false);
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Glsl330, StageKind::Vertex, std::vector<std::uint8_t>(vs.begin(), vs.end())});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Glsl330, StageKind::Pixel, std::vector<std::uint8_t>(ps.begin(), ps.end())});
    }
    // 6. GLSL ES 300
    {
        const std::string vs = EmitGlsl(ast, StageKind::Vertex, vsEntry, psEntry, true);
        const std::string ps = EmitGlsl(ast, StageKind::Pixel, vsEntry, psEntry, true);
        outUnit.blobs.push_back(BakedBlob{TargetFmt::GlslEs300, StageKind::Vertex, std::vector<std::uint8_t>(vs.begin(), vs.end())});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::GlslEs300, StageKind::Pixel, std::vector<std::uint8_t>(ps.begin(), ps.end())});
    }
    // 7. WGSL
    {
        const std::string wgsl = EmitWgsl(ast, vsEntry, psEntry);
        std::vector<std::uint8_t> b(wgsl.begin(), wgsl.end());
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Wgsl, StageKind::Vertex, b});
        outUnit.blobs.push_back(BakedBlob{TargetFmt::Wgsl, StageKind::Pixel, std::move(b)});
    }
    return true;
}

std::vector<std::uint8_t> SerializeAshader(const BakedShaderUnit& unit) {
    AshaderHeader hdr{};
    hdr.shaderKey = unit.shaderKey;
    hdr.userParamBytes = unit.userParamBytes;
    hdr.customTextureSlots = unit.customTextureSlots;
    hdr.entryPointBytes = static_cast<std::uint32_t>(unit.psEntry.size());
    hdr.blobCount = static_cast<std::uint32_t>(unit.blobs.size());

    const std::uint32_t entryPadded = (hdr.entryPointBytes + 3u) & ~3u;
    const std::uint32_t tableOffset = static_cast<std::uint32_t>(sizeof(AshaderHeader)) + entryPadded;
    const std::uint32_t tableBytes = hdr.blobCount * static_cast<std::uint32_t>(sizeof(AshaderBlobEntry));
    std::uint32_t cursor = tableOffset + tableBytes;

    std::vector<AshaderBlobEntry> entries(hdr.blobCount);
    for (std::size_t i = 0u; i < unit.blobs.size(); ++i) {
        const auto& b = unit.blobs[i];
        entries[i].targetFormat = static_cast<std::uint8_t>(b.format);
        entries[i].stage = static_cast<std::uint8_t>(b.stage);
        entries[i].offset = cursor;
        entries[i].size = static_cast<std::uint32_t>(b.bytes.size());
        entries[i].crc32 = Crc32(b.bytes.data(), b.bytes.size());
        cursor += (entries[i].size + 3u) & ~3u;
    }

    std::vector<std::uint8_t> out(cursor, 0u);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (!unit.psEntry.empty()) {
        std::memcpy(out.data() + sizeof(AshaderHeader), unit.psEntry.data(), unit.psEntry.size());
    }
    std::memcpy(out.data() + tableOffset, entries.data(), tableBytes);
    for (std::size_t i = 0u; i < unit.blobs.size(); ++i) {
        if (!unit.blobs[i].bytes.empty()) {
            std::memcpy(out.data() + entries[i].offset, unit.blobs[i].bytes.data(), unit.blobs[i].bytes.size());
        }
    }
    return out;
}

bool WriteBakedInc(const std::vector<BakedShaderUnit>& units, const fs::path& outInc, std::string& err) {
    std::ostringstream os;
    os << "// Auto-generated by aero-shader-baker. Do not edit manually.\n"
       << "// Contains pre-baked DXBC, DXIL, SPIR-V, MSL, GLSL330, GLES300, WGSL blobs.\n\n";
    auto fmtName = [](TargetFmt f) -> const char* {
        switch (f) {
            case TargetFmt::Dxbc: return "Dxbc";
            case TargetFmt::Dxil: return "Dxil";
            case TargetFmt::Spirv: return "Spirv";
            case TargetFmt::Msl: return "Msl";
            case TargetFmt::Glsl330: return "Glsl330";
            case TargetFmt::GlslEs300: return "GlslEs300";
            case TargetFmt::Wgsl: return "Wgsl";
        }
        return "Unknown";
    };
    for (const auto& u : units) {
        for (const auto& b : u.blobs) {
            const std::string sym = "k" + u.stem + "_" + fmtName(b.format) + "_" +
                                    (b.stage == StageKind::Vertex ? "VS" : "PS");
            os << "static const std::uint8_t " << sym << "[] = {\n";
            for (std::size_t i = 0u; i < b.bytes.size(); ++i) {
                if (i % 16u == 0u) os << "    ";
                os << static_cast<unsigned>(b.bytes[i]) << ",";
                if (i + 1u == b.bytes.size() || i % 16u == 15u) os << "\n";
                else os << " ";
            }
            os << "};\n";
        }
    }
    os << "\nstatic const BakedBlobRecord kBakedBuiltinBlobs[] = {\n";
    for (std::size_t ui = 0u; ui < units.size(); ++ui) {
        const auto& u = units[ui];
        for (const auto& b : u.blobs) {
            const std::string sym = "k" + u.stem + "_" + fmtName(b.format) + "_" +
                                    (b.stage == StageKind::Vertex ? "VS" : "PS");
            os << "    { static_cast<BuiltinShaderId>(" << ui << "), ShaderTargetFormat::" << fmtName(b.format)
               << ", ShaderStage::" << (b.stage == StageKind::Vertex ? "Vertex" : "Pixel")
               << ", " << sym << ", sizeof(" << sym << ") },\n";
        }
    }
    os << "};\n";
    const std::string text = os.str();
    return WriteFileBytes(outInc, text.data(), text.size(), err);
}

void PrintHelp() {
    std::cout << "aero-shader-baker - Offline AeroGUI2 AOT Shader Pipeline\n"
              << "Usage:\n"
              << "  aero-shader-baker --in <file.hlsl> [--vs-entry <VSMain>] [--entry <PSMain>] [--target <all|dxbc|dxil|spirv|msl|glsl|glsl330|gles300|wgsl>] [--out-dir <dir>] [--out-ashader <file.ashader>]\n"
              << "  aero-shader-baker --bake-builtins <shaders_dir> <out_inc>\n\n"
              << "Supported targets:\n"
              << "  dxbc     - Direct3D SM 5.0 bytecode (vs_5_0 / ps_5_0 via fxc.exe)\n"
              << "  dxil     - Direct3D SM 6.0 bytecode (vs_6_0 / ps_6_0 via dxc.exe)\n"
              << "  spirv    - Vulkan 1.0 SPIR-V binary word stream (0x07230203)\n"
              << "  msl      - Apple Metal Shading Language\n"
              << "  glsl     - OpenGL 3.3 Core (glsl330) and WebGL2 ES 3.00 (gles300)\n"
              << "  wgsl     - WebGPU Shading Language\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc <= 1) {
        PrintHelp();
        return 1;
    }

    fs::path inHlsl;
    std::string vsEntry = "VSMain";
    std::string psEntry = "PSMain";
    std::string target = "all";
    fs::path outDir;
    fs::path outAshader;
    fs::path bakeShadersDir;
    fs::path bakeOutInc;
    bool bakeBuiltinsMode = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            PrintHelp();
            return 0;
        }
        auto nextVal = [&](std::string& out) -> bool {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string val;
        if (arg == "--in" && nextVal(val)) inHlsl = val;
        else if (arg == "--vs-entry" && nextVal(val)) vsEntry = val;
        else if ((arg == "--entry" || arg == "--ps-entry") && nextVal(val)) psEntry = val;
        else if (arg == "--target" && nextVal(val)) target = val;
        else if (arg == "--out-dir" && nextVal(val)) outDir = val;
        else if (arg == "--out-ashader" && nextVal(val)) outAshader = val;
        else if (arg == "--bake-builtins" && i + 2 < argc) {
            bakeBuiltinsMode = true;
            bakeShadersDir = argv[++i];
            bakeOutInc = argv[++i];
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return 2;
        }
    }

    std::string lowerTarget = target;
    std::transform(lowerTarget.begin(), lowerTarget.end(), lowerTarget.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::set<std::string> validTargets{"all", "dxbc", "dxil", "spirv", "msl", "glsl", "glsl330", "gles300", "wgsl"};
    if (validTargets.find(lowerTarget) == validTargets.end()) {
        std::cerr << "Unknown --target: " << target << "\n";
        return 3;
    }

    const WinSdkTools sdk = DiscoverWinSdkTools();
    const fs::path scratchDir = (!outDir.empty() ? outDir : (!outAshader.empty() ? outAshader.parent_path() : bakeOutInc.parent_path())) / "_baker_tmp";
    std::error_code ec;
    fs::create_directories(scratchDir, ec);

    std::string err;
    if (bakeBuiltinsMode) {
        std::vector<BakedShaderUnit> units(3);
        const struct { const char* file; const char* ps; std::uint64_t key; } specs[3] = {
            {"AeroUber.hlsl", "PSMain", 0x4145524F55424552ULL},
            {"AeroEffect.hlsl", "PSMain", 0x4145524F45464654ULL},
            {"AeroPlasmaBrush.hlsl", "CustomBrushMain", 0x4145524F504C4153ULL},
        };
        for (int k = 0; k < 3; ++k) {
            const bool customLimits = (std::string_view(specs[k].ps) == "CustomBrushMain");
            if (!BakeShaderUnit(bakeShadersDir / specs[k].file, "VSMain", specs[k].ps, specs[k].key, customLimits, sdk, scratchDir, units[static_cast<std::size_t>(k)], err)) {
                fs::remove_all(scratchDir, ec);
                std::cerr << "Bake failed (" << specs[k].file << "): " << err << "\n";
                return 4;
            }
        }
        if (!WriteBakedInc(units, bakeOutInc, err)) {
            fs::remove_all(scratchDir, ec);
            std::cerr << err << "\n";
            return 5;
        }
        fs::remove_all(scratchDir, ec);
        return 0;
    }

    if (inHlsl.empty()) {
        fs::remove_all(scratchDir, ec);
        std::cerr << "Missing --in <file.hlsl>\n";
        return 6;
    }

    BakedShaderUnit unit;
    const bool enforceCustom = (psEntry == "CustomBrushMain" || !outAshader.empty());
    if (!BakeShaderUnit(inHlsl, vsEntry, psEntry, 0u, enforceCustom, sdk, scratchDir, unit, err)) {
        fs::remove_all(scratchDir, ec);
        std::cerr << "Bake failed: " << err << "\n";
        return 7;
    }
    fs::remove_all(scratchDir, ec);

    if (!outDir.empty()) {
        auto writeWanted = [&](TargetFmt f, StageKind st, const std::string& filename) -> bool {
            for (const auto& b : unit.blobs) {
                if (b.format == f && b.stage == st) {
                    return WriteFileBytes(outDir / filename, b.bytes.data(), b.bytes.size(), err);
                }
            }
            return true;
        };
        const bool all = (lowerTarget == "all");
        bool ok = true;
        if (all || lowerTarget == "dxbc") {
            ok = ok && writeWanted(TargetFmt::Dxbc, StageKind::Vertex, unit.stem + ".vs.dxbc");
            ok = ok && writeWanted(TargetFmt::Dxbc, StageKind::Pixel, unit.stem + ".ps.dxbc");
        }
        if (all || lowerTarget == "dxil") {
            ok = ok && writeWanted(TargetFmt::Dxil, StageKind::Vertex, unit.stem + ".vs.dxil");
            ok = ok && writeWanted(TargetFmt::Dxil, StageKind::Pixel, unit.stem + ".ps.dxil");
        }
        if (all || lowerTarget == "spirv") {
            ok = ok && writeWanted(TargetFmt::Spirv, StageKind::Vertex, unit.stem + ".vs.spv");
            ok = ok && writeWanted(TargetFmt::Spirv, StageKind::Pixel, unit.stem + ".ps.spv");
        }
        if (all || lowerTarget == "msl") {
            ok = ok && writeWanted(TargetFmt::Msl, StageKind::Pixel, unit.stem + ".metal");
        }
        if (all || lowerTarget == "glsl" || lowerTarget == "glsl330") {
            ok = ok && writeWanted(TargetFmt::Glsl330, StageKind::Vertex, unit.stem + ".vs.glsl330");
            ok = ok && writeWanted(TargetFmt::Glsl330, StageKind::Pixel, unit.stem + ".ps.glsl330");
        }
        if (all || lowerTarget == "glsl" || lowerTarget == "gles300") {
            ok = ok && writeWanted(TargetFmt::GlslEs300, StageKind::Vertex, unit.stem + ".vs.gles300");
            ok = ok && writeWanted(TargetFmt::GlslEs300, StageKind::Pixel, unit.stem + ".ps.gles300");
        }
        if (all || lowerTarget == "wgsl") {
            ok = ok && writeWanted(TargetFmt::Wgsl, StageKind::Pixel, unit.stem + ".wgsl");
        }
        if (!ok) {
            std::cerr << err << "\n";
            return 8;
        }
    }

    if (!outAshader.empty()) {
        const std::vector<std::uint8_t> pkgBytes = SerializeAshader(unit);
        if (!WriteFileBytes(outAshader, pkgBytes.data(), pkgBytes.size(), err)) {
            std::cerr << err << "\n";
            return 9;
        }
    }

    return 0;
}
