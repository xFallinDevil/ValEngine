// HLSL of scene.cpp, compiled when the application starts.
// Supports 4 quality tiers via sun.w: 0=Low, 1=Medium, 2=VALORANT Max, 3=Ultra+.
#pragma once

static const char* kFx = R"(
// light: sun, ambient, exposure, study(w); eye.w: Light::open; sun.w: quality(0..3); sunColor.w: bit0=reflCube, bit1=dynShadow
cbuffer Q : register(b0) {
    row_major float4x4 vp, vpS, vpSDyn;
    float4 eye, sun, sunColor, light, indirect, nv0, nv1, nv2;
};

// uses: color, normal, mra, cutout; ao.w: glow; tint.w: blend power; xn: Low Brightness, Metallic, Roughness, AO
cbuffer M : register(b1) {
    float4 tint, tint2, ao;
    float4 uses, uses2;
    int4 op;
    float4 xm, xn, xa, xb, xl;
};

struct Piece {
    float4 a, b, c;
    float4 lightUv, e0, s0, e1, s1;
    int colors, light, ao, glow;
};

StructuredBuffer<Piece> pieces : register(t8);
Buffer<float4> colors : register(t9);
Texture2D tColor : register(t0);
Texture2D tNor : register(t1);
Texture2D tMra : register(t2);
Texture2D tS : register(t3);
Texture2D tLight : register(t4);
Texture2D tColor2 : register(t5);
Texture2D tNor2 : register(t6);
Texture2D tMra2 : register(t7);
Texture2D tTo : register(t10);
TextureCube tRefl : register(t11);
Texture2D tSDyn : register(t13);
SamplerState s0 : register(s0);
SamplerComparisonState s1 : register(s1);
SamplerState s2 : register(s2);

struct E {
    float3 p : P;
    float3 n : N;
    float2 uv : T;
    float2 l : L;
    uint id : I;
    uint v : SV_VertexID;
};

struct V {
    float4 p : SV_Position;
    float3 w : W;
    float3 n : N;
    float2 uv : T;
    float2 l : L;
    float4 color : C;
    nointerpolation uint id : I;
    nointerpolation uint mirrored : M;
};

float3 world(Piece e, float3 v, float k) {
    return float3(dot(e.a, float4(v, k)), dot(e.b, float4(v, k)), dot(e.c, float4(v, k)));
}

V vs(E q) {
    Piece e = pieces[q.id];
    V o;
    o.w = world(e, q.p, 1);
    o.uv = q.uv;
    o.p = mul(vp, float4(o.w, 1));
    o.id = q.id;
    o.l = q.l * e.lightUv.xy + e.lightUv.zw;
    o.color = e.colors >= 0 ? colors[e.colors + q.v] : float4(1, 1, 1, 1);
    float3 x = float3(e.a.x, e.b.x, e.c.x), y = float3(e.a.y, e.b.y, e.c.y), z = float3(e.a.z, e.b.z, e.c.z);
    float d = dot(cross(x, y), z) < 0 ? -1 : 1;
    o.n = d * (cross(y, z) * q.n.x + cross(z, x) * q.n.y + cross(x, y) * q.n.z);
    o.mirrored = d < 0;
    return o;
}

static const float2 kPoisson16[16] = {
    {-0.94201624, -0.39906216}, { 0.94558609, -0.76890725}, {-0.09418410, -0.92938870}, { 0.34495938,  0.29387760},
    {-0.91588581,  0.45771432}, {-0.81544232, -0.87912464}, {-0.38277543,  0.27676845}, { 0.97484398,  0.75648379},
    { 0.44323325, -0.97511554}, { 0.53742981, -0.47373420}, {-0.26496911, -0.41893023}, { 0.79197514,  0.19090188},
    {-0.24188840,  0.99706507}, {-0.81409955,  0.91437590}, { 0.19984126,  0.78641367}, { 0.14383161, -0.14100790}
};

