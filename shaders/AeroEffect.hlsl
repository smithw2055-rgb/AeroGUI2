#include "AeroCommon.hlsli"

cbuffer EffectParams : register(b1) {
    float2 u_TexelSize;
    int    u_EffectMode;
    float  u_EffectPad0;
    float2 u_EffectParams;
    float2 u_ShadowOffsetUv;
    float2 u_EffectUvMin;
    float2 u_EffectUvMax;
    float4 u_MaskMatRow0;
    float4 u_MaskMatRow1;
    float4 u_MaskSizeGrad;
    float4 u_MaskGradPts;
    float4 u_MaskStopOffsets;
    float4 u_MaskStopAlphas;
    int    u_MaskStopCount;
    float3 u_EffectPad1;
};

Texture2D<float4> u_SrcTex      : register(t0);
Texture2D<float4> u_OrigTex     : register(t1);
SamplerState      u_SrcSampler  : register(s0);
SamplerState      u_OrigSampler : register(s1);

AeroPixelInput VSMain(AeroVertexInput vin) {
    AeroPixelInput vout = AeroBuildVertex(vin);
    vout.quadNormUv = vin.pos;
    return vout;
}

float4 SampleEffectClamped(float2 uv) {
    return u_SrcTex.SampleLevel(u_SrcSampler, clamp(uv, u_EffectUvMin, u_EffectUvMax), 0.0);
}

float4 SampleEffectInBounds(float2 uv) {
    if (uv.x < u_EffectUvMin.x || uv.x > u_EffectUvMax.x ||
        uv.y < u_EffectUvMin.y || uv.y > u_EffectUvMax.y) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    return u_SrcTex.SampleLevel(u_SrcSampler, uv, 0.0);
}

