#version 450

// AMD FidelityFX Super Resolution 1.0 - Pass 1 (EASU: Edge-Adaptive Spatial Upsampling).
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

float fsrLuma(vec3 c)
{
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

void fsrEasuSet(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
                float lA, float lB, float lC, float lD, float lE)
{
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w = pp.x * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) * pp.y;
    if (biV) w = pp.x * pp.y;

    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 1e-5 ? (1.0 / lenX) : 0.0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 1e-5 ? (1.0 / lenY) : 0.0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void fsrEasuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c)
{
    vec2 v;
    v.x = (off.x * dir.x) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    v *= len;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (9.0 / 16.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main()
{
    vec2 srcSize = 1.0 / params.srcInvSize;
    vec2 minUV = params.srcOrigin + 0.5 * params.srcInvSize;
    vec2 maxUV = params.srcOrigin + params.srcSpan - 0.5 * params.srcInvSize;
    vec2 texUV = clamp(params.srcOrigin + uv * params.srcSpan, minUV, maxUV);

    vec2 pp = texUV * srcSize - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;

    vec2 baseUV = (fp + 0.5) * params.srcInvSize;
#define SAMPLE_TAP(ox, oy) \
    textureLod(srcTex, clamp(baseUV + vec2(float(ox), float(oy)) * params.srcInvSize, minUV, maxUV), 0.0).rgb

    vec3 b = SAMPLE_TAP( 0, -1);
    vec3 c = SAMPLE_TAP( 1, -1);
    vec3 e = SAMPLE_TAP(-1,  0);
    vec3 f = SAMPLE_TAP( 0,  0);
    vec3 g = SAMPLE_TAP( 1,  0);
    vec3 h = SAMPLE_TAP( 2,  0);
    vec3 i = SAMPLE_TAP(-1,  1);
    vec3 j = SAMPLE_TAP( 0,  1);
    vec3 k = SAMPLE_TAP( 1,  1);
    vec3 l = SAMPLE_TAP( 2,  1);
    vec3 n = SAMPLE_TAP( 0,  2);
    vec3 o = SAMPLE_TAP( 1,  2);
#undef SAMPLE_TAP

    float lb = fsrLuma(b), lc = fsrLuma(c);
    float le = fsrLuma(e), lf = fsrLuma(f), lg = fsrLuma(g), lh = fsrLuma(h);
    float li = fsrLuma(i), lj = fsrLuma(j), lk = fsrLuma(k), ll = fsrLuma(l);
    float ln = fsrLuma(n), lo = fsrLuma(o);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    fsrEasuSet(dir, len, pp, true,  false, false, false, lb, le, lf, lg, lj);
    fsrEasuSet(dir, len, pp, false, true,  false, false, lc, lf, lg, lh, lk);
    fsrEasuSet(dir, len, pp, false, false, true,  false, lf, li, lj, lk, ln);
    fsrEasuSet(dir, len, pp, false, false, false, true,  lg, lj, lk, ll, lo);

    float dir2 = dot(dir, dir);
    if (dir2 < 1.0 / 32768.0) {
        dir = vec2(1.0, 0.0);
    } else {
        dir *= inversesqrt(dir2);
    }

    len = len * 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 min4 = min(min(f, g), min(j, k));
    vec3 max4 = max(max(f, g), max(j, k));

    vec3 aC = vec3(0.0);
    float aW = 0.0;
    fsrEasuTap(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    fsrEasuTap(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    fsrEasuTap(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    fsrEasuTap(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    fsrEasuTap(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    fsrEasuTap(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    fsrEasuTap(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    fsrEasuTap(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    fsrEasuTap(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    fsrEasuTap(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    fsrEasuTap(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);
    fsrEasuTap(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);

    vec3 outRGB = clamp(aC / max(aW, 1e-5), min4, max4);
    color = vec4(outRGB, 1.0);
}
