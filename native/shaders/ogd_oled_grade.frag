#version 450

precision highp float;
precision mediump int;

// D3 Odin-tuned OLED debanding + black-floor + vibrance / ACES filmic grading.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D srcTex;

layout(push_constant) uniform OledParams {
    vec2 srcInvSize;
    vec2 cursorPos;
    vec2 srcSpan;
    float mode;
    float pad;
} params;

float ign(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

vec3 deband(vec2 texUV, vec3 c, float n)
{
    float r = 2.0 + 4.0 * n;
    vec2 d1 = vec2(round(r), round(r * 0.5)) * params.srcInvSize;
    vec2 d2 = vec2(-d1.y, d1.x);
    vec3 avg = 0.25 * (
        textureLod(srcTex, clamp(texUV + d1, vec2(0.0), vec2(1.0)), 0.0).rgb +
        textureLod(srcTex, clamp(texUV - d1, vec2(0.0), vec2(1.0)), 0.0).rgb +
        textureLod(srcTex, clamp(texUV + d2, vec2(0.0), vec2(1.0)), 0.0).rgb +
        textureLod(srcTex, clamp(texUV - d2, vec2(0.0), vec2(1.0)), 0.0).rgb
    );
    vec3 diff = abs(avg - c);
    float m = max(diff.r, max(diff.g, diff.b));
    // Smoothly blend only on near-flat gradients (< 3.5/255) so edges and UI stay sharp
    float w = smoothstep(3.5 / 255.0, 0.5 / 255.0, m);
    vec3 outc = mix(c, avg, w * 0.75);
    outc += (n - 0.5) / 255.0;
    return clamp(outc, 0.0, 1.0);
}

vec3 vibrance(vec3 c, float amount)
{
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float sat = mx - mn;
    float amt = amount * (1.0 - clamp(sat * 1.15, 0.0, 0.85));
    return clamp(mix(vec3(l), c, 1.0 + amt), 0.0, 1.0);
}

vec3 aces_approx(vec3 x)
{
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main()
{
    vec2 texUV = uv * params.srcSpan;
    vec4 base = textureLod(srcTex, texUV, 0.0);
    vec3 c = base.rgb;

    if (params.mode >= 0.5) {
        float n = ign(gl_FragCoord.xy);
        c = deband(texUV, c, n);

        // Subtle OLED black-floor toe (deepens raised shadow haze without crushing dark detail)
        vec3 toe = smoothstep(vec3(0.0), vec3(0.065), c);
        c = mix(c * 0.80, c, toe);

        if (params.mode < 1.5) {
            // Mode 1 (OLED Rich): mild S-contrast + +12% saturation-aware vibrance
            vec3 sc = c * c * (3.0 - 2.0 * c);
            c = mix(c, sc, 0.14);
            c = vibrance(c, 0.12);
        } else {
            // Mode 2 (Filmic ACES): linear-light filmic tone rolloff + +15% vibrance
            vec3 lin = pow(max(c, vec3(0.0)), vec3(2.2));
            lin = aces_approx(lin * 1.12);
            c = pow(lin, vec3(1.0 / 2.2));
            c = vibrance(c, 0.15);
        }
    }

    if (params.cursorPos.x >= 0.0) {
        vec2 d = gl_FragCoord.xy - params.cursorPos;
        if (d.x >= -2.5 && d.x <= 24.0 && d.y >= -2.5 && d.y <= 30.0) {
            bool in_head = (d.x >= 0.0) && (d.x <= d.y * 0.72) && (d.y <= 18.0 + d.x * 0.32);
            bool in_border = (d.x >= -1.8) && (d.x <= d.y * 0.72 + 2.2) &&
                             (d.y >= d.x * 1.15 - 2.0) && (d.y <= 19.8 + d.x * 0.32);
            if (in_head) {
                c = mix(vec3(1.0, 0.95, 0.80), vec3(0.92, 0.76, 0.42), clamp(d.y / 24.0, 0.0, 1.0));
            } else if (in_border) {
                c = vec3(0.05, 0.04, 0.03);
            }
        }
    }

    color = vec4(c, base.a);
}
