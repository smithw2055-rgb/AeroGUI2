// Append consistently wound stroke triangles. On the stencil path they form
// the union of the segment bodies, joins and caps, so semitransparent paints
// are composited once, even where the stroke crosses or doubles back.
void BuildMotionStrokeTriangles(
    const std::vector<MotionSubpath>& paths,
    float halfWidth,
    std::uint32_t cap,
    std::uint32_t join,
    float pixelScale,
    std::vector<Point>& out) {
    out.clear();
    if (!std::isfinite(halfWidth) || halfWidth <= 1e-4f) return;
    enum : std::uint32_t { kRoundCap = 1u, kSquareCap = 2u, kMiterJoin = 0u, kRoundJoin = 1u };
    constexpr float kMiterLimit = 4.0f;
    constexpr float kEpsilon = 1e-5f;
    const auto add = [](Point a, Point b) { return Point{a.x + b.x, a.y + b.y}; };
    const auto delta = [](Point a, Point b) { return Point{a.x - b.x, a.y - b.y}; };
    const auto mul = [](Point p, float w) { return Point{p.x * w, p.y * w}; };
    const auto dot = [](Point a, Point b) { return a.x * b.x + a.y * b.y; };
    const auto cross = [](Point a, Point b) { return a.x * b.y - a.y * b.x; };
    const auto normal = [](Point p) { return Point{-p.y, p.x}; };

    auto triangle = [&](Point a, Point b, Point c) {
        const float area = cross(delta(b, a), delta(c, a));
        if (!std::isfinite(area) || std::fabs(area) <= 1e-8f) return;
        if (area < 0.0f) std::swap(b, c);
        out.push_back(a);
        out.push_back(b);
        out.push_back(c);
    };
    auto arc = [&](Point center, Point start, float sweep, Point end) {
        // Limit the sagitta in screen pixels and pin both arc endpoints to
        // exactly the segment offsets (including at tiny or near-180° turns).
        const float radiusPx = std::max(0.01f, halfWidth * pixelScale);
        const float step = std::clamp(2.0f * std::acos(std::clamp(1.0f - 0.25f / radiusPx, -1.0f, 1.0f)), 0.08f, kPi * 0.25f);
        const int segments = std::clamp(static_cast<int>(std::ceil(std::fabs(sweep) / step)), 1, 64);
        const float startAngle = std::atan2(start.y - center.y, start.x - center.x);
        Point prev = start;
        for (int i = 1; i <= segments; ++i) {
            const float angle = startAngle + sweep * (static_cast<float>(i) / static_cast<float>(segments));
            const Point next = i == segments ? end : Point{center.x + std::cos(angle) * halfWidth, center.y + std::sin(angle) * halfWidth};
            triangle(center, prev, next);
            prev = next;
        }
    };

    thread_local std::vector<Point> points;
    thread_local std::vector<Point> directions;
    for (const MotionSubpath& sp : paths) {
        points.clear();
        for (const Point& p : sp.pts) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) continue;
            const Point sep = points.empty() ? Point{1.0f, 0.0f} : delta(p, points.back());
            if (dot(sep, sep) > kEpsilon * kEpsilon) points.push_back(p);
        }
        if (sp.closed && points.size() > 2u) {
            const Point sep = delta(points.front(), points.back());
            if (dot(sep, sep) <= kEpsilon * kEpsilon) points.pop_back();
        }
        const std::size_t n = points.size();
        if (n < 2u) continue;
        const bool closed = sp.closed && n > 2u;
        const std::size_t segmentCount = closed ? n : n - 1u;
        directions.resize(segmentCount);
        for (std::size_t i = 0u; i < segmentCount; ++i) {
            Point a = points[i];
            Point b = points[(i + 1u) % n];
            const Point span = delta(b, a);
            const Point direction = mul(span, 1.0f / std::max(kEpsilon, std::hypot(span.x, span.y)));
            directions[i] = direction;
            if (!closed && cap == kSquareCap) {
                if (i == 0u) a = add(a, mul(direction, -halfWidth));
                if (i == segmentCount - 1u) b = add(b, mul(direction, halfWidth));
            }
            const Point offset = mul(normal(direction), halfWidth);
            const Point aLeft = add(a, offset);
            const Point aRight = delta(a, offset);
            const Point bLeft = add(b, offset);
            const Point bRight = delta(b, offset);
            triangle(aLeft, bLeft, bRight);
            triangle(aLeft, bRight, aRight);
        }

        const std::size_t firstJoin = closed ? 0u : 1u;
        const std::size_t afterJoin = closed ? n : n - 1u;
        for (std::size_t i = firstJoin; i < afterJoin; ++i) {
            const Point p = points[i];
            const Point d0 = directions[(i + segmentCount - 1u) % segmentCount];
            const Point d1 = directions[i % segmentCount];
            const float turn = cross(d0, d1);
            const float cosine = std::clamp(dot(d0, d1), -1.0f, 1.0f);
            if (std::fabs(turn) < kEpsilon) {
                if (cosine < 0.0f && join == kRoundJoin) {
                    const Point offset = mul(normal(d0), halfWidth);
                    arc(p, add(p, offset), -kPi, delta(p, offset));
                }
                continue;
            }
            const float outerSign = (turn > 0.0f) ? -1.0f : 1.0f;
            const Point n0 = mul(normal(d0), outerSign);
            const Point n1 = mul(normal(d1), outerSign);
            const Point outer0 = add(p, mul(n0, halfWidth));
            const Point outer1 = add(p, mul(n1, halfWidth));
            if (join == kRoundJoin) {
                arc(p, outer0, std::atan2(turn, cosine), outer1);
                continue;
            }
            if (join == kMiterJoin && 1.0f + cosine > kEpsilon) {
                const Point offset = mul(add(n0, n1), halfWidth / (1.0f + cosine));
                const float maxLen = kMiterLimit * halfWidth;
                if (dot(offset, offset) <= maxLen * maxLen) {
                    const Point tip = add(p, offset);
                    triangle(p, outer0, tip);
                    triangle(p, tip, outer1);
                    continue;
                }
            }
            triangle(p, outer0, outer1); // Bevel, or a miter past its limit.
        }
        if (!closed && cap == kRoundCap) {
            const Point sOffset = mul(normal(directions.front()), halfWidth);
            const Point eOffset = mul(normal(directions.back()), halfWidth);
            arc(points.front(), delta(points.front(), sOffset), -kPi, add(points.front(), sOffset));
            arc(points.back(), add(points.back(), eOffset), -kPi, delta(points.back(), eOffset));
        }
    }
}
