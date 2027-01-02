// HLSL of renderer.cpp, compiled when the application starts.
#pragma once

static const char* kShader = R"(
cbuffer C : register(b0) {
    row_major float4x4 vp;
    float4 bmin;
    float4 bmax;
    float4 color;
    float4 sun;
    float4 light;  // light: sun, ambient/bloom, exposure, finishMode
};

struct V {
    float4 p : SV_Position;
    float3 w : W;
    float3 n : N;
};

static const float3 N6[6] = { {1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1} };

V vs(uint i : SV_VertexID) {
    static const float2 q[6] = { {0,0},{1,0},{1,1},{0,0},{1,1},{0,1} };
    uint f = i / 6;
    float2 c = q[i % 6];
    float3 n = N6[f], u;
    float side = (f & 1) ? 0 : 1;
    if (f < 2) u = float3(side, c.x, c.y);
    else if (f < 4) u = float3(c.x, side, c.y);
    else u = float3(c.x, c.y, side);
    V o;
    o.w = lerp(bmin.xyz, bmax.xyz, u);
    o.n = n;
    o.p = mul(vp, float4(o.w, 1));
    return o;
}

float4 ps(V i) : SV_Target {
    if (color.w < -1) return float4(color.rgb, 1);
    float2 g = abs(i.n.x) > .5 ? i.w.yz : abs(i.n.y) > .5 ? i.w.xz : i.w.xy;
    float2 d = abs(frac(g / 100 - .5) - .5) / max(fwidth(g / 100), 1e-5);
    float ln = 1 - saturate(min(d.x, d.y));
    float3 base = color.rgb * (1 + color.w * ln);
    float diffuse = saturate(dot(i.n, normalize(sun.xyz)));
    float3 c = base * (diffuse * light.x * float3(1, .95, .85) * 1.6 + light.y * float3(.8, .9, 1) * (.75 + .25 * i.n.z));
    return float4(c, 1);
}

Texture2D tImg : register(t0), tFlash : register(t1), tExtra : register(t2);
SamplerState sFlash : register(s0);
float4 vsF(uint i : SV_VertexID) : SV_Position { return float4(float2((i << 1) & 2, i & 2) * 2 - 1, 0, 1); }

static const float kStep = .746832, kStepShown = .886951, kStepSize = .451613;
float3 toMonitor(float3 x) { return x < .003131 ? x * 12.92 : 1.055 * pow(max(x, 1e-6), 1 / 2.4) - .055; }
float3 fromMonitor(float3 x) { return x < .04045 ? x / 12.92 : pow((max(x, 0) + .055) / 1.055, 2.4); }

float3 tone(float3 x) {
    float3 m = max(x, .0270874), b = max(.0270874 - x, 0);
    float3 straight = m * 1.03 - b * .11625 / (b + .112864) - .0074;
    float3 slope = fromMonitor(lerp(kStepShown, 1, saturate(log2(max(x, kStep) / kStep) / kStepSize)));
    return saturate(x > kStep ? slope : straight);
}

float3 softTone(float3 x) {
    float3 a = max(x, .323301), m = clamp(x, .0270874, .323301), b = max(.0270874 - x, 0);
    return saturate((a * .701617 - .226833) / (a + .357881) + m * 1.03 - b * .11625 / (b + .112864) - .0054 - .002);
}

float3 ultraTone(float3 x) {
    float3 c = tone(max(x, 0));
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    // Keep VALORANT's deep black toe 100% intact; gently enrich midtone clarity without washing shadows
    float mid = smoothstep(0.05, 0.24, luma) * (1.0 - smoothstep(0.76, 0.98, luma));
    float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    float vib = 1.0 + 0.09 * mid * (1.0 - saturate(sat * 1.4));
    return saturate(lerp(luma.xxx, c, vib));
}

float3 untone(float3 y) {
    float3 q = max(.0205 - y, 0), low = .0270874 - q * .112864 / (.11625 - q);
    float3 high = kStep * exp2(kStepSize * (toMonitor(min(y, 1)) - kStepShown) / (1 - kStepShown));
    return y > kStep * 1.03 - .0074 ? high : y < .0205 ? low : (y + .0074) / 1.03;
}

float4 psToScreen(float4 p : SV_Position) : SV_Target { return float4(tone(max(tImg.Load(int3(p.xy, 0)).rgb * light.z, 0)), 1); }

