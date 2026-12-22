#version 450

// AMD FidelityFX Super Resolution 1.0 - Pass 2 (RCAS) + optional pre-UI subpixel Edge AA & emissive bloom.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D srcTex;

layout(push_constant) uniform UpscaleParams {
    vec2 srcInvSize;
    vec2 srcOrigin;
    vec2 srcSpan;
    float sharpness;
    float pad;
} params;

float luma(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 bright_extract(vec3 c)
{
    float l = max(c.r, max(c.g, c.b));
    float w = smoothstep(0.62, 0.96, l);
    return c * (w * w);
}

void main()
{
    vec2 minUV = params.srcOrigin + 0.5 * params.srcInvSize;
    vec2 maxUV = params.srcOrigin + params.srcSpan - 0.5 * params.srcInvSize;
    vec2 texUV = clamp(params.srcOrigin + uv * params.srcSpan, minUV, maxUV);

    vec3 b = textureLod(srcTex, clamp(texUV + vec2( 0.0, -1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
    vec3 d = textureLod(srcTex, clamp(texUV + vec2(-1.0,  0.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
    vec3 e = textureLod(srcTex, texUV, 0.0).rgb;
    vec3 f = textureLod(srcTex, clamp(texUV + vec2( 1.0,  0.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
    vec3 h = textureLod(srcTex, clamp(texUV + vec2( 0.0,  1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;

    bool do_aa = params.pad >= 5.0;
    float bloom_amt = clamp(params.pad - (do_aa ? 10.0 : 0.0), 0.0, 1.0);

    vec3 center = e;
    if (do_aa) {
        vec3 nw = textureLod(srcTex, clamp(texUV + vec2(-1.0, -1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
        vec3 ne = textureLod(srcTex, clamp(texUV + vec2( 1.0, -1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
        vec3 sw = textureLod(srcTex, clamp(texUV + vec2(-1.0,  1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;
        vec3 se = textureLod(srcTex, clamp(texUV + vec2( 1.0,  1.0) * params.srcInvSize, minUV, maxUV), 0.0).rgb;

        float lM  = luma(e);
        float lNW = luma(nw);
        float lNE = luma(ne);
        float lSW = luma(sw);
        float lSE = luma(se);
        float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
        float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
        if ((lMax - lMin) >= max(0.05, 0.125 * lMax)) {
            vec2 dir = vec2(
                -((lNW + lNE) - (lSW + lSE)),
                 ((lNW + lSW) - (lNE + lSE))
            );
            float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);
            float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
            dir = clamp(dir * rcpDirMin, vec2(-4.0), vec2(4.0)) * params.srcInvSize;

            vec3 rgbA = 0.5 * (
                textureLod(srcTex, clamp(texUV + dir * (1.0 / 3.0 - 0.5), minUV, maxUV), 0.0).rgb +
                textureLod(srcTex, clamp(texUV + dir * (2.0 / 3.0 - 0.5), minUV, maxUV), 0.0).rgb
            );
            vec3 rgbB = rgbA * 0.5 + 0.25 * (
                textureLod(srcTex, clamp(texUV + dir * -0.5, minUV, maxUV), 0.0).rgb +
                textureLod(srcTex, clamp(texUV + dir *  0.5, minUV, maxUV), 0.0).rgb
            );
            float lB = luma(rgbB);
            center = (lB < lMin || lB > lMax) ? rgbA : rgbB;
        }
    }

    vec3 outRGB = center;
    if (params.sharpness > 0.01) {
        float bL = b.b * 0.5 + (b.r * 0.5 + b.g);
        float dL = d.b * 0.5 + (d.r * 0.5 + d.g);
        float eL = center.b * 0.5 + (center.r * 0.5 + center.g);
        float fL = f.b * 0.5 + (f.r * 0.5 + f.g);
        float hL = h.b * 0.5 + (h.r * 0.5 + h.g);

        float nz = 0.25 * (bL + dL + fL + hL) - eL;
        float maxL = max(max(max(bL, dL), max(fL, hL)), eL);
        float minL = min(min(min(bL, dL), min(fL, hL)), eL);
        nz = clamp(abs(nz) / max(maxL - minL, 1e-5), 0.0, 1.0);
        nz = -0.5 * nz + 1.0;

        vec3 mn4 = min(min(b, d), min(f, h));
        vec3 mx4 = max(max(b, d), max(f, h));

        vec3 hitMin = -min(mn4, center) / max(4.0 * mx4, vec3(1e-5));
        vec3 hitMax = (vec3(1.0) - max(mx4, center)) / min(4.0 * mn4 - vec3(4.0), vec3(-1e-5));
        vec3 lobeRGB = max(hitMin, hitMax);

        const float rcasLimit = 0.25 - 1.0 / 16.0;
        float lobe = max(-rcasLimit, min(max(max(lobeRGB.r, lobeRGB.g), lobeRGB.b), 0.0));
        lobe *= clamp(params.sharpness, 0.0, 1.0) * nz;

        outRGB = clamp((lobe * (b + d + f + h) + center) / (4.0 * lobe + 1.0), 0.0, 1.0);
    }

    if (bloom_amt > 0.01) {
        vec2 r1 = 2.2 * params.srcInvSize;
        vec2 r2 = 5.2 * params.srcInvSize;
        vec3 g1 =
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( r1.x,  0.0), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2(-r1.x,  0.0), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( 0.0,  r1.y), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( 0.0, -r1.y), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( r1.x,  r1.y) * 0.707, minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2(-r1.x,  r1.y) * 0.707, minUV, maxUV), 0.0).rgb);
        vec3 g2 =
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( r2.x,  0.0), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2(-r2.x,  0.0), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( 0.0,  r2.y), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( 0.0, -r2.y), minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2( r2.x, -r2.y) * 0.707, minUV, maxUV), 0.0).rgb) +
            bright_extract(textureLod(srcTex, clamp(texUV + vec2(-r2.x, -r2.y) * 0.707, minUV, maxUV), 0.0).rgb);
        vec3 glow = (g1 * 0.60 + g2 * 0.40) * (1.0 / 6.0);
        outRGB = clamp(outRGB + glow * (bloom_amt * 0.65) * (vec3(1.0) - outRGB * 0.45), 0.0, 1.0);
    }

    color = vec4(outRGB, 1.0);
}
