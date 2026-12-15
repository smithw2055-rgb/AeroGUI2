// Bounded, pixel-snapped coverage tiles for MotionView. Paint and opacity are
// resolved at draw time so the same alpha geometry works for every paint.
struct MotionCoverageGrid {
    float left=0.f, top=0.f;
    int width=0, height=0;
    Rect destination{};
};

[[nodiscard]] bool MakeMotionCoverageGrid(const Rect& bounds, const Matrix2D& world,
    int maxSide, int maxPixels, MotionCoverageGrid& g) {
    if (!(world.m00 > 0.f && world.m11 > 0.f) ||
        std::fabs(world.m01) > 1e-5f || std::fabs(world.m10) > 1e-5f) return false;
    const float ax = bounds.x * world.m00 + world.tx;
    const float ay = bounds.y * world.m11 + world.ty;
    const float bx = (bounds.x + bounds.width) * world.m00 + world.tx;
    const float by = (bounds.y + bounds.height) * world.m11 + world.ty;
    if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(bx) || !std::isfinite(by) ||
        std::max({std::fabs(ax),std::fabs(ay),std::fabs(bx),std::fabs(by)}) > 32768.f ||
        bx <= ax || by <= ay) return false;
    g.left=std::floor(ax)-1.f;
    g.top=std::floor(ay)-1.f;
    g.width=static_cast<int>(std::ceil(bx)+1.f-g.left);
    g.height=static_cast<int>(std::ceil(by)+1.f-g.top);
    if (g.width>maxSide || g.height>maxSide || g.width*g.height>maxPixels) return false;
    g.destination={(g.left-world.tx)/world.m00,(g.top-world.ty)/world.m11,
                   g.width/world.m00,g.height/world.m11};
    return true;
}

[[nodiscard]] bool ProjectMotionCoveragePoint(Point p, const MotionCoverageGrid& grid,
    const Matrix2D& world, std::uint64_t& hash, Point& out) {
    const float x=p.x*world.m00+world.tx-grid.left;
    const float y=p.y*world.m11+world.ty-grid.top;
    constexpr float quant=256.f;
    if (!std::isfinite(x) || !std::isfinite(y) || x < -1.f || y < -1.f ||
        x > grid.width+1.f || y > grid.height+1.f) return false;
    const int qx=static_cast<int>(std::lround(x*quant));
    const int qy=static_cast<int>(std::lround(y*quant));
    MotionHashMix64(hash,static_cast<std::uint32_t>(qx));
    MotionHashMix64(hash,static_cast<std::uint32_t>(qy));
    out={qx/quant,qy/quant};
    return true;
}

struct MotionCoverageEdge { Point a,b; int delta; };

// Integrate span overlap horizontally rather than counting a few binary taps.
// Vertically use subrows; only intersecting edges participate in each subrow.
// Both fills and the union of stroke triangles composite the paint just once.
[[nodiscard]] bool RasterizeMotionCoverage(
    const MotionCoverageGrid& grid, std::vector<MotionCoverageEdge>& edges,
    bool evenOdd, std::uint64_t key, UIResourceStore& store, RasterizedPathMaskEntry& image) {
    struct Cross { float x; int delta; };
    constexpr int subrows=8;
    constexpr float weight=1.f/subrows;
    if (edges.empty()) return false;
    std::sort(edges.begin(),edges.end(),[](const auto& a,const auto& b){return a.a.y<b.a.y;});
    thread_local std::vector<std::size_t> active;
    thread_local std::vector<Cross> crossings;
    thread_local std::vector<float> row;
    active.clear();
    row.resize(static_cast<std::size_t>(grid.width)+1u);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(grid.width)*grid.height);
    std::size_t next=0u;
    std::size_t work=0u;
    for (int y=0;y<grid.height;++y) {
        std::fill(row.begin(),row.end(),0.f);
        for (int sample=0;sample<subrows;++sample) {
            const float sy=y+(sample+.5f)*weight;
            active.erase(std::remove_if(active.begin(),active.end(),[&](std::size_t i){
                return edges[i].b.y<=sy;
            }),active.end());
            while (next<edges.size() && edges[next].a.y<=sy) {
                if (sy<edges[next].b.y) active.push_back(next);
                ++next;
            }
            work+=active.size();
            if (work>512u*1024u) return false;
            crossings.clear();
            for (const auto i:active) {
                const auto& e=edges[i];
                const float x=e.a.x+(sy-e.a.y)*(e.b.x-e.a.x)/(e.b.y-e.a.y);
                crossings.push_back({x,e.delta});
            }
            std::sort(crossings.begin(),crossings.end(),[](const auto& a,const auto& b){return a.x<b.x;});
            int winding=0;
            float start=0.f;
            for (const auto& crossing:crossings) {
                const bool wasInside=evenOdd ? winding%2!=0 : winding!=0;
                winding+=crossing.delta;
                const bool inside=evenOdd ? winding%2!=0 : winding!=0;
                if (wasInside==inside) continue;
                if (inside) {
                    start=std::clamp(crossing.x,0.f,static_cast<float>(grid.width));
                    continue;
                }
                const float end=std::clamp(crossing.x,0.f,static_cast<float>(grid.width));
                if (start>=end) continue;
                const int first=static_cast<int>(start), last=static_cast<int>(end);
                const float a=weight*(1.f-(start-first)), b=weight*(end-last);
                if (first==last) {
                    const float part=weight*(end-start);
                    row[first]+=part;
                    row[first+1]-=part;
                } else {
                    // Difference row: O(1) even if the interior span is wide.
                    row[first]+=a;
                    row[first+1]+=weight-a;
                    row[last]+=b-weight;
                    if (last<grid.width) row[last+1]-=b;
                }
            }
        }
        float coverage=0.f;
        for (int x=0;x<grid.width;++x) {
            coverage+=row[x];
            pixels[static_cast<std::size_t>(y)*grid.width+x]=static_cast<std::uint8_t>(
                std::lround(std::clamp(coverage,0.f,1.f)*255.f));
        }
    }
    return store.StoreCachedAlpha8PathMask(
        key,static_cast<std::uint32_t>(grid.width),static_cast<std::uint32_t>(grid.height),
        0.f,0.f,1.f,1.f,std::move(pixels),image);
}

