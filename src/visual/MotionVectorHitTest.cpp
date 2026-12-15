#include "aero/visual/MotionVectorHitTest.hpp"
#include "aero/motion/MotionTextLayout.hpp"
#include "aero/motion/MotionVertexAnimation.hpp"
#include "aero/visual/VisualTree.hpp"

#include <algorithm>
#include <cmath>

namespace aero::motion {

namespace {

using aero::Matrix2D;
using aero::Point;
using namespace aero::motion;

struct MotionSubpath {
    std::vector<Point> pts;
    bool closed = false;
};
constexpr float kPi=3.14159265358979323846f;
#include "MotionStrokeTessellation.inl"
#include "MotionPathTrim.inl"
#include "MotionMaskStrength.inl"
#include "MotionIsolatedMask.inl"
using VectorContour=MotionSubpath;

Matrix2D VectorPickMatrix(const MotionMat2D& m) {
    return {m.m00,m.m01,m.m10,m.m11,m.tx,m.ty};
}

float VectorPickSegmentDistance(Point p, Point a, Point b) {
    const float dx = b.x-a.x, dy = b.y-a.y;
    const float len = dx*dx+dy*dy;
    const float t = len > 1e-7f ? std::clamp(((p.x-a.x)*dx+(p.y-a.y)*dy)/len,0.0f,1.0f) : 0.0f;
    return std::hypot(p.x-a.x-dx*t,p.y-a.y-dy*t);
}

Point VectorMidpoint(Point a, Point b) {
    return {(a.x+b.x)*0.5f,(a.y+b.y)*0.5f};
}

void FlattenVectorPickCubic(Point a, Point b, Point c, Point d, int depth, std::vector<Point>& points) {
    if (depth >= 8 || (VectorPickSegmentDistance(b,a,d)<0.4f && VectorPickSegmentDistance(c,a,d)<0.4f)) {
        points.push_back(d);
        return;
    }
    const auto ab=VectorMidpoint(a,b), bc=VectorMidpoint(b,c), cd=VectorMidpoint(c,d);
    const auto abc=VectorMidpoint(ab,bc), bcd=VectorMidpoint(bc,cd), mid=VectorMidpoint(abc,bcd);
    FlattenVectorPickCubic(a,ab,abc,mid,depth+1,points);
    FlattenVectorPickCubic(mid,bcd,cd,d,depth+1,points);
}

// Geometry-only counterpart to render picking: no synchronous pixel readback,
// so hidden or alpha-zero shapes cannot steal a click from visible artwork.
struct MotionVectorPickScene {
    const MotionDocumentView& doc;
    ConstSpan<MotionNodeDef> nodes;
    ConstSpan<MotionMat2D> world;
    ConstSpan<MotionEvaluatedNodePose> poses;
    std::uint32_t base=0u;
    aero::FontAtlas* fontAtlas=nullptr;
    MotionTextOwnerIndex textOwners{doc.texts};

    bool TextPathPolyline(const MotionTextPathDef& item,std::vector<std::array<float,2>>& points) const {
        points.clear();
        const auto owner=Local(item.ownerNodeIdx), guide=Local(item.pathNodeIdx);
        if (owner>=nodes.size() || guide>=nodes.size()) return false;
        const auto paths=doc.paths.subspan(nodes[guide].pathsRange.offset,nodes[guide].pathsRange.count);
        if (item.pathIndex>=paths.size()) return false;
        Matrix2D inverse{};
        if (!VectorPickMatrix(world[owner]).TryInvert(inverse)) return false;
        bool skinned=false;
        const auto outline=Outline(guide,paths[item.pathIndex],item.pathIndex,skinned);
        for (const auto p:outline.pts) {
            const auto local=inverse.TransformPoint(p);
            if (!std::isfinite(local.x) || !std::isfinite(local.y)) { points.clear(); return false; }
            if (points.empty() || points.back()[0]!=local.x || points.back()[1]!=local.y)
                points.push_back({local.x,local.y});
        }
        if (outline.closed && points.size()>1u && points.front()!=points.back()) points.push_back(points.front());
        return points.size()>1u;
    }


