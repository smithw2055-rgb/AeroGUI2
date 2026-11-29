cbuffer Scene3DCB : register(b0) {
    float4 mvpRow0;
    float4 mvpRow1;
    float4 mvpRow2;
    float4 mvpRow3;
    float4 modelRow0;
    float4 modelRow1;
    float4 modelRow2;
    float4 modelRow3;
    float4 lightDir;
    float4 tintColor;
    uint useTexture;
    float3 pad0;
};

Texture2D<float4> u_ScreenTex : register(t0);
SamplerState u_ScreenSampler : register(s0);

struct VSInput {
    float3 pos : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

struct PSInput {
    float4 svPos : SV_Position;
    float3 worldNormal : TEXCOORD0;
    float2 uv : TEXCOORD1;
    float4 color : COLOR0;
};

PSInput VSMain(VSInput vin) {
    PSInput vout;
    float4 p = float4(vin.pos, 1.0f);
    vout.svPos = float4(
        dot(mvpRow0, p),
        dot(mvpRow1, p),
        dot(mvpRow2, p),
        dot(mvpRow3, p));

    float4 n = float4(vin.normal, 0.0f);
    vout.worldNormal = normalize(float3(
        dot(modelRow0, n),
        dot(modelRow1, n),
        dot(modelRow2, n)));
    vout.uv = vin.uv;
    vout.color = vin.color * tintColor;
    return vout;
}

float4 PSMain(PSInput pin) : SV_Target {
    if (useTexture != 0u) {
        float4 texCol = u_ScreenTex.Sample(u_ScreenSampler, pin.uv);
        // Diegetic monitor screen: emissive boost + subtle scanline vignette
        float scan = 0.94f + 0.06f * sin(pin.uv.y * 240.0f);
        float3 rgb = texCol.rgb * scan * tintColor.rgb;
        return float4(rgb, 1.0f);
    }

    float3 n = normalize(pin.worldNormal);
    float3 l = normalize(lightDir.xyz);
    float ndotl = saturate(dot(n, l));
    float3 hemi = lerp(float3(0.14f, 0.17f, 0.24f), float3(0.35f, 0.42f, 0.55f), n.y * 0.5f + 0.5f);
    float3 lit = pin.color.rgb * (hemi + 0.85f * ndotl);
    return float4(lit, pin.color.a);
}
