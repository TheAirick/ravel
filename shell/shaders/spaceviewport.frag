#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    float radius;
    float featherPx;
};

layout(binding = 1) uniform sampler2D source;

// RAV-76 / RAV-53 item 4: Space pager viewport mask (enabled ONLY while moving).
// Applies rounded corners (radius) and a moving-only left/right edge feather (featherPx)
// so pills and rows never hit a hard vertical clip edge mid-slide.
void main()
{
    vec4 color = texture(source, qt_TexCoord0);
    vec2 sz = max(itemSize, vec2(1.0));
    vec2 px = qt_TexCoord0 * sz;

    // Rounded-rectangle corner SDF (1 px anti-aliased edge).
    vec2 halfSize = sz * 0.5;
    float r = clamp(radius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q = abs(px - halfSize) - (halfSize - vec2(r));
    float dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
    float cornerAlpha = 1.0 - smoothstep(-0.5, 0.5, dist);

    // Soft left/right horizontal edge feather while the pager is moving.
    float featherAlpha = 1.0;
    if (featherPx > 0.5) {
        float edgeDist = min(px.x, sz.x - px.x);
        featherAlpha = clamp(edgeDist / featherPx, 0.0, 1.0);
    }

    fragColor = color * (cornerAlpha * featherAlpha * qt_Opacity);
}