    template <class Visitor>
    bool VisitTextBoxes(std::uint32_t idx,Visitor&& visitor) const {
        if (Opacity(idx)<=0.001f) return false;
        const auto* pose=idx<poses.size() ? &poses[idx] : nullptr;
        const auto rows=textOwners.Find(base+idx);
        if (rows.begin()==rows.end()) return false;
        const auto& primary=**rows.begin();
        const bool overrideColor=pose && pose->hasFillColorOverride;
        auto shaped=ShapeMotionText(fontAtlas ? *fontAtlas : FontAtlas::Instance(),doc,rows);
        if (const auto* path=FindMotionTextPath(doc,base+idx)) {
            std::vector<std::array<float,2>> guide;
            if (!TextPathPolyline(*path,guide)) return false;
            for (const auto& p:PlaceMotionPathGlyphs(shaped.layout,guide,*path,primary.anchor)) {
                const auto& glyph=shaped.layout.glyphs[p.index];
                const auto color=overrideColor ? pose->fillColorOverride :
                    (glyph.hasCustomRgba ? glyph.customRgba : primary.argb);
                if ((color>>24u)==0u || glyph.x1<=glyph.x0 || glyph.y1<=glyph.y0) continue;
                const auto corner=[&](float gx,float gy) {
                    const auto x=gx-p.pivot,y=gy-p.basis;
                    return Point{p.x+p.c*x-p.s*y,p.y+p.s*x+p.c*y};
                };
                const auto a=corner(glyph.x0,glyph.y0),b=corner(glyph.x1,glyph.y0);
                const auto c=corner(glyph.x0,glyph.y1),d=corner(glyph.x1,glyph.y1);
                if (visitor(std::min({a.x,b.x,c.x,d.x}),std::min({a.y,b.y,c.y,d.y}),
                    std::max({a.x,b.x,c.x,d.x}),std::max({a.y,b.y,c.y,d.y}))) return true;
            }
            return false;
        }
        for (const auto& glyph:shaped.layout.glyphs) {
            const auto color=overrideColor ? pose->fillColorOverride :
                (glyph.hasCustomRgba ? glyph.customRgba : primary.argb);
            if ((color>>24u)==0u || glyph.isWhitespace || glyph.x1<=glyph.x0 || glyph.y1<=glyph.y0) continue;
            if (visitor(glyph.x0+shaped.x,glyph.y0+shaped.y,glyph.x1+shaped.x,glyph.y1+shaped.y))
                return true;
        }
        return false;
    }

    bool HitText(std::uint32_t idx,Point point,float tolerance) const {
        auto text=textOwners.Find(base+idx);
        if (text.begin()==text.end()) return false;
        Matrix2D inverse{};
        if (!VectorPickMatrix(world[idx]).TryInvert(inverse)) return false;
        const auto p=inverse.TransformPoint(point);
        const float xSlop=tolerance*std::hypot(inverse.m00,inverse.m01);
        const float ySlop=tolerance*std::hypot(inverse.m10,inverse.m11);
        return VisitTextBoxes(idx,[&](float x0,float y0,float x1,float y1) {
            return p.x>=x0-xSlop && p.x<=x1+xSlop && p.y>=y0-ySlop && p.y<=y1+ySlop;
        });
    }

    std::uint32_t Local(std::uint32_t raw) const {
        if (raw >= base && raw - base < nodes.size()) return raw-base;
        if (doc.artboards.size() == 1u && raw < nodes.size()) return raw;
        return kMotionInvalidIndex;
    }
    bool Visible(std::uint32_t idx) const {
        for (std::size_t guard=0u;idx<nodes.size() && guard<nodes.size();++guard) {
            const auto& n=nodes[idx];
            if (idx<poses.size() ? poses[idx].hidden : n.hidden!=0u) return false;
            const auto parent=Local(n.parentNodeIdx);
            if (parent==idx) break;
            idx=parent;
        }
        return true;
    }
    float Opacity(std::uint32_t idx) const {
        float a=1.0f;
        for (std::size_t guard=0u; idx<nodes.size() && guard<nodes.size(); ++guard) {
            const auto& n=nodes[idx];
            const auto* p=idx<poses.size() ? &poses[idx] : nullptr;
            if (p ? p->hidden : n.hidden!=0u) return 0.0f;
            a*=std::clamp(p ? p->opacity : n.opacity,0.0f,1.0f);
            if (a<=0.001f) return 0.0f;
            const auto parent=Local(n.parentNodeIdx);
            if (parent==idx) break;
            idx=parent;
        }
        return a;
    }

