#version 450

// AMD FidelityFX Super Resolution 1.0 - Pass 2 (RCAS: Robust Contrast-Adaptive Sharpening).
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

    float bL = b.b * 0.5 + (b.r * 0.5 + b.g);
    float dL = d.b * 0.5 + (d.r * 0.5 + d.g);
    float eL = e.b * 0.5 + (e.r * 0.5 + e.g);
    float fL = f.b * 0.5 + (f.r * 0.5 + f.g);
    float hL = h.b * 0.5 + (h.r * 0.5 + h.g);

    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    float maxL = max(max(max(bL, dL), max(fL, hL)), eL);
    float minL = min(min(min(bL, dL), min(fL, hL)), eL);
    nz = clamp(abs(nz) / max(maxL - minL, 1e-5), 0.0, 1.0);
    nz = -0.5 * nz + 1.0;

    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));

    vec3 hitMin = -min(mn4, e) / max(4.0 * mx4, vec3(1e-5));
    vec3 hitMax = (vec3(1.0) - max(mx4, e)) / min(4.0 * mn4 - vec3(4.0), vec3(-1e-5));
    vec3 lobeRGB = max(hitMin, hitMax);

    const float rcasLimit = 0.25 - 1.0 / 16.0;
    float lobe = max(-rcasLimit, min(max(max(lobeRGB.r, lobeRGB.g), lobeRGB.b), 0.0));
    lobe *= clamp(params.sharpness, 0.0, 1.0) * nz;

    vec3 outRGB = clamp((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 0.0, 1.0);
    color = vec4(outRGB, 1.0);
}
