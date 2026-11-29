#include "AeroCommon.hlsli"

cbuffer UserParams : register(b1) {
    float4 u_ScaleTimeSeed;   // x = sx, y = sy, z = timeSec, w = seed
    float4 u_BaseColorRgba;   // straight r, g, b, a
    float4 u_ViewportAndMode; // x = vw, y = vh, z = tileWrap (0/1), w = hasMask (0/1)
    float4 u_PlasmaUvXform;   // xy = uvOffset, zw = uvScale (quadNormUv -> plasma normP)
};

Texture2D<float4> u_CustomTex0     : register(t0);
Texture2D<float4> u_CustomTex1     : register(t1);
SamplerState      u_CustomSampler0 : register(s0);
SamplerState      u_CustomSampler1 : register(s1);

AeroPixelInput VSMain(AeroVertexInput vin) {
    return AeroBuildVertex(vin);
}

uint PlasmaHashLattice3D(int ix, int iy, int iz, uint seed) {
    uint h = uint(ix) * 374761393u +
             uint(iy) * 668265263u +
             uint(iz) * 2147483647u +
             seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float PlasmaGrad3D(uint h, float x, float y, float z) {
    uint g = h & 15u;
    if (g == 0u)  return  x + y;
    if (g == 1u)  return -x + y;
    if (g == 2u)  return  x - y;
    if (g == 3u)  return -x - y;
    if (g == 4u)  return  x + z;
    if (g == 5u)  return -x + z;
    if (g == 6u)  return  x - z;
    if (g == 7u)  return -x - z;
    if (g == 8u)  return  y + z;
    if (g == 9u)  return -y + z;
    if (g == 10u) return  y - z;
    if (g == 11u) return -y - z;
    if (g == 12u) return  y + x;
    if (g == 13u) return -y + z;
    if (g == 14u) return  y - x;
    return -y - z;
}

float PlasmaPerlin3D(float x, float y, float z, uint seed) {
    float flX = floor(x);
    float flY = floor(y);
    float flZ = floor(z);
    int x0 = int(flX);
    int y0 = int(flY);
    int z0 = int(flZ);
    float fx = x - flX;
    float fy = y - flY;
    float fz = z - flZ;
    float ux = fx * fx * fx * (fx * (fx * 6.0 - 15.0) + 10.0);
    float uy = fy * fy * fy * (fy * (fy * 6.0 - 15.0) + 10.0);
    float uz = fz * fz * fz * (fz * (fz * 6.0 - 15.0) + 10.0);

    float n000 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0,     z0,     seed), fx,       fy,       fz);
    float n100 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0,     z0,     seed), fx - 1.0, fy,       fz);
    float n010 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0 + 1, z0,     seed), fx,       fy - 1.0, fz);
    float n110 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0 + 1, z0,     seed), fx - 1.0, fy - 1.0, fz);
    float n001 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0,     z0 + 1, seed), fx,       fy,       fz - 1.0);
    float n101 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0,     z0 + 1, seed), fx - 1.0, fy,       fz - 1.0);
    float n011 = PlasmaGrad3D(PlasmaHashLattice3D(x0,     y0 + 1, z0 + 1, seed), fx,       fy - 1.0, fz - 1.0);
    float n111 = PlasmaGrad3D(PlasmaHashLattice3D(x0 + 1, y0 + 1, z0 + 1, seed), fx - 1.0, fy - 1.0, fz - 1.0);

    float nx00 = lerp(n000, n100, ux);
    float nx10 = lerp(n010, n110, ux);
    float nx01 = lerp(n001, n101, ux);
    float nx11 = lerp(n011, n111, ux);
    float nxy0 = lerp(nx00, nx10, uy);
    float nxy1 = lerp(nx01, nx11, uy);
    return lerp(nxy0, nxy1, uz);
}

float4 CustomBrushMain(AeroPixelInput pin) : SV_Target {
    float maskAlpha = (u_ViewportAndMode.w > 0.5)
        ? u_CustomTex0.SampleLevel(u_CustomSampler0, pin.uvOrLocal, 0.0).w
        : 1.0;
    if (maskAlpha <= 0.0005 || pin.color.w <= 0.0005) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 normP = pin.quadNormUv * u_PlasmaUvXform.zw + u_PlasmaUvXform.xy;
    if (u_ViewportAndMode.z > 0.5) {
        normP = normP - floor(normP);
    } else if (normP.x < 0.0 || normP.x > 1.0 || normP.y < 0.0 || normP.y > 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float vw = clamp(u_ViewportAndMode.x, 32.0, 512.0);
    float vh = clamp(u_ViewportAndMode.y, 16.0, 512.0);
    float pxF = clamp(normP.x * vw - 0.5, 0.0, max(0.0, vw - 1.0));
    float pyF = clamp(normP.y * vh - 0.5, 0.0, max(0.0, vh - 1.0));

    uint seedU = uint(int(floor(u_ScaleTimeSeed.w + 0.5)));
    uint seedW1 = seedU * 3u + 11u;
    uint seedW2 = seedU * 5u + 29u;
    uint seedN0 = seedU * 7u + 53u;
    uint seedN1 = seedU * 11u + 97u;
    float seedOx = float((seedU * 17u) % 997u) * 0.37;
    float seedOy = float((seedU * 31u) % 997u) * 0.43;

    float invSx = 0.88 / max(4.0, u_ScaleTimeSeed.x);
    float invSy = 0.88 / max(4.0, u_ScaleTimeSeed.y);
    float tz = u_ScaleTimeSeed.z * 0.55;
    float driftX = u_ScaleTimeSeed.z * 0.35;
    float driftY = -u_ScaleTimeSeed.z * 0.18;

    float x = (pxF + 0.5) * invSx + seedOx + driftX;
    float y = (pyF + 0.5) * invSy + seedOy + driftY;
    float wx = PlasmaPerlin3D(x * 0.65, y * 0.65, tz * 0.80, seedW1);
    float wy = PlasmaPerlin3D(x * 0.65 + 13.7, y * 0.65 + 7.3, tz * 0.80 + 5.1, seedW2);
    float n0 = PlasmaPerlin3D(x + wx * 0.60, y + wy * 0.60, tz, seedN0);
    float n1 = 0.10 * PlasmaPerlin3D(x * 1.40 - wx * 0.20, y * 1.40 + wy * 0.20, tz * 1.20 + 9.4, seedN1);
    float field = n0 + n1;

    float band = abs(sin(field * 3.5 + 0.40));
    float haloRaw = clamp(1.0 - band / 0.68, 0.0, 1.0);
    float halo = haloRaw * haloRaw * (3.0 - 2.0 * haloRaw);
    float plasmaAlpha = clamp(halo * 1.15, 0.0, 1.0);
    float boost = 1.0 + 0.35 * halo;
    float coreT = clamp(1.0 - band / 0.28, 0.0, 1.0);
    float hotCore = coreT * coreT * (3.0 - 2.0 * coreT) * 0.42;

    float3 cRgb = clamp(u_BaseColorRgba.xyz * boost, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
    float3 plasmaRgb = cRgb + (float3(1.0, 1.0, 1.0) - cRgb) * hotCore;
    float outA = clamp(u_BaseColorRgba.w * plasmaAlpha, 0.0, 1.0) * maskAlpha * pin.color.w;
    float3 premulRgb = plasmaRgb * pin.color.xyz * outA;
    return AeroEncodeOutputPremul(float4(premulRgb, outA), u_OutputEncoding, u_PaperWhiteNits, false);
}
