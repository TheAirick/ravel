#version 440
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec3 across;
layout(location = 3) in vec4 what;
layout(location = 4) in vec3 edges;
layout(location = 0) out vec2 vWhere;

#include "ribbon.glsl"

void main()
{
    vWhere = vec2(edges.z / trackLength, (position.z + 96.) / 384.);
    gl_Position = qt_Matrix * vec4(position.xy + SHIFT * position.z, 0., 1.);
}
