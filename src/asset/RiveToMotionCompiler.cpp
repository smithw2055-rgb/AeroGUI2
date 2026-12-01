#include "aero/motion/RiveToMotionCompiler.hpp"
#include "aero/motion/MotionBinaryCodec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace aero::motion {
namespace {

struct RivPropVal {
    std::uint64_t u = 0u;
    float f = 0.0f;
    std::string s;
    std::uint8_t kind = 0u; // 0=uint, 1=str, 2=float, 3=color
};

struct RivObject {
    std::uint32_t typeKey = 0u;
    std::unordered_map<std::uint32_t, RivPropVal> props;

    [[nodiscard]] bool Has(std::uint32_t k) const noexcept {
        return props.find(k) != props.end();
    }
    [[nodiscard]] std::uint32_t GetU(std::uint32_t k, std::uint32_t def = 0u) const noexcept {
        const auto it = props.find(k);
        return (it != props.end()) ? static_cast<std::uint32_t>(it->second.u) : def;
    }
    [[nodiscard]] float GetF(std::uint32_t k, float def = 0.0f) const noexcept {
        const auto it = props.find(k);
        return (it != props.end()) ? it->second.f : def;
    }
    [[nodiscard]] std::string_view GetS(std::uint32_t k) const noexcept {
        const auto it = props.find(k);
        return (it != props.end()) ? std::string_view(it->second.s) : std::string_view{};
    }
};

struct CubicDef {
    float x1 = 0.42f;
    float y1 = 0.0f;
    float x2 = 0.58f;
    float y2 = 1.0f;
};

[[nodiscard]] bool ReadVarUint(
    const std::uint8_t* data,
    std::size_t size,
    std::size_t& pos,
    std::uint64_t& out) noexcept {
    out = 0u;
    unsigned shift = 0u;
    while (pos < size && shift < 64u) {
        const std::uint8_t b = data[pos++];
        out |= static_cast<std::uint64_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0u) {
            return true;
        }
        shift += 7u;
    }
    return false;
}

const std::unordered_map<std::uint32_t, std::uint8_t>& CoreRivPropTypes() {
    static const std::unordered_map<std::uint32_t, std::uint8_t> kMap = {
        {4,1},{5,0},{7,2},{8,2},{9,2},{10,2},{11,2},{12,2},{13,2},{14,2},{15,2},{16,2},{17,2},{18,2},
        {20,2},{21,2},{23,0},{24,2},{25,2},{26,2},{27,2},{28,2},{29,2},{31,2},{32,0},{33,2},{34,2},{35,2},
        {37,3},{38,3},{39,2},{40,0},{41,0},{42,2},{46,2},{47,2},{48,0},{49,0},{50,0},{51,0},{53,0},{55,1},
        {56,0},{57,0},{58,2},{59,0},{60,0},{61,0},{62,0},{63,2},{64,2},{65,2},{66,2},{67,0},{68,0},{69,0},
        {70,2},{78,2},{79,2},{80,2},{81,2},{82,2},{83,2},{84,2},{85,2},{86,2},{87,2},{88,3},{89,2},{90,2},
        {91,2},{92,0},{93,0},{94,0},{95,0},{96,2},{97,2},{98,2},{99,2},{100,2},{101,2},{102,0},{103,0},
        {104,2},{105,2},{106,2},{107,2},{108,2},{109,2},{110,0},{111,0},{112,0},{113,0},{114,2},{115,2},
        {116,2},{117,0},{119,0},{120,0},{121,0},{122,0},{123,2},{124,2},{125,0},{126,2},{127,2},{128,0},
        {129,0},{138,1},{140,2},{141,0},{149,0},{151,0},{152,0},{153,0},{155,0},{156,0},{157,2},{158,0},
        {160,0},{161,2},{162,2},{163,2},{164,0},{165,0},{166,2},{167,0},{168,0},{172,2},{173,0},{174,0},{175,0},
        {177,2},{178,0},{179,0},{180,0},{181,0},{188,0},{189,0},{190,2},{192,0},{193,2},{196,0},{197,0},{198,0},
        {199,2},{200,2},{201,0},{202,2},{206,0},{215,2},{216,2},{223,1},{224,0},{225,0},{227,0},{228,0},{229,2},
        {236,0},{237,0},{238,2},{239,0},{240,0},{363,2},{364,0},{365,0},{372,2},{373,2},{380,2},{381,2},{389,0}
    };
    return kMap;
}

