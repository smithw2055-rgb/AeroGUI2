#include "AeroCommon.hlsli"

Texture2D<float4> u_GlyphAndUiAtlas : register(t0);
Texture2D<float4> u_ImageAtlas      : register(t1);
SamplerState      u_AtlasSampler    : register(s0);
SamplerState      u_ImageSampler    : register(s1);

AeroPixelInput VSMain(AeroVertexInput vin) {
    return AeroBuildVertex(vin);
}

float UnpackAtlasFloat32(float4 texel) {
    uint b0 = uint(texel.x * 255.0 + 0.5);
    uint b1 = uint(texel.y * 255.0 + 0.5);
    uint b2 = uint(texel.z * 255.0 + 0.5);
    uint b3 = uint(texel.w * 255.0 + 0.5);
    return asfloat(b0 | (b1 << 8u) | (b2 << 16u) | (b3 << 24u));
}

float ApplyGradientSpread(float rawT, uint spreadMethod) {
    if (spreadMethod == 2u) {
        return rawT - floor(rawT);
    }
    if (spreadMethod == 1u) {
        float m = abs(rawT) - 2.0 * floor(abs(rawT) * 0.5);
        return (m > 1.0) ? (2.0 - m) : m;
    }
    return clamp(rawT, 0.0, 1.0);
}

float4 SampleAtlasGradientBrush(uint brushId, float2 normUv, float2 quadSize) {
    if (brushId == 0u) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    uint w = 0u;
    uint h = 0u;
    u_GlyphAndUiAtlas.GetDimensions(w, h);
    int dimX = int(w);
    int dimY = int(h);
    int rampRow = dimY - 2 - (int(brushId) - 1) * 2;
    int metaRow = rampRow - 1;
    if (metaRow < 0 || dimX < 8) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    float4 m0 = u_GlyphAndUiAtlas.Load(int3(0, metaRow, 0));
    uint kind = uint(m0.x * 255.0 + 0.5);
    uint mappingMode = uint(m0.y * 255.0 + 0.5);
    uint spreadMethod = uint(m0.z * 255.0 + 0.5);

    float p0x = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(1, metaRow, 0)));
    float p0y = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(2, metaRow, 0)));
    float p1x = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(3, metaRow, 0)));
    float p1y = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(4, metaRow, 0)));
    float rx  = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(5, metaRow, 0)));
    float ry  = UnpackAtlasFloat32(u_GlyphAndUiAtlas.Load(int3(6, metaRow, 0)));

    float2 samplePt = (mappingMode == 1u) ? (normUv * quadSize) : normUv;
    float rawT = 0.0;
    if (kind == 0u) {
        float2 safeBox = max(quadSize, float2(1e-4, 1e-4));
        float2 scale = (mappingMode == 1u) ? float2(1.0, 1.0) : safeBox;
        float2 q0 = float2(p0x, p0y) * scale;
        float2 q1 = float2(p1x, p1y) * scale;
        float2 qPt = normUv * safeBox;
        float2 dir = q1 - q0;
        float lenSq = dot(dir, dir);
        rawT = (lenSq > 1e-8) ? (dot(qPt - q0, dir) / lenSq) : 0.0;
    } else if (kind == 2u) {
        float dx = samplePt.x - p0x;
        float dy = samplePt.y - p0y;
        if (abs(dx) + abs(dy) > 1e-6) {
            float angle = atan2(dy, dx);
            if (angle < 0.0) {
                angle += 6.283185307179586;
            }
            rawT = angle / 6.283185307179586;
        }
    } else {
        float2 safeRad = max(abs(float2(rx, ry)), float2(1e-5, 1e-5));
        float2 sp = (samplePt - float2(p0x, p0y)) / safeRad;
        float2 fp = (float2(p1x, p1y) - float2(p0x, p0y)) / safeRad;
        float fLen = length(fp);
        if (fLen > 0.99) {
            fp *= (0.99 / fLen);
        }
        float2 d = sp - fp;
        float aCoef = dot(d, d);
        if (aCoef > 1e-8) {
            float bCoef = 2.0 * dot(fp, d);
            float cCoef = dot(fp, fp) - 1.0;
            float disc = max(0.0, bCoef * bCoef - 4.0 * aCoef * cCoef);
            float s = (-bCoef + sqrt(disc)) / (2.0 * aCoef);
            rawT = (s > 1e-6) ? (1.0 / s) : 0.0;
        }
    }
    float t = ApplyGradientSpread(rawT, spreadMethod);
    float rampSpan = min(float(dimX), 256.0);
    float uTex = (0.5 + t * max(1.0, rampSpan - 1.0)) / float(dimX);
    float vTex = (float(rampRow) + 0.5) / float(dimY);
    return u_GlyphAndUiAtlas.SampleLevel(u_AtlasSampler, float2(uTex, vTex), 0.0);
}

