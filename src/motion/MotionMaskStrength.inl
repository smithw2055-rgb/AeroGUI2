// Painted masks are a compound Shape filled with a common rule. A single
// gradient may be evaluated spatially; multiple solid layers use source-over.
struct MotionMaskStrength {
    float opacity = 0.0f;
    bool evenOdd = false;
    const aero::motion::MotionPaintDef* gradient = nullptr;
    bool luminance = false;
    float constant = 0, alphaScale = 0, colorScale = 1;
};

float MotionMaskColorAlpha(std::uint32_t argb,bool luminance) {
    const auto byte=[&](unsigned shift) { return static_cast<float>((argb>>shift)&255u)/255.0f; };
    return byte(24u)*(luminance?0.2126f*byte(16u)+0.7152f*byte(8u)+0.0722f*byte(0u):1.0f);
}

MotionMaskStrength ResolveMotionMaskStrength(const aero::motion::MotionDocumentView& doc,
    const aero::motion::MotionClipRefDef& ref, const aero::motion::MotionNodeDef& source,
    const aero::motion::MotionEvaluatedNodePose* pose, float sourceOpacity) {
    using namespace aero::motion;
    if (ref.maskMode==MotionMaskMode::Geometric) return {1.0f,ref.evenOdd!=0u,nullptr,false};
    if ((ref.maskMode!=MotionMaskMode::Alpha && ref.maskMode!=MotionMaskMode::Luminance) ||
        source.kind!=MotionNodeKind::Shape || source.pathsRange.count==0u || source.childrenRange.count!=0u ||
        source.clipsRange.count!=0u || !std::isfinite(sourceOpacity)) return {};
    const bool luminance=ref.maskMode==MotionMaskMode::Luminance;
    bool filled=false,evenOdd=false;
    float composite=0.0f;
    const MotionPaintDef* gradient=nullptr;
    float alphaScale=0.0f,colorScale=1.0f;
    for (const auto& paint : doc.paints.subspan(source.paintsRange.offset,source.paintsRange.count)) {
        if (!paint.enabled || paint.style==MotionPaintStyle::None) continue;
        if (paint.isStroke || paint.blendMode || !std::isfinite(paint.opacity) ||
            (filled && evenOdd!=(paint.evenOdd!=0u))) return {};
        const auto op=std::clamp(paint.opacity,0.0f,1.0f);
        if (paint.style==MotionPaintStyle::Solid) {
            const auto argb=pose && pose->hasFillColorOverride ? pose->fillColorOverride : paint.solidArgb;
            const auto alpha=MotionMaskColorAlpha(argb,false)*op;
            composite=MotionMaskColorAlpha(argb,luminance)*op+composite*(1.0f-alpha);
            alphaScale*=1.0f-alpha; colorScale*=1.0f-alpha;
        } else if (!gradient && (paint.style==MotionPaintStyle::LinearGradient || paint.style==MotionPaintStyle::RadialGradient)) {
            const auto stops=doc.paintStops.subspan(paint.stopsRange.offset,paint.stopsRange.count);
            if (stops.empty() || !std::isfinite(paint.gradX0) || !std::isfinite(paint.gradY0) ||
                !std::isfinite(paint.gradX1) || !std::isfinite(paint.gradY1)) return {};
            gradient=&paint;
            alphaScale=-composite*op;
            colorScale=op;
        } else {
            return {};
        }
        filled=true;
        evenOdd=paint.evenOdd!=0u;
    }
    const float opacity=std::clamp(sourceOpacity,0.0f,1.0f);
    return gradient ? MotionMaskStrength{opacity,evenOdd,gradient,luminance,composite,alphaScale,colorScale}
        : MotionMaskStrength{opacity*composite,evenOdd,nullptr,luminance};
}

float MotionMaskGradientStopAlpha(const MotionMaskStrength& m,std::uint32_t color) {
    return std::clamp(m.constant+m.alphaScale*MotionMaskColorAlpha(color,false)+
        m.colorScale*MotionMaskColorAlpha(color,m.luminance),0.0f,1.0f);
}

[[maybe_unused]] float SampleMotionMaskGradient(const aero::motion::MotionDocumentView& doc,
    const MotionMaskStrength& m,aero::Point p,aero::Point start,aero::Point end) {
    using namespace aero::motion;
    if (!m.gradient) return m.opacity;
    const auto& g=*m.gradient;
    const float dx=end.x-start.x,dy=end.y-start.y;
    const float norm=dx*dx+dy*dy;
    const float t=std::clamp(g.style==MotionPaintStyle::RadialGradient ?
        std::hypot(p.x-start.x,p.y-start.y)/std::max(.001f,std::sqrt(norm)) :
        ((p.x-start.x)*dx+(p.y-start.y)*dy)/std::max(1e-6f,norm),0.0f,1.0f);
    const auto stops=doc.paintStops.subspan(g.stopsRange.offset,g.stopsRange.count);
    for (std::size_t i=1u;i<stops.size();++i) {
        if (t>stops[i].position) continue;
        const auto& a=stops[i-1u]; const auto& b=stops[i];
        const float u=std::clamp((t-a.position)/std::max(1e-6f,b.position-a.position),0.0f,1.0f);
        const float lo=MotionMaskGradientStopAlpha(m,a.argb),hi=MotionMaskGradientStopAlpha(m,b.argb);
        return m.opacity*(lo+(hi-lo)*u);
    }
    return stops.empty()?0.0f:m.opacity*MotionMaskGradientStopAlpha(m,stops[stops.size()-1u].argb);
}