[[nodiscard]] bool IsKnownRiveTypeKey(std::uint32_t tk) noexcept {
    switch (tk) {
    case 1u: case 2u: case 3u: case 4u: case 5u: case 6u: case 7u: case 8u:
    case 16u: case 17u: case 18u: case 19u: case 20u: case 22u: case 23u: case 24u:
    case 25u: case 26u: case 28u: case 30u: case 31u: case 34u: case 35u: case 37u:
    case 40u: case 41u: case 42u: case 43u: case 44u: case 45u: case 46u: case 47u:
    case 48u: case 49u: case 50u: case 52u: case 53u: case 56u: case 57u: case 58u:
    case 59u: case 61u: case 62u: case 63u: case 64u: case 65u: case 67u: case 68u:
    case 69u: case 70u: case 71u: case 73u: case 74u: case 75u: case 77u: case 78u:
    case 81u: case 82u: case 83u: case 84u: case 87u: case 88u: case 89u: case 92u:
    case 95u: case 96u: case 98u: case 100u: case 108u: case 109u: case 114u: case 115u:
    case 117u: case 118u: case 123u: case 124u: case 126u: case 128u: case 165u:
    case 8064u:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] MotionMat2D MatMul(const MotionMat2D& a, const MotionMat2D& b) noexcept {
    // Row-major 2D affine multiply matching UnifiedMotionRuntime & VisualRenderAdapter:
    // p' = (m00*x + m01*y + tx, m10*x + m11*y + ty)
    MotionMat2D r{};
    r.m00 = a.m00 * b.m00 + a.m01 * b.m10;
    r.m01 = a.m00 * b.m01 + a.m01 * b.m11;
    r.m10 = a.m10 * b.m00 + a.m11 * b.m10;
    r.m11 = a.m10 * b.m01 + a.m11 * b.m11;
    r.tx = a.m00 * b.tx + a.m01 * b.ty + a.tx;
    r.ty = a.m10 * b.tx + a.m11 * b.ty + a.ty;
    return r;
}

[[nodiscard]] MotionMat2D MatInv(const MotionMat2D& m) noexcept {
    const float det = m.m00 * m.m11 - m.m01 * m.m10;
    if (std::fabs(det) < 1e-8f) {
        return MotionMat2D{};
    }
    const float id = 1.0f / det;
    MotionMat2D r{};
    r.m00 = m.m11 * id;
    r.m01 = -m.m01 * id;
    r.m10 = -m.m10 * id;
    r.m11 = m.m00 * id;
    r.tx = -(r.m00 * m.tx + r.m01 * m.ty);
    r.ty = -(r.m10 * m.tx + r.m11 * m.ty);
    return r;
}

[[nodiscard]] MotionPropTarget MapRivePropKey(std::uint32_t pk) noexcept {
    switch (pk) {
    case 13u: case 90u: return MotionPropTarget::X;
    case 14u: case 91u: return MotionPropTarget::Y;
    case 15u: return MotionPropTarget::RotationRad;
    case 16u: return MotionPropTarget::ScaleX;
    case 17u: return MotionPropTarget::ScaleY;
    case 18u: return MotionPropTarget::Opacity;
    case 20u: return MotionPropTarget::Width;
    case 21u: return MotionPropTarget::Height;
    case 24u: return MotionPropTarget::VertexX;
    case 25u: return MotionPropTarget::VertexY;
    case 31u: return MotionPropTarget::CornerRadius;
    case 37u: return MotionPropTarget::FillColor;
    case 38u: return MotionPropTarget::StopColor;
    case 39u: return MotionPropTarget::StopOffset;
    case 46u: return MotionPropTarget::PaintOpacity;
    case 47u: return MotionPropTarget::StrokeWidth;
    case 89u: return MotionPropTarget::BoneLength;
    case 114u: return MotionPropTarget::TrimStart;
    case 115u: return MotionPropTarget::TrimEnd;
    case 116u: return MotionPropTarget::TrimOffset;
    case 129u: return MotionPropTarget::Hidden;
    case 172u: return MotionPropTarget::ConstraintStrength;
    default: return MotionPropTarget::None;
    }
}

[[nodiscard]] bool ParseRiveBytes(
    const std::uint8_t* data,
    std::size_t size,
    std::vector<RivObject>& outObjects,
    RiveCompileResult& res) {
    outObjects.clear();
    if (!data || size < 6u || std::memcmp(data, "RIVE", 4u) != 0) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, "Invalid RIVE header magic."});
        return false;
    }
    std::size_t pos = 4u;
    std::uint64_t major = 0u, minor = 0u, fileId = 0u;
    if (!ReadVarUint(data, size, pos, major) || major != 7u ||
        !ReadVarUint(data, size, pos, minor) ||
        !ReadVarUint(data, size, pos, fileId)) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, "Unsupported or truncated RIVE v7 header."});
        return false;
    }
    std::vector<std::uint32_t> tocKeys;
    while (pos < size) {
        std::uint64_t k = 0u;
        if (!ReadVarUint(data, size, pos, k)) return false;
        if (k == 0u) break;
        tocKeys.push_back(static_cast<std::uint32_t>(k));
    }
    std::unordered_map<std::uint32_t, std::uint8_t> propTypes = CoreRivPropTypes();
    std::uint32_t curBits = 0u;
    for (std::size_t i = 0u; i < tocKeys.size(); ++i) {
        if ((i % 16u) == 0u) {
            if (pos + 4u > size) return false;
            std::memcpy(&curBits, data + pos, 4u);
            pos += 4u;
        }
        const std::uint8_t bt = static_cast<std::uint8_t>((curBits >> ((i % 16u) * 2u)) & 3u);
        propTypes[tocKeys[i]] = bt;
    }

    std::unordered_set<std::uint32_t> reportedUnknownTks;
    while (pos < size) {
        std::uint64_t tk = 0u;
        if (!ReadVarUint(data, size, pos, tk)) break;
        RivObject obj{};
        obj.typeKey = static_cast<std::uint32_t>(tk);
        if (!IsKnownRiveTypeKey(obj.typeKey)) {
            ++res.unknownTypeKeyCount;
            if (reportedUnknownTks.insert(obj.typeKey).second) {
                res.diagnostics.push_back({
                    MotionDiagSeverity::Warning,
                    static_cast<std::uint32_t>(outObjects.size()),
                    obj.typeKey,
                    "Skipped unsupported/newer Rive TypeKey during compile."
                });
            }
        }
        while (pos < size) {
            std::uint64_t pk = 0u;
            if (!ReadVarUint(data, size, pos, pk)) return false;
            if (pk == 0u) break;
            const auto it = propTypes.find(static_cast<std::uint32_t>(pk));
            if (it == propTypes.end()) {
                res.diagnostics.push_back({
                    MotionDiagSeverity::Warning,
                    static_cast<std::uint32_t>(outObjects.size()),
                    obj.typeKey,
                    "Stopped Rive object stream early due to unknown property backing type."
                });
                return !outObjects.empty();
            }
            RivPropVal pv{};
            pv.kind = it->second;
            if (pv.kind == 0u) {
                if (!ReadVarUint(data, size, pos, pv.u)) return false;
                pv.f = static_cast<float>(pv.u);
            } else if (pv.kind == 1u) {
                std::uint64_t slen = 0u;
                if (!ReadVarUint(data, size, pos, slen) || slen > size - pos || slen > 16u * 1024u * 1024u) {
                    return false;
                }
                pv.s.assign(reinterpret_cast<const char*>(data + pos), static_cast<std::size_t>(slen));
                pos += static_cast<std::size_t>(slen);
            } else if (pv.kind == 2u) {
                if (pos + 4u > size) return false;
                std::memcpy(&pv.f, data + pos, 4u);
                pos += 4u;
            } else {
                if (pos + 4u > size) return false;
                std::uint32_t col = 0u;
                std::memcpy(&col, data + pos, 4u);
                pos += 4u;
                pv.u = col;
            }
            obj.props[static_cast<std::uint32_t>(pk)] = std::move(pv);
        }
        outObjects.push_back(std::move(obj));
    }
    return !outObjects.empty();
}

MotionPaintDef EmitPaint(
    MotionDocumentBuilder& b,
    const std::vector<RivObject>& objs,
    const std::vector<std::vector<std::size_t>>& childrenOf,
    std::size_t pIdx) {
    MotionPaintDef p{};
    const std::uint32_t ptk = objs[pIdx].typeKey;
    p.sourceObjectId = static_cast<std::uint32_t>(pIdx);
    p.enabled = (objs[pIdx].GetU(41u, 1u) != 0u) ? 1u : 0u;
    p.isStroke = (ptk == 24u) ? 1u : 0u;
    p.evenOdd = (ptk == 20u && objs[pIdx].GetU(40u, 0u) == 1u) ? 1u : 0u;
    p.strokeThickness = objs[pIdx].GetF(47u, 1.0f);
    p.strokeCap = static_cast<std::uint8_t>(objs[pIdx].GetU(48u, 0u));
    p.strokeJoin = static_cast<std::uint8_t>(objs[pIdx].GetU(49u, 0u));
    p.transformAffectsStroke = (objs[pIdx].GetU(50u, 1u) != 0u) ? 1u : 0u;

    const std::uint32_t stopStart = static_cast<std::uint32_t>(b.paintStops.size());
    for (std::size_t sc : childrenOf[pIdx]) {
        const std::uint32_t stk = objs[sc].typeKey;
        if (stk == 18u) {
            p.style = MotionPaintStyle::Solid;
            p.solidArgb = objs[sc].GetU(37u, 0xFFFFFFFFu);
        } else if (stk == 22u || stk == 17u) {
            p.style = (stk == 22u) ? MotionPaintStyle::LinearGradient : MotionPaintStyle::RadialGradient;
            p.gradX0 = objs[sc].GetF(42u, 0.0f);
            p.gradY0 = objs[sc].GetF(33u, 0.0f);
            p.gradX1 = objs[sc].GetF(34u, 0.0f);
            p.gradY1 = objs[sc].GetF(35u, 0.0f);
            p.opacity = std::clamp(objs[sc].GetF(46u, 1.0f), 0.0f, 1.0f);
            std::vector<MotionPaintStopDef> stops;
            for (std::size_t stc : childrenOf[sc]) {
                if (objs[stc].typeKey == 19u) {
                    MotionPaintStopDef sd{};
                    sd.sourceObjectId = static_cast<std::uint32_t>(stc);
                    sd.position = objs[stc].GetF(39u, 0.0f);
                    sd.argb = objs[stc].GetU(38u, 0xFFFFFFFFu);
                    stops.push_back(sd);
                }
            }
            std::sort(stops.begin(), stops.end(),
                      [](const MotionPaintStopDef& x, const MotionPaintStopDef& y) { return x.position < y.position; });
            b.paintStops.insert(b.paintStops.end(), stops.begin(), stops.end());
        }
    }
    p.stopsRange = {stopStart, static_cast<std::uint32_t>(b.paintStops.size()) - stopStart};

    const std::uint32_t trimStart = static_cast<std::uint32_t>(b.paintTrims.size());
    if (p.isStroke != 0u) {
        for (std::size_t tc : childrenOf[pIdx]) {
            if (objs[tc].typeKey == 47u) {
                MotionPaintTrimDef td{};
                td.sourceObjectId = static_cast<std::uint32_t>(tc);
                td.start = objs[tc].GetF(114u, 0.0f);
                td.end = objs[tc].GetF(115u, 0.0f);
                td.offset = objs[tc].GetF(116u, 0.0f);
                td.mode = objs[tc].GetU(117u, 1u);
                b.paintTrims.push_back(td);
            }
        }
    }
    p.trimsRange = {trimStart, static_cast<std::uint32_t>(b.paintTrims.size()) - trimStart};
    return p;
}

