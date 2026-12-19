#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    vec2 texelSize;
    float radius;
    float blurScale;
    float borderWidth;
    float guardAlpha;
    float guardLo;
    float guardHi;
    vec4 tintColor;
    vec4 workspaceTint;
    vec4 borderColor;
};

layout(binding = 1) uniform sampler2D source;

vec4 sampleClamped(vec2 uv, vec2 offset)
{
    vec2 halfTexel = texelSize * 0.5;
    vec2 clampedUv = clamp(uv + offset, halfTexel, vec2(1.0) - halfTexel);
    return texture(source, clampedUv);
}

void main()
{
    // Stage 2 of 2-pass separable Gaussian blur: 13 bilinear-interpolated vertical taps
    // over the horizontally blurred intermediate texture (effective 25x25 = 625-tap smooth
    // Gaussian kernel with zero grain or ghosting on sharp web text).
    vec2 axis = vec2(0.0, texelSize.y * blurScale);

    vec4 acc = sampleClamped(qt_TexCoord0, vec2(0.0)) * 0.08729172;

    acc += (sampleClamped(qt_TexCoord0,  axis *  1.48228530) + sampleClamped(qt_TexCoord0, -axis *  1.48228530)) * 0.16467224;
    acc += (sampleClamped(qt_TexCoord0,  axis *  3.45874242) + sampleClamped(qt_TexCoord0, -axis *  3.45874242)) * 0.13037960;
    acc += (sampleClamped(qt_TexCoord0,  axis *  5.43538230) + sampleClamped(qt_TexCoord0, -axis *  5.43538230)) * 0.08563763;
    acc += (sampleClamped(qt_TexCoord0,  axis *  7.41230558) + sampleClamped(qt_TexCoord0, -axis *  7.41230558)) * 0.04666334;
    acc += (sampleClamped(qt_TexCoord0,  axis *  9.38960799) + sampleClamped(qt_TexCoord0, -axis *  9.38960799)) * 0.02109257;
    acc += (sampleClamped(qt_TexCoord0,  axis * 11.36737882) + sampleClamped(qt_TexCoord0, -axis * 11.36737882)) * 0.00790876;

    // Qt Quick 6 ShaderEffect premultiplies QColor uniforms before uploading them to the UBO
    // (rgb is already multiplied by a), and ShaderEffectSource textures are premultiplied.
    // Composite every layer with standard premultiplied Porter-Duff srcOver so light mode,
    // Space tint, and the hairline rim are never double-premultiplied.
    float tintA = clamp(tintColor.a, 0.0, 1.0);
    vec3 tintStraightRgb = (tintA > 0.001) ? (tintColor.rgb / tintA) : vec3(0.0);

    // Composite premultiplied blurred strip over opaque tintStraightRgb so off-canvas edges
    // during slide-in/slide-out remain smoothly frosted without dark fringes.
    vec3 backdropRgb = acc.rgb + tintStraightRgb * (1.0 - clamp(acc.a, 0.0, 1.0));

    // RAV-86 §3.2 contrast guard: pulls tint opacity up toward guardAlpha only where
    // the blurred page behind differs strongly in brightness from the glass tint.
    // Enabled by default via Theme.glassGuardEnabled; setting guardAlpha == tintColor.a turns it off.
    float guardA = clamp(guardAlpha, tintA, 1.0);
    vec3 frosted;
    if (guardA > tintA + 0.0001) {
        float lb = dot(backdropRgb, vec3(0.2126, 0.7152, 0.0722));
        float lt = dot(tintStraightRgb, vec3(0.2126, 0.7152, 0.0722));
        float k = smoothstep(guardLo, max(guardHi, guardLo + 0.001), abs(lb - lt));
        float effectiveA = mix(tintA, guardA, k);
        frosted = backdropRgb * (1.0 - effectiveA) + tintStraightRgb * effectiveA;
    } else {
        frosted = backdropRgb * (1.0 - tintA) + tintColor.rgb;
    }
    frosted = frosted * (1.0 - clamp(workspaceTint.a, 0.0, 1.0)) + workspaceTint.rgb;

    // Rounded-rect SDF clip + crisp 1 px hairline rim in the same draw call.
    vec2 halfSize = max(itemSize * 0.5, vec2(1.0));
    vec2 p = (qt_TexCoord0 - vec2(0.5)) * itemSize;
    float r = clamp(radius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q = abs(p) - (halfSize - vec2(r));
    float dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;

    float aa = 0.75;
    float outerMask = 1.0 - smoothstep(-aa, aa, dist);
    float bw = max(borderWidth, 0.0);
    float innerMask = 1.0 - smoothstep(-bw - aa, -bw + aa, dist);
    float borderMask = clamp(outerMask - innerMask, 0.0, 1.0);

    vec3 borderOver = frosted * (1.0 - clamp(borderColor.a, 0.0, 1.0)) + borderColor.rgb;
    vec3 rimmed = mix(frosted, borderOver, borderMask);
    fragColor = vec4(rimmed * outerMask, outerMask) * qt_Opacity;
}