    VectorContour Outline(std::uint32_t idx, const MotionPathDef& path, std::uint32_t pathIndex, bool& skinned) const {
        VectorContour out{};
        const auto m=VectorPickMatrix(world[idx]);
        if (path.kind!=MotionPathKind::Points) {
            const auto* pose=idx<poses.size()?&poses[idx]:nullptr;
            const float w=pose && pose->hasWidthOverride?pose->width:path.width;
            const float h=pose && pose->hasHeightOverride?pose->height:path.height;
            const float x=-path.originX*w, y=-path.originY*h;
            if (std::fabs(w)<1e-5f || std::fabs(h)<1e-5f) return out;
            out.closed=true;
            if (path.kind==MotionPathKind::Ellipse) {
                for (int i=0; i<48; ++i) {
                    const float a=float(i)*6.283185307f/48.0f;
                    out.pts.push_back(m.TransformPoint({x+0.5f*w*(1.0f+std::cos(a)),y+0.5f*h*(1.0f+std::sin(a))}));
                }
            } else if (path.kind==MotionPathKind::Rectangle) {
                const float lim=0.5f*(std::min)(std::fabs(w),std::fabs(h));
                const float radii[]={path.radiusTR,path.radiusBR,path.radiusBL,path.radiusTL};
                const Point corners[]={{x+w,y},{x+w,y+h},{x,y+h},{x,y}};
                for (std::size_t i=0u;i<4u;++i) {
                    const float r=std::clamp(radii[i],0.0f,lim);
                    const float cx=corners[i].x+(i<2u ? -r : r);
                    const float cy=corners[i].y+((i==0u||i==3u) ? r : -r);
                    for (int j=0;j<=8;++j) {
                        const float a=(float(i)-1.0f+float(j)/8.0f)*1.570796327f;
                        out.pts.push_back(m.TransformPoint({cx+r*std::cos(a),cy+r*std::sin(a)}));
                    }
                }
            } else {
                // Matches the runtime primitive fallback for polygon/star assets.
                out.pts={m.TransformPoint({x+0.5f*w,y}),m.TransformPoint({x+w,y+h}),m.TransformPoint({x,y+h})};
            }
            return out;
        }

        const auto verts=doc.pathVertices.subspan(path.verticesRange.offset,path.verticesRange.count);
        if (verts.size()<2u) return out;
        out.closed=path.closed!=0u;
        const auto skin=doc.skinBones.subspan(path.skinBonesRange.offset,path.skinBonesRange.count);
        std::vector<Matrix2D> palette;
        if (skin.size()>1u && std::all_of(verts.begin(),verts.end(),[](const auto& v){ return (v.vertexFlags&8u)!=0u; })) {
            skinned=true;
            for (std::size_t i=0;i<skin.size();++i) {
                const auto bone=Local(skin[i].boneNodeIdx);
                palette.push_back(i==0u && skin[i].boneNodeIdx==kMotionInvalidIndex ? m :
                    Matrix2D::Multiply(VectorPickMatrix(world[bone<world.size()?bone:0u]),VectorPickMatrix(skin[i].invBindMulSkinBind)));
            }
        }
        const auto transform=[&](Point pt,std::uint32_t indices,std::uint32_t weights) {
            Point sum{};
            float total=0.0f;
            for (unsigned shift=0u;shift<32u;shift+=8u) {
                const auto k=(indices>>shift)&255u;
                const auto w=(weights>>shift)&255u;
                if (k>=palette.size() || w==0u) continue;
                const auto p=palette[k].TransformPoint(pt);
                sum.x+=float(w)*p.x;
                sum.y+=float(w)*p.y;
                total+=float(w);
            }
            return total>0.0f ? Point{sum.x/total,sum.y/total}:m.TransformPoint(pt);
        };
        const auto evaluatedVertex=[&](std::uint32_t pointIndex) {
            auto vertex=verts[pointIndex];
            if (idx<poses.size()) {
                for (const auto& delta:poses[idx].vertexDeltas) {
                    if (VertexAnimationPath(delta.address)==pathIndex &&
                        VertexAnimationPoint(delta.address)==pointIndex)
                        ApplyVertexAnimationDelta(vertex,delta);
                }
            }
            return vertex;
        };
        const auto position=[&](const MotionPathVertexDef& v) {
            return transform({v.x,v.y},v.boneIndicesPacked,v.boneWeightsPacked);
        };
        const auto handle=[&](const MotionPathVertexDef& v,bool in) {
            if ((v.vertexFlags&7u)==0u) return position(v);
            const auto weights=in?v.inBoneWeightsPacked:v.outBoneWeightsPacked;
            const auto indices=in?v.inBoneIndicesPacked:v.outBoneIndicesPacked;
            return transform({v.x+(in?v.inX:v.outX),v.y+(in?v.inY:v.outY)},
                weights!=0u?indices:v.boneIndicesPacked,weights!=0u?weights:v.boneWeightsPacked);
        };
        out.pts.push_back(position(evaluatedVertex(0u)));
        const auto segs=out.closed?verts.size():verts.size()-1u;
        for (std::size_t i=0u;i<segs;++i) {
            const auto a=evaluatedVertex(static_cast<std::uint32_t>(i));
            const auto b=evaluatedVertex(static_cast<std::uint32_t>((i+1u)%verts.size()));
            const auto end=position(b);
            if (((a.vertexFlags|b.vertexFlags)&7u)==0u) out.pts.push_back(end);
            else FlattenVectorPickCubic(out.pts.back(),handle(a,false),handle(b,true),end,0,out.pts);
        }
        return out;
    }