bool CompileIntoBuilder(
    const std::uint8_t* data,
    std::size_t byteSize,
    MotionDocumentBuilder& b,
    RiveCompileResult& res) {
    std::vector<RivObject> allObjs;
    if (!ParseRiveBytes(data, byteSize, allObjs, res)) {
        return false;
    }

    struct Slice {
        std::size_t startIdx = 0u;
        std::size_t endIdx = 0u;
    };
    std::vector<Slice> abSlices;
    for (std::size_t i = 0u; i < allObjs.size(); ++i) {
        if (allObjs[i].typeKey == 1u) {
            if (!abSlices.empty()) abSlices.back().endIdx = i;
            abSlices.push_back({i, allObjs.size()});
        }
    }
    if (abSlices.empty()) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, "RIVE file contains zero Artboards."});
        return false;
    }

    for (const auto& sl : abSlices) {
        const std::size_t s0 = sl.startIdx;
        const std::size_t s1 = sl.endIdx;
        if (s1 <= s0) continue;

        std::size_t rawCompEnd = s1;
        for (std::size_t idx = s0 + 1u; idx < s1; ++idx) {
            if (allObjs[idx].typeKey == 31u || allObjs[idx].typeKey == 53u) {
                rawCompEnd = idx;
                break;
            }
        }
        std::unordered_map<std::uint32_t, CubicDef> cubicMap;
        std::vector<RivObject> objs;
        objs.reserve(s1 - s0);
        for (std::size_t idx = s0; idx < rawCompEnd; ++idx) {
            const std::uint32_t tk = allObjs[idx].typeKey;
            if (idx > s0 && tk == 28u) {
                CubicDef cd{};
                cd.x1 = std::clamp(allObjs[idx].GetF(63u, 0.42f), 0.0f, 1.0f);
                cd.y1 = allObjs[idx].GetF(64u, 0.0f);
                cd.x2 = std::clamp(allObjs[idx].GetF(65u, 0.58f), 0.0f, 1.0f);
                cd.y2 = allObjs[idx].GetF(66u, 1.0f);
                cubicMap[static_cast<std::uint32_t>(idx - s0)] = cd;
                continue;
            }
            if (idx > s0 && tk == 8064u) {
                continue;
            }
            objs.push_back(allObjs[idx]);
        }
        for (std::size_t idx = rawCompEnd; idx < s1; ++idx) {
            objs.push_back(allObjs[idx]);
        }

        std::size_t compEnd = objs.size();
        for (std::size_t i = 1u; i < objs.size(); ++i) {
            if (objs[i].typeKey == 31u || objs[i].typeKey == 53u) {
                compEnd = i;
                break;
            }
        }

        std::vector<std::vector<std::size_t>> childrenOf(compEnd);
        for (std::size_t i = 1u; i < compEnd; ++i) {
            const std::uint32_t pid = objs[i].GetU(5u, 0u);
            if (pid < compEnd) {
                childrenOf[pid].push_back(i);
            }
        }

        const std::uint32_t nodeBase = static_cast<std::uint32_t>(b.nodes.size());
        b.nodes.resize(nodeBase + compEnd);

        for (std::size_t i = 0u; i < compEnd; ++i) {
            const RivObject& o = objs[i];
            const std::uint32_t tk = o.typeKey;
            MotionNodeDef& nd = b.nodes[nodeBase + i];
            nd.name = b.InternString(o.GetS(4u));
            nd.sourceObjectId = static_cast<std::uint32_t>(i);
            nd.parentNodeIdx = (i == 0u) ? kMotionInvalidIndex : (nodeBase + o.GetU(5u, 0u));
            if (tk == 40u || tk == 41u) nd.kind = MotionNodeKind::Bone;
            else if (tk == 3u) nd.kind = MotionNodeKind::Shape;
            else if (tk == 100u) nd.kind = MotionNodeKind::ImageMesh;
            else if (tk == 92u) nd.kind = MotionNodeKind::NestedArtboard;
            else nd.kind = MotionNodeKind::Group;

            nd.x = (tk == 41u) ? o.GetF(90u, 0.0f) : o.GetF(13u, 0.0f);
            nd.y = (tk == 41u) ? o.GetF(91u, 0.0f) : o.GetF(14u, 0.0f);
            if (tk == 40u && i > 0u) {
                const std::uint32_t pid = o.GetU(5u, 0u);
                if (pid < compEnd && (objs[pid].typeKey == 40u || objs[pid].typeKey == 41u)) {
                    nd.x = objs[pid].GetF(89u, 0.0f);
                    nd.y = 0.0f;
                }
            }
            nd.rotationRad = o.GetF(15u, 0.0f);
            nd.scaleX = o.GetF(16u, 1.0f);
            nd.scaleY = o.GetF(17u, 1.0f);
            nd.opacity = std::clamp(o.GetF(18u, 1.0f), 0.0f, 1.0f);
            nd.boneLength = (tk == 40u || tk == 41u) ? o.GetF(89u, 0.0f) : 0.0f;
            nd.hidden = (o.GetU(129u, 0u) & 1u) != 0u ? 1u : 0u;
            nd.targetArtboardIdx = (tk == 92u) ? o.GetU(197u, kMotionInvalidIndex) : kMotionInvalidIndex;

            // Children indices
            const std::uint32_t chStart = static_cast<std::uint32_t>(b.u32Indices.size());
            for (std::size_t ch : childrenOf[i]) {
                b.u32Indices.push_back(nodeBase + static_cast<std::uint32_t>(ch));
            }
            nd.childrenRange = {chStart, static_cast<std::uint32_t>(b.u32Indices.size()) - chStart};

            // Clips on node
            const std::uint32_t clipStart = static_cast<std::uint32_t>(b.clipRefs.size());
            for (std::size_t ch : childrenOf[i]) {
                if (objs[ch].typeKey == 42u) {
                    MotionClipRefDef cr{};
                    const std::uint32_t srcLocal = objs[ch].GetU(92u, kMotionInvalidIndex);
                    cr.sourceNodeIdx = (srcLocal < compEnd) ? (nodeBase + srcLocal) : kMotionInvalidIndex;
                    cr.enabled = (objs[ch].GetU(94u, 1u) != 0u) ? 1u : 0u;
                    cr.evenOdd = (objs[ch].GetU(93u, 0u) != 0u) ? 1u : 0u;
                    b.clipRefs.push_back(cr);
                }
            }
            nd.clipsRange = {clipStart, static_cast<std::uint32_t>(b.clipRefs.size()) - clipStart};

            // Paths on Shape or Path node
            if (tk == 16u || tk == 7u || tk == 4u || tk == 8u) {
                const std::uint32_t pStart = static_cast<std::uint32_t>(b.paths.size());
                MotionPathDef pd{};
                pd.sourceObjectId = static_cast<std::uint32_t>(i);
                if (tk == 16u) {
                    pd.kind = MotionPathKind::Points;
                    pd.closed = (o.GetU(32u, 0u) != 0u) ? 1u : 0u;
                    const std::uint32_t sbStart = static_cast<std::uint32_t>(b.skinBones.size());
                    for (std::size_t sc : childrenOf[i]) {
                        if (objs[sc].typeKey != 43u) continue;
                        MotionMat2D skinBind{
                            objs[sc].GetF(104u, 1.0f), objs[sc].GetF(106u, 0.0f),
                            objs[sc].GetF(105u, 0.0f), objs[sc].GetF(107u, 1.0f),
                            objs[sc].GetF(108u, 0.0f), objs[sc].GetF(109u, 0.0f)};
                        MotionSkinBoneDef zeroBone{};
                        zeroBone.boneNodeIdx = kMotionInvalidIndex;
                        b.skinBones.push_back(zeroBone);
                        for (std::size_t tc : childrenOf[sc]) {
                            if (objs[tc].typeKey != 44u) continue;
                            MotionSkinBoneDef sb{};
                            const std::uint32_t bid = objs[tc].GetU(95u, 0u);
                            sb.boneNodeIdx = (bid < compEnd) ? (nodeBase + bid) : kMotionInvalidIndex;
                            MotionMat2D tBind{
                                objs[tc].GetF(96u, 1.0f), objs[tc].GetF(98u, 0.0f),
                                objs[tc].GetF(97u, 0.0f), objs[tc].GetF(99u, 1.0f),
                                objs[tc].GetF(100u, 0.0f), objs[tc].GetF(101u, 0.0f)};
                            sb.invBindMulSkinBind = MatMul(MatInv(tBind), skinBind);
                            b.skinBones.push_back(sb);
                        }
                        break;
                    }
                    pd.skinBonesRange = {sbStart, static_cast<std::uint32_t>(b.skinBones.size()) - sbStart};

                    const std::uint32_t vStart = static_cast<std::uint32_t>(b.pathVertices.size());
                    for (std::size_t vc : childrenOf[i]) {
                        const std::uint32_t vtk = objs[vc].typeKey;
                        if (vtk != 5u && vtk != 6u && vtk != 34u && vtk != 35u) continue;
                        MotionPathVertexDef pv{};
                        pv.sourceObjectId = static_cast<std::uint32_t>(vc);
                        pv.x = objs[vc].GetF(24u, 0.0f);
                        pv.y = objs[vc].GetF(25u, 0.0f);
                        if (vtk == 5u) {
                            pv.inX = objs[vc].GetF(26u, 0.0f);
                        } else if (vtk == 6u) {
                            pv.vertexFlags |= 4u;
                            const float inR = objs[vc].GetF(84u, 0.0f);
                            const float inD = objs[vc].GetF(85u, 0.0f);
                            const float outR = objs[vc].GetF(86u, 0.0f);
                            const float outD = objs[vc].GetF(87u, 0.0f);
                            pv.inX = std::cos(inR) * inD;
                            pv.inY = std::sin(inR) * inD;
                            pv.outX = std::cos(outR) * outD;
                            pv.outY = std::sin(outR) * outD;
                        } else if (vtk == 34u) {
                            pv.vertexFlags |= 2u;
                            const float rot = objs[vc].GetF(79u, 0.0f);
                            const float inD = objs[vc].GetF(80u, 0.0f);
                            const float outD = objs[vc].GetF(81u, 0.0f);
                            const float c = std::cos(rot), s = std::sin(rot);
                            pv.inX = -c * inD;
                            pv.inY = -s * inD;
                            pv.outX = c * outD;
                            pv.outY = s * outD;
                        } else if (vtk == 35u) {
                            pv.vertexFlags |= 1u;
                            const float rot = objs[vc].GetF(82u, 0.0f);
                            const float dist = objs[vc].GetF(83u, 0.0f);
                            const float c = std::cos(rot), s = std::sin(rot);
                            pv.inX = -c * dist;
                            pv.inY = -s * dist;
                            pv.outX = c * dist;
                            pv.outY = s * dist;
                        }
                        for (std::size_t wc : childrenOf[vc]) {
                            const std::uint32_t wtk = objs[wc].typeKey;
                            if (wtk == 45u || wtk == 46u) {
                                pv.vertexFlags |= 8u;
                                pv.boneWeightsPacked = objs[wc].GetU(102u, 255u);
                                pv.boneIndicesPacked = objs[wc].GetU(103u, 1u);
                                if (wtk == 46u) {
                                    pv.inBoneWeightsPacked = objs[wc].GetU(110u, 255u);
                                    pv.inBoneIndicesPacked = objs[wc].GetU(111u, 1u);
                                    pv.outBoneWeightsPacked = objs[wc].GetU(112u, 255u);
                                    pv.outBoneIndicesPacked = objs[wc].GetU(113u, 1u);
                                }
                                break;
                            }
                        }
                        b.pathVertices.push_back(pv);
                    }
                    pd.verticesRange = {vStart, static_cast<std::uint32_t>(b.pathVertices.size()) - vStart};
                } else {
                    pd.kind = (tk == 7u) ? MotionPathKind::Rectangle : MotionPathKind::Ellipse;
                    pd.width = o.GetF(20u, 0.0f);
                    pd.height = o.GetF(21u, 0.0f);
                    pd.originX = o.GetF(123u, 0.5f);
                    pd.originY = o.GetF(124u, 0.5f);
                    if (tk == 7u) {
                        pd.radiusTL = o.GetF(31u, 0.0f);
                        pd.linkedCorners = (o.GetU(164u, 1u) != 0u) ? 1u : 0u;
                        pd.radiusTR = pd.linkedCorners ? pd.radiusTL : o.GetF(161u, pd.radiusTL);
                        pd.radiusBL = pd.linkedCorners ? pd.radiusTL : o.GetF(162u, pd.radiusTL);
                        pd.radiusBR = pd.linkedCorners ? pd.radiusTL : o.GetF(163u, pd.radiusTL);
                    }
                }
                b.paths.push_back(pd);
                nd.pathsRange = {pStart, 1u};
            }

            // Shape paints
            if (tk == 3u) {
                const std::uint32_t pntStart = static_cast<std::uint32_t>(b.paints.size());
                for (std::size_t ch : childrenOf[i]) {
                    const std::uint32_t ctk = objs[ch].typeKey;
                    if (ctk == 20u || ctk == 24u) {
                        b.paints.push_back(EmitPaint(b, objs, childrenOf, ch));
                    }
                }
                nd.paintsRange = {pntStart, static_cast<std::uint32_t>(b.paints.size()) - pntStart};
            }

            // ImageMesh (tk == 100u Image -> child tk == 109u Mesh -> tk == 108u MeshVertex + tk == 43u Skin/44u Tendon/45u Weight)
            if (tk == 100u) {
                for (std::size_t mc : childrenOf[i]) {
                    if (objs[mc].typeKey != 109u) continue;
                    MotionMeshDef md{};
                    md.ownerNodeIdx = nodeBase + static_cast<std::uint32_t>(i);
                    const std::string_view imgName = o.GetS(4u);
                    if (!imgName.empty()) {
                        md.imageAssetUri = b.InternString(imgName);
                    }

                    // Skin + Tendons attached to Mesh
                    const std::uint32_t sbStart = static_cast<std::uint32_t>(b.skinBones.size());
                    for (std::size_t sc : childrenOf[mc]) {
                        if (objs[sc].typeKey != 43u) continue;
                        MotionMat2D skinBind{
                            objs[sc].GetF(104u, 1.0f), objs[sc].GetF(106u, 0.0f),
                            objs[sc].GetF(105u, 0.0f), objs[sc].GetF(107u, 1.0f),
                            objs[sc].GetF(108u, 0.0f), objs[sc].GetF(109u, 0.0f)};
                        MotionSkinBoneDef zeroBone{};
                        zeroBone.boneNodeIdx = kMotionInvalidIndex;
                        b.skinBones.push_back(zeroBone);
                        for (std::size_t tc : childrenOf[sc]) {
                            if (objs[tc].typeKey != 44u) continue;
                            MotionSkinBoneDef sb{};
                            const std::uint32_t bid = objs[tc].GetU(95u, 0u);
                            sb.boneNodeIdx = (bid < compEnd) ? (nodeBase + bid) : kMotionInvalidIndex;
                            MotionMat2D tBind{
                                objs[tc].GetF(96u, 1.0f), objs[tc].GetF(98u, 0.0f),
                                objs[tc].GetF(97u, 0.0f), objs[tc].GetF(99u, 1.0f),
                                objs[tc].GetF(100u, 0.0f), objs[tc].GetF(101u, 0.0f)};
                            sb.invBindMulSkinBind = MatMul(MatInv(tBind), skinBind);
                            b.skinBones.push_back(sb);
                        }
                        break;
                    }
                    md.skinBonesRange = {sbStart, static_cast<std::uint32_t>(b.skinBones.size()) - sbStart};

                    // Mesh vertices + optional per-vertex Weight (tk == 45u)
                    const std::uint32_t mvStart = static_cast<std::uint32_t>(b.meshVertices.size());
                    for (std::size_t vc : childrenOf[mc]) {
                        if (objs[vc].typeKey != 108u) continue;
                        MotionMeshVertexDef mv{};
                        mv.x = objs[vc].GetF(24u, 0.0f);
                        mv.y = objs[vc].GetF(25u, 0.0f);
                        mv.u = objs[vc].GetF(215u, 0.0f);
                        mv.v = objs[vc].GetF(216u, 0.0f);
                        for (std::size_t wc : childrenOf[vc]) {
                            if (objs[wc].typeKey != 45u) continue;
                            const std::uint32_t wp = objs[wc].GetU(102u, 255u);
                            const std::uint32_t ip = objs[wc].GetU(103u, 1u);
                            for (int bi = 0; bi < 4; ++bi) {
                                mv.boneWeight[bi] = static_cast<std::uint8_t>((wp >> (bi * 8)) & 0xFFu);
                                mv.boneIdx[bi] = static_cast<std::uint16_t>((ip >> (bi * 8)) & 0xFFu);
                            }
                            break;
                        }
                        b.meshVertices.push_back(mv);
                    }
                    md.verticesRange = {mvStart, static_cast<std::uint32_t>(b.meshVertices.size()) - mvStart};

                    // Triangle indices encoded as VarUint stream in property 223
                    const std::uint32_t miStart = static_cast<std::uint32_t>(b.meshIndices.size());
                    const std::string_view triBytes = objs[mc].GetS(223u);
                    if (!triBytes.empty()) {
                        const auto* raw = reinterpret_cast<const std::uint8_t*>(triBytes.data());
                        std::size_t tpos = 0u;
                        std::uint64_t idxVal = 0u;
                        while (tpos < triBytes.size() && ReadVarUint(raw, triBytes.size(), tpos, idxVal)) {
                            b.meshIndices.push_back(static_cast<std::uint16_t>(idxVal));
                        }
                    }
                    md.indicesRange = {miStart, static_cast<std::uint32_t>(b.meshIndices.size()) - miStart};
                    if (md.verticesRange.count > 0u && md.indicesRange.count >= 3u) {
                        b.meshes.push_back(md);
                    }
                }
            }

            // Constraints (Extension CNST):
            //   81=IKConstraint, 82=DistanceConstraint, 83=TransformConstraint,
            //   87=TranslationConstraint, 88=ScaleConstraint, 89=RotationConstraint, 165=FollowPathConstraint
            if (tk == 81u || tk == 82u || tk == 83u || tk == 87u || tk == 88u || tk == 89u || tk == 165u) {
                const std::uint32_t pid = o.GetU(5u, 0u);
                if (pid > 0u && pid < compEnd) {
                    const std::uint32_t tid = o.GetU(173u, kMotionInvalidIndex);
                    const std::uint32_t targetGlobal = (tid < compEnd) ? (nodeBase + tid) : kMotionInvalidIndex;
                    const float strength = o.GetF(172u, 1.0f);

                    if (tk == 81u) {
                        // Rive IKConstraint: attached to tip/lower bone; parentBoneCount>=1 links parent as upper bone
                        MotionConstraintDef c{};
                        c.kind = MotionConstraintKind::IkTwoBone;
                        const std::uint32_t lowerGlobal = nodeBase + pid;
                        const std::uint32_t upperLocal = objs[pid].GetU(5u, 0u);
                        if (upperLocal > 0u && upperLocal < compEnd) {
                            c.ownerNodeIdx = nodeBase + upperLocal;
                            c.auxNodeIdx = lowerGlobal;
                        } else {
                            c.ownerNodeIdx = lowerGlobal;
                            c.auxNodeIdx = kMotionInvalidIndex;
                        }
                        c.targetNodeIdx = targetGlobal;
                        c.strength = strength;
                        if (o.GetU(174u, 0u) != 0u) {
                            c.flags |= 8u; // invertBend
                        }
                        b.constraints.push_back(c);
                    } else if (tk == 82u) {
                        // Rive DistanceConstraint: modeValue 0=Closer (max), 1=Further (min), 2=Exact (min==max)
                        MotionConstraintDef c{};
                        c.kind = MotionConstraintKind::Distance;
                        c.ownerNodeIdx = nodeBase + pid;
                        c.targetNodeIdx = targetGlobal;
                        c.strength = strength;
                        const float dist = std::max(0.0f, o.GetF(177u, 100.0f));
                        const std::uint32_t mode = o.GetU(178u, 0u);
                        if (mode == 0u) {
                            c.minVal = 0.0f;
                            c.maxVal = dist;
                        } else if (mode == 1u) {
                            c.minVal = dist;
                            c.maxVal = 0.0f;
                        } else {
                            c.minVal = dist;
                            c.maxVal = dist;
                        }
                        b.constraints.push_back(c);
                    } else if (tk == 83u) {
                        // Rive TransformConstraint -> Translation + Rotation + Scale constraints
                        const std::uint8_t srcSp = static_cast<std::uint8_t>(o.GetU(179u, 0u));
                        const std::uint8_t dstSp = static_cast<std::uint8_t>(o.GetU(180u, 0u));
                        const MotionConstraintKind kinds[3]{
                            MotionConstraintKind::Translation,
                            MotionConstraintKind::Rotation,
                            MotionConstraintKind::Scale};
                        for (MotionConstraintKind mk : kinds) {
                            MotionConstraintDef c{};
                            c.kind = mk;
                            c.ownerNodeIdx = nodeBase + pid;
                            c.targetNodeIdx = targetGlobal;
                            c.strength = strength;
                            c.srcSpace = srcSp;
                            c.dstSpace = dstSp;
                            c.flags = 6u; // copyX | copyY
                            b.constraints.push_back(c);
                        }
                    } else if (tk == 165u) {
                        MotionConstraintDef c{};
                        c.kind = MotionConstraintKind::FollowPath;
                        c.ownerNodeIdx = nodeBase + pid;
                        c.targetNodeIdx = targetGlobal;
                        c.strength = strength;
                        c.copyFactorX = o.GetF(363u, 0.0f);
                        if (o.GetU(364u, 1u) != 0u) c.flags |= 2u;
                        if (o.GetU(365u, 0u) != 0u) c.flags |= 1u;
                        b.constraints.push_back(c);
                    } else {
                        MotionConstraintDef c{};
                        c.kind = (tk == 87u) ? MotionConstraintKind::Translation
                               : (tk == 88u) ? MotionConstraintKind::Scale
                                             : MotionConstraintKind::Rotation;
                        c.ownerNodeIdx = nodeBase + pid;
                        c.targetNodeIdx = targetGlobal;
                        c.strength = strength;
                        c.copyFactorX = o.GetF(190u, 1.0f);
                        c.copyFactorY = o.GetF(193u, 1.0f);
                        c.srcSpace = static_cast<std::uint8_t>(o.GetU(179u, 0u));
                        c.dstSpace = static_cast<std::uint8_t>(o.GetU(180u, 0u));
                        if (o.GetU(188u, 0u) != 0u) c.flags |= 1u;
                        if (o.GetU(189u, 1u) != 0u) c.flags |= 2u;
                        if (o.GetU(192u, 1u) != 0u) c.flags |= 4u;
                        b.constraints.push_back(c);
                    }
                }
            }
        }

        // Artboard background paints
        const std::uint32_t bgPaintStart = static_cast<std::uint32_t>(b.paints.size());
        for (std::size_t ch : childrenOf[0]) {
            if (objs[ch].typeKey == 20u) {
                b.paints.push_back(EmitPaint(b, objs, childrenOf, ch));
            }
        }
        const Range32 bgPaintsRange{bgPaintStart, static_cast<std::uint32_t>(b.paints.size()) - bgPaintStart};

        // Back-to-front render order
        const std::uint32_t roStart = static_cast<std::uint32_t>(b.u32Indices.size());
        for (std::size_t i = compEnd; i-- > 1u;) {
            const std::uint32_t tk = objs[i].typeKey;
            if (tk == 3u || tk == 92u || tk == 100u) {
                b.u32Indices.push_back(nodeBase + static_cast<std::uint32_t>(i));
            }
        }
        const Range32 renderOrderRange{roStart, static_cast<std::uint32_t>(b.u32Indices.size()) - roStart};

        // Animations (Clips)
        const std::uint32_t clipBase = static_cast<std::uint32_t>(b.clips.size());
        for (std::size_t i = compEnd; i < objs.size(); ++i) {
            if (objs[i].typeKey != 31u) continue;
            const RivObject& ao = objs[i];
            MotionClipDef clip{};
            clip.name = b.InternString(ao.GetS(55u));
            clip.fps = static_cast<float>(std::max(1u, ao.GetU(56u, 60u)));
            const std::uint32_t durFrames = std::max(1u, ao.GetU(57u, 60u));
            clip.speed = ao.GetF(58u, 1.0f);
            if (std::fabs(clip.speed) < 1e-4f) clip.speed = 1.0f;
            const std::uint32_t loopRaw = ao.GetU(59u, 0u);
            clip.loopMode = (loopRaw == 1u) ? MotionLoopMode::Loop
                          : (loopRaw == 2u) ? MotionLoopMode::PingPong
                                            : MotionLoopMode::OneShot;
            const bool enWork = ao.GetU(62u, 0u) != 0u;
            const float ws = enWork ? static_cast<float>(ao.GetU(60u, 0u)) : 0.0f;
            const float we = (enWork && ao.GetU(61u, 0u) > ao.GetU(60u, 0u))
                ? static_cast<float>(ao.GetU(61u, 0u))
                : static_cast<float>(durFrames);
            clip.workStartSec = ws / clip.fps;
            clip.workEndSec = we / clip.fps;
            clip.durationSec = std::max(1e-4f, (we - ws) / std::max(1.0f, clip.fps * std::fabs(clip.speed)));

            const std::uint32_t trkStart = static_cast<std::uint32_t>(b.tracks.size());
            std::size_t curTargetObj = kMotionInvalidIndex;
            std::uint32_t curPropKey = 0u;
            std::vector<MotionKeyFrameDef> propKfs;

            auto flushTrack = [&]() {
                if (!propKfs.empty() && curTargetObj < compEnd && curPropKey != 0u) {
                    const std::uint32_t kfStart = static_cast<std::uint32_t>(b.keyFrames.size());
                    b.keyFrames.insert(b.keyFrames.end(), propKfs.begin(), propKfs.end());
                    MotionTrackDef td{};
                    td.targetNodeIdx = nodeBase + static_cast<std::uint32_t>(curTargetObj);
                    td.propTarget = MapRivePropKey(curPropKey);
                    td.valueKind = (curPropKey == 37u || curPropKey == 38u)
                        ? MotionTrackValueKind::ColorRgba
                        : MotionTrackValueKind::Float;
                    td.keyFramesRange = {kfStart, static_cast<std::uint32_t>(propKfs.size())};
                    b.tracks.push_back(td);
                }
                propKfs.clear();
            };

            for (std::size_t k = i + 1u; k < objs.size(); ++k) {
                const std::uint32_t tk = objs[k].typeKey;
                if (tk == 31u || tk == 53u) break;
                if (tk == 25u) {
                    flushTrack();
                    curTargetObj = objs[k].GetU(51u, kMotionInvalidIndex);
                    curPropKey = 0u;
                } else if (tk == 26u) {
                    flushTrack();
                    curPropKey = objs[k].GetU(53u, 0u);
                } else if (tk == 30u || tk == 37u || tk == 50u || tk == 84u) {
                    MotionKeyFrameDef kf{};
                    kf.timeSec = static_cast<float>(objs[k].GetU(67u, 0u)) / clip.fps;
                    const std::uint32_t interp = objs[k].GetU(68u, 0u);
                    if (interp == 0u) kf.interpKind = MotionInterpKind::Hold;
                    else if (interp == 2u) {
                        kf.interpKind = MotionInterpKind::CubicBezier;
                        const auto cit = cubicMap.find(objs[k].GetU(69u, 0u));
                        if (cit != cubicMap.end()) {
                            kf.p0 = cit->second.x1;
                            kf.p1 = cit->second.y1;
                            kf.p2 = cit->second.x2;
                            kf.p3 = cit->second.y2;
                        }
                    } else {
                        kf.interpKind = MotionInterpKind::Linear;
                    }
                    if (tk == 30u) {
                        kf.scalarValue = objs[k].GetF(70u, 0.0f);
                    } else if (tk == 37u) {
                        kf.rgbaOrU32 = objs[k].GetU(88u, 0u);
                    } else {
                        kf.rgbaOrU32 = objs[k].GetU(122u, 0u);
                        kf.scalarValue = static_cast<float>(kf.rgbaOrU32);
                    }
                    propKfs.push_back(kf);
                }
            }
            flushTrack();
            clip.tracksRange = {trkStart, static_cast<std::uint32_t>(b.tracks.size()) - trkStart};
            b.clips.push_back(clip);
            ++res.clipCount;
        }
        const Range32 clipsRange{clipBase, static_cast<std::uint32_t>(b.clips.size()) - clipBase};

        // State Machines (tk == 53u)
        const std::uint32_t smBase = static_cast<std::uint32_t>(b.stateMachines.size());
        for (std::size_t i = compEnd; i < objs.size(); ++i) {
            if (objs[i].typeKey != 53u) continue;
            MotionStateMachineDef sm{};
            sm.name = b.InternString(objs[i].GetS(55u));

            const std::uint32_t inpStart = static_cast<std::uint32_t>(b.smInputs.size());
            for (std::size_t k = i + 1u; k < objs.size(); ++k) {
                const std::uint32_t tk = objs[k].typeKey;
                if (tk == 53u) break;
                if (tk == 56u || tk == 58u || tk == 59u) {
                    MotionSmInputDef inp{};
                    inp.name = b.InternString(objs[k].GetS(138u));
                    if (tk == 56u) {
                        inp.kind = MotionSmInputKind::Number;
                        inp.defaultValue = objs[k].GetF(140u, 0.0f);
                    } else if (tk == 59u) {
                        inp.kind = MotionSmInputKind::Bool;
                        inp.defaultValue = (objs[k].GetU(141u, 0u) != 0u) ? 1.0f : 0.0f;
                    } else {
                        inp.kind = MotionSmInputKind::Trigger;
                    }
                    b.smInputs.push_back(inp);
                }
            }
            sm.inputsRange = {inpStart, static_cast<std::uint32_t>(b.smInputs.size()) - inpStart};

            const std::uint32_t layerStart = static_cast<std::uint32_t>(b.smLayers.size());
            for (std::size_t k = i + 1u; k < objs.size(); ++k) {
                if (objs[k].typeKey == 53u) break;
                if (objs[k].typeKey != 57u) continue;

                struct TempTrans {
                    MotionSmTransitionDef def{};
                    std::vector<MotionSmConditionDef> conds;
                };
                struct TempState {
                    MotionSmStateDef def{};
                    std::vector<TempTrans> transitions;
                    std::vector<MotionSmBlendEntryDef> blendEntries;
                };
                std::vector<TempState> tmpStates;
                std::uint32_t entryIdx = 0u;
                std::uint32_t anyIdx = kMotionInvalidIndex;

                std::size_t p = k + 1u;
                for (; p < objs.size(); ++p) {
                    const std::uint32_t tk = objs[p].typeKey;
                    if (tk == 57u || tk == 53u || tk == 114u) break;
                    if (tk == 61u || tk == 62u || tk == 63u || tk == 64u || tk == 73u || tk == 74u) {
                        TempState ts{};
                        if (tk == 63u) {
                            ts.def.kind = MotionSmStateKind::Entry;
                            entryIdx = static_cast<std::uint32_t>(tmpStates.size());
                        } else if (tk == 62u) {
                            ts.def.kind = MotionSmStateKind::AnyState;
                            anyIdx = static_cast<std::uint32_t>(tmpStates.size());
                        } else if (tk == 64u) {
                            ts.def.kind = MotionSmStateKind::Exit;
                        } else if (tk == 73u) {
                            ts.def.kind = MotionSmStateKind::Blend1D;
                            ts.def.blendInputIdx = objs[p].GetU(167u, 0u);
                        } else if (tk == 74u) {
                            ts.def.kind = MotionSmStateKind::BlendDirect;
                        } else {
                            ts.def.kind = MotionSmStateKind::Clip;
                            const std::uint32_t localAnimId = objs[p].GetU(149u, 0u);
                            if (localAnimId < clipsRange.count) {
                                ts.def.clipIdx = clipBase + localAnimId;
                            }
                        }
                        tmpStates.push_back(std::move(ts));
                    } else if ((tk == 75u || tk == 77u) && !tmpStates.empty()) {
                        MotionSmBlendEntryDef be{};
                        const std::uint32_t localAnimId = objs[p].GetU(165u, 0u);
                        be.clipIdx = (localAnimId < clipsRange.count) ? (clipBase + localAnimId) : kMotionInvalidIndex;
                        if (tk == 75u) {
                            be.thresholdX = objs[p].GetF(166u, 0.0f);
                        } else {
                            be.inputIdx = objs[p].GetU(168u, kMotionInvalidIndex);
                        }
                        tmpStates.back().blendEntries.push_back(be);
                    } else if ((tk == 65u || tk == 78u) && !tmpStates.empty()) {
                        TempTrans tt{};
                        tt.def.toStateIdx = objs[p].GetU(151u, 0u);
                        tt.def.flags = objs[p].GetU(152u, 0u);
                        tt.def.durationSec = static_cast<float>(objs[p].GetU(158u, 0u)) / 1000.0f;
                        tt.def.exitTime = objs[p].GetF(160u, 0.0f);
                        tmpStates.back().transitions.push_back(std::move(tt));
                    } else if ((tk == 67u || tk == 68u || tk == 69u || tk == 70u || tk == 71u) &&
                               !tmpStates.empty() && !tmpStates.back().transitions.empty()) {
                        MotionSmConditionDef cd{};
                        cd.inputIdx = objs[p].GetU(155u, 0u);
                        const std::uint32_t rawOp = objs[p].GetU(156u, 0u);
                        cd.op = (tk == 68u || tk == 71u)
                            ? MotionSmCondOp::TriggerFired
                            : static_cast<MotionSmCondOp>(std::min<std::uint32_t>(rawOp, 5u));
                        cd.threshold = objs[p].Has(157u) ? objs[p].GetF(157u, 0.0f) : ((tk == 68u || tk == 71u) ? 1.0f : 0.0f);
                        tmpStates.back().transitions.back().conds.push_back(cd);
                    }
                }

                const std::uint32_t stStart = static_cast<std::uint32_t>(b.smStates.size());
                for (auto& ts : tmpStates) {
                    const std::uint32_t beStart = static_cast<std::uint32_t>(b.smBlendEntries.size());
                    b.smBlendEntries.insert(b.smBlendEntries.end(), ts.blendEntries.begin(), ts.blendEntries.end());
                    ts.def.blendEntriesRange = {beStart, static_cast<std::uint32_t>(ts.blendEntries.size())};

                    const std::uint32_t trStart = static_cast<std::uint32_t>(b.smTransitions.size());
                    for (auto& tt : ts.transitions) {
                        const std::uint32_t cdStart = static_cast<std::uint32_t>(b.smConditions.size());
                        b.smConditions.insert(b.smConditions.end(), tt.conds.begin(), tt.conds.end());
                        tt.def.conditionsRange = {cdStart, static_cast<std::uint32_t>(tt.conds.size())};
                        b.smTransitions.push_back(tt.def);
                    }
                    ts.def.transitionsRange = {trStart, static_cast<std::uint32_t>(ts.transitions.size())};
                    b.smStates.push_back(ts.def);
                }

                MotionSmLayerDef layer{};
                layer.name = b.InternString(objs[k].GetS(4u));
                layer.entryStateIdx = entryIdx;
                layer.anyStateIdx = anyIdx;
                layer.statesRange = {stStart, static_cast<std::uint32_t>(tmpStates.size())};
                b.smLayers.push_back(layer);
                k = p - 1u;
            }

            // StateMachine Listeners (tk == 114u) & Actions (115=Trigger, 117=Bool, 118=Number, 126=AlignTarget)
            const std::uint32_t curSmIdx = static_cast<std::uint32_t>(b.stateMachines.size());
            for (std::size_t k = i + 1u; k < objs.size(); ++k) {
                if (objs[k].typeKey == 53u) break;
                if (objs[k].typeKey != 114u) continue;
                const StrRef32 lstName = b.InternString(objs[k].GetS(4u));
                const std::uint32_t targetLocal = objs[k].GetU(224u, kMotionInvalidIndex);
                const std::uint32_t targetGlobal = (targetLocal < compEnd) ? (nodeBase + targetLocal) : kMotionInvalidIndex;
                const std::uint8_t evType = static_cast<std::uint8_t>(objs[k].GetU(225u, 0u));

                std::size_t p = k + 1u;
                bool emittedAction = false;
                for (; p < objs.size(); ++p) {
                    const std::uint32_t atk = objs[p].typeKey;
                    if (atk == 114u || atk == 57u || atk == 53u) break;
                    if (atk == 115u || atk == 117u || atk == 118u || atk == 126u) {
                        MotionListenerDef ld{};
                        ld.name = lstName;
                        ld.targetNodeIdx = targetGlobal;
                        ld.stateMachineIdx = curSmIdx;
                        ld.eventType = evType;
                        if (atk == 115u) {
                            ld.actionType = 2u; // FireTrigger
                            ld.inputIdx = objs[p].GetU(227u, kMotionInvalidIndex);
                        } else if (atk == 117u) {
                            ld.actionType = 1u; // SetBool
                            ld.inputIdx = objs[p].GetU(227u, kMotionInvalidIndex);
                            ld.value = (objs[p].GetU(228u, 0u) != 0u) ? 1.0f : 0.0f;
                        } else if (atk == 118u) {
                            ld.actionType = 0u; // SetNumber
                            ld.inputIdx = objs[p].GetU(227u, kMotionInvalidIndex);
                            ld.value = objs[p].GetF(229u, 0.0f);
                        } else {
                            ld.actionType = 3u; // AlignTarget
                            const std::uint32_t alignT = objs[p].GetU(240u, kMotionInvalidIndex);
                            ld.inputIdx = (alignT < compEnd) ? (nodeBase + alignT) : kMotionInvalidIndex;
                        }
                        b.listeners.push_back(ld);
                        emittedAction = true;
                    }
                }
                if (!emittedAction) {
                    MotionListenerDef ld{};
                    ld.name = lstName;
                    ld.targetNodeIdx = targetGlobal;
                    ld.stateMachineIdx = curSmIdx;
                    ld.eventType = evType;
                    b.listeners.push_back(ld);
                }
                k = p - 1u;
            }
            sm.layersRange = {layerStart, static_cast<std::uint32_t>(b.smLayers.size()) - layerStart};
            b.stateMachines.push_back(sm);
            ++res.stateMachineCount;
        }
        const Range32 smRange{smBase, static_cast<std::uint32_t>(b.stateMachines.size()) - smBase};

        MotionArtboardDef abDef{};
        abDef.name = b.InternString(objs[0].GetS(4u));
        abDef.width = std::max(1.0f, objs[0].GetF(7u, 500.0f));
        abDef.height = std::max(1.0f, objs[0].GetF(8u, 200.0f));
        abDef.originX = objs[0].GetF(11u, 0.0f);
        abDef.originY = objs[0].GetF(12u, 0.0f);
        abDef.nodesRange = {nodeBase, static_cast<std::uint32_t>(compEnd)};
        abDef.renderOrderRange = renderOrderRange;
        abDef.bgPaintsRange = bgPaintsRange;
        abDef.clipsRange = clipsRange;
        abDef.stateMachinesRange = smRange;
        abDef.defaultStateMachineIdx = (smRange.count > 0u) ? smBase : kMotionInvalidIndex;
        abDef.defaultClipIdx = (clipsRange.count > 0u) ? clipBase : kMotionInvalidIndex;
        b.artboards.push_back(abDef);
        ++res.artboardCount;
    }

    return res.artboardCount > 0u;
}

} // namespace

