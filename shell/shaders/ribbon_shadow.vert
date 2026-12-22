#version 440
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 position;
layout(location = 1) in vec4 strip; // place across, half width, blur, strength
layout(location = 0) out vec4 vStrip;

#include "ribbon.glsl"

void main()
{
    vStrip = strip;
    gl_Position = qt_Matrix * vec4(position, 0., 1.);
}
