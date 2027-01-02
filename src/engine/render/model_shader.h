// HLSL of model.cpp, compiled when the application starts.
#pragma once
#include "engine/render/model.h"

const char* const kFxModel = R"(
cbuffer Q : register(b0) {
    row_major float4x4 vp;
    float4 eye, sun, light;
    float4 mark[128];
};

cbuffer O : register(b1) { row_major float4x4 bone[256]; };
cbuffer M : register(b2) { float4 tint, uses; };
Texture2D tColor : register(t0);
Texture2D tNor : register(t1);
Texture2D tMra : register(t2);
Texture2D tAem : register(t3);
SamplerState s0 : register(s0);

struct V {
    float4 p : SV_Position;
    float3 w : W;
    float3 n : N;
    float2 uv : T;
};

V vs(float3 p : P, float3 n : N, float2 uv : T, uint4 o : O, float4 k : K) {
    row_major float4x4 m = bone[o.x] * k.x + bone[o.y] * k.y + bone[o.z] * k.z + bone[o.w] * k.w;
    V r;
    r.w = mul(float4(p, 1), m).xyz;
    r.n = mul(n, (float3x3)m);
    r.uv = uv;
    r.p = mul(vp, float4(r.w, 1));
    return r;
}

float4 ps(V i) : SV_Target {
    float4 t = uses.x > 0 ? tColor.Sample(s0, i.uv) : 1;
    if (uses.w == 1) clip(t.a - .33);
    float3 n = normalize(i.n), v = normalize(eye.xyz - i.w);
    if (uses.y > 0) {
        float2 q = tNor.Sample(s0, i.uv).xy * 2 - 1;
        float3 dp1 = ddx(i.w), dp2 = ddy(i.w);
        float2 d1 = ddx(i.uv), d2 = ddy(i.uv);
        float3 a = cross(dp2, n), b = cross(n, dp1), T = a * d1.x + b * d2.x, B = a * d1.y + b * d2.y;
        float k = max(dot(T, T), dot(B, B));
        if (k > 1e-14) n = normalize(T * q.x / sqrt(k) + B * q.y / sqrt(k) + n * sqrt(saturate(1 - dot(q, q))));
    }
    float3 m = uses.z > 0 ? tMra.Sample(s0, i.uv).rgb : float3(0, .55, .5), color = t.rgb * tint.rgb,
        aem = tint.a > 0 ? tAem.Sample(s0, i.uv).rgb : float3(1, 0, 0), H = normalize(sun.xyz + v);
    float a2 = pow(clamp(m.g, .15, 1), 4), nh = saturate(dot(n, H)), D = a2 / (3.14159 * pow(nh * nh * (a2 - 1) + 1, 2));
    float3 F0 = lerp(uses.z > 1 ? .08 * m.b : .04, color, m.r);
    float3 sky = lerp(float3(.42, .36, .32), float3(.62, .68, .82), n.z * .5 + .5),
        solar = float3(1, .72, .42) * saturate(dot(n, sun.xyz)) * sun.w * light.x * 1.6;
    float3 ref = reflect(-v, n), amb = lerp(float3(.20, .17, .15), float3(.75, .85, 1.05), smoothstep(-.35, .55, ref.z));
    float fr = pow(1 - saturate(dot(n, v)), 5) * (1 - m.g);
    float3 c = color * (1 - m.r) * (sky * light.y * 1.1 * aem.r + solar) + F0 * min(D, 8) * .25 * solar
        + (F0 * .65 + (1 - F0) * fr * .25) * lerp(sky, amb, 1 - m.g) * light.y * aem.r + t.rgb * aem.g * 2
        + (tint.a < 0 ? tint.rgb * 1.5 : 0);
    return float4(c * 1.1, 1);
}

struct VM {
    float4 p : SV_Position;
    float2 q : T;
};

VM vsM(uint v : SV_VertexID, uint i : SV_InstanceID) {
    // shot mark: a 5 uu square resting on the surface
    float3 n = mark[i * 2 + 1].xyz, a = normalize(cross(n, abs(n.z) < .9 ? float3(0, 0, 1) : float3(1, 0, 0))), b = cross(n, a);
    float2 c = float2(v == 1 || v == 2 || v == 4, v == 2 || v == 4 || v == 5) * 2 - 1;
    VM o;
    o.q = c;
    o.p = mul(vp, float4(mark[i * 2].xyz + n * .6 + (a * c.x + b * c.y) * 2.5, 1));
    return o;
}

struct VC {
    float4 p : SV_Position;
    float2 q : T;
    float f : F;
};

VC vsC(uint v : SV_VertexID) {
    // flash: a square facing the camera, drawn by us
    float2 c = float2(v == 1 || v == 2 || v == 4, v == 2 || v == 4 || v == 5) * 2 - 1;
    float s = sin(mark[1].x), k = cos(mark[1].x);
    VC o;
    o.q = float2(c.x * k - c.y * s, c.x * s + c.y * k);
    o.f = mark[1].y;
    float4 p = mul(vp, float4(mark[0].xyz, 1));
    p.xy += c * float2(mark[1].w, 1) * mark[0].w * p.w;
    o.p = p;
    return o;
}

float4 psC(VC i) : SV_Target {
    float r = length(i.q), a = atan2(i.q.y, i.q.x), p = pow(abs(cos(a * 2.5)), 6) * .7 + .3;
    float b = saturate(1 - r / p), n = saturate(1 - r * 3);
    return float4((float3(1, .55, .18) * b * b * 1.4 + float3(1, .9, .7) * n) * i.f, 1);
}

// Enemy highlight. The curve is a reference measurement.
// a hair in front, so it does not fight with the body
V vsR(float3 p : P, float3 n : N, float2 uv : T, uint4 o : O, float4 k : K) {
    V r = vs(p, n, uv, o, k);
    r.p.z *= 1.0004;
    return r;
}

float falloff(float u) {
    // 1 at the edge; falls between points 15 and 26 of a 32 entry table
    static const float t[14] = {1, .980, .875, .765, .659, .553, .447, .341, .235, .125, .020, 0, 0, 0};
    float x = clamp(saturate(u) * 32 - .5 - 15, 0, 12);
    int i = int(x);
    return lerp(t[i], t[i + 1], x - i);
}

float4 psR(V i) : SV_Target {
    float3 n = normalize(i.n), d = eye.xyz - i.w;
    float dist = length(d) / 100, distant = mark[1].y * smoothstep(5, 30, dist);
    float edge = min(1, abs(dot(n, d / (dist * 100))) * 1.25 / mark[1].x),
        a = falloff(.3 + .8 * edge - .15 * distant - .05 * max(n.z, 0)) * (1 + .6 * distant);
    a *= lerp(.25, 1, smoothstep(-.95, -.35, n.z)) * lerp(.5, 1, smoothstep(.14, .56, (i.w.z - mark[1].z) / 180));
    a = saturate(a) * mark[0].w;
    return float4(mark[0].rgb * a, a);
}

float4 psM(VM i) : SV_Target {
    float r = length(i.q);
    return float4(.02, .018, .016, saturate((1 - r) * 3) * .9);
}
)";
