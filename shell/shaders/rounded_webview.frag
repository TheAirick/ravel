#version 440

layout(location = 0) in vec2 v_localPos;

layout(location = 0) out vec4 fragColor;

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

layout(binding = 1) uniform sampler2D tex;

void main()
{
    vec4 color = bgColor;
    if (contentSize.x > 0.5 && contentSize.y > 0.5
        && v_localPos.x >= 0.0 && v_localPos.y >= 0.0
        && v_localPos.x <= contentSize.x && v_localPos.y <= contentSize.y) {
        vec2 localNorm = clamp(v_localPos / contentSize, vec2(0.0), vec2(1.0));
        vec2 uv = uvRect.xy + localNorm * uvRect.zw;
        vec4 texel = texture(tex, uv);
        color = (forceOpaque > 0.5) ? vec4(texel.rgb, 1.0) : texel;
    }

    float r = clamp(cornerRadius, 0.0, 0.5 * min(itemSize.x, itemSize.y));
    float coverage = 1.0;
    if (r > 0.0) {
        vec2 halfSize = 0.5 * itemSize;
        vec2 p = abs(v_localPos - halfSize) - (halfSize - vec2(r));
        float dist = length(max(p, vec2(0.0))) + min(max(p.x, p.y), 0.0) - r;
        float px = max(length(vec2(dFdx(dist), dFdy(dist))), 0.0001);
        coverage = 1.0 - smoothstep(-0.5 * px, 0.5 * px, dist);
    }

    fragColor = color * (coverage * qt_Opacity);
}
