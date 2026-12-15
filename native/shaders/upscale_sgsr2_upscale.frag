#version 450

precision highp float;
precision mediump int;

// Qualcomm SGSR v2 Upscale pass (Adreno-optimized): 5-tap spatial cross + single bilinear history temporal accumulation.
layout(location = 0) in highp vec2 uv;
layout(location = 0) out mediump vec4 outColor;
layout(location = 1) out mediump vec4 outHistory;

layout(set = 0, binding = 0) uniform sampler2D colorTex;
layout(set = 0, binding = 1) uniform sampler2D motionDepthTex;
layout(set = 0, binding = 2) uniform sampler2D prevHistoryTex;

layout(push_constant) uniform Sgsr2UpscaleParams {
    vec2 srcOrigin;
    vec2 srcSpan;
    vec2 renderSize;
    vec2 texInvSize;
    vec2 displaySize;
    vec2 jitterOffset;
    float resetHistory;
    float sharpness;
    vec2 pad;
} params;

mediump vec3 rgbToYCoCg(mediump vec3 c)
{
    return vec3(
         0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
         0.5  * c.r             - 0.5  * c.b,
        -0.25 * c.r + 0.5 * c.g - 0.25 * c.b
    );
}

mediump vec3 yCoCgToRgb(mediump vec3 ycc)
{
    mediump float t = ycc.x - ycc.z;
    return vec3(t + ycc.y, ycc.x + ycc.z, t - ycc.y);
}

mediump vec3 clipToBox(mediump vec3 p, mediump vec3 boxCenter, mediump vec3 boxHalf)
{
    mediump vec3 delta = p - boxCenter;
    mediump vec3 scale = abs(delta) / max(boxHalf, vec3(1e-4));
    mediump float maxScale = max(scale.x, max(scale.y, scale.z));
    return maxScale > 1.0 ? boxCenter + delta / maxScale : p;
}

void main()
{
    highp vec2 minUV = params.srcOrigin + 0.5 * params.texInvSize;
    highp vec2 maxUV = params.srcOrigin + params.srcSpan - 0.5 * params.texInvSize;
    highp vec2 renderPos = uv * params.renderSize + params.jitterOffset;
    highp vec2 centerUV = clamp(params.srcOrigin + renderPos * params.texInvSize, minUV, maxUV);

    mediump vec3 c = textureLod(colorTex, centerUV, 0.0).rgb;
    mediump vec3 n = textureLod(colorTex, clamp(centerUV + vec2(0.0, -params.texInvSize.y), minUV, maxUV), 0.0).rgb;
    mediump vec3 s = textureLod(colorTex, clamp(centerUV + vec2(0.0,  params.texInvSize.y), minUV, maxUV), 0.0).rgb;
    mediump vec3 e = textureLod(colorTex, clamp(centerUV + vec2( params.texInvSize.x, 0.0), minUV, maxUV), 0.0).rgb;
    mediump vec3 w = textureLod(colorTex, clamp(centerUV + vec2(-params.texInvSize.x, 0.0), minUV, maxUV), 0.0).rgb;

    mediump vec3 crossMean = (c + n + s + e + w) * 0.2;
    mediump vec3 minRGB = min(c, min(min(n, s), min(e, w)));
    mediump vec3 maxRGB = max(c, max(max(n, s), max(e, w)));

    mediump vec3 yc = rgbToYCoCg(c);
    mediump vec3 yn = rgbToYCoCg(n);
    mediump vec3 ys = rgbToYCoCg(s);
    mediump vec3 ye = rgbToYCoCg(e);
    mediump vec3 yw = rgbToYCoCg(w);
    mediump vec3 m1 = (yc + yn + ys + ye + yw) * 0.2;
    mediump vec3 m2 = (yc * yc + yn * yn + ys * ys + ye * ye + yw * yw) * 0.2;

    mediump vec3 span = maxRGB - minRGB;
    mediump float lumaRange = dot(span, vec3(0.25, 0.5, 0.25));
    mediump float edgeAtten = 1.0 / (1.0 + lumaRange * 3.5);
    mediump vec3 curSample = clamp(c + (c - crossMean) * (params.sharpness * edgeAtten), minRGB, maxRGB);

    highp vec4 md = textureLod(motionDepthTex, clamp(uv, vec2(0.0), vec2(1.0)), 0.0);
    highp vec2 motion = md.xy;
    mediump float disocc = md.w;
    highp vec2 prevUV = uv + motion;

    if (params.resetHistory > 0.5 || disocc > 0.5 ||
        prevUV.x < 0.0 || prevUV.x > 1.0 || prevUV.y < 0.0 || prevUV.y > 1.0) {
        outColor = vec4(curSample, 1.0);
        outHistory = vec4(curSample, 0.0);
        return;
    }

    mediump vec4 prevSample = textureLod(prevHistoryTex, prevUV, 0.0);
    mediump vec3 prevRGB = prevSample.rgb;
    mediump float prevConf = prevSample.a;

    mediump float motionLen = length(motion * params.displaySize);
    mediump float motionFactor = clamp(motionLen * (1.0 / 16.0), 0.0, 1.0);

    mediump vec3 sigma = sqrt(max(m2 - m1 * m1, vec3(0.0)));
    mediump float gamma = mix(1.15, 0.65, motionFactor);
    mediump vec3 prevYcc = rgbToYCoCg(prevRGB);
    mediump vec3 clippedYcc = clipToBox(prevYcc, m1, gamma * sigma);
    mediump vec3 clippedPrev = clamp(yCoCgToRgb(clippedYcc), vec3(0.0), vec3(1.0));

    mediump float clipDist = length(prevYcc - clippedYcc);
    mediump float sigmaLen = max(length(sigma), 0.03);
    mediump float reject = clamp((clipDist - 0.25 * sigmaLen) / (1.5 * sigmaLen), 0.0, 1.0);

    mediump float alpha = mix(0.10, 0.35, motionFactor);
    alpha = max(alpha, mix(alpha, 0.85, reject));
    if (prevConf < 0.5)
        alpha = max(alpha, 0.35);

    mediump vec3 accum = mix(clippedPrev, curSample, alpha);
    mediump float newAlpha = mix(min(prevConf + 0.25, 1.0), 0.25, reject);
    mediump float sharpScale = mix(1.0, 0.30, reject);

    mediump vec3 lo = min(accum, minRGB);
    mediump vec3 hi = max(accum, maxRGB);
    mediump vec3 finalRGB = clamp(accum + (accum - crossMean) * (params.sharpness * sharpScale * edgeAtten), lo, hi);

    outColor = vec4(finalRGB, 1.0);
    outHistory = vec4(accum, newAlpha);
}
