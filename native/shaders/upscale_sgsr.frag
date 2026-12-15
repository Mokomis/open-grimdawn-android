#version 450

precision highp float;
precision mediump int;

// Qualcomm Snapdragon Game Super Resolution (SGSR v1) single-pass spatial upscaler.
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

float fastLanczos2(float x)
{
    float wA = x - 4.0;
    float wB = x * wA - wA;
    wA *= wA;
    return wB * wA;
}

float sgsrWeight(vec2 delta, vec2 dir, float stdVal, float tapY, float baseY)
{
    float x = dot(delta, dir);
    float y = dot(delta, vec2(-dir.y, dir.x));
    float aX = 1.0 + clamp(stdVal * 0.5, 0.0, 1.0);
    float aY = 1.0 / aX;
    float d2 = clamp((x * x) * aY + (y * y) * aX, 0.0, 4.0);
    float w = fastLanczos2(d2);
    // Reduce overshoot across high-contrast boundaries.
    float diff = abs(tapY - baseY);
    return w / (1.0 + diff * diff * 8.0);
}

void main()
{
    vec2 srcSize = 1.0 / params.srcInvSize;
    vec2 minUV = params.srcOrigin + 0.5 * params.srcInvSize;
    vec2 maxUV = params.srcOrigin + params.srcSpan - 0.5 * params.srcInvSize;
    vec2 texUV = clamp(params.srcOrigin + uv * params.srcSpan, minUV, maxUV);

    vec4 base = textureLod(srcTex, texUV, 0.0);

    vec2 pos = texUV * srcSize - 0.5;
    vec2 baseIdx = floor(pos);
    vec2 f = pos - baseIdx;

    // 4x4 green-channel luma neighborhood via core-Vulkan textureGather.
    vec2 tlUV = clamp((baseIdx + vec2(0.0, 0.0)) * params.srcInvSize, minUV, maxUV);
    vec2 trUV = clamp((baseIdx + vec2(2.0, 0.0)) * params.srcInvSize, minUV, maxUV);
    vec2 blUV = clamp((baseIdx + vec2(0.0, 2.0)) * params.srcInvSize, minUV, maxUV);
    vec2 brUV = clamp((baseIdx + vec2(2.0, 2.0)) * params.srcInvSize, minUV, maxUV);

    vec4 tl = textureGather(srcTex, tlUV, 1);
    vec4 tr = textureGather(srcTex, trUV, 1);
    vec4 bl = textureGather(srcTex, blUV, 1);
    vec4 br = textureGather(srcTex, brUV, 1);

    // Center 2x2 texels around f: (0,0), (1,0), (0,1), (1,1)
    float y00 = tl.y;
    float y10 = tr.x;
    float y01 = bl.z;
    float y11 = br.w;

    // Outer 8 taps of the 12-tap cross:
    float ym10 = tl.x;
    float y0m1 = tl.z;
    float y1m1 = tr.w;
    float y20  = tr.y;
    float ym11 = bl.w;
    float y02  = bl.x;
    float y12  = br.x;
    float y21  = br.y;

    // Local edge direction and sharpness from the 2x2 center and immediate neighbors.
    float leftEdge   = abs(y10 - ym10) + abs(y11 - ym11);
    float rightEdge  = abs(y20 - y00)  + abs(y21 - y01);
    float topEdge    = abs(y01 - y0m1) + abs(y11 - y1m1);
    float bottomEdge = abs(y02 - y00)  + abs(y12 - y10);

    vec2 grad = vec2((y10 - y00) + (y11 - y01), (y01 - y00) + (y11 - y10));
    float gradLen = length(grad);
    vec2 dir = gradLen > 1e-4 ? vec2(-grad.y, grad.x) / gradLen : vec2(1.0, 0.0);

    float edgeSum = leftEdge + rightEdge + topEdge + bottomEdge;
    float stdVal = clamp(edgeSum * (0.5 + params.sharpness * 1.5), 0.0, 2.0);
    float baseY = mix(mix(y00, y10, f.x), mix(y01, y11, f.x), f.y);

    float sumY = 0.0;
    float sumW = 0.0;

#define SGSR_ACC(ox, oy, ty)                                                   \
    do {                                                                       \
        float w = sgsrWeight(vec2(float(ox), float(oy)) - f, dir, stdVal,      \
                             (ty), baseY);                                     \
        sumY += w * (ty);                                                      \
        sumW += w;                                                             \
    } while (false)

    SGSR_ACC( 0, -1, y0m1);
    SGSR_ACC( 1, -1, y1m1);
    SGSR_ACC(-1,  0, ym10);
    SGSR_ACC( 0,  0, y00);
    SGSR_ACC( 1,  0, y10);
    SGSR_ACC( 2,  0, y20);
    SGSR_ACC(-1,  1, ym11);
    SGSR_ACC( 0,  1, y01);
    SGSR_ACC( 1,  1, y11);
    SGSR_ACC( 2,  1, y21);
    SGSR_ACC( 0,  2, y02);
    SGSR_ACC( 1,  2, y12);
#undef SGSR_ACC

    float reconY = sumW > 1e-5 ? (sumY / sumW) : baseY;
    float deltaY = (reconY - base.g) * (0.65 + 0.7 * clamp(params.sharpness, 0.0, 1.0));

    // Exact 2x2 RGB bounds via core textureGather to prevent any edge ringing.
    vec2 cUV = clamp((baseIdx + 1.0) * params.srcInvSize, minUV, maxUV);
    vec4 r4 = textureGather(srcTex, cUV, 0);
    vec4 g4 = textureGather(srcTex, cUV, 1);
    vec4 b4 = textureGather(srcTex, cUV, 2);

    vec3 minRGB = vec3(
        min(min(r4.x, r4.y), min(r4.z, r4.w)),
        min(min(g4.x, g4.y), min(g4.z, g4.w)),
        min(min(b4.x, b4.y), min(b4.z, b4.w))
    );
    vec3 maxRGB = vec3(
        max(max(r4.x, r4.y), max(r4.z, r4.w)),
        max(max(g4.x, g4.y), max(g4.z, g4.w)),
        max(max(b4.x, b4.y), max(b4.z, b4.w))
    );

    vec3 outRGB = clamp(base.rgb + vec3(deltaY), minRGB, maxRGB);
    color = vec4(outRGB, 1.0);
}