RiveCompileResult CompileRiveBytesToAmob(
    const std::uint8_t* data,
    std::size_t byteSize,
    std::vector<std::uint8_t>& outAmobBytes) {
    outAmobBytes.clear();
    RiveCompileResult res{};
    MotionDocumentBuilder builder;
    if (!CompileIntoBuilder(data, byteSize, builder, res)) {
        res.ok = false;
        return res;
    }
    std::string err;
    if (!builder.BuildAmobBytes(outAmobBytes, &err)) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, err});
        res.ok = false;
        return res;
    }
    res.ok = true;
    return res;
}

RiveCompileResult CompileRiveBytesToMotion(
    const std::uint8_t* data,
    std::size_t byteSize,
    MotionDocumentOwner& outOwner) {
    outOwner.Reset();
    std::vector<std::uint8_t> amobBytes;
    RiveCompileResult res = CompileRiveBytesToAmob(data, byteSize, amobBytes);
    if (!res.ok) {
        return res;
    }
    std::string err;
    if (!DecodeAmobOwned(amobBytes.data(), amobBytes.size(), outOwner, &err)) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, err});
        res.ok = false;
        return res;
    }
    return res;
}

RiveCompileResult CompileRiveFileToMotion(
    const std::filesystem::path& rivPath,
    MotionDocumentOwner& outOwner) {
    outOwner.Reset();
    RiveCompileResult res{};
    std::ifstream ifs(rivPath, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, "Failed to open .riv file."});
        return res;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, ".riv file is empty."});
        return res;
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        res.diagnostics.push_back({MotionDiagSeverity::Error, 0u, 0u, "Failed to read .riv file bytes."});
        return res;
    }
    return CompileRiveBytesToMotion(buf.data(), buf.size(), outOwner);
}

} // namespace aero::motion