void AddMotionCoverageEdge(Point a, Point b, std::vector<MotionCoverageEdge>& edges) {
    if (a.y<b.y) edges.push_back({a,b,1});
    else if (b.y<a.y) edges.push_back({b,a,-1});
}

[[nodiscard]] bool BuildMotionStrokeCoverage(
    const std::vector<Point>& triangles, const Rect& bounds, const Matrix2D& world,
    UIResourceStore& store, Rect& destination, RasterizedPathMaskEntry& image) {
    MotionCoverageGrid grid{};
    if (triangles.empty() || triangles.size()>3072u ||
        !MakeMotionCoverageGrid(bounds,world,640,196608,grid)) return false;
    destination=grid.destination;
    // Relative coordinates retain subpixel placement but reuse integer translations.
    std::uint64_t hash=0x4d4f545354524f4bULL;
    MotionHashMix64(hash,static_cast<std::uint32_t>(grid.width));
    MotionHashMix64(hash,static_cast<std::uint32_t>(grid.height));
    thread_local std::vector<MotionCoverageEdge> edges;
    edges.clear();
    for (std::size_t i=0;i+2<triangles.size();i+=3) {
        Point a{},b{},c{};
        if (!ProjectMotionCoveragePoint(triangles[i],grid,world,hash,a) ||
            !ProjectMotionCoveragePoint(triangles[i+1],grid,world,hash,b) ||
            !ProjectMotionCoveragePoint(triangles[i+2],grid,world,hash,c)) return false;
        const float area=(b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
        if (std::fabs(area)<1e-6f) continue;
        if (area<0.f) std::swap(b,c); // Positive winding makes overlaps a union.
        AddMotionCoverageEdge(a,b,edges);
        AddMotionCoverageEdge(b,c,edges);
        AddMotionCoverageEdge(c,a,edges);
    }
    if (store.LookupCachedPathMask(hash,image)) return true;
    return RasterizeMotionCoverage(grid,edges,false,hash,store,image);
}

// Scan the actual contour edges with the same even-odd/nonzero rule as stencil fill.
[[nodiscard]] bool BuildMotionFillCoverage(
    const std::vector<MotionSubpath>& contours, const Rect& bounds, const Matrix2D& world,
    bool evenOdd, UIResourceStore& store, Rect& destination, RasterizedPathMaskEntry& image) {
    MotionCoverageGrid grid{};
    if (!MakeMotionCoverageGrid(bounds,world,640,196608,grid) || contours.size()>32u) return false;
    destination=grid.destination;
    std::uint64_t hash=0x4d4f54494f4e4632ULL;
    MotionHashMix64(hash,static_cast<std::uint32_t>(grid.width));
    MotionHashMix64(hash,static_cast<std::uint32_t>(grid.height));
    MotionHashMix64(hash,evenOdd ? 1u : 0u);
    thread_local std::vector<MotionCoverageEdge> edges;
    edges.clear();
    std::size_t points=0u;
    for (const auto& contour:contours) {
        const auto size=contour.pts.size();
        if (size<3u) continue;
        if (size>1024u-points) return false;
        points+=size;
        MotionHashMix64(hash,size);
        Point first{},last{};
        if (!ProjectMotionCoveragePoint(contour.pts[0],grid,world,hash,first)) return false;
        last=first;
        for (std::size_t i=1;i<size;++i) {
            Point q{};
            if (!ProjectMotionCoveragePoint(contour.pts[i],grid,world,hash,q)) return false;
            AddMotionCoverageEdge(last,q,edges);
            last=q;
        }
        AddMotionCoverageEdge(last,first,edges);
    }
    if (store.LookupCachedPathMask(hash,image)) return true;
    return RasterizeMotionCoverage(grid,edges,evenOdd,hash,store,image);
}
