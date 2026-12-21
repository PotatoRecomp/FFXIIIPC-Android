#version 450
precision mediump float;
precision mediump int;

/* AMD FidelityFX FSR 1.0 EASU (Edge-Adaptive Spatial Upsampling) fragment shader.
 * 12-tap directional Lanczos2 filter with local gradient anisotropy and 2x2 anti-ringing.
 * Uses mediump (fp16) ALU on Adreno/Mali for 2x throughput while keeping UV math highp.
 */
layout(set = 0, binding = 0) uniform sampler2D uSrc;

layout(push_constant) uniform PushConsts {
    highp vec4 con0; /* xy = srcSize, zw = 1.0 / srcSize */
    highp vec4 con1; /* x = sharpness (unused in EASU), yzw = reserved */
} pc;

layout(location = 0) in highp vec2 vUV;
layout(location = 0) out mediump vec4 oColor;

float luma(vec3 c) {
    return 0.5 * c.g + 0.25 * (c.r + c.b);
}

void easuSet(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE) {
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w =        pp.x  * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) *        pp.y;
    if (biV) w =        pp.x  *        pp.y;

    highp float dc = lD - lC;
    highp float cb = lC - lB;
    highp float lenX = max(abs(dc), abs(cb));
    lenX = (lenX > 1e-4) ? (1.0 / lenX) : 0.0;
    highp float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    highp float ec = lE - lC;
    highp float ca = lC - lA;
    highp float lenY = max(abs(ec), abs(ca));
    lenY = (lenY > 1e-4) ? (1.0 / lenY) : 0.0;
    highp float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c) {
    vec2 v;
    v.x = (off.x *  dir.x) + (off.y * dir.y);
    v.y = (off.x * -dir.y) + (off.y * dir.x);
    v *= len;
    float d2 = min(dot(v, v), clp);
    float wB = (2.0 / 5.0) * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main() {
    highp vec2 srcSize = pc.con0.xy;
    highp vec2 invSrc  = pc.con0.zw;

    highp vec2 ppH = vUV * srcSize - vec2(0.5);
    highp vec2 fp  = floor(ppH);
    vec2 pp        = vec2(ppH - fp);

    /* Sample 12-tap cross around (fp + 0.5):
     *      b  c
     *   e  f  g  h
     *   i  j  k  l
     *      n  o
     */
    highp vec2 base = (fp + vec2(0.5)) * invSrc;
    vec3 b = texture(uSrc, base + vec2( 0.0, -1.0) * invSrc).rgb;
    vec3 c = texture(uSrc, base + vec2( 1.0, -1.0) * invSrc).rgb;
    vec3 e = texture(uSrc, base + vec2(-1.0,  0.0) * invSrc).rgb;
    vec3 f = texture(uSrc, base + vec2( 0.0,  0.0) * invSrc).rgb;
    vec3 g = texture(uSrc, base + vec2( 1.0,  0.0) * invSrc).rgb;
    vec3 h = texture(uSrc, base + vec2( 2.0,  0.0) * invSrc).rgb;
    vec3 i = texture(uSrc, base + vec2(-1.0,  1.0) * invSrc).rgb;
    vec3 j = texture(uSrc, base + vec2( 0.0,  1.0) * invSrc).rgb;
    vec3 k = texture(uSrc, base + vec2( 1.0,  1.0) * invSrc).rgb;
    vec3 l = texture(uSrc, base + vec2( 2.0,  1.0) * invSrc).rgb;
    vec3 n = texture(uSrc, base + vec2( 0.0,  2.0) * invSrc).rgb;
    vec3 o = texture(uSrc, base + vec2( 1.0,  2.0) * invSrc).rgb;

    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f);
    float gL = luma(g), hL = luma(h), iL = luma(i), jL = luma(j);
    float kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    easuSet(dir, len, pp, true,  false, false, false, bL, eL, fL, gL, jL);
    easuSet(dir, len, pp, false, true,  false, false, cL, fL, gL, hL, kL);
    easuSet(dir, len, pp, false, false, true,  false, fL, iL, jL, kL, nL);
    easuSet(dir, len, pp, false, false, false, true,  gL, jL, kL, lL, oL);

    highp vec2 dir2 = dir * dir;
    highp float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = zro ? 1.0 : inversesqrt(dirR);
    dir = zro ? vec2(1.0, 0.0) : vec2(dir * dirR);

    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 min4 = min(min(f, g), min(j, k));
    vec3 max4 = max(max(f, g), max(j, k));

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    easuTap(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easuTap(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easuTap(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    easuTap(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    easuTap(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    easuTap(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    easuTap(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    easuTap(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    easuTap(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    easuTap(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    easuTap(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);
    easuTap(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);

    highp vec3 aCH = aC;
    highp float aWH = aW;
    aWH = max(aWH, 1e-4);
    vec3 pix = clamp(vec3(aCH / aWH), min4, max4);
    oColor = vec4(pix, 1.0);
}