struct Returned { float4 color : SV_Target0; float noHalo : SV_Target1; };
Returned psFromScreen(float4 p : SV_Position) {
    float3 drawn = tImg.Load(int3(p.xy, 0)).rgb, was = tone(max(tFlash.Load(int3(p.xy, 0)).rgb * light.z, 0));
    float3 far = abs(sqrt(max(drawn, 0)) - sqrt(was));
    if (max(far.r, max(far.g, far.b)) < .001) discard;
    Returned r;
    r.color = float4(max(untone(drawn), 0) / light.z, 1);
    r.noHalo = 1;
    return r;
}

float lineAt(float away, float wide) { return exp(-away * away / (wide * wide)); }

float platform(float2 q) {
    static const float3 ring[3] = { {780, 240, 18}, {848, 419, 35}, {924, 606, 56} };
    float lit = 0;
    for (int k = 0; k < 3; k++) {
        float2 corner[6] = { {-1,0}, {-.52,-.86}, {.52,-.86}, {1,0}, {.56,1.05}, {-.56,1.05} };
        float least = 1e4;
        for (int e = 0; e < 6; e++) {
            float2 from = float2(corner[e].x * ring[k].y, ring[k].x + corner[e].y * ring[k].z);
            float2 to = float2(corner[(e + 1) % 6].x * ring[k].y, ring[k].x + corner[(e + 1) % 6].y * ring[k].z);
            float2 d = to - from, v = q - from;
            least = min(least, length(v - d * saturate(dot(v, d) / dot(d, d))));
        }
        lit += lineAt(least, 1.7) + .32 * lineAt(least, 7);
    }
    return lit;
}

float4 psRoom(float4 p : SV_Position) : SV_Target {
    float high = 1 / bmin.y, unit = high / 1080, left = p.x / unit;
    float2 at = float2(left - .5 / bmin.x / unit, p.y / unit), q = float2(at.x - color.y, at.y);
    float3 c = lerp(float3(.063, .094, .149), float3(.122, .133, .176), smoothstep(20, 330, q.y));
    c += float3(-.004, .055, .094) * exp(-dot((q - float2(-60, 930)) / float2(620, 210), (q - float2(-60, 930)) / float2(620, 210)));
    for (int k = 0; k < 2; k++) {
        float side = k ? 1 : -1, across = q.x * .72 + side * q.y * .69 + 130, along = q.x * .69 - side * q.y * .72;
        float n = floor(across / 470), away = (frac(across / 470) - .5) * 470;
        float runs = pow(.5 + .5 * sin(along * .0036 + sun.x * .3 * side + n * 2.4), 8);
        c += float3(.04, .14, .2) * lineAt(away, 1) * (.13 + .55 * runs) + float3(.02, .07, .11) * lineAt(away, 8) * runs * .22;
    }
    float2 u = float2(q.x / 2006 + .5, (q.y - 540) / 1128 + .5);
    float4 picture = tImg.SampleLevel(sFlash, u, 0);
    float inside = smoothstep(0, .06, u.x) * smoothstep(0, .06, 1 - u.x);
    c = lerp(c, picture.rgb, picture.a * color.x * inside);
    c += float3(.36, .47, .5) * platform(q) * .33 * color.w * saturate(1.25 - abs(q.x) / 640);
    float2 far = q - float2(0, 560);
    far /= float2(720, far.y < 0 ? 440 : 600);
    float panel = max(smoothstep(.86, 1.2, length(far)), 1 - smoothstep(438, 500, left));
    c = lerp(c, float3(.031, .106, .161), panel * color.z);
    if (sun.y < 1) c = lerp(toMonitor(tone(max(tFlash.Load(int3(p.xy, 0)).rgb * light.z, 0))), c, sun.y);
    c += (frac(52.9829189 * frac(dot(p.xy, float2(.06711056, .00583715)))) - .5) / 255;
    return float4(max(untone(fromMonitor(saturate(c))), 0) / light.z, 1);
}

float linZ(float z) { return z > 1e-6 ? 5.0 / z : 50000.0; }