float4 PSMain(AeroPixelInput pin) : SV_Target {
    // 0: SolidQuad
    if (pin.primType == 0u) {
        bool isPremul = (pin.flags & 4u) != 0u;
        float3 rgb = isPremul ? pin.color.xyz : (pin.color.xyz * pin.color.w);
        return AeroEncodeOutputPremul(float4(rgb, pin.color.w), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 1: SdfRoundedRect
    if (pin.primType == 1u) {
        if (pin.color.w <= 0.0001) {
            return float4(0.0, 0.0, 0.0, 0.0);
        }
        float2 halfSize = max(abs(u_QuadHalfExtent), pin.quadHalfSize);
        uint sdfMode = (pin.flags >> 16u) & 0x3u;
        uint payload27 = (pin.flags & 0xFFFFu) | (((pin.flags >> 18u) & 0x7FFu) << 16u);
        if (sdfMode == 0u) {
            float cornerRadius    = float(pin.flags & 0xFFu) * 0.5;
            float borderThickness = float((pin.flags >> 8u) & 0xFFu) * 0.5;
            float softShadowPad   = float((payload27 >> 16u) & 0x7FFu) * 0.5;
            float2 boxHalf = (softShadowPad > 0.0) ? max(float2(0.5, 0.5), halfSize - float2(softShadowPad, softShadowPad)) : halfSize;
            float dist = AeroSdRoundedBox(pin.uvOrLocal, boxHalf, cornerRadius);
            float aa = max(fwidth(dist) * 0.5, 1e-4);
            float outerCoverage = 0.0;
            if (softShadowPad > 1.05) {
                float s = max(0.5, softShadowPad * 0.145);
                float edgeFade = smoothstep(softShadowPad, softShadowPad * 0.72, dist);
                outerCoverage = (1.0 / (1.0 + exp(clamp(dist / s, -16.0, 16.0)))) * edgeFade;
            } else {
                outerCoverage = smoothstep(aa, -aa, dist);
            }
            float outA = pin.color.w * outerCoverage;
            if (borderThickness > 0.0) {
                float innerDist = dist + borderThickness;
                float innerCoverage = smoothstep(aa, -aa, innerDist);
                float ringCov = clamp(outerCoverage - innerCoverage, 0.0, 1.0);
                float3 hiRgb = min(float3(1.0, 1.0, 1.0), pin.color.xyz * 1.25 + float3(0.08, 0.08, 0.08));
                float3 rgb = lerp(pin.color.xyz, hiRgb, ringCov);
                return AeroEncodeOutputPremul(float4(rgb * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
            }
            return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
        }
        if (sdfMode == 1u) {
            uint asymBt = (payload27 >> 26u) & 1u;
            bool hasAaPad = (asymBt == 0u) && (((payload27 >> 25u) & 1u) != 0u);
            float2 boxHalf = hasAaPad ? max(float2(0.5, 0.5), halfSize - float2(1.0, 1.0)) : halfSize;
            float r = (asymBt == 0u) ? (float(payload27 & 0xFFu) * 0.5) : float(payload27 & 0x3Fu);
            uint subBt16 = (payload27 >> 16u) & 0x1FFu;
            float uniformBt = (subBt16 > 0u) ? (float(subBt16) * 0.0625) : (float((payload27 >> 8u) & 0xFFu) * 0.5);
            float4 rawBt = (asymBt == 0u)
                ? float4(uniformBt, uniformBt, uniformBt, uniformBt)
                : float4(
                    float((payload27 >>  6u) & 0x1Fu),
                    float((payload27 >> 11u) & 0x1Fu),
                    float((payload27 >> 16u) & 0x1Fu),
                    float((payload27 >> 21u) & 0x1Fu));
            float dist = AeroSdRoundedBox(pin.uvOrLocal, boxHalf, r);
            float aa = max(fwidth(dist) * 0.5, 1e-4);
            float minHairline = max(aa * 2.0, 0.001);
            float maxRaw = max(max(rawBt.x, rawBt.y), max(rawBt.z, rawBt.w));
            bool isSubpixel = (maxRaw > 0.0 && maxRaw < minHairline);
            float4 btVec = isSubpixel
                ? float4(
                    rawBt.x > 0.0 ? max(rawBt.x, minHairline) : 0.0,
                    rawBt.y > 0.0 ? max(rawBt.y, minHairline) : 0.0,
                    rawBt.z > 0.0 ? max(rawBt.z, minHairline) : 0.0,
                    rawBt.w > 0.0 ? max(rawBt.w, minHairline) : 0.0)
                : rawBt;
            float hairlineScale = isSubpixel
                ? clamp(0.65 + 0.35 * (maxRaw / minHairline), 0.65, 1.0)
                : 1.0;
            float outerCoverage = smoothstep(aa, -aa, dist);
            float2 innerCenter = float2(0.5 * (btVec.x - btVec.z), 0.5 * (btVec.y - btVec.w));
            float2 innerHalf = boxHalf - float2(0.5 * (btVec.x + btVec.z), 0.5 * (btVec.y + btVec.w));
            float4 innerRadii = max(
                float4(0.0, 0.0, 0.0, 0.0),
                float4(r, r, r, r) - float4(
                    max(btVec.z, btVec.y),
                    max(btVec.z, btVec.w),
                    max(btVec.x, btVec.y),
                    max(btVec.x, btVec.w)));
            float innerCoverage = (innerHalf.x > 0.0 && innerHalf.y > 0.0)
                ? smoothstep(aa, -aa, AeroSdRoundedBox4(pin.uvOrLocal - innerCenter, innerHalf, innerRadii))
                : 0.0;
            float outA = pin.color.w * hairlineScale * clamp(outerCoverage - innerCoverage, 0.0, 1.0);
            return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
        }
        if (sdfMode == 2u) {
            bool hasAaPad = ((payload27 >> 26u) & 1u) != 0u;
            float2 boxHalf = hasAaPad ? max(float2(0.5, 0.5), halfSize - float2(1.0, 1.0)) : halfSize;
            uint scaleSel = (payload27 >> 24u) & 0x3u;
            float rStep = 0.5 * float(1u << scaleSel);
            float tl = float((payload27 >>  0u) & 0x3Fu) * rStep;
            float tr = float((payload27 >>  6u) & 0x3Fu) * rStep;
            float br = float((payload27 >> 12u) & 0x3Fu) * rStep;
            float bl = float((payload27 >> 18u) & 0x3Fu) * rStep;
            float dist = AeroSdRoundedBox4(pin.uvOrLocal, boxHalf, float4(tr, br, tl, bl));
            float aa = max(fwidth(dist) * 0.5, 1e-4);
            float outA = pin.color.w * smoothstep(aa, -aa, dist);
            return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
        }
        bool asymBt = ((payload27 >> 26u) & 1u) != 0u;
        if (!asymBt) {
            float rStep = (((payload27 >> 25u) & 1u) != 0u) ? 2.0 : 1.0;
            float tl = float((payload27 >>  0u) & 0x1Fu) * rStep;
            float tr = float((payload27 >>  5u) & 0x1Fu) * rStep;
            float br = float((payload27 >> 10u) & 0x1Fu) * rStep;
            float bl = float((payload27 >> 15u) & 0x1Fu) * rStep;
            float borderThickness = float((payload27 >> 20u) & 0x1Fu) * 0.5;
            float4 outerRadii = float4(tr, br, tl, bl);
            float dist = AeroSdRoundedBox4(pin.uvOrLocal, halfSize, outerRadii);
            float aa = max(fwidth(dist) * 0.5, 1e-4);
            float outerCoverage = smoothstep(aa, -aa, dist);
            float2 innerHalf = halfSize - float2(borderThickness, borderThickness);
            float innerCoverage = (innerHalf.x > 0.0 && innerHalf.y > 0.0)
                ? smoothstep(aa, -aa, AeroSdRoundedBox4(pin.uvOrLocal, innerHalf, max(float4(0.0, 0.0, 0.0, 0.0), outerRadii - float4(borderThickness, borderThickness, borderThickness, borderThickness))))
                : 0.0;
            float outA = pin.color.w * clamp(outerCoverage - innerCoverage, 0.0, 1.0);
            return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
        }
        uint rSel = (payload27 >> 24u) & 0x3u;
        float rStep = (rSel == 0u) ? 0.25 : ((rSel == 1u) ? 0.5 : ((rSel == 2u) ? 1.0 : 4.0));
        float tl = float((payload27 >>  0u) & 0x7u) * rStep;
        float tr = float((payload27 >>  3u) & 0x7u) * rStep;
        float br = float((payload27 >>  6u) & 0x7u) * rStep;
        float bl = float((payload27 >>  9u) & 0x7u) * rStep;
        float4 outerRadii = float4(tr, br, tl, bl);
        float4 rawBt = float4(
            float((payload27 >> 12u) & 0x7u),
            float((payload27 >> 15u) & 0x7u),
            float((payload27 >> 18u) & 0x7u),
            float((payload27 >> 21u) & 0x7u));
        float dist = AeroSdRoundedBox4(pin.uvOrLocal, halfSize, outerRadii);
        float aa = max(fwidth(dist) * 0.5, 1e-4);
        float minHairline = max(aa * 2.0, 0.001);
        float maxRaw = max(max(rawBt.x, rawBt.y), max(rawBt.z, rawBt.w));
        bool isSubpixel = (maxRaw > 0.0 && maxRaw < minHairline);
        float4 btVec = isSubpixel
            ? float4(
                rawBt.x > 0.0 ? max(rawBt.x, minHairline) : 0.0,
                rawBt.y > 0.0 ? max(rawBt.y, minHairline) : 0.0,
                rawBt.z > 0.0 ? max(rawBt.z, minHairline) : 0.0,
                rawBt.w > 0.0 ? max(rawBt.w, minHairline) : 0.0)
            : rawBt;
        float hairlineScale = isSubpixel
            ? clamp(0.65 + 0.35 * (maxRaw / minHairline), 0.65, 1.0)
            : 1.0;
        float outerCoverage = smoothstep(aa, -aa, dist);
        float2 innerCenter = float2(0.5 * (btVec.x - btVec.z), 0.5 * (btVec.y - btVec.w));
        float2 innerHalf = halfSize - float2(0.5 * (btVec.x + btVec.z), 0.5 * (btVec.y + btVec.w));
        float4 innerRadii = max(
            float4(0.0, 0.0, 0.0, 0.0),
            outerRadii - float4(
                max(btVec.z, btVec.y),
                max(btVec.z, btVec.w),
                max(btVec.x, btVec.y),
                max(btVec.x, btVec.w)));
        float innerCoverage = (innerHalf.x > 0.0 && innerHalf.y > 0.0)
            ? smoothstep(aa, -aa, AeroSdRoundedBox4(pin.uvOrLocal - innerCenter, innerHalf, innerRadii))
            : 0.0;
        float outA = pin.color.w * hairlineScale * clamp(outerCoverage - innerCoverage, 0.0, 1.0);
        return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 2: SdfTextGlyph (u_GlyphAndUiAtlas is UNORM)
    if (pin.primType == 2u) {
        float sdfSample = u_GlyphAndUiAtlas.Sample(u_AtlasSampler, pin.uvOrLocal).x;
        float edgeWidth = ((u_GlobalFlags & 2u) != 0u)
            ? clamp(fwidth(sdfSample) * 0.85, 0.025, 0.22)
            : max(fwidth(sdfSample), 0.04);
        float alpha = smoothstep(0.5 - edgeWidth, 0.5 + edgeWidth, sdfSample);
        bool isPremul = (pin.flags & 4u) != 0u;
        float outA = pin.color.w * alpha;
        float3 rgb = isPremul ? (pin.color.xyz * alpha) : (pin.color.xyz * outA);
        return AeroEncodeOutputPremul(float4(rgb, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 3: TexturedQuad (u_ImageAtlas uses _SRGB view when u_OutputEncoding != 0)
    if (pin.primType == 3u) {
        float4 texel = u_ImageAtlas.Sample(u_ImageSampler, pin.uvOrLocal);
        float2 fwQuad = fwidth(pin.quadNormUv);
        uint pathBrushId = (pin.flags >> 17u) & 0x0FFFu;
        float4 gradCol = float4(1.0, 1.0, 1.0, 1.0);
        if (pathBrushId > 0u) {
            float2 approxQuadPx = float2(1.0, 1.0) / max(fwQuad, float2(1e-4, 1e-4));
            gradCol = SampleAtlasGradientBrush(pathBrushId, pin.quadNormUv, approxQuadPx);
        }
        bool isPremul = (pin.flags & 4u) != 0u;
        float outA = texel.w * pin.color.w * gradCol.w;
        if (u_OutputEncoding != 0u) {
            float3 linVert = AeroSrgbToLinear(pin.color.xyz);
            float3 linGrad = AeroSrgbToLinear(gradCol.xyz);
            float3 rgb = isPremul
                ? (texel.xyz * linVert * linGrad * gradCol.w)
                : (texel.xyz * linVert * linGrad * outA);
            return AeroEncodeOutputPremul(float4(rgb, outA), u_OutputEncoding, u_PaperWhiteNits, true);
        }
        float3 rgb = isPremul
            ? (texel.xyz * pin.color.xyz * gradCol.xyz * gradCol.w)
            : (texel.xyz * pin.color.xyz * gradCol.xyz * outA);
        return float4(rgb, outA);
    }

    // 4: MsdfVectorPath (u_GlyphAndUiAtlas is UNORM)
    if (pin.primType == 4u) {
        float4 mtsdf = u_GlyphAndUiAtlas.Sample(u_AtlasSampler, pin.uvOrLocal);
        float2 fwUv = fwidth(pin.uvOrLocal);
        float2 fwQuad = fwidth(pin.quadNormUv);
        float uvRange = max(float(pin.flags & 0xFFu), 1.0) / 4096.0;
        float2 screenTexSize = float2(1.0, 1.0) / max(fwUv, float2(1e-5, 1e-5));
        float screenPxRange = max(0.5 * dot(float2(uvRange, uvRange), screenTexSize), 1.0);
        float sd = AeroMedian3(mtsdf.x, mtsdf.y, mtsdf.z);
        bool strokeOnly = (pin.flags & 0x8000u) != 0u;
        float fillCov = strokeOnly ? 0.0 : clamp((sd - 0.5) * screenPxRange + 0.5, 0.0, 1.0);
        float strokePx = float((pin.flags >> 8u) & 0x7Fu) * 0.5;
        if (strokePx > 0.0) {
            float trueDistPx = (mtsdf.w - 0.5) * screenPxRange;
            float strokeCov = clamp(0.5 + strokePx * 0.5 - abs(trueDistPx), 0.0, 1.0);
            fillCov = max(fillCov, strokeCov);
        }
        uint pathBrushId = (pin.flags >> 17u) & 0x0FFFu;
        float4 gradCol = float4(1.0, 1.0, 1.0, 1.0);
        if (pathBrushId > 0u) {
            float2 approxQuadPx = float2(1.0, 1.0) / max(fwQuad, float2(1e-4, 1e-4));
            gradCol = SampleAtlasGradientBrush(pathBrushId, pin.quadNormUv, approxQuadPx);
        }
        float outA = gradCol.w * pin.color.w * fillCov;
        return AeroEncodeOutputPremul(float4(gradCol.xyz * pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 5: SdfRadialArc
    if (pin.primType == 5u) {
        float startRad = float(pin.flags & 0x3Fu) * (6.2831853 / 64.0);
        float sweepRad = float((pin.flags >> 6u) & 0x3Fu) * (6.2831853 / 63.0);
        float innerRatio = float((pin.flags >> 12u) & 0x0Fu) * (1.0 / 16.0);
        float2 halfSize = max(abs(u_QuadHalfExtent), pin.quadHalfSize);
        float outerR = max(1.0, min(halfSize.x, halfSize.y));
        float innerR = innerRatio * outerR;
        float midR = 0.5 * (outerR + innerR);
        float halfThick = max(0.5, 0.5 * (outerR - innerR));
        float midAngle = startRad + 0.5 * sweepRad;
        float halfSweep = clamp(0.5 * sweepRad, 0.001, 3.14159265);
        float cs = cos(midAngle);
        float sn = sin(midAngle);
        float2 q = float2(
            pin.uvOrLocal.x * cs + pin.uvOrLocal.y * sn,
            abs(-pin.uvOrLocal.x * sn + pin.uvOrLocal.y * cs));
        float2 sc = float2(cos(halfSweep), sin(halfSweep));
        float dist = (sc.y * q.x > sc.x * q.y)
            ? (abs(length(q) - midR) - halfThick)
            : (length(q - sc * midR) - halfThick);
        float aa = max(fwidth(dist) * 0.5, 1e-4);
        float cov = (sweepRad <= 0.001) ? 0.0 : smoothstep(aa, -aa, dist);
        float outA = pin.color.w * cov;
        return AeroEncodeOutputPremul(float4(pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 7: SdfEllipse
    if (pin.primType == 7u) {
        float2 halfSize = max(abs(u_QuadHalfExtent), pin.quadHalfSize);
        bool hasAaPad = (pin.flags & 0x4000u) != 0u;
        float2 boxHalf = hasAaPad ? max(float2(0.5, 0.5), halfSize - float2(1.0, 1.0)) : halfSize;
        float strokeThickness = float(pin.flags & 0x3FFFu) * 0.5;
        bool hollowStroke = (pin.flags & 0x8000u) != 0u;
        float dist = AeroSdEllipseApprox(pin.uvOrLocal, boxHalf);
        float aa = max(fwidth(dist) * 0.5, 1e-4);
        float outerCov = smoothstep(aa, -aa, dist);
        float cov = outerCov;
        if (hollowStroke) {
            float2 innerAb = boxHalf - float2(strokeThickness, strokeThickness);
            float innerCov = (innerAb.x > 0.0 && innerAb.y > 0.0)
                ? smoothstep(aa, -aa, AeroSdEllipseApprox(pin.uvOrLocal, innerAb))
                : 0.0;
            cov = clamp(outerCov - innerCov, 0.0, 1.0);
        }
        uint brushId = (pin.flags >> 17u) & 0x0FFFu;
        float4 gradSample = float4(1.0, 1.0, 1.0, 1.0);
        if (brushId > 0u) {
            float2 quadSize = max(boxHalf * 2.0, float2(1e-4, 1e-4));
            float2 normUv = clamp(pin.uvOrLocal / quadSize + float2(0.5, 0.5), float2(0.0, 0.0), float2(1.0, 1.0));
            gradSample = SampleAtlasGradientBrush(brushId, normUv, quadSize);
        }
        float outA = gradSample.w * pin.color.w * cov;
        return AeroEncodeOutputPremul(float4(gradSample.xyz * pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 8: GradientRoundedRect
    if (pin.primType == 8u) {
        float2 halfSize = max(abs(u_QuadHalfExtent), pin.quadHalfSize);
        bool hasAaPad = (pin.flags & 0x4000u) != 0u;
        float2 boxHalf = hasAaPad ? max(float2(0.5, 0.5), halfSize - float2(1.0, 1.0)) : halfSize;
        float cornerRadius = float(pin.flags & 0x3FFFu) * 0.5;
        bool isEllipse = (pin.flags & 0x8000u) != 0u;
        uint brushId = (pin.flags >> 17u) & 0x0FFFu;
        float dist = isEllipse
            ? AeroSdEllipseApprox(pin.uvOrLocal, boxHalf)
            : AeroSdRoundedBox(pin.uvOrLocal, boxHalf, cornerRadius);
        float aa = max(fwidth(dist) * 0.5, 1e-4);
        float shapeCov = smoothstep(aa, -aa, dist);

        float2 quadSize = max(boxHalf * 2.0, float2(1e-4, 1e-4));
        float2 normUv = clamp(pin.uvOrLocal / quadSize + float2(0.5, 0.5), float2(0.0, 0.0), float2(1.0, 1.0));
        float4 gradSample = SampleAtlasGradientBrush(brushId, normUv, quadSize);
        float outA = gradSample.w * pin.color.w * shapeCov;
        return AeroEncodeOutputPremul(float4(gradSample.xyz * pin.color.xyz * outA, outA), u_OutputEncoding, u_PaperWhiteNits, false);
    }

    // 6: DynamicMesh (samples u_ImageAtlas with sRGB/Linear/HDR parity matching TexturedQuad)
    float4 texel = u_ImageAtlas.Sample(u_ImageSampler, pin.uvOrLocal);
    bool isPremul = (pin.flags & 4u) != 0u;
    float outA = texel.w * pin.color.w;
    if (u_OutputEncoding != 0u) {
        float3 linVert = AeroSrgbToLinear(pin.color.xyz);
        float3 rgb = isPremul ? (texel.xyz * linVert) : (texel.xyz * linVert * outA);
        return AeroEncodeOutputPremul(float4(rgb, outA), u_OutputEncoding, u_PaperWhiteNits, true);
    }
    float3 rgb = isPremul ? (texel.xyz * pin.color.xyz) : (texel.xyz * pin.color.xyz * outA);
    return float4(rgb, outA);
}
