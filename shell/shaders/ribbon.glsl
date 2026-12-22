// RAV-201: what every welcome-ribbon shader is told. Matches RibbonUniforms in RibbonLayer.cpp.
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    vec4 ramp[8];       // the ribbon's greys, dark to bright, linear light
    vec4 mark;          // the icon: middle x, y, size, and how much its near-white is held back
    vec4 shade;         // the shadow on the window: colour
    vec2 view;          // the window the track was made for, px
    float qt_Opacity;
    float shadows;      // 0 off .. 1 full
    float landing;      // 1: it is the icon now
    float trackLength;
};
const vec2 SHIFT = vec2(.44, .60); // which way shadows fall, px per px of height (RibbonMesh::Shift)
