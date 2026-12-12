#version 440

layout(location = 0) in vec4 qt_VertexPosition;

layout(location = 0) out vec2 v_localPos;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    vec4 uvRect;
    vec4 bgColor;
    vec2 itemSize;
    vec2 contentSize;
    float cornerRadius;
    float qt_Opacity;
    float forceOpaque;
    float _pad;
};

void main()
{
    v_localPos = qt_VertexPosition.xy;
    gl_Position = qt_Matrix * qt_VertexPosition;
}