float4 PSMain(AeroPixelInput pin) : SV_Target {
    float2 uv = pin.uvOrLocal;
    float2 physPos = pin.quadNormUv;

    if (u_EffectMode == 10) {
        float2 hOff = u_TexelSize;
        if (u_EffectParams.x > 0.5) {
            return 0.25 * (
                SampleEffectClamped(uv + float2(-hOff.x, -hOff.y)) +
                SampleEffectClamped(uv + float2( hOff.x, -hOff.y)) +
                SampleEffectClamped(uv + float2(-hOff.x,  hOff.y)) +
                SampleEffectClamped(uv + float2( hOff.x,  hOff.y)));
        }
        return 0.25 * (
            SampleEffectInBounds(uv + float2(-hOff.x, -hOff.y)) +
            SampleEffectInBounds(uv + float2( hOff.x, -hOff.y)) +
            SampleEffectInBounds(uv + float2(-hOff.x,  hOff.y)) +
            SampleEffectInBounds(uv + float2( hOff.x,  hOff.y)));
    }

    if (u_EffectMode == 11) {
        float2 dp = physPos - u_MaskGradPts.xy;
        float halfV = ((u_GlobalFlags & 4u) != 0u) ? (dp.y * u_MaskGradPts.w) : (1.0 - dp.y * u_MaskGradPts.w);
        float2 halfUv = float2(dp.x * u_MaskGradPts.z, halfV);
        float blurA = clamp(u_SrcTex.SampleLevel(u_SrcSampler, clamp(halfUv, u_EffectUvMin, u_EffectUvMax), 0.0).w, 0.0, 1.0);
        float4 src = u_OrigTex.SampleLevel(u_OrigSampler, clamp(uv, u_MaskStopOffsets.xy, u_MaskStopOffsets.zw), 0.0);
        float shA = clamp(blurA * pin.color.w, 0.0, 1.0);
        float4 shadow = float4(pin.color.xyz * shA, shA);
        float4 combined = src + shadow * (1.0 - clamp(src.w, 0.0, 1.0));
        return combined * clamp(u_EffectParams.y, 0.0, 1.0);
    }

    if (u_EffectMode == 1) {
        float radius = clamp(u_EffectParams.x, 0.5, 256.0);
        float sigma = max(0.35, radius * 0.38);
        float stepPx = max(1.0, radius / 12.0);
        float4 acc = float4(0.0, 0.0, 0.0, 0.0);
        float wSum = 0.0;
        for (int k = -12; k <= 12; ++k) {
            float d = float(k) * stepPx;
            if (abs(d) <= radius + 0.5) {
                float w = exp(-0.5 * (d * d) / (sigma * sigma));
                acc += SampleEffectClamped(uv + u_TexelSize * d) * w;
                wSum += w;
            }
        }
        float4 res = (wSum > 0.0) ? (acc / wSum) : SampleEffectClamped(uv);
        return res * pin.color.w;
    }

    if (u_EffectMode == 8) {
        float2 baseUv = uv + u_ShadowOffsetUv;
        float radius = clamp(u_EffectParams.x, 0.0, 256.0);
        float blurA = 0.0;
        if (radius <= 0.5) {
            blurA = SampleEffectInBounds(baseUv).w;
        } else {
            float sigma = max(0.35, radius * 0.38);
            float stepPx = max(1.0, radius / 12.0);
            float accA = 0.0;
            float wSum = 0.0;
            for (int k = -12; k <= 12; ++k) {
                float d = float(k) * stepPx;
                if (abs(d) <= radius + 0.5) {
                    float w = exp(-0.5 * (d * d) / (sigma * sigma));
                    accA += SampleEffectInBounds(baseUv + u_TexelSize * d).w * w;
                    wSum += w;
                }
            }
            blurA = (wSum > 0.0) ? (accA / wSum) : SampleEffectInBounds(baseUv).w;
        }
        return float4(0.0, 0.0, 0.0, clamp(blurA, 0.0, 1.0));
    }

    if (u_EffectMode == 9) {
        float radius = clamp(u_EffectParams.x, 0.0, 256.0);
        float blurA = 0.0;
        if (radius <= 0.5) {
            blurA = SampleEffectInBounds(uv).w;
        } else {
            float sigma = max(0.35, radius * 0.38);
            float stepPx = max(1.0, radius / 12.0);
            float accA = 0.0;
            float wSum = 0.0;
            for (int k = -12; k <= 12; ++k) {
                float d = float(k) * stepPx;
                if (abs(d) <= radius + 0.5) {
                    float w = exp(-0.5 * (d * d) / (sigma * sigma));
                    accA += SampleEffectInBounds(uv + u_TexelSize * d).w * w;
                    wSum += w;
                }
            }
            blurA = (wSum > 0.0) ? (accA / wSum) : SampleEffectInBounds(uv).w;
        }
        float4 src = u_OrigTex.SampleLevel(u_OrigSampler, clamp(uv, u_EffectUvMin, u_EffectUvMax), 0.0);
        float shA = clamp(blurA * pin.color.w, 0.0, 1.0);
        float4 shadow = float4(pin.color.xyz * shA, shA);
        float4 combined = src + shadow * (1.0 - clamp(src.w, 0.0, 1.0));
        return combined * clamp(u_EffectParams.y, 0.0, 1.0);
    }

    if (u_EffectMode == 2) {
        float radius = clamp(u_EffectParams.x, 0.5, 128.0);
        float stepPx = radius / 6.0;
        float4 acc = float4(0.0, 0.0, 0.0, 0.0);
        for (int k = -6; k <= 6; ++k) {
            acc += SampleEffectClamped(uv + u_TexelSize * (float(k) * stepPx));
        }
        return (acc / 13.0) * pin.color.w;
    }

    if (u_EffectMode == 12) {
        float4 src = SampleEffectClamped(uv);
        float2 rel = clamp((physPos - u_MaskGradPts.xy) * u_MaskGradPts.zw, float2(0.0, 0.0), float2(1.0, 1.0));
        float2 maskUv = u_MaskStopOffsets.xy + rel * u_MaskStopOffsets.zw;
        float4 mtsdf = u_OrigTex.SampleLevel(u_OrigSampler, maskUv, 0.0);
        float cov = 1.0;
        if (u_MaskStopAlphas.w > 0.5) {
            float sd = AeroMedian3(mtsdf.x, mtsdf.y, mtsdf.z);
            float spr = max(u_MaskStopAlphas.x, 1.0);
            cov = clamp((sd - 0.5) * spr + 0.5, 0.0, 1.0);
        }
        float effMask = clamp(cov * u_MaskStopAlphas.z, 0.0, 1.0);
        return src * effMask;
    }

    if (u_EffectMode == 3) {
        float blockPx = max(1.5, u_EffectParams.x);
        float2 cellUv = max(u_TexelSize * blockPx, float2(1e-6, 1e-6));
        float2 snapped = floor((uv - u_EffectUvMin) / cellUv) * cellUv + 0.5 * cellUv + u_EffectUvMin;
        return SampleEffectClamped(min(snapped, u_EffectUvMax)) * pin.color.w;
    }

    float4 c = SampleEffectClamped(uv);
    if (u_EffectMode == 4) {
        float strength = clamp(u_EffectParams.x, 0.0, 1.0);
        c.xyz = clamp(c.xyz * lerp(float3(1.0, 1.0, 1.0), pin.color.xyz, strength), float3(0.0, 0.0, 0.0), float3(c.w, c.w, c.w));
    } else if (u_EffectMode == 5) {
        float shift = clamp(u_EffectParams.x, -64.0, 64.0);
        float4 sR = SampleEffectClamped(uv - u_TexelSize * shift);
        float4 sB = SampleEffectClamped(uv + u_TexelSize * shift);
        float outA = max(c.w, max(sR.w, sB.w));
        c = float4(min(sR.x, outA), min(c.y, outA), min(sB.z, outA), outA);
    } else if (u_EffectMode == 6) {
        float sat = max(0.0, u_EffectParams.x);
        if (c.w > 1e-4) {
            float3 straight = c.xyz / c.w;
            float lum = dot(straight, float3(0.2126, 0.7152, 0.0722));
            float3 satRgb = clamp(lerp(float3(lum, lum, lum), straight, sat), 0.0, 1.0);
            c.xyz = satRgb * c.w;
        }
    } else if (u_EffectMode == 7) {
        if (u_MaskStopCount <= 0) {
            c *= clamp(u_EffectParams.x, 0.0, 1.0);
        } else {
            float2 localPt = float2(
                dot(u_MaskMatRow0.xyz, float3(physPos, 1.0)),
                dot(u_MaskMatRow1.xyz, float3(physPos, 1.0)));
            float normU = (localPt.x - u_MaskMatRow0.w) / max(1e-4, u_MaskSizeGrad.x);
            float normV = (localPt.y - u_MaskMatRow1.w) / max(1e-4, u_MaskSizeGrad.y);
            bool isRadialMask = (u_MaskSizeGrad.z >= 1.5);
            float absMapping = isRadialMask ? (u_MaskSizeGrad.z - 2.0) : u_MaskSizeGrad.z;
            float2 samplePos = (absMapping > 0.5)
                ? float2(normU * u_MaskSizeGrad.x, normV * u_MaskSizeGrad.y)
                : float2(normU, normV);
            float rawT = 0.0;
            if (isRadialMask) {
                float2 rel = (samplePos - u_MaskGradPts.xy) / max(u_MaskGradPts.zw, float2(1e-5, 1e-5));
                rawT = length(rel);
            } else {
                float2 safeBox = max(u_MaskSizeGrad.xy, float2(1e-4, 1e-4));
                float2 scale = (absMapping > 0.5) ? float2(1.0, 1.0) : safeBox;
                float2 q0 = u_MaskGradPts.xy * scale;
                float2 q1 = u_MaskGradPts.zw * scale;
                float2 qPt = float2(normU, normV) * safeBox;
                float2 d = q1 - q0;
                float lenSq = dot(d, d);
                rawT = (lenSq > 1e-8) ? dot(qPt - q0, d) / lenSq : 0.0;
            }
            float t01 = clamp(rawT, 0.0, 1.0);
            if (u_MaskSizeGrad.w > 1.5) {
                t01 = clamp(rawT - floor(rawT), 0.0, 1.0);
            } else if (u_MaskSizeGrad.w > 0.5) {
                float m = abs(rawT) - 2.0 * floor(abs(rawT) * 0.5);
                t01 = clamp((m > 1.0) ? (2.0 - m) : m, 0.0, 1.0);
            }
            float maskA = u_MaskStopAlphas.x;
            int sc = min(u_MaskStopCount, 4);
            float lastOff = u_MaskStopOffsets.x;
            float lastA = u_MaskStopAlphas.x;
            if (sc >= 2) { lastOff = u_MaskStopOffsets.y; lastA = u_MaskStopAlphas.y; }
            if (sc >= 3) { lastOff = u_MaskStopOffsets.z; lastA = u_MaskStopAlphas.z; }
            if (sc >= 4) { lastOff = u_MaskStopOffsets.w; lastA = u_MaskStopAlphas.w; }
            if (t01 <= u_MaskStopOffsets.x || sc == 1) {
                maskA = u_MaskStopAlphas.x;
            } else if (t01 >= lastOff) {
                maskA = lastA;
            } else if (sc >= 2 && t01 <= u_MaskStopOffsets.y) {
                float sp = u_MaskStopOffsets.y - u_MaskStopOffsets.x;
                float f = (sp > 1e-6) ? clamp((t01 - u_MaskStopOffsets.x) / sp, 0.0, 1.0) : 0.0;
                maskA = lerp(u_MaskStopAlphas.x, u_MaskStopAlphas.y, f);
            } else if (sc >= 3 && t01 <= u_MaskStopOffsets.z) {
                float sp = u_MaskStopOffsets.z - u_MaskStopOffsets.y;
                float f = (sp > 1e-6) ? clamp((t01 - u_MaskStopOffsets.y) / sp, 0.0, 1.0) : 0.0;
                maskA = lerp(u_MaskStopAlphas.y, u_MaskStopAlphas.z, f);
            } else if (sc >= 4) {
                float sp = u_MaskStopOffsets.w - u_MaskStopOffsets.z;
                float f = (sp > 1e-6) ? clamp((t01 - u_MaskStopOffsets.z) / sp, 0.0, 1.0) : 0.0;
                maskA = lerp(u_MaskStopAlphas.z, u_MaskStopAlphas.w, f);
            }
            c *= clamp(maskA * u_EffectParams.x, 0.0, 1.0);
        }
    }
    return c * pin.color.w;
}
