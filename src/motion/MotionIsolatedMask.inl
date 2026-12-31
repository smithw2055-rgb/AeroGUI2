struct MotionIsoColor { float r=0,g=0,b=0,a=0; };
struct MotionIsoLayer {
    std::vector<MotionSubpath> paths;
    const aero::motion::MotionPaintDef* paint=nullptr;
    aero::Point start{},end{};
    float opacity=1;
    std::uint32_t argb=0;
};
MotionIsoColor MotionIsoUnpack(std::uint32_t c,float opacity) {
    const auto v=[&](unsigned s){return float((c>>s)&255u)/255.f;};
    const float a=v(24)*opacity;
    return {a*v(16),a*v(8),a*v(0),a};
}
MotionIsoColor MotionIsoSample(const aero::motion::MotionDocumentView& doc,
    const std::vector<MotionIsoLayer>& layers,aero::Point p) {
    using namespace aero::motion;
    MotionIsoColor result{};
    for(const auto& l:layers) {
        int winding=0;
        for(const auto& path:l.paths) for(std::size_t i=0;i<path.pts.size();++i) {
            const auto a=path.pts[i],b=path.pts[(i+1u)%path.pts.size()];
            const float side=(b.x-a.x)*(p.y-a.y)-(b.y-a.y)*(p.x-a.x);
            if(a.y<=p.y && b.y>p.y && side>0) ++winding;
            if(a.y>p.y && b.y<=p.y && side<0) --winding;
        }
        if(l.paint->evenOdd ? winding%2==0 : winding==0) continue;
        auto out=MotionIsoUnpack(l.argb,l.opacity);
        if(l.paint->style!=MotionPaintStyle::Solid) {
            const auto stops=doc.paintStops.subspan(l.paint->stopsRange.offset,l.paint->stopsRange.count);
            if(stops.empty()) continue;
            const float dx=l.end.x-l.start.x,dy=l.end.y-l.start.y;
            const float n=dx*dx+dy*dy;
            const float t=std::clamp(l.paint->style==MotionPaintStyle::RadialGradient?
                std::hypot(p.x-l.start.x,p.y-l.start.y)/std::max(.001f,std::sqrt(n)):
                ((p.x-l.start.x)*dx+(p.y-l.start.y)*dy)/std::max(1e-6f,n),0.f,1.f);
            const auto* a=&stops[0]; const auto* b=a;
            for(const auto& stop:stops){b=&stop; if(t<=stop.position) break; a=b;}
            const float u=std::clamp((t-a->position)/std::max(1e-6f,b->position-a->position),0.f,1.f);
            const auto x=MotionIsoUnpack(a->argb,l.opacity),y=MotionIsoUnpack(b->argb,l.opacity);
            out={x.r+(y.r-x.r)*u,x.g+(y.g-x.g)*u,x.b+(y.b-x.b)*u,x.a+(y.a-x.a)*u};
        }
        const float inv=1-out.a;
        result={out.r+result.r*inv,out.g+result.g*inv,out.b+result.b*inv,out.a+result.a*inv};
    }
    return result;
}
float MotionIsoMask(const MotionIsoColor& c,bool luminance) {
    return luminance?.2126f*c.r+.7152f*c.g+.0722f*c.b:c.a;
}

struct MotionIsoScene {
    struct Ref {
        std::unique_ptr<MotionIsoScene> scene;
        bool luminance=false;
        bool geometric=false;
    };
    std::vector<MotionIsoLayer> layers;
    std::vector<MotionIsoScene> children;
    std::vector<Ref> masks;
    std::vector<MotionSubpath> geometric;
    bool evenOdd=false;
    float opacity=1.0f;
};

MotionIsoColor MotionIsoOver(MotionIsoColor src,MotionIsoColor dst) {
    const float inv=1.f-src.a;
    return {src.r+dst.r*inv,src.g+dst.g*inv,src.b+dst.b*inv,src.a+dst.a*inv};
}

bool MotionIsoGeometryContains(const MotionIsoScene& scene,aero::Point p) {
    int winding=0;
    for(const auto& path:scene.geometric) for(std::size_t i=0;i<path.pts.size();++i) {
        const auto a=path.pts[i],b=path.pts[(i+1u)%path.pts.size()];
        const float side=(b.x-a.x)*(p.y-a.y)-(b.y-a.y)*(p.x-a.x);
        if(a.y<=p.y&&b.y>p.y&&side>0) ++winding;
        if(a.y>p.y&&b.y<=p.y&&side<0) --winding;
    }
    return scene.evenOdd?winding%2!=0:winding!=0;
}