float shadow(float3 w, float3 n, float2 sp, int qual) {
    float4 q = mul(vpS, float4(w + n * 6, 1));
    float2 uv = q.xy * float2(.5, -.5) + .5;
    if (any(uv != saturate(uv))) return 1;
    if (qual >= 3) {
        float ang = 6.2831853 * frac(52.9829189 * frac(dot(sp, float2(0.06711056, 0.00583715))));
        float ca = cos(ang), sa = sin(ang);
        float2x2 rot = float2x2(ca, -sa, sa, ca);
        float rad = 2.35 / 8192.0;
        float r = 0;
        [unroll] for (int k = 0; k < 16; k++)
            r += tS.SampleCmpLevelZero(s1, uv + mul(rot, kPoisson16[k]) * rad, q.z - .00045);
        return r * (1.0 / 16.0);
    }
    float r = 0;
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) r += tS.SampleCmpLevelZero(s1,
        uv + float2(x, y) / 8192., q.z - .0004);
    return r / 9;
}

float dynShadow(float3 w, float3 n, float2 sp, int qual) {
    float4 q = mul(vpSDyn, float4(w + n * 4, 1));
    float2 uv = q.xy * float2(.5, -.5) + .5;
    if (any(uv != saturate(uv)) || q.z <= 0 || q.z >= 1) return 1;
    if (qual >= 3) {
        float ang = 6.2831853 * frac(52.9829189 * frac(dot(sp, float2(0.06711056, 0.00583715))));
        float ca = cos(ang), sa = sin(ang);
        float2x2 rot = float2x2(ca, -sa, sa, ca);
        float rad = 2.6 / 2048.0;
        float r = 0;
        [unroll] for (int k = 0; k < 16; k++)
            r += tSDyn.SampleCmpLevelZero(s1, uv + mul(rot, kPoisson16[k]) * rad, q.z - .0006);
        return r * (1.0 / 16.0);
    }
    float r = 0;
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++)
        r += tSDyn.SampleCmpLevelZero(s1, uv + float2(x, y) / 2048.0, q.z - .0005);
    return r / 9.0;
}

float3 fog(float3 c, float3 w) {
    float3 r = w - eye.xyz;
    float d = length(r), res = d - nv0.w;
    if (nv0.x <= 0 || res <= 0) return c;
    float ex = nv0.w / d, q = max(-127, nv0.y * r.z * (1 - ex)), den = nv0.x * exp2(-nv0.y * (eye.z + r.z * ex - nv0.z));
    float t = max(saturate(exp2(-den * res * (abs(q) > .01 ? (1 - exp2(-q)) / q : .693147 - .240227 * q))), 1 - nv1.w);
    float3 fogCol = nv1.rgb;
    int qual = int(sun.w + .5);
    if (qual >= 2 && dot(nv2.rgb, nv2.rgb) > 1e-6) {
        float sunDot = saturate(dot(r / max(d, 1e-4), sun.xyz));
        float scatter = pow(sunDot, max(nv2.w, 2.0));
        fogCol += nv2.rgb * scatter * (qual >= 3 ? 1.15 : 0.85);
    }
    return c * t + fogCol * (1 - t);
}

float weight(float va, float ta, float m, float p) {
    float q = (op.x & 4 ? va * (1 + ta * m) : ta * m);
    return q <= 0 ? 0 : min(1, pow(q, p));
}

float3 bakedLight(Piece e, float2 uv) {
    float4 a = tLight.Sample(s2, uv * float2(1, .5));
    return max(0, (exp2(a.w * e.e0.w + e.s0.w) - .01858136) * (a.rgb * a.rgb * e.e0.rgb + e.s0.rgb));
}

float3 perturbNormal(float3 n, float3 w, float2 uv, float3 mapN) {
    float3 dp1 = ddx(w), dp2 = ddy(w);
    float2 duv1 = ddx(uv), duv2 = ddy(uv);
    float3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float m2 = max(dot(T, T), dot(B, B));
    if (m2 < 1e-8) return n;
    float invmax = rsqrt(m2);
    return normalize(T * (mapN.x * invmax) + B * (mapN.y * invmax) + n * mapN.z);
}

float3 decodeNormal(float2 rg) {
    float2 xy = rg * 2.0 - 1.0;
    return float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
}