    std::vector<VectorContour> Contours(std::uint32_t root,bool& skinned,bool maskGeometry=false) const {
        std::vector<VectorContour> result;
        std::vector<std::uint32_t> owners{root};
        std::vector<bool> seen(nodes.size(),false);
        seen[root]=true;
        for (std::size_t i=0u;i<owners.size();++i) {
            const auto k=owners[i];
            // A mask contributes its geometry, not the opacity of its painted artwork.
            if (maskGeometry ? !Visible(k) : Opacity(k)<=0.001f) continue;
            const auto& n=nodes[k];
            const auto paths=doc.paths.subspan(n.pathsRange.offset,n.pathsRange.count);
            for (std::uint32_t pathIndex=0u;pathIndex<paths.size();++pathIndex) {
                const auto& path=paths[pathIndex];
                auto outline=Outline(k,path,pathIndex,skinned);
                if (outline.pts.size()>=2u) result.push_back(std::move(outline));
            }
            for (const auto raw:doc.u32Indices.subspan(n.childrenRange.offset,n.childrenRange.count)) {
                const auto ch=Local(raw);
                if (ch>=nodes.size()||seen[ch]) continue;
                const auto kind=nodes[ch].kind;
                if (kind==MotionNodeKind::ImageMesh || kind==MotionNodeKind::NestedArtboard ||
                    (!maskGeometry && kind==MotionNodeKind::Shape)) continue;
                seen[ch]=true;
                owners.push_back(ch);
            }
        }
        return result;
    }

    static int Winding(const std::vector<VectorContour>& contours,Point p) {
        int winding=0;
        for (const auto& c:contours) {
            // Fill implicitly closes an open contour; stroke testing below does not.
            for (std::size_t i=0u;i<c.pts.size();++i) {
                const auto a=c.pts[i], b=c.pts[(i+1u)%c.pts.size()];
                if ((a.y<=p.y && b.y>p.y) || (a.y>p.y && b.y<=p.y)) {
                    const float cross=a.x+(p.y-a.y)*(b.x-a.x)/(b.y-a.y);
                    if (p.x<cross) winding+=b.y>a.y ? 1 : -1;
                }
            }
        }
        return winding;
    }

