#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    vec2 texelSize;
    float radius;
    float blurRadius;
    float borderWidth;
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
    // 25-tap interleaved 3-ring circular blur over the 2x-downsampled live canvas strip.
    // Effective visual blur radius is ~2x blurRadius logical pixels (~30 px), dissolving
    // underlying web page text into smooth frosted glass while staying single-pass at 120 fps.
    vec2 r1 = texelSize * (blurRadius * 0.35);
    vec2 r2 = texelSize * (blurRadius * 0.70);
    vec2 r3 = texelSize * blurRadius;

    vec4 acc = sampleClamped(qt_TexCoord0, vec2(0.0, 0.0)) * 0.12;

    // Ring 1 (8 taps at 0, 45, 90, ... degrees; weight 0.055 each = 0.44)
    const float c45 = 0.70710678;
    acc += sampleClamped(qt_TexCoord0, vec2( 1.0,  0.0) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2( c45,  c45) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2( 0.0,  1.0) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2(-c45,  c45) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2(-1.0,  0.0) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2(-c45, -c45) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2( 0.0, -1.0) * r1) * 0.055;
    acc += sampleClamped(qt_TexCoord0, vec2( c45, -c45) * r1) * 0.055;

    // Ring 2 (8 taps rotated by 22.5 degrees; weight 0.035 each = 0.28)
    const float c22 = 0.92387953;
    const float s22 = 0.38268343;
    acc += sampleClamped(qt_TexCoord0, vec2( c22,  s22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2( s22,  c22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2(-s22,  c22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2(-c22,  s22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2(-c22, -s22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2(-s22, -c22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2( s22, -c22) * r2) * 0.035;
    acc += sampleClamped(qt_TexCoord0, vec2( c22, -s22) * r2) * 0.035;

    // Ring 3 (8 taps rotated by 11.25 degrees; weight 0.020 each = 0.16)
    const float c11 = 0.98078528;
    const float s11 = 0.19509032;
    const float c56 = 0.55557023;
    const float s56 = 0.83146961;
    acc += sampleClamped(qt_TexCoord0, vec2( c11,  s11) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2( c56,  s56) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2(-s11,  c11) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2(-s56,  c56) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2(-c11, -s11) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2(-c56, -s56) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2( s11, -c11) * r3) * 0.020;
    acc += sampleClamped(qt_TexCoord0, vec2( s56, -c56) * r3) * 0.020;

    // Qt Quick 6 ShaderEffect premultiplies QColor uniforms before uploading them to the UBO
    // (rgb is already multiplied by a), and ShaderEffectSource textures are premultiplied.
    // Composite every layer with standard premultiplied Porter-Duff srcOver so light mode,
    // Space tint, and the hairline rim are never double-premultiplied.
    float tintA = clamp(tintColor.a, 0.0, 1.0);
    vec3 tintStraightRgb = (tintA > 0.001) ? (tintColor.rgb / tintA) : vec3(0.0);

    // Composite premultiplied blurred strip over opaque tintStraightRgb so off-canvas edges
    // during slide-in/slide-out remain smoothly frosted without dark fringes.
    vec3 backdropRgb = acc.rgb + tintStraightRgb * (1.0 - clamp(acc.a, 0.0, 1.0));

    // Composite premultiplied frosted glass tint and Space accent tint over opaque backdropRgb.
    vec3 frosted = backdropRgb * (1.0 - tintA) + tintColor.rgb;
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