float4 psSsao(float4 p : SV_Position) : SV_Target {
    float2 uv = p.xy * bmin.xy;
    float zc = tImg.SampleLevel(sFlash, uv, 0).r;
    float dc = linZ(zc);
    if (zc <= 1e-5 || dc > 14000.0 || dc < 55.0) return float4(1, 1, 1, 1);
    float fadeWeapon = smoothstep(55.0, 115.0, dc);
    float fadeFar = 1.0 - smoothstep(2600.0, 7500.0, dc);
    // Screen-space radius scaled cleanly by world distance for crisp corner & prop contact occlusion
    float radiusPx = clamp(34.0 * bmax.y / max(dc, 90.0), 2.5, 22.0);
    float2 stepUv = radiusPx * bmin.xy * 0.5;
    float ang = 6.2831853 * frac(52.9829189 * frac(dot(p.xy, float2(0.06711056, 0.00583715))));
    static const float2 dirs[6] = {
        {1.0, 0.0}, {0.5, 0.866025}, {-0.5, 0.866025},
        {-1.0, 0.0}, {-0.5, -0.866025}, {0.5, -0.866025}
    };
    float ca = cos(ang), sa = sin(ang);
    float2x2 rot = float2x2(ca, -sa, sa, ca);
    float occ = 0;
    float maxRange = clamp(dc * 0.12, 16.0, 82.0);
    float slopeTol = 2.0 + dc * 0.004;
    [unroll] for (int r = 0; r < 2; r++) {
        float ring = r == 0 ? 0.45 : 1.0;
        [unroll] for (int k = 0; k < 6; k++) {
            float2 off = mul(rot, dirs[k]) * stepUv * ring;
            float d1 = linZ(tImg.SampleLevel(sFlash, uv + off, 0).r);
            float d2 = linZ(tImg.SampleLevel(sFlash, uv - off, 0).r);
            float diff1 = dc - d1, diff2 = dc - d2;
            // On a flat tilted wall, diff1 + diff2 ~= 0; in a true concave corner, diff1 + diff2 > 0!
            float concavity = (diff1 + diff2) - slopeTol;
            if (concavity <= 0) continue;
            float w1 = smoothstep(maxRange, 3.0, abs(diff1)) * saturate(diff1 / 22.0);
            float w2 = smoothstep(maxRange, 3.0, abs(diff2)) * saturate(diff2 / 22.0);
            float pairBoost = saturate(concavity / 18.0);
            occ += (w1 + w2) * 0.5 * pairBoost;
        }
    }
    float ao = saturate(1.0 - (occ / 12.0) * 1.85 * sun.x * fadeWeapon * fadeFar);
    return float4(max(ao, 0.48), max(ao, 0.48), max(ao, 0.48), 1);
}

float4 psSsaoBlur(float4 p : SV_Position) : SV_Target {
    float2 uv = p.xy * bmin.xy;
    float dc = linZ(tFlash.SampleLevel(sFlash, uv, 0).r);
    float sum = 0, wsum = 0;
    [unroll] for (int y = -2; y <= 2; y++) {
        [unroll] for (int x = -2; x <= 2; x++) {
            float2 suv = uv + float2(x, y) * bmin.xy;
            float ao = tImg.SampleLevel(sFlash, suv, 0).r;
            float ds = linZ(tFlash.SampleLevel(sFlash, suv, 0).r);
            float w = exp(-float(x * x + y * y) * 0.18 - abs(dc - ds) * 0.025);
            sum += ao * w;
            wsum += w;
        }
    }
    float outAo = wsum > 1e-4 ? sum / wsum : 1.0;
    return float4(outAo, outAo, outAo, 1);
}

float3 finished(int2 at, float3 halo, float ao) {
    float3 x = tImg.Load(int3(at, 0)).rgb;
    if (light.w == 1) return x;
    x = max(x * light.z * ao, 0) + halo;
    float3 mapped = light.w == 2 ? softTone(x) : light.w == 3 ? ultraTone(x) : tone(x);
    return toMonitor(mapped);
}

float4 psF(float4 p : SV_Position) : SV_Target {
    float2 uv = p.xy * bmin.xy;
    float3 halo = light.y > 0 ? tFlash.SampleLevel(sFlash, uv, 0).rgb * light.y : 0;
    float ao = color.w > 0.5 ? tExtra.SampleLevel(sFlash, uv, 0).r : 1.0;
    if (bmax.z == 0) return float4(finished(int2(p.xy), halo, ao), 1);
    float2 at = uv * bmax.xy - .5, f = frac(at);
    int2 a = int2(floor(at)), last = int2(bmax.xy) - 1;
    float3 c[4];
    for (int k = 0; k < 4; k++) c[k] = finished(clamp(a + int2(k & 1, k >> 1), 0, last), halo, ao);
    return float4(lerp(lerp(c[0], c[1], f.x), lerp(c[2], c[3], f.x), f.y), 1);
}

