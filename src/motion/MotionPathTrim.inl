void AppendMotionTrimmedSubpathSegment(
    const MotionSubpath& sp,
    const std::vector<float>& cumDist,
    float d0,
    float d1,
    std::vector<MotionSubpath>& out) {
    const std::size_t n = sp.pts.size();
    const std::size_t segCount = sp.closed ? n : (n > 0u ? (n - 1u) : 0u);
    if (segCount == 0u || cumDist.size() != segCount + 1u) return;
    const float totalLen = cumDist.back();
    const float c0 = std::clamp(d0, 0.0f, totalLen);
    const float c1 = std::clamp(d1, 0.0f, totalLen);
    if (c1 - c0 <= 1e-4f) return;

    auto evalAt = [&](float dist, std::size_t& outSegIdx) noexcept -> Point {
        for (std::size_t s = 0u; s < segCount; ++s) {
            if (dist <= cumDist[s + 1u] || s + 1u == segCount) {
                outSegIdx = s;
                const float s0 = cumDist[s];
                const float s1 = cumDist[s + 1u];
                const float segLen = s1 - s0;
                const float t = (segLen > 1e-6f) ? std::clamp((dist - s0) / segLen, 0.0f, 1.0f) : 0.0f;
                const Point a = sp.pts[s];
                const Point b = sp.pts[(s + 1u) % n];
                return Point{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            }
        }
        outSegIdx = segCount - 1u;
        return sp.pts[sp.closed ? 0u : (n - 1u)];
    };

    std::size_t segStart = 0u, segEnd = 0u;
    const Point pStart = evalAt(c0, segStart);
    const Point pEnd = evalAt(c1, segEnd);
    MotionSubpath seg{};
    seg.closed = false;
    seg.pts.push_back(pStart);
    for (std::size_t v = segStart + 1u; v <= segEnd && v < n; ++v) {
        if (cumDist[v] > c0 + 1e-5f && cumDist[v] < c1 - 1e-5f) {
            seg.pts.push_back(sp.pts[v]);
        }
    }
    if (std::hypot(pEnd.x - seg.pts.back().x, pEnd.y - seg.pts.back().y) > 1e-5f) {
        seg.pts.push_back(pEnd);
    }
    if (seg.pts.size() >= 2u) {
        out.push_back(std::move(seg));
    }
}

void TrimMotionSubpaths(
    const std::vector<MotionSubpath>& src,
    float trimStart,
    float trimEnd,
    float trimOffset,
    std::uint32_t trimMode,
    std::vector<MotionSubpath>& out) {
    out.clear();
    const float lo = std::min(trimStart, trimEnd);
    const float hi = std::max(trimStart, trimEnd);
    const float span = hi - lo;
    if (span <= 1e-4f) return;
    if (span >= 1.0f - 1e-4f) {
        out = src;
        return;
    }
    const float shiftedStart = lo + trimOffset;
    const float ws = shiftedStart - std::floor(shiftedStart);
    const float we = ws + span;
    std::pair<float, float> intervals[2];
    int intervalCount = 0;
    intervals[intervalCount++] = {ws, std::min(1.0f, we)};
    if (we > 1.0f + 1e-4f) {
        intervals[intervalCount++] = {0.0f, std::min(1.0f, we - 1.0f)};
    }
    std::vector<std::vector<float>> allCumDist(src.size());
    float grandTotal = 0.0f;
    for (std::size_t idx = 0u; idx < src.size(); ++idx) {
        const MotionSubpath& sp = src[idx];
        const std::size_t n = sp.pts.size();
        const std::size_t segCount = sp.closed ? n : (n > 0u ? (n - 1u) : 0u);
        auto& cd = allCumDist[idx];
        cd.assign(segCount + 1u, 0.0f);
        for (std::size_t s = 0u; s < segCount; ++s) {
            const Point a = sp.pts[s];
            const Point b = sp.pts[(s + 1u) % n];
            cd[s + 1u] = cd[s] + std::hypot(b.x - a.x, b.y - a.y);
        }
        grandTotal += cd.back();
    }
    if (trimMode == 2u) {
        if (grandTotal <= 1e-4f) return;
        for (int ii = 0; ii < intervalCount; ++ii) {
            const float targetStart = intervals[ii].first * grandTotal;
            const float targetEnd = intervals[ii].second * grandTotal;
            float cursor = 0.0f;
            for (std::size_t idx = 0u; idx < src.size(); ++idx) {
                const float subLen = allCumDist[idx].back();
                const float subEnd = cursor + subLen;
                const float ov0 = std::max(targetStart, cursor);
                const float ov1 = std::min(targetEnd, subEnd);
                if (ov1 - ov0 > 1e-4f) {
                    AppendMotionTrimmedSubpathSegment(src[idx], allCumDist[idx], ov0 - cursor, ov1 - cursor, out);
                }
                cursor = subEnd;
            }
        }
    } else {
        for (std::size_t idx = 0u; idx < src.size(); ++idx) {
            const float subLen = allCumDist[idx].back();
            if (subLen <= 1e-4f) continue;
            for (int ii = 0; ii < intervalCount; ++ii) {
                AppendMotionTrimmedSubpathSegment(
                    src[idx], allCumDist[idx],
                    intervals[ii].first * subLen,
                    intervals[ii].second * subLen,
                    out);
            }
        }
    }
}

// Applies the authored paint's trim stack to the same flattened contours used by stroke tessellation.
const std::vector<MotionSubpath>& ResolveMotionStrokeTrim(
    const std::vector<MotionSubpath>& source, const aero::motion::MotionDocumentView& doc,
    const aero::motion::MotionPaintDef& paint, aero::motion::ConstSpan<aero::motion::MotionEvaluatedNodePose> poses,
    std::vector<MotionSubpath>& trimmed, std::vector<MotionSubpath>& scratch) {
    const auto* current = &source;
    trimmed.clear();
    for (const auto& t : doc.paintTrims.subspan(paint.trimsRange.offset, paint.trimsRange.count)) {
        const auto* pose = t.sourceObjectId < poses.size() ? &poses[t.sourceObjectId] : nullptr;
        const float start = pose && pose->hasTrimStartOverride ? pose->trimStart : t.start;
        const float end = pose && pose->hasTrimEndOverride ? pose->trimEnd : t.end;
        const float offset = pose && pose->hasTrimOffsetOverride ? pose->trimOffset : t.offset;
        if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(offset) ||
            std::fabs(end - start) <= 1e-4f) {
            trimmed.clear();
            return trimmed;
        }
        if (std::fabs(end - start) >= 1.0f - 1e-4f) continue;
        TrimMotionSubpaths(*current, start, end, offset, t.mode, scratch);
        trimmed.swap(scratch);
        current = &trimmed;
        if (trimmed.empty()) break;
    }
    return *current;
}
