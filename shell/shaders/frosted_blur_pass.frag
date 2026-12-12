#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 texelSize;
    vec2 direction;
    float blurScale;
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
    // Stage 1 of 2-pass separable Gaussian blur: 13 bilinear-interpolated taps
    // covering a full 25-texel discrete Gaussian (sigma = 4.6) with zero skipped texels.
    vec2 axis = direction * texelSize * blurScale;

    vec4 acc = sampleClamped(qt_TexCoord0, vec2(0.0)) * 0.08729172;

    acc += (sampleClamped(qt_TexCoord0,  axis *  1.48228530) + sampleClamped(qt_TexCoord0, -axis *  1.48228530)) * 0.16467224;
    acc += (sampleClamped(qt_TexCoord0,  axis *  3.45874242) + sampleClamped(qt_TexCoord0, -axis *  3.45874242)) * 0.13037960;
    acc += (sampleClamped(qt_TexCoord0,  axis *  5.43538230) + sampleClamped(qt_TexCoord0, -axis *  5.43538230)) * 0.08563763;
    acc += (sampleClamped(qt_TexCoord0,  axis *  7.41230558) + sampleClamped(qt_TexCoord0, -axis *  7.41230558)) * 0.04666334;
    acc += (sampleClamped(qt_TexCoord0,  axis *  9.38960799) + sampleClamped(qt_TexCoord0, -axis *  9.38960799)) * 0.02109257;
    acc += (sampleClamped(qt_TexCoord0,  axis * 11.36737882) + sampleClamped(qt_TexCoord0, -axis * 11.36737882)) * 0.00790876;

    fragColor = acc * qt_Opacity;
}