float lumaOf(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

float4 psPost(float4 p : SV_Position) : SV_Target {
    float2 uv = p.xy * bmin.xy;
    float2 px = bmin.xy;
    float3 cM = tImg.SampleLevel(sFlash, uv, 0).rgb;
    float3 cN = tImg.SampleLevel(sFlash, uv + float2(0, -px.y), 0).rgb;
    float3 cS = tImg.SampleLevel(sFlash, uv + float2(0,  px.y), 0).rgb;
    float3 cW = tImg.SampleLevel(sFlash, uv + float2(-px.x, 0), 0).rgb;
    float3 cE = tImg.SampleLevel(sFlash, uv + float2( px.x, 0), 0).rgb;
    float3 res = cM;
    if (sun.x > 0.5) {
        float lM = lumaOf(cM), lN = lumaOf(cN), lS = lumaOf(cS), lW = lumaOf(cW), lE = lumaOf(cE);
        float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
        float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
        float range = lMax - lMin;
        if (range > max(0.0312, lMax * 0.125)) {
            float lNW = lumaOf(tImg.SampleLevel(sFlash, uv + float2(-px.x, -px.y), 0).rgb);
            float lNE = lumaOf(tImg.SampleLevel(sFlash, uv + float2( px.x, -px.y), 0).rgb);
            float lSW = lumaOf(tImg.SampleLevel(sFlash, uv + float2(-px.x,  px.y), 0).rgb);
            float lSE = lumaOf(tImg.SampleLevel(sFlash, uv + float2( px.x,  px.y), 0).rgb);
            float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), ((lNW + lSW) - (lNE + lSE)));
            float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);
            float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
            dir = clamp(dir * rcpDirMin, -4.0, 4.0) * px;
            float3 rgbA = 0.5 * (tImg.SampleLevel(sFlash, uv + dir * (1.0 / 3.0 - 0.5), 0).rgb
                + tImg.SampleLevel(sFlash, uv + dir * (2.0 / 3.0 - 0.5), 0).rgb);
            float3 rgbB = rgbA * 0.5 + 0.25 * (tImg.SampleLevel(sFlash, uv + dir * -0.5, 0).rgb
                + tImg.SampleLevel(sFlash, uv + dir * 0.5, 0).rgb);
            float lB = lumaOf(rgbB);
            res = (lB < lMin || lB > lMax) ? rgbA : rgbB;
        }
    }
    if (sun.y > 0.01) {
        float3 mn = min(res, min(min(cN, cS), min(cW, cE)));
        float3 mx = max(res, max(max(cN, cS), max(cW, cE)));
        float3 amp = saturate(min(mn, 1.0 - mx) / max(mx, 1e-4));
        float3 w = sqrt(amp) * (-0.18 * sun.y);
        res = saturate((res + (cN + cS + cW + cE) * w) / (1.0 + 4.0 * w));
    }
    return float4(res, 1);
}

float4 psStretch(float4 p : SV_Position) : SV_Target { return float4(tImg.SampleLevel(sFlash, p.xy * bmin.xy, 0).rgb, 1); }

float4 psDownscale(float4 p : SV_Position) : SV_Target {
    float2 u = p.xy * bmin.xy, q = bmin.xy * .25;
    float3 c = 0;
    for (int k = 0; k < 4; k++) {
        float2 at = u + q * float2(k & 1 ? 1 : -1, k & 2 ? 1 : -1);
        float3 one = tImg.SampleLevel(sFlash, at, 0).rgb;
        if (light.x > 0) one = lerp(one, min(one, .3), tFlash.SampleLevel(sFlash, at, 0).r);
        c += one * .25;
    }
    if (light.x > 1.5) {
        c = min(max(c * light.z, 0), 1000);
        float br = max(c.r, max(c.g, c.b));
        float thresh = 1.08, knee = 0.42;
        float rq = clamp(br - (thresh - knee), 0.0, 2.0 * knee);
        float soft = (rq * rq) / (4.0 * knee + 1e-4);
        float contrib = max(soft, br - thresh) / max(br, 1e-4);
        c *= contrib;
    } else if (light.x > 0) {
        c = min(max(c * light.z, 0), 1000);
        c *= saturate((dot(c, float3(.3, .59, .11)) + .5) * .5);
    }
    return float4(c, 1);
}

float4 psBlur(float4 p : SV_Position) : SV_Target {
    float2 u = p.xy * bmin.xy;
    float3 c = 0;
    float t = 0;
    int n = int(ceil(bmax.z));
    for (int k = -n; k <= n; k++) {
        float d = k / bmax.z, g = exp(-16.7 * d * d);
        c += tImg.SampleLevel(sFlash, u + bmax.xy * k, 0).rgb * g;
        t += g;
    }
    c *= color.rgb / t;
    if (sun.x > 0) c += tFlash.SampleLevel(sFlash, u, 0).rgb;
    return float4(c, 1);
}
)";
