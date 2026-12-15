#version 450

// Qualcomm SGSR v2 Convert pass: 3x3 nearest-depth search and clip-space reprojection.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outMotionDepth;

layout(set = 0, binding = 0) uniform sampler2D depthTex;
layout(set = 0, binding = 1) uniform sampler2D prevMotionDepthTex;
layout(set = 0, binding = 2) uniform sampler2D mvTex;

layout(push_constant) uniform Sgsr2ConvertParams {
    mat4 clipToPrevClip;
    vec2 srcOrigin;
    vec2 srcSpan;
    vec2 renderInvSize;
    vec2 texInvSize;
    vec4 extra; // x = hasPrevDepth, y = nearPlane
} params;

void main()
{
    vec2 minUV = params.srcOrigin + 0.5 * params.texInvSize;
    vec2 maxUV = params.srcOrigin + params.srcSpan - 0.5 * params.texInvSize;
    vec2 centerTexUV = clamp(params.srcOrigin + uv * params.srcSpan, minUV, maxUV);
    float centerDepth = textureLod(depthTex, centerTexUV, 0.0).r;

    float nearestDepth = centerDepth;
    vec2 nearestOffset = vec2(0.0);
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            if (ox == 0 && oy == 0) continue;
            vec2 off = vec2(float(ox), float(oy));
            vec2 sampleUV = clamp(centerTexUV + off * params.texInvSize, minUV, maxUV);
            float d = textureLod(depthTex, sampleUV, 0.0).r;
            if (d < nearestDepth) {
                nearestDepth = d;
                nearestOffset = off;
            }
        }
    }

    vec2 nearestRegionUV = clamp(uv + nearestOffset * params.renderInvSize, vec2(0.0), vec2(1.0));
    vec2 rawMV = textureLod(mvTex, nearestRegionUV, 0.0).rg;

    vec2 motion = vec2(0.0);
    float disocc = 0.0;
    vec2 prevUV = uv;
    if (abs(rawMV.x) > 100.0 || abs(rawMV.y) > 100.0) {
        vec2 ndc = vec2(nearestRegionUV.x * 2.0 - 1.0, 1.0 - nearestRegionUV.y * 2.0);
        vec4 prevClip = params.clipToPrevClip * vec4(ndc, nearestDepth, 1.0);
        if (prevClip.w <= 1e-5) {
            disocc = 1.0;
        } else {
            vec2 prevNdc = prevClip.xy / prevClip.w;
            prevUV = vec2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
            motion = prevUV - nearestRegionUV;
        }
    } else {
        motion = rawMV;
        prevUV = uv + motion;
    }

    float nearP = max(params.extra.y, 0.01);
    float zCur = min(nearP / max(1.0 - clamp(centerDepth, 0.0, 0.99999), 1e-5), 65000.0);

    if (prevUV.x < 0.0 || prevUV.x > 1.0 || prevUV.y < 0.0 || prevUV.y > 1.0)
        disocc = 1.0;

    if (length(motion) > 0.12)
        disocc = 1.0;

    if (disocc < 0.5 && params.extra.x > 0.5) {
        float zSamp = textureLod(prevMotionDepthTex, prevUV, 0.0).z;
        float relErr = abs(zSamp - zCur) / max(min(zSamp, zCur), nearP * 4.0);
        if (relErr > 0.25)
            disocc = 1.0;
    }

    if (disocc > 0.5)
        motion = vec2(0.0);

    outMotionDepth = vec4(motion.x, motion.y, zCur, disocc);
}
