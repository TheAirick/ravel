#version 440
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec3 across;
layout(location = 3) in vec4 what;   // sheen, place across the ribbon, half width, inside the icon
layout(location = 4) in vec3 edges;  // px to the two edges, px along the track

layout(location = 0) out vec3 vPosition;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec3 vAcross;
layout(location = 3) out vec4 vWhat;
layout(location = 4) out vec3 vEdges;

#include "ribbon.glsl"

void main()
{
    vPosition = position;
    vNormal = normal;
    vAcross = across;
    vWhat = what;
    vEdges = edges;
    gl_Position = qt_Matrix * vec4(position.xy, 0., 1.);
}