float3 fresnelSchlickRough(float cosTheta, float3 F0, float rough) {
    return F0 + (max((1.0 - rough).xxx, F0) - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float ggxSpec(float3 n, float3 v, float3 l, float rough, float3 F0, out float3 F) {
    float3 h = normalize(v + l);
    float NoL = saturate(dot(n, l)), NoV = max(dot(n, v), 1e-4), NoH = saturate(dot(n, h)), VoH = saturate(dot(v, h));
    float a = max(rough * rough, 0.004);
    float a2 = a * a;
    float d = NoH * NoH * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d + 1e-6);
    float k = (rough + 1.0) * (rough + 1.0) * 0.125;
    float G = (NoV / (NoV * (1.0 - k) + k)) * (NoL / (NoL * (1.0 - k) + k));
    F = F0 + (1.0 - F0) * pow(1.0 - VoH, 5.0);
    return D * G / (4.0 * NoV * NoL + 1e-4) * NoL;
}

float4 ps(V i, bool front : SV_IsFrontFace) : SV_Target {
    if ((op.x & 4194304) && front != (i.mirrored != 0)) discard;
    int qual = int(sun.w + .5);
    Piece e = pieces[i.id];
    float4 t = uses.x > 0 ? tColor.Sample(s0, i.uv) : float4(1, 1, 1, 1);
    if (uses.w == 1) clip(t.a - .33);
    if (op.x & 524288) t = float4(t.aaa, t.b);
    if (uses.w == 3) return float4((fog(t.rgb, i.w)), 1);
    float3 geoN = normalize(i.n), v = normalize(eye.xyz - i.w);
    if (e.light < 0 && dot(geoN, v) < 0) geoN = -geoN;
    float3 color = t.rgb * tint.rgb;
    float blendK = 0;
    float2 uvB = i.uv * xm.w;
    if (op.x & 2) {
        float4 b = uses2.x > 0 ? tColor2.Sample(s0, uvB) : float4(1, 1, 1, 1);
        float ta = op.x & 2048 && uses2.x > 0 ? tColor2.Sample(s0, i.uv).a : t.a;
        if (op.x & 16) ta = 1 - ta;
        blendK = weight(i.color.a, ta, xm.x, tint.w);
        if (op.x & 512) color = lerp(color, op.x & 1024 ? tint2.rgb : b.rgb * tint2.rgb, blendK);
    }
    float3 n = geoN;
    bool hasNor = false;
    if (qual >= 1 && (uses.y > 0 || ((op.x & 2) && uses2.y > 0))) {
        float3 nA = uses.y > 0 ? decodeNormal(tNor.Sample(s0, i.uv).rg) : float3(0, 0, 1);
        float3 mapN = nA;
        if (op.x & 2) {
            float3 nB = (op.x & 128) ? float3(0, 0, 1)
                : ((op.x & 256) && uses2.y > 0 ? decodeNormal(tNor2.Sample(s0, uvB).rg) : float3(0, 0, 1));
            mapN = normalize(lerp(nA, nB, blendK));
        }
        n = perturbNormal(geoN, i.w, i.uv, mapN);
        hasNor = true;
    }
    float oc = 0;
    if (e.ao >= 0) {
        oc = tTo.Sample(s2, i.l).r;
        oc *= oc;
    }
    color = lerp(color, ao.rgb, oc);
    if (op.x & 1) color *= i.color.rgb;
    color = saturate(color * xn.x);
    float3 l = 0;
    float dark = 1;
    float bakedY = 0;
    if (e.light >= 0) {
        l = bakedLight(e, i.l);
        bakedY = dot(l, float3(.3, .59, .11));
        float base = min(bakedY, .6);
        l *= (base * light.y + (bakedY - base) * light.x) / max(bakedY, 1e-4) * indirect.rgb;
        if (qual >= 1 && hasNor) {
            float4 dirRaw = tLight.Sample(s2, i.l * float2(1, .5) + float2(0, .5));
            float3 sh = dirRaw.rgb * e.e1.rgb + e.s1.rgb;
            float shW = max(dirRaw.w * e.e1.w + e.s1.w, 0.25);
            float dirDot = saturate(dot(sh, n) / shW + 0.30);
            l *= lerp(0.70, 1.18, dirDot);
        }
        dark = eye.w > 1 ? 1 - smoothstep(.02, .45, bakedY) : 0;
        if (dot(geoN, v) < 0) { geoN = -geoN; n = -n; }
    }
    float shVis = 1;
    if (dark > 0 || qual >= 2) shVis = shadow(i.w, geoN, i.p.xy, qual);
    int flags = int(sunColor.w + .5);
    bool hasRefl = (flags & 1) != 0;
    bool hasDynSh = (flags & 2) != 0;
    float sunFacing = saturate(dot(geoN, sun.xyz) * 3.5);
    float sunShare = e.light >= 0 ? smoothstep(0.16, 0.60, bakedY) * sunFacing : sunFacing;
    if (hasDynSh && qual >= 2 && sunShare > 0.01) {
        float dSh = dynShadow(i.w, geoN, i.p.xy, qual);
        l *= lerp(1.0, 0.42, (1.0 - dSh) * sunShare);
        shVis = min(shVis, dSh);
    }
    if (dark > 0) {
        float3 sky = lerp(float3(.46, .42, .38), float3(.72, .84, 1), n.z * .5 + .5);
        if (e.light >= 0) sky *= float3(1.3, 1.45, 1.9);
        l = lerp(l, sunColor.rgb * saturate(dot(n, sun.xyz)) * shVis * light.x * 2 + sky * light.y * .35 * eye.w, dark);
    }
    float metal = saturate(xn.y);
    float rough = saturate(xn.z);
    float matAo = 1.0;
    if (qual >= 2) {
        float3 mraA = uses.z > 0 ? tMra.Sample(s0, i.uv).rgb : float3(metal, rough, 1.0);
        float rA = uses.z > 0 ? clamp(mraA.g * xa.x, xa.y, xa.z) : rough;
        float mA = uses.z > 0 ? mraA.r : metal;
        float aA = uses.z > 0 ? mraA.b : 1.0;
        if ((op.x & 2) && uses2.z > 0) {
            float3 mraB = tMra2.Sample(s0, uvB).rgb;
            float rB = clamp(mraB.g * xb.x, xb.y, xb.z);
            rA = lerp(rA, rB, blendK);
            mA = lerp(mA, mraB.r, blendK);
            aA = lerp(aA, mraB.b, blendK);
        }
        rough = clamp(rA, 0.12, 0.96);
        metal = saturate(mA);
        matAo = lerp(1.0, saturate(aA), qual >= 3 ? 0.72 : 0.55);
    }
    float3 c;
    if (op.x & 262144)
        c = color;
    else {
        if (xb.w > 0 && xb.w <= .99) l += saturate(xb.w - dot(l, float3(.3, .59, .11))) * xl.rgb;
        // Subtle sunlit normal relief micro-contrast on Ultra+ without touching shadowed interiors
        if (qual >= 3 && hasNor && sunShare > 0.02) {
            float micro = clamp((dot(n, sun.xyz) - dot(geoN, sun.xyz)) * 0.45, -0.14, 0.18);
            l *= 1.0 + micro * sunShare * shVis;
        }
        c = color * (1 - metal) * l * matAo;
        if (qual >= 2) {
            float3 F0 = lerp(float3(0.035, 0.035, 0.035), color, metal);
            float specMult = clamp(xa.w, 0.25, 1.5) * (qual >= 3 ? 0.85 : 0.70);
            float3 Fdir;
            float spec = ggxSpec(n, v, sun.xyz, rough, F0, Fdir);
            c += Fdir * spec * sunColor.rgb * shVis * sunShare * light.x * specMult * 0.65;
            if (hasRefl) {
                float lightLuma = dot(l, float3(.3, .59, .11));
                // Strictly zero sky IBL inside shaded overhangs/archways; scales cleanly with real illumination & metalness
                float envMask = smoothstep(0.10, 0.62, lightLuma) * matAo * (1.0 - oc * 0.75);
                if (envMask > 0.005) {
                    float3 reflDir = reflect(-v, n);
                    float3 env = min(tRefl.SampleLevel(s0, reflDir, rough * 6.5).rgb, float3(2.2, 2.2, 2.2));
                    float NoV = saturate(dot(n, v));
                    float3 Fibl = fresnelSchlickRough(NoV, F0, rough);
                    float surfScale = lerp(0.11, 0.42, metal) * (qual >= 3 ? 1.15 : 1.0);
                    c += env * Fibl * envMask * specMult * surfScale;
                }
            }
        }
    }
    if (op.x & 8) {
        if (op.x & 2) c += t.rgb * t.a * ao.w;
        else {
            float k = t.a * ao.w;
            float3 g = e.glow ? float3(e.glow >> 20 & 1023, e.glow >> 10 & 1023, e.glow & 1023) / 102.3 : tint2.rgb;
            c = (op.x & 1048576 ? 0 : c) + (k > 0 ? min(pow(k, tint.w), 1) * g : 0);
        }
    }
    if (light.w > 0 && light.w < 10) {
        float3 d = light.w == 1 ? (e.light >= 0 ? bakedLight(e, i.l) : float3(1, 0, 1)) * .5 : light.w == 2 ? color
            : light.w == 3 ? i.color.rgb : light.w == 4 ? i.color.aaa : light.w == 5 ? t.aaa : light.w == 6 ? n * .5 + .5
            : oc.xxx;
        return float4(pow(saturate(d), 1 / 2.2), 1);
    }
    float opacity = op.x & 2097152 ? weight(i.color.a, t.a, tint2.w, tint.w) : t.a * tint2.w * (op.x & 4 ? i.color.a : 1);
    return float4((fog(c, i.w)), uses.w == 2 ? opacity : 1);
}

float4 vsS(E e, out float2 uv : T) : SV_Position {
    uv = e.uv;
    return mul(vpS, float4(world(pieces[e.id], e.p, 1), 1));
}

void psS(float4 p : SV_Position, float2 uv : T) { if (uses.w == 1) clip(tColor.Sample(s0, uv).a - .33); }

float4 vsC(uint i : SV_VertexID, out float3 d : D) : SV_Position {
    float2 q = float2((i << 1) & 2, i & 2) * 2 - 1;
    float3 f = float3(vp[3].xyz), x = vp[0].xyz, y = vp[1].xyz;
    d = f + x / dot(x, x) * q.x + y / dot(y, y) * q.y;
    return float4(q, 0, 1);
}

float4 psC(float4 p : SV_Position, float3 d : D) : SV_Target {
    d = normalize(d);
    float3 c = lerp(float3(.62, .74, .86), float3(.16, .36, .72), pow(saturate(d.z), .55));
    c += sunColor.rgb * light.x * (pow(saturate(dot(d, sun.xyz)), 1500) * 6 + pow(saturate(dot(d, sun.xyz)), 24) * .12);
    return float4((c), 1);
}

Texture2D tZ : register(t12);

float3 rotate(float3 p, float3 e, float a) {
    float3 q = e * dot(p, e);
    p -= q;
    return q + p * cos(a) + cross(e, p) * sin(a);
}

float spin(Piece e) {
    float2 d = float2(e.a.w, e.b.w) - eye.xy;
    return atan2(d.y, d.x) + xa.y * 6.283185;
}

V vsE(E q) {
    V o = vs(q);
    Piece e = pieces[q.id];
    float3 c = float3(e.a.w, e.b.w, e.c.w);
    int type = op.x & 15;
    if (type == 2)
        o.w = c + normalize(eye.xyz - c) * xm.y + (normalize(vp[0].xyz) * (q.uv.x - .5) - normalize(vp[1].xyz) * (q.uv.y - .5))
            * xm.x;
    if (type == 3 && op.x & 32) {
        float3 z = normalize(float3(e.a.z, e.b.z, e.c.z));
        float a = spin(e);
        o.w = c + rotate(o.w - c, z, a);
        o.n = rotate(o.n, z, a);
    }
    o.p = mul(vp, float4(o.w, 1));
    return o;
}

float4 read(Texture2D t, int i, float2 uv) { return op.x & (256 << i) ? t.Sample(s2, uv) : t.Sample(s0, uv); }
float raise(float b, float e) { return b <= 0 ? 0 : pow(b, e); }

float4 psE(V i) : SV_Target {
    Piece e = pieces[i.id];
    int type = op.x & 15;
    float t = indirect.w, a = 1;
    float3 c = tint.rgb, v = normalize(eye.xyz - i.w), n = normalize(i.n);
    float z = tZ.Load(int3(i.p.xy, 0)).r, d = 5 / max(i.p.z, 1e-9), behind = abs((z > 0 ? 5 / z : 1e7) - d);
    float2 uv = i.uv;
    if (type == 1) {
        float2 q = (op.x & 64 ? float2(uv.x, 1 - uv.y) : uv.yy) * xm.xy + xm.zw;
        a = raise(read(tColor, 0, q).r, xn.x) * xn.y;
        if (op.x & 16) a *= min(1, behind * xa.y);
        if (op.x & 32) {
            float f = 1 - abs(dot(n, v));
            a *= raise(f <= 0 ? 1 : 1 - pow(f, xn.z), xn.w) * xa.x;
        }
        if (op.x & 4096) a *= raise(i.color.a, xa.w);
        float3 b = read(tNor, 1, op.x & 128 ? float2(1 - uv.y, uv.x) : uv).rgb;
        c *= float3(raise(b.r, xa.z), raise(b.g, xa.z), raise(b.b, xa.z));
    } else if (type == 2) {
        a = raise(read(tColor, 0, uv).r, xm.z) * xm.w * min(1, behind * xn.x);
        if (op.x & 16) a *= saturate((d - xn.z) / xn.y);
    } else if (type == 3) {
        clip(dot(n, v));
        float s = t * xa.x + i.color.r * .5 + (e.a.w + e.b.w + e.c.w) * 10;
        s = frac(s / 1000) * 1000;
        float p = raise(read(tColor, 0, float2(uv.x * .1 + s * .09, uv.y * .7)).r, xm.x) * read(tNor, 1,
            float2(uv.x * .420168 + .289916, uv.y * .5 + s * .2 + .25)).r;
        float f = (1 - saturate(dot(n, v))) * .96 + .04;
        a = (p - read(tMra, 2, uv * xn.xy + s * xm.yz).r * xm.w) * i.color.a * (1 - f * f) * lerp(xn.z * xn.w, xn.z, i.color.r);
        if (op.x & 16) a *= min(1, behind * xa.z);
    } else if (type == 4) {
        clip(dot(n, v));
        float s = t * xm.w, h = e.c.w;
        c += (1 - c) * pow(max(uv.y, 0), 4);
        float3 o = read(tColor, 0, float2(uv.x * 3.5 - .3 * t, .2 * t)).rgb;
        float2 q = float2(.12857, dot(o, 1) / 13 + .12857) * 2 + float2(uv.x + .2 * t, uv.y * 4);
        c += read(tNor, 1, q).r * tint.rgb;
        a = (read(tMra, 2, (uv + h) * xm.z + s * float2(-.2, -1)).r + 1 + uv.y * (xm.x - 1)) * i.color.a * read(tColor2, 3,
            float2(uv.x, uv.y + h - .5 * s)).r * xm.y;
    } else if (type == 5) {
        clip(dot(n, v));
        float s = frac(t / 60), h = e.c.w;
        c += (dot(c, float3(.3, .59, .11)) - c) * raise(uv.y, 1.5);
        float3 o = read(tColor, 0, float2(uv.x * 3.5 - 18 * s, 12 * s)).rgb;
        s *= xm.w;
        float2 q = float2(.12857, dot(o, 1) * .02 + .12857) * 2 + (uv * float2(.2, .85) + h) * xm.z + s * float2(-.9, -60);
        c += read(tNor, 1, q).r * c;
        a = (read(tMra, 2, (uv + h) * xm.z + float2(0, -60 * s)).r + 1.2 - uv.y * (i.color.r * 5 + 1.2)) * i.color.a
            * read(tColor2, 3, float2(uv.y * .5 + h - 21 * s, uv.x)).r * xm.y;
    } else if (type == 7)
        return float4((read(tColor, 0, uv + t * xm.xy).rgb * c), 0);
    else if (type == 8) {
        clip(dot(n, v));
        a = read(tColor, 0, uv + float2(t * xm.z, 0)).r * i.color.a * xm.x * .96 * (1 - raise(1 - saturate(dot(n, v)), xm.y))
            * min(1, behind * .2);
    } else {
        c = i.color.rgb;
        if (op.x & 16) c *= saturate(read(tColor, 0, uv + t * float2(-.015, -.01)).rgb + .85);
    }
    a = saturate(a);
    if (light.w == 10) {
        a = saturate(a * 4);
        return float4(a, 0, a, a);
    }
    return float4((fog(c, i.w)) * a, a);
}
)";
