#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float fadeStart;
    float fadeEnd;
};

layout(binding = 1) uniform sampler2D source;

void main()
{
    vec4 color = texture(source, qt_TexCoord0);
    float alpha = 1.0;
    if (fadeEnd < 0.9999 || fadeStart < fadeEnd) {
        if (qt_TexCoord0.x >= fadeEnd) {
            alpha = 0.0;
        } else if (qt_TexCoord0.x > fadeStart) {
            float span = max(fadeEnd - fadeStart, 0.0001);
            float t = clamp((qt_TexCoord0.x - fadeStart) / span, 0.0, 1.0);
            alpha = 1.0 - smoothstep(0.0, 1.0, t);
        }
    }
    fragColor = color * (alpha * qt_Opacity);
}
