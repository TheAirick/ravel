#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    float radius;
    float ringWidth;
    float activeMix;
    vec4 idleFill;
    vec4 idleStroke;
    vec4 fillA;
    vec4 fillB;
    vec4 ringA;
    vec4 ringB;
};

void main()
{
    vec2 halfSize = max(itemSize * 0.5, vec2(1.0));
    vec2 p = (qt_TexCoord0 - vec2(0.5)) * itemSize;
    float r = clamp(radius, 0.0, min(halfSize.x, halfSize.y));

    vec2 q = abs(p) - (halfSize - vec2(r));
    float dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;

    float aa = 0.75;
    float outerMask = 1.0 - smoothstep(-aa, aa, dist);
    float borderW = mix(1.0, max(ringWidth, 1.0), clamp(activeMix, 0.0, 1.0));
    float innerMask = 1.0 - smoothstep(-borderW - aa, -borderW + aa, dist);
    float ringMask = clamp(outerMask - innerMask, 0.0, 1.0);

    float t = clamp(qt_TexCoord0.x, 0.0, 1.0);
    vec4 activeFill = mix(fillA, fillB, t);
    vec4 activeRing = mix(ringA, ringB, t);

    float mixFactor = clamp(activeMix, 0.0, 1.0);
    vec4 fillCol = mix(idleFill, activeFill, mixFactor);
    vec4 ringCol = mix(idleStroke, activeRing, mixFactor);

    vec4 fillPre = vec4(fillCol.rgb * fillCol.a, fillCol.a) * innerMask;
    vec4 ringPre = vec4(ringCol.rgb * ringCol.a, ringCol.a) * ringMask;

    fragColor = (fillPre + ringPre) * qt_Opacity;
}
