#version 450
precision mediump float;
precision mediump int;

/* AMD FidelityFX FSR 1.0 RCAS (Robust Contrast-Adaptive Sharpening) fragment shader.
 * 5-tap cross filter with per-pixel anti-ringing lobe clamp.
 * Uses mediump (fp16) ALU on Adreno/Mali for 2x throughput while keeping UV math highp.
 */
layout(set = 0, binding = 0) uniform sampler2D uSrc;

layout(push_constant) uniform PushConsts {
    highp vec4 con0; /* xy = srcSize, zw = 1.0 / srcSize */
    highp vec4 con1; /* x = sharpness in [0.0..1.0], yzw = reserved */
} pc;

layout(location = 0) in highp vec2 vUV;
layout(location = 0) out mediump vec4 oColor;

float luma(vec3 c) {
    return 0.5 * c.g + 0.25 * (c.r + c.b);
}

void main() {
    highp vec2 inv = pc.con0.zw;
    vec3 b = texture(uSrc, vUV + vec2( 0.0, -inv.y)).rgb;
    vec3 d = texture(uSrc, vUV + vec2(-inv.x,  0.0)).rgb;
    vec3 e = texture(uSrc, vUV).rgb;
    vec3 f = texture(uSrc, vUV + vec2( inv.x,  0.0)).rgb;
    vec3 h = texture(uSrc, vUV + vec2( 0.0,  inv.y)).rgb;

    float bL = luma(b);
    float dL = luma(d);
    float eL = luma(e);
    float fL = luma(f);
    float hL = luma(h);

    /* Noise attenuation (FSR 1.0 RCAS) — keep division denominators highp to avoid FP16 flush-to-zero */
    highp float nz = 0.25 * (bL + dL + fL + hL) - eL;
    highp float rangeL = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = clamp(abs(nz) / max(rangeL, 1e-4), 0.0, 1.0);
    nz = -0.5 * nz + 1.0;

    highp vec3 mn4 = min(min(b, d), min(f, h));
    highp vec3 mx4 = max(max(b, d), max(f, h));

    /* ffx_fsr1.h FsrRcasF limiters include the center pixel e (min(mn4,e) / max(mx4,e)); the
     * denominator guards replace AMD's rcp(0) = inf, which is not reliable under mediump. */
    highp vec3 eLim = e;
    highp vec3 hitMin = min(mn4, eLim) / max(4.0 * mx4, vec3(1e-4));
    highp vec3 hitMax = (vec3(1.0) - max(mx4, eLim)) / min(4.0 * mn4 - vec3(4.0), vec3(-1e-4));
    highp vec3 lobeRGB = max(-hitMin, hitMax);
    highp float lobe = max(-0.1875, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0));

    /* Scale by user sharpness (0..1) and noise factor */
    highp float sharp = clamp(pc.con1.x, 0.0, 1.0);
    lobe *= sharp * nz;

    highp float rcpL = 1.0 / (4.0 * lobe + 1.0);
    highp vec3 sum4 = b;
    sum4 += d;
    sum4 += f;
    sum4 += h;
    highp vec3 eH = e;
    highp vec3 pix = (sum4 * lobe + eH) * rcpL;
    oColor = vec4(clamp(pix, 0.0, 1.0), 1.0);
}
