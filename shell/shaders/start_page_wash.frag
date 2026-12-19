#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    float cornerRadius;
    float topAlpha;
    float bottomAlpha;
    vec4 backdropColor;
    vec4 accentColor;
};

vec3 unpremul(vec4 c)
{
    return (c.a > 0.001) ? (c.rgb / c.a) : vec3(0.0);
}

void main()
{
    vec2 safeSize = max(itemSize, vec2(1.0));
    vec2 pos = qt_TexCoord0 * safeSize;
    float maxDim = max(safeSize.x, safeSize.y);

    // Qt Quick 6 ShaderEffect premultiplies QColor uniforms before uploading them to the UBO.
    vec3 baseRgb = unpremul(backdropColor);
    vec3 accentRgb = unpremul(accentColor);

    // Top-left wash: smooth quartic/cubic falloff with zero center cone or outer cutoff ring.
    vec2 c1 = vec2(safeSize.x * 0.24, safeSize.y * 0.14);
    float r1 = max(maxDim * 0.72, 1.0);
    vec2 d1 = pos - c1;
    float s1 = 1.0 - clamp(dot(d1, d1) / (r1 * r1), 0.0, 1.0);
    float w1 = s1 * s1 * s1 * (0.5 + 0.5 * s1);
    float a1 = clamp(topAlpha * w1, 0.0, 1.0);

    // Bottom-right wash: smooth quadratic falloff.
    vec2 c2 = vec2(safeSize.x * 0.80, safeSize.y * 0.86);
    float r2 = max(maxDim * 0.60, 1.0);
    vec2 d2 = pos - c2;
    float s2 = 1.0 - clamp(dot(d2, d2) / (r2 * r2), 0.0, 1.0);
    float w2 = s2 * s2;
    float a2 = clamp(bottomAlpha * w2, 0.0, 1.0);

    vec3 col = mix(mix(baseRgb, accentRgb, a1), accentRgb, a2);

    // Static physical-pixel Interleaved Gradient Noise (+/-0.5 LSB) eliminates 8-bit banding.
    float ign = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
    col = clamp(col + vec3((ign - 0.5) / 255.0), vec3(0.0), vec3(1.0));

    float outerMask = 1.0;
    if (cornerRadius > 0.01) {
        vec2 halfSize = safeSize * 0.5;
        vec2 p = pos - halfSize;
        float r = clamp(cornerRadius, 0.0, min(halfSize.x, halfSize.y));
        vec2 q = abs(p) - (halfSize - vec2(r));
        float dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
        float aa = 0.75;
        outerMask = 1.0 - smoothstep(-aa, aa, dist);
    }

    fragColor = vec4(col * outerMask, outerMask) * qt_Opacity;
}
