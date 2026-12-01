#ifndef AERO_COMMON_HLSLI
#define AERO_COMMON_HLSLI

cbuffer AeroGlobals : register(b0) {
    float2 u_ViewportSize;
    float2 u_QuadHalfExtent;
    uint   u_OutputEncoding; // 0=GammaSRGB, 1=LinearSRGB, 2=HdrScRgb, 3=HdrPq10
    float  u_PaperWhiteNits;
    float  u_MaxLuminanceNits;
    uint   u_GlobalFlags;    // bit 0: ndcKeepY (0=flip Y, 1=keep Y), bit 1: grayscaleSdfAA, bit 2: textureOriginTopLeft (1=D3D11/D3D12, 0=GL/WebGL2)
};

struct AeroVertexInput {
    float2 pos        : POSITION;
    float2 uvOrLocal  : TEXCOORD0;
    uint   packedRgba : COLOR0;
    uint   primFlags  : TEXCOORD1;
    float  clipW      : TEXCOORD2;
    uint   vertexId   : SV_VertexID;
};

struct AeroPixelInput {
    float4 svPos        : SV_Position;
    float2 uvOrLocal    : TEXCOORD0;
    float2 quadNormUv   : TEXCOORD1;
    float4 color        : COLOR0;
    nointerpolation uint   primType     : TEXCOORD2;
    nointerpolation uint   flags        : TEXCOORD3;
    nointerpolation float2 quadHalfSize : TEXCOORD4;
};

AeroPixelInput AeroBuildVertex(AeroVertexInput vin) {
    AeroPixelInput vout;
    float2 safeVp = max(u_ViewportSize, float2(1.0, 1.0));
    float2 ndc = (vin.pos / safeVp) * 2.0 - 1.0;
    if ((u_GlobalFlags & 1u) == 0u) {
        ndc.y = -ndc.y;
    }
    float cw = (vin.clipW > 1e-4) ? vin.clipW : 1.0;
    vout.svPos = float4(ndc * cw, 0.0, cw);

    uint basePrim = vin.primFlags & 0x0007u;
    vout.primType = (basePrim == 0u && (vin.primFlags & 0x0008u) != 0u) ? 8u : basePrim;
    if (vout.primType == 6u) {
        vout.quadNormUv = vin.uvOrLocal;
    } else {
        uint qCorner = vin.vertexId & 3u;
        float qx = (qCorner == 1u || qCorner == 2u) ? 1.0 : 0.0;
        float qy = (qCorner >= 2u) ? 1.0 : 0.0;
        vout.quadNormUv = float2(qx, qy);
    }
    vout.uvOrLocal = vin.uvOrLocal;
    vout.quadHalfSize = abs(vin.uvOrLocal);

    vout.color = float4(
        float((vin.packedRgba >>  0u) & 0xFFu) / 255.0,
        float((vin.packedRgba >>  8u) & 0xFFu) / 255.0,
        float((vin.packedRgba >> 16u) & 0xFFu) / 255.0,
        float((vin.packedRgba >> 24u) & 0xFFu) / 255.0
    );
    vout.flags = ((vin.primFlags >> 16u) & 0xFFFFu) | ((vin.primFlags & 0xFFF8u) << 13u);
    return vout;
}