MotionIsoColor SampleMotionIsoScene(const aero::motion::MotionDocumentView& doc,const MotionIsoScene& scene,aero::Point p) {
    float alpha=scene.opacity;
    for(const auto& ref:scene.masks) {
        alpha*=ref.geometric ? (MotionIsoGeometryContains(*ref.scene,p)?1.f:0.f) :
            MotionIsoMask(SampleMotionIsoScene(doc,*ref.scene,p),ref.luminance);
        if(alpha<=.001f) return {};
    }
    auto color=MotionIsoSample(doc,scene.layers,p);
    for(const auto& child:scene.children) color=MotionIsoOver(SampleMotionIsoScene(doc,child,p),color);
    return {color.r*alpha,color.g*alpha,color.b*alpha,color.a*alpha};
}

template<class Local,class Contours,class Matrix,class Opacity,class Append>
bool BuildMotionIsoScene(const aero::motion::MotionDocumentView& doc,
    aero::motion::ConstSpan<aero::motion::MotionNodeDef> nodes,std::uint32_t index,float parentOpacity,
    Local&& local,Contours&& contours,Matrix&& matrix,Opacity&& opacity,Append&& append,
    std::vector<std::uint32_t>& path,std::uint32_t& budget,MotionIsoScene& scene) {
    using namespace aero::motion;
    (void)matrix;
    if(index>=nodes.size() || path.size()>=8u || !budget ||
        std::find(path.begin(),path.end(),index)!=path.end()) return false;
    --budget;
    path.push_back(index);
    const auto finish=[&](bool ok){path.pop_back();return ok;};
    const auto& n=nodes[index];
    const float cumulative=opacity(index);
    scene.opacity=std::clamp(cumulative/std::max(1e-6f,parentOpacity),0.f,1.f);
    if(scene.opacity<=.001f) return finish(true);
    for(const auto& mask:doc.clipRefs.subspan(n.clipsRange.offset,n.clipsRange.count)) {
        if(!mask.enabled) continue;
        const auto src=local(mask.sourceNodeIdx);
        if(src>=nodes.size()) continue;
        if(scene.masks.size()>=4u || !budget) return finish(false);
        MotionIsoScene::Ref ref{};
        ref.scene=std::make_unique<MotionIsoScene>();
        ref.geometric=mask.maskMode==MotionMaskMode::Geometric;
        ref.luminance=mask.maskMode==MotionMaskMode::Luminance;
        if(ref.geometric) {
            --budget;
            ref.scene->evenOdd=mask.evenOdd!=0u;
            contours(src,true,ref.scene->geometric);
        } else if((mask.maskMode!=MotionMaskMode::Alpha && mask.maskMode!=MotionMaskMode::Luminance) ||
            !BuildMotionIsoScene(doc,nodes,src,1.f,local,contours,matrix,opacity,append,path,budget,*ref.scene)) return finish(false);
        scene.masks.push_back(std::move(ref));
    }
    if(n.kind==MotionNodeKind::Shape) return finish(append(index,1.f,scene.layers));
    if(n.kind!=MotionNodeKind::Group) return finish(false);
    for(const auto raw:doc.u32Indices.subspan(n.childrenRange.offset,n.childrenRange.count)) {
        scene.children.emplace_back();
        if(!BuildMotionIsoScene(doc,nodes,local(raw),cumulative,local,contours,matrix,opacity,append,path,budget,scene.children.back()))
            return finish(false);
    }
    return finish(true);
}

template<class Add>
bool VisitMotionIsoEdges(const MotionIsoScene& scene,Add&& add) {
    for(const auto& layer:scene.layers) for(const auto& p:layer.paths) if(!add(p.pts.size())) return false;
    for(const auto& p:scene.geometric) if(!add(p.pts.size())) return false;
    for(const auto& child:scene.children) if(!VisitMotionIsoEdges(child,add)) return false;
    for(const auto& ref:scene.masks) if(!VisitMotionIsoEdges(*ref.scene,add)) return false;
    return true;
}
