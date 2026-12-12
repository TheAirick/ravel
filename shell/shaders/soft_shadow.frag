#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    vec2 cardSize;
    vec2 shadowOffset;
    float radius;
    float blurSigma;
    float spread;
    vec4 shadowColor;
};

float sdRoundedBox(vec2 p, vec2 halfExtents, float r)
{
    vec2 q = abs(p) - (halfExtents - vec2(r));
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

void main()
{
    vec2 quadSize = max(itemSize, vec2(1.0));
    vec2 cardHalf = max(cardSize * 0.5, vec2(1.0));
    float r = clamp(radius, 0.0, min(cardHalf.x, cardHalf.y));
    float sigma = max(blurSigma, 1.0);
    float maxSpread = max(spread, 1.0);

    // Pixel coordinate relative to the card center.
    vec2 pCard = (qt_TexCoord0 - vec2(0.5)) * quadSize;

    // Signed distance to the card itself (for interior knockout & tight contact shadow).
    float dCard = sdRoundedBox(pCard, cardHalf, r);

    // Signed distance to the offset shadow caster (for key Gaussian falloff).
    float dShadow = sdRoundedBox(pCard - shadowOffset, cardHalf, r);

    // Smooth analytic Gaussian-blurred box approximation:
    // 1 / (1 + exp(1.6*u + 0.14*u*|u|)) matches 0.5 * erfc(u / sqrt(2)) within ~1%
    // across all distances while using only GLSL 100es/120-safe built-ins.
    float u = clamp(dShadow / sigma, -6.0, 6.0);
    float keyLobe = 1.0 / (1.0 + exp(1.6 * u + 0.14 * u * abs(u)));

    // Tight ambient contact lobe right along the card perimeter for crisp grounding
    // on both white web pages and dark glass.
    float contactSigma = max(2.5, sigma * 0.28);
    float tc = max(dCard, 0.0) / contactSigma;
    float contactLobe = exp(-0.5 * tc * tc * 1.6);

    // Feather smoothly to exact 0.0 well before the quad boundary -> zero visible box edge.
    float spreadFade = 1.0 - smoothstep(maxSpread * 0.15, maxSpread, max(dShadow, 0.0));
    vec2 edgeDist = quadSize * 0.5 - abs(pCard);
    float edgeFade = smoothstep(0.0, 6.0, min(edgeDist.x, edgeDist.y));

    // Knock out the card interior with anti-aliasing so translucent frosted glass cards
    // never darken unevenly and opaque cards never show a light hairline seam.
    float outsideCard = smoothstep(-1.5, 0.0, dCard);

    float shadowMask = clamp(keyLobe * 0.88 + contactLobe * 0.24, 0.0, 1.0)
        * spreadFade * edgeFade * outsideCard;

    // Qt Quick 6 ShaderEffect premultiplies QColor uniforms before uploading to the UBO.
    // Unpremultiply once so both pure black and tinted shadows output exact premultiplied RGBA.
    float baseA = clamp(shadowColor.a, 0.0, 1.0);
    vec3 straightRgb = (baseA > 0.001) ? (shadowColor.rgb / baseA) : vec3(0.0);
    float alpha = baseA * shadowMask;

    fragColor = vec4(straightRgb * alpha, alpha) * qt_Opacity;
}