float AeroSrgbChannelToLinear(float c) {
    if (c <= 0.0) {
        return 0.0;
    }
    if (c <= 0.04045) {
        return c / 12.92;
    }
    return pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

float3 AeroSrgbToLinear(float3 c) {
    return float3(
        AeroSrgbChannelToLinear(c.x),
        AeroSrgbChannelToLinear(c.y),
        AeroSrgbChannelToLinear(c.z)
    );
}

float AeroLinearChannelToSrgb(float c) {
    if (c <= 0.0) {
        return 0.0;
    }
    if (c <= 0.0031308) {
        return c * 12.92;
    }
    return 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
}

float3 AeroLinearToSrgb(float3 c) {
    return float3(
        AeroLinearChannelToSrgb(c.x),
        AeroLinearChannelToSrgb(c.y),
        AeroLinearChannelToSrgb(c.z)
    );
}

float3 AeroLinearRec709ToRec2020(float3 c) {
    return float3(
        0.627404 * c.x + 0.329283 * c.y + 0.043313 * c.z,
        0.069097 * c.x + 0.919540 * c.y + 0.011362 * c.z,
        0.016391 * c.x + 0.088013 * c.y + 0.895595 * c.z
    );
}

float AeroLinearNitsToPqChannel(float nits) {
    if (nits <= 0.0) {
        return 0.0;
    }
    float y = clamp(nits / 10000.0, 0.0, 1.0);
    float m1 = 2610.0 / 16384.0;
    float m2 = (2523.0 / 4096.0) * 128.0;
    float c1 = 3424.0 / 4096.0;
    float c2 = (2413.0 / 4096.0) * 32.0;
    float c3 = (2392.0 / 4096.0) * 32.0;
    float ym1 = pow(max(y, 0.0), m1);
    float num = c1 + c2 * ym1;
    float den = 1.0 + c3 * ym1;
    return clamp(pow(max(num / den, 0.0), m2), 0.0, 1.0);
}

float3 AeroLinearNitsToPq2084(float3 nits) {
    return float3(
        AeroLinearNitsToPqChannel(nits.x),
        AeroLinearNitsToPqChannel(nits.y),
        AeroLinearNitsToPqChannel(nits.z)
    );
}

float4 AeroEncodeOutputPremul(float4 premulCol, uint encoding, float paperWhiteNits, bool inputIsLinear) {
    float a = clamp(premulCol.w, 0.0, 1.0);
    if (encoding == 0u) {
        if (!inputIsLinear) {
            return premulCol;
        }
        float3 straight = (a > 1e-4) ? (premulCol.xyz / a) : float3(0.0, 0.0, 0.0);
        return float4(AeroLinearToSrgb(max(straight, float3(0.0, 0.0, 0.0))) * a, a);
    }

    float3 linearPremul = premulCol.xyz;
    if (!inputIsLinear) {
        float3 straightSrgb = (a > 1e-4) ? (premulCol.xyz / a) : float3(0.0, 0.0, 0.0);
        linearPremul = AeroSrgbToLinear(max(straightSrgb, float3(0.0, 0.0, 0.0))) * a;
    }
    if (encoding == 1u) {
        return float4(linearPremul, a);
    }

    float safeWhite = (paperWhiteNits > 0.0) ? clamp(paperWhiteNits, 1.0, 10000.0) : 200.0;
    if (encoding == 2u) {
        float scScale = ((paperWhiteNits > 0.0) ? clamp(paperWhiteNits, 1.0, 10000.0) : 80.0) / 80.0;
        return float4(linearPremul * scScale, a);
    }

    float3 straightLin = (a > 1e-4) ? max(linearPremul / a, float3(0.0, 0.0, 0.0)) : float3(0.0, 0.0, 0.0);
    float3 rec2020 = max(AeroLinearRec709ToRec2020(straightLin), float3(0.0, 0.0, 0.0));
    float3 pq = AeroLinearNitsToPq2084(rec2020 * safeWhite);
    return float4(pq * a, a);
}

float AeroSdRoundedBox(float2 p, float2 b, float r) {
    float cr = min(r, min(b.x, b.y));
    float2 q = abs(p) - b + float2(cr, cr);
    return min(max(q.x, q.y), 0.0) + length(max(q, float2(0.0, 0.0))) - cr;
}

// r = float4(tr, br, tl, bl)
float AeroSdRoundedBox4(float2 p, float2 b, float4 r) {
    float2 selX = (p.x > 0.0) ? r.xy : r.zw;
    float cr = (p.y > 0.0) ? selX.y : selX.x;
    cr = min(cr, min(b.x, b.y));
    float2 q = abs(p) - b + float2(cr, cr);
    return min(max(q.x, q.y), 0.0) + length(max(q, float2(0.0, 0.0))) - cr;
}

float AeroMedian3(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

float AeroSdEllipseApprox(float2 p, float2 ab) {
    float2 safeAb = max(ab, float2(0.5, 0.5));
    float2 q = p / safeAb;
    float k0 = length(q);
    if (k0 < 1e-4) {
        return -min(safeAb.x, safeAb.y);
    }
    float k1 = length(q / safeAb);
    return k0 * (k0 - 1.0) / max(k1, 1e-5);
}

#endif