    bool Hit(std::uint32_t idx,Point p,float tolerance,std::uint32_t clipBudget,float inheritedOpacity) const {
        if (idx>=nodes.size()||nodes[idx].kind!=MotionNodeKind::Shape||Opacity(idx)<=0.001f) return false;
        float maskOpacity=inheritedOpacity;
        bool spatialMask=false;
        std::uint32_t isolated=0u;
        if (!PassesMasks(idx,p,&clipBudget,&maskOpacity,&spatialMask,&isolated)) return false;
        if (!spatialMask && isolated==0u && maskOpacity*Opacity(idx)>.001f && HitText(idx,p,tolerance)) return true;
        bool skinned=false;
        const auto contours=Contours(idx,skinned);
        if (contours.empty()) return false;
        const auto& node=nodes[idx];
        const auto m=world[idx];
        const float avgScale=0.5f*(std::hypot(m.m00,m.m10)+std::hypot(m.m01,m.m11));
        bool hit=false;
        const int winding=Winding(contours,p);
        const auto* pose=idx<poses.size()?&poses[idx]:nullptr;
        if (isolated) {
            std::vector<MotionIsoLayer> layers;
            const auto mat=VectorPickMatrix(m);
            for (const auto& f:doc.paints.subspan(node.paintsRange.offset,node.paintsRange.count)) {
                if (!f.enabled || f.style==MotionPaintStyle::None) continue;
                if (f.isStroke || f.blendMode || layers.size()>=16u ||
                    (f.style!=MotionPaintStyle::Solid && f.style!=MotionPaintStyle::LinearGradient &&
                     f.style!=MotionPaintStyle::RadialGradient)) return false;
                layers.push_back({contours,&f,mat.TransformPoint({f.gradX0,f.gradY0}),mat.TransformPoint({f.gradX1,f.gradY1}),
                    std::clamp(f.opacity,0.f,1.f),pose&&pose->hasFillColorOverride?pose->fillColorOverride:f.solidArgb});
            }
            return MotionIsoSample(doc,layers,p).a*Opacity(idx)*maskOpacity>.001f;
        }
        std::vector<Point> triangles;
        std::vector<MotionSubpath> trimmed, scratch;
        for (const auto& paint:doc.paints.subspan(node.paintsRange.offset,node.paintsRange.count)) {
            if (spatialMask && paint.style!=MotionPaintStyle::Solid) continue;
            if (!paint.enabled || paint.opacity<=.001f || paint.style==MotionPaintStyle::None) continue;
            auto color=paint.solidArgb;
            if (pose && paint.isStroke && pose->hasStrokeColorOverride) color=pose->strokeColorOverride;
            else if (pose && !paint.isStroke && pose->hasFillColorOverride) color=pose->fillColorOverride;
            if (paint.style==MotionPaintStyle::Solid && (color>>24)==0u) continue;
            if (paint.isStroke) {
                const auto* paintPose=paint.sourceObjectId<poses.size()?&poses[paint.sourceObjectId]:nullptr;
                const float width=paintPose && paintPose->hasStrokeWidthOverride ? paintPose->strokeWidthOverride :
                    (pose && pose->hasStrokeWidthOverride ? pose->strokeWidthOverride : paint.strokeThickness);
                const float scale=paint.transformAffectsStroke ? (std::max)(avgScale,1e-4f) : 1.0f;
                const auto& strokeSrc=ResolveMotionStrokeTrim(contours, doc, paint, poses, trimmed, scratch);
                BuildMotionStrokeTriangles(strokeSrc,0.5f*width*scale,paint.strokeCap,paint.strokeJoin,1.0f,triangles);
                for (std::size_t i=0;i+2u<triangles.size();i+=3u) {
                    const auto a=triangles[i], b=triangles[i+1u], c=triangles[i+2u];
                    const auto cross=[&](Point a0,Point b0) { return (b0.x-a0.x)*(p.y-a0.y)-(b0.y-a0.y)*(p.x-a0.x); };
                    if ((cross(a,b)>=0 && cross(b,c)>=0 && cross(c,a)>=0) ||
                        (tolerance>0 && (VectorPickSegmentDistance(p,a,b)<=tolerance ||
                            VectorPickSegmentDistance(p,b,c)<=tolerance || VectorPickSegmentDistance(p,c,a)<=tolerance))) {
                        hit=true; break;
                    }
                }
            } else {
                hit=paint.evenOdd ? winding%2!=0 : winding!=0;
                if (!hit && tolerance>0) {
                    for (const auto& contour:contours) {
                        for (std::size_t i=0;i<contour.pts.size();++i) {
                            if (VectorPickSegmentDistance(p,contour.pts[i],contour.pts[(i+1u)%contour.pts.size()])<=tolerance) {
                                hit=true; break;
                            }
                        }
                        if (hit) break;
                    }
                }
            }
            if (hit) break;
        }
        return hit && maskOpacity*Opacity(idx)>.001f;
    }
    bool PassesMasks(std::uint32_t idx,Point p,std::uint32_t* clipBudget,float* opacity,bool* spatialMask=nullptr,std::uint32_t* isolated=nullptr) const {
        std::vector<std::uint64_t> used;
        std::vector<std::uint64_t> painted;
        bool useIsolated=false;
        for (std::uint32_t i=idx,guard=0u;i<nodes.size() && guard<64u;++guard) {
            const auto& n=nodes[i];
            for (const auto& ref:doc.clipRefs.subspan(n.clipsRange.offset,n.clipsRange.count)) {
                const auto src=Local(ref.sourceNodeIdx);
                if (!ref.enabled || src>=nodes.size() || ref.maskMode==MotionMaskMode::Geometric) continue;
                const auto key=(std::uint64_t(src)<<16u)|static_cast<std::uint64_t>(ref.maskMode);
                if (std::find(painted.begin(),painted.end(),key)==painted.end()) painted.push_back(key);
                useIsolated=useIsolated || nodes[src].kind==MotionNodeKind::Group || nodes[src].clipsRange.count!=0u;
            }
            const auto par=Local(n.parentNodeIdx);
            if (par==i) break;
            i=par;
        }
        useIsolated=useIsolated || painted.size()>1u;
        bool usedStencil=false;
        std::uint32_t sourceBudget=64u;
        bool skinned=false;
        for (std::size_t guard=0u;idx<nodes.size() && guard<nodes.size();++guard) {
            const auto& n=nodes[idx];
            for (const auto& mask:doc.clipRefs.subspan(n.clipsRange.offset,n.clipsRange.count)) {
                const auto src=Local(mask.sourceNodeIdx);
                if (mask.enabled==0u || src>=nodes.size()) continue;
                if (mask.maskMode!=MotionMaskMode::Geometric && useIsolated) {
                    if (!opacity || !isolated || !spatialMask || *spatialMask ||
                        (mask.maskMode!=MotionMaskMode::Alpha && mask.maskMode!=MotionMaskMode::Luminance)) return false;
                    const auto key=(static_cast<std::uint64_t>(src)<<17u)|(static_cast<std::uint64_t>(mask.maskMode)<<1u)|0x10000u;
                    if (std::find(used.begin(),used.end(),key)!=used.end()) continue;
                    if (++*isolated>4u) return false;
                    MotionIsoScene scene;
                    std::vector<std::uint32_t> traversal;
                    const auto local=[&](std::uint32_t raw){return Local(raw);};
                    const auto op=[&](std::uint32_t i){return Opacity(i);};
                    const auto append=[&](std::uint32_t i,float alpha,std::vector<MotionIsoLayer>& layers) {
                        const auto paths=Contours(i,skinned);
                        const auto m=VectorPickMatrix(world[i]);
                        for (const auto& f:doc.paints.subspan(nodes[i].paintsRange.offset,nodes[i].paintsRange.count)) {
                            if (!f.enabled || f.style==MotionPaintStyle::None) continue;
                            if (f.isStroke || f.blendMode || layers.size()>=16u ||
                                (f.style!=MotionPaintStyle::Solid && f.style!=MotionPaintStyle::LinearGradient &&
                                 f.style!=MotionPaintStyle::RadialGradient)) return false;
                            const auto c=i<poses.size()&&poses[i].hasFillColorOverride?poses[i].fillColorOverride:f.solidArgb;
                            layers.push_back({paths,&f,m.TransformPoint({f.gradX0,f.gradY0}),m.TransformPoint({f.gradX1,f.gradY1}),
                                alpha*std::clamp(f.opacity,0.f,1.f),c});
                        }
                        return true;
                    };
                    if (!BuildMotionIsoScene(doc,nodes,src,1.f,local,
                        [&](std::uint32_t i,bool maskGeometry,std::vector<MotionSubpath>& paths){paths=Contours(i,skinned,maskGeometry);},
                        world,op,append,traversal,sourceBudget,scene)) return false;
                    std::uint64_t edgeBudget=24u*1024u*1024u;
                    if (!VisitMotionIsoEdges(scene,[&](std::size_t edges){
                        if (edges>edgeBudget) return false;
                        edgeBudget-=edges;
                        return true;
                    })) return false;
                    *opacity*=MotionIsoMask(SampleMotionIsoScene(doc,scene,p),mask.maskMode==MotionMaskMode::Luminance);
                    if (*opacity<=.001f) return false;
                    used.push_back(key);
                    continue;
                }
                const auto strength=ResolveMotionMaskStrength(doc,mask,nodes[src],
                    src<poses.size()?&poses[src]:nullptr,Opacity(src));
                const auto clipKey=(static_cast<std::uint64_t>(src)<<17u) |
                    (static_cast<std::uint64_t>(mask.maskMode)<<1u) | (strength.evenOdd?1u:0u);
                if (std::find(used.begin(),used.end(),clipKey)!=used.end()) continue;
                if (strength.opacity<=.001f) return false;
                if (!usedStencil && clipBudget) {
                    if (*clipBudget==0u) return false;
                    --*clipBudget;
                    usedStencil=true;
                }
                used.push_back(clipKey);
                if (opacity) {
                    if (strength.gradient) {
                        if (!spatialMask || *spatialMask || (isolated && *isolated)) return false;
                        *spatialMask=true;
                        const auto m=VectorPickMatrix(world[src]);
                        const auto& g=*strength.gradient;
                        *opacity*=SampleMotionMaskGradient(doc,strength,p,m.TransformPoint({g.gradX0,g.gradY0}),
                            m.TransformPoint({g.gradX1,g.gradY1}));
                    } else *opacity*=strength.opacity;
                    if (*opacity<=.001f) return false;
                }
                const int w=Winding(Contours(src,skinned,true),p);
                if (!(strength.evenOdd?w%2!=0:w!=0)) return false;
            }
            const auto par=Local(n.parentNodeIdx);
            if (par==idx) break;
            idx=par;
        }
        return true;
    }
};

} // namespace

bool SampleMotionTextPath(const MotionDocumentView& doc,std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,ConstSpan<MotionMat2D> world,const MotionTextPathDef& path,
    std::vector<std::array<float,2>>& points) {
    if (artboard>=doc.artboards.size()) return false;
    const auto r=doc.artboards[artboard].nodesRange;
    const auto nodes=doc.nodes.subspan(r.offset,r.count);
    if (world.size()!=nodes.size() || (!poses.empty() && poses.size()!=nodes.size())) return false;
    return MotionVectorPickScene{doc,nodes,world,poses,r.offset}.TextPathPolyline(path,points);
}

std::uint32_t PickMotionVectorNodeWithClipBudget(const MotionDocumentView& doc, std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses, ConstSpan<MotionMat2D> world,
    float x,float y,float tolerance,bool listenersOnly,std::uint32_t activeMachineIdx,std::uint32_t clipBudget,float inheritedOpacity,
    aero::FontAtlas* fontAtlas) {
    if (artboard>=doc.artboards.size() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(tolerance))
        return kMotionInvalidIndex;
    const auto& ab=doc.artboards[artboard];
    const auto nodes=doc.nodes.subspan(ab.nodesRange.offset,ab.nodesRange.count);
    if (nodes.empty() || world.size()!=nodes.size() || (!poses.empty() && poses.size()!=nodes.size()))
        return kMotionInvalidIndex;
    MotionVectorPickScene scene{doc,nodes,world,poses,ab.nodesRange.offset,fontAtlas};
    const auto listens=[&](std::uint32_t idx) {
        if (!listenersOnly) return true;
        for (const auto& l:doc.listeners) {
            if (l.targetNodeIdx!=ab.nodesRange.offset+idx || l.stateMachineIdx>=doc.stateMachines.size() ||
                (activeMachineIdx!=kMotionInvalidIndex && l.stateMachineIdx!=activeMachineIdx) ||
                l.eventType>5u || l.actionType>2u) continue;
            const auto range=doc.stateMachines[l.stateMachineIdx].inputsRange;
            const auto inputs=doc.smInputs.subspan(range.offset,range.count);
            if (l.inputIdx>=inputs.size()) continue;
            if (static_cast<std::uint8_t>(inputs[l.inputIdx].kind)==l.actionType &&
                (l.actionType==2u || std::isfinite(l.value))) return true;
        }
        return false;
    };
    const auto order=doc.u32Indices.subspan(ab.renderOrderRange.offset,ab.renderOrderRange.count);
    for (std::size_t i=order.empty()?nodes.size():order.size();i>0u;--i) {
        const auto idx=order.empty()?static_cast<std::uint32_t>(i-1u):scene.Local(order[i-1u]);
        if (idx<nodes.size() && listens(idx) && scene.Hit(idx,{x,y},std::clamp(tolerance,0.0f,25.0f),clipBudget,inheritedOpacity)) return idx;
    }
    return kMotionInvalidIndex;
}

std::uint32_t PickMotionVectorNode(const MotionDocumentView& doc,std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,ConstSpan<MotionMat2D> world,
    float x,float y,float tolerance,bool listenersOnly,std::uint32_t activeMachineIdx,
    aero::FontAtlas* fontAtlas) {
    return PickMotionVectorNodeWithClipBudget(doc,artboard,poses,world,x,y,tolerance,listenersOnly,activeMachineIdx,
        kMotionVectorStencilClipBudget,1.0f,fontAtlas);
}

bool MotionVectorPointPassesMasks(const MotionDocumentView& doc,std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,ConstSpan<MotionMat2D> world,
    std::uint32_t idx,float x,float y,std::uint32_t* clipBudget,float* opacity) {
    if (artboard>=doc.artboards.size() || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto range=doc.artboards[artboard].nodesRange;
    const auto nodes=doc.nodes.subspan(range.offset,range.count);
    if (idx>=nodes.size() || world.size()!=nodes.size() || (!poses.empty() && poses.size()!=nodes.size())) return false;
    return MotionVectorPickScene{doc,nodes,world,poses,range.offset}.PassesMasks(idx,{x,y},clipBudget,opacity);
}

bool GetMotionVectorLocalBounds(const MotionDocumentView& doc,std::uint32_t artboard,
    ConstSpan<MotionEvaluatedNodePose> poses,ConstSpan<MotionMat2D> world,
    std::uint32_t idx,MotionVectorLocalBounds& out,aero::FontAtlas* fontAtlas) {
    out={};
    if (artboard>=doc.artboards.size()) return false;
    const auto range=doc.artboards[artboard].nodesRange;
    const auto nodes=doc.nodes.subspan(range.offset,range.count);
    if (idx>=nodes.size() || world.size()!=nodes.size() || (!poses.empty() && poses.size()!=nodes.size()) ||
        nodes[idx].kind!=MotionNodeKind::Shape) return false;
    MotionVectorPickScene scene{doc,nodes,world,poses,range.offset,fontAtlas};
    Matrix2D inv{};
    if (!VectorPickMatrix(world[idx]).TryInvert(inv)) return false;
    bool any=false;
    for (const auto& c:scene.Contours(idx,out.skinned)) for (const auto p:c.pts) {
        const auto q=inv.TransformPoint(p);
        if (!std::isfinite(q.x)||!std::isfinite(q.y)) continue;
        if (!any) { out.left=out.right=q.x; out.top=out.bottom=q.y; any=true; }
        else {
            out.left=(std::min)(out.left,q.x); out.right=(std::max)(out.right,q.x);
            out.top=(std::min)(out.top,q.y); out.bottom=(std::max)(out.bottom,q.y);
        }
    }
    scene.VisitTextBoxes(idx,[&](float x0,float y0,float x1,float y1) {
        if (!any) { out.left=x0; out.top=y0; out.right=x1; out.bottom=y1; any=true; }
        else {
            out.left=std::min(out.left,x0); out.top=std::min(out.top,y0);
            out.right=std::max(out.right,x1); out.bottom=std::max(out.bottom,y1);
        }
        return false;
    });
    return any;
}

} // namespace aero::motion
