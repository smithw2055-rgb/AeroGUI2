#pragma once

#include "aero/motion/MotionDocumentView.hpp"
#include "aero/render/FontAtlas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace aero::motion {

// Build once per render/pick, shared by nested artboards, without an array sized to all nodes.
class MotionTextOwnerIndex {
public:
    explicit MotionTextOwnerIndex(ConstSpan<MotionTextDef> text) {
        rows_.reserve(text.size());
        for (const auto& item:text) rows_.push_back(&item);
        std::stable_sort(rows_.begin(),rows_.end(),[](const auto* lhs,const auto* rhs) {
            return lhs->ownerNodeIdx<rhs->ownerNodeIdx;
        });
    }
    class Range {
    public:
        using Iterator=std::vector<const MotionTextDef*>::const_iterator;
        Iterator first,last;
        Iterator begin() const { return first; }
        Iterator end() const { return last; }
    };
    Range Find(std::uint32_t owner) const {
        const auto first=std::lower_bound(rows_.begin(),rows_.end(),owner,[](const auto* row,auto id) {
            return row->ownerNodeIdx<id;
        });
        const auto last=std::upper_bound(first,rows_.end(),owner,[](auto id,const auto* row) {
            return id<row->ownerNodeIdx;
        });
        return {first,last};
    }
private:
    std::vector<const MotionTextDef*> rows_;
};

// Adjust the native shaped positions, not the Unicode input. This retains
// ligatures, combining marks and script-specific positioning for every line.
struct MotionShapedText {
    TextLayoutResult layout;
    float x=0.0f,y=0.0f;
};

inline std::uint32_t MotionTextPackedColor(std::uint32_t argb) {
    return (argb&0xFF00FF00u)|((argb&0xFFu)<<16u)|((argb>>16u)&0xFFu);
}

inline MotionShapedText ShapeMotionText(FontAtlas& font,const MotionDocumentView& doc,
    MotionTextOwnerIndex::Range rows) {
    if (rows.begin()==rows.end()) return {};
    const auto& run=**rows.begin();
    auto next=rows.begin();
    ++next;
    TextLayoutResult out;
    if (next==rows.end()) {
        const auto utf8=doc.ResolveString(run.text);
        if (utf8.empty()) return {};
        out=font.MeasureLayout(utf8,doc.ResolveString(run.fontFamily),run.fontSize,
            1000000.0f,TextWrapping::NoWrap,0.0f,run.fontWeight,run.italic!=0u);
    } else {
        std::vector<RichTextRunInput> spans;
        for (const auto* row:rows) {
            RichTextRunInput span{};
            span.text=doc.ResolveString(row->text);
            if (span.text.empty()) continue;
            span.fontFamily=doc.ResolveString(row->fontFamily);
            span.fontSize=row->fontSize;
            span.fontWeight=row->fontWeight;
            span.fontItalic=row->italic!=0u ? 1 : 0;
            span.fgRgba=MotionTextPackedColor(row->argb);
            span.hasFg=true;
            spans.push_back(span);
        }
        if (spans.empty()) return {};
        out=font.MeasureRichLayout(spans,doc.ResolveString(run.fontFamily),run.fontSize,run.fontWeight,run.italic!=0u);
    }
    const float dy=run.origin==0u && !out.lines.empty() ? -out.lines.front().baselineY : 0.0f;
    const float anchor=run.anchor==1u ? 0.5f : (run.anchor==2u ? 1.0f : 0.0f);
    for (auto& glyph:out.glyphs) {
        const float dx=glyph.lineIndex<out.lines.size() ? anchor*(out.totalWidth-out.lines[glyph.lineIndex].width) : 0.0f;
        glyph.penX+=dx;
        glyph.x0+=dx;
        glyph.x1+=dx;
    }
    const float x=-anchor*out.totalWidth;
    return {std::move(out),x,dy};
}

inline const MotionTextPathDef* FindMotionTextPath(const MotionDocumentView& doc,std::uint32_t owner) {
    for (const auto& path:doc.textPaths) if (path.ownerNodeIdx==owner) return &path;
    return nullptr;
}

struct MotionTextGlyphPose {
    std::size_t index;
    float x,y,c,s,pivot,basis;
};
inline std::vector<MotionTextGlyphPose> PlaceMotionPathGlyphs(const TextLayoutResult& layout,
    const std::vector<std::array<float,2>>& points,const MotionTextPathDef& path,std::uint8_t anchor) {
    std::vector<MotionTextGlyphPose> result;
    if (points.size()<2u) return result;
    const auto point=[&](std::size_t index) -> const std::array<float,2>& {
        return points[path.side==1u ? points.size()-1u-index : index];
    };
    std::vector<float> distances(points.size(),0.0f);
    for (std::size_t i=1u;i<points.size();++i)
        distances[i]=distances[i-1u]+std::hypot(point(i)[0]-point(i-1u)[0],point(i)[1]-point(i-1u)[1]);
    const auto total=distances.back();
    if (!(total>0.0f)) return result;
    // ShapeMotionText has already moved line one relative to the widest line.
    const float anchorFactor=anchor==1u ? .5f : (anchor==2u ? 1.0f : 0.0f);
    const float origin=path.startOffset*(path.offsetIsPercent ? total : 1.0f)-anchorFactor*layout.totalWidth;
    for (std::size_t i=0u;i<layout.glyphs.size() && i<2048u;++i) {
        const auto& g=layout.glyphs[i];
        if (g.lineIndex!=0u || g.isWhitespace) continue;
        const float pivot=g.penX+g.advanceX*.5f;
        const float at=origin+pivot;
        if (at<0.0f || at>total) continue;
        auto j=static_cast<std::size_t>(std::upper_bound(distances.begin(),distances.end(),at)-distances.begin());
        j=std::min(j,points.size()-1u);
        if (j<1u) continue;
        const auto length=distances[j]-distances[j-1u];
        if (!(length>0.0f)) continue;
        const auto& first=point(j-1u);
        const auto& last=point(j);
        const auto c=(last[0]-first[0])/length;
        const auto s=(last[1]-first[1])/length;
        const auto d=at-distances[j-1u];
        result.push_back({i,first[0]+d*c,first[1]+d*s,c,s,pivot,g.baselineY});
    }
    return result;
}

} // namespace aero::motion