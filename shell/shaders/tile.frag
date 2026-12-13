#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 itemSize;
    float radius;
    float ringWidth;
    float haloPad;
    float activeMix;
    vec4 idleFill;
    vec4 idleStroke;
    vec4 activeBaseFill;
    vec4 ringTL;
    vec4 ringTR;
    vec4 ringBR;
    vec4 ringBL;
};

// Premultiplied Porter-Duff srcOver. Qt Quick 6 premultiplies QColor uniforms
// before uploading them to the UBO, so never double-multiply src.rgb * src.a.
vec4 srcOver(vec4 src, vec4 dst)
{
    return src + dst * (1.0 - clamp(src.a, 0.0, 1.0));
}

void main()
{
    float pad = max(haloPad, 0.0);
    vec2 tileSize = max(itemSize - vec2(pad * 2.0), vec2(2.0));
    vec2 halfSize = tileSize * 0.5;
    vec2 p = (qt_TexCoord0 - vec2(0.5)) * itemSize;
    vec2 uv = clamp((p + halfSize) / tileSize, vec2(0.0), vec2(1.0));

    float r = clamp(radius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q = abs(p) - (halfSize - vec2(r));
    float dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;

    float mixFactor = clamp(activeMix, 0.0, 1.0);
    float aa = 0.75;
    float outerMask = 1.0 - smoothstep(-aa, aa, dist);
    float borderW = mix(1.0, max(ringWidth, 1.5), mixFactor);
    float innerMask = 1.0 - smoothstep(-borderW - aa, -borderW + aa, dist);
    float ringMask = clamp(outerMask - innerMask, 0.0, 1.0);

    // Smooth 4-quadrant bilinear jewel color around the tile perimeter (Ardia DockRing feel).
    vec4 topCol = mix(ringTL, ringTR, uv.x);
    vec4 botCol = mix(ringBL, ringBR, uv.x);
    vec4 jewelCol = mix(topCol, botCol, uv.y);

    // Translucent frosted tinted glass interior (~18-24% favicon tint, warming gently near ring).
    float minHalf = max(min(halfSize.x, halfSize.y), 1.0);
    float edgeGlow = smoothstep(-minHalf * 0.92, -borderW, dist);
    float tintStrength = mix(0.18, 0.26, edgeGlow);
    vec4 activeFill = srcOver(jewelCol * tintStrength, activeBaseFill);

    // Subtle top-edge inner glass highlight on the luminous jewel ring.
    float topSheen = (1.0 - smoothstep(0.0, 0.35, uv.y)) * 0.14;
    vec4 activeRing = srcOver(vec4(topSheen), jewelCol);

    vec4 fillCol = mix(idleFill, activeFill, mixFactor);
    vec4 ringCol = mix(idleStroke, activeRing, mixFactor);

    // Soft subtle outer ambient halo (~4-6px gentle bleed, zero hard box edge).
    float outsideMask = 1.0 - outerMask;
    float dOut = max(dist, 0.0);
    float haloSigma = max(pad * 0.40, 1.0);
    float haloFalloff = exp(-(dOut * dOut) / (2.0 * haloSigma * haloSigma))
        * (1.0 - smoothstep(pad * 0.45, max(pad, 0.5), dOut));
    vec4 outerHalo = jewelCol * (0.28 * haloFalloff * mixFactor) * outsideMask;

    vec4 body = fillCol * innerMask + ringCol * ringMask;
    fragColor = (body + outerHalo) * qt_Opacity;
}
