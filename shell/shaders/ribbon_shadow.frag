#version 440
#extension GL_GOOGLE_include_directive : require

// The ribbon's soft shadow on the window. Overlaps keep the darker one, they don't add up.
layout(location = 0) in vec4 vStrip;
layout(location = 0) out vec4 fragColor;

#include "ribbon.glsl"

void main()
{
    float a = (1. - smoothstep(vStrip.y - vStrip.z, vStrip.y + vStrip.z, abs(vStrip.x))) * vStrip.w;
    fragColor = vec4(shade.rgb, 1.) * a;
}
