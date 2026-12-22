#version 440
#extension GL_GOOGLE_include_directive : require

// The satin. RibbonStill.cpp has the same lines for computers without a graphics card.
layout(location = 0) in vec3 vPosition;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec3 vAcross;
layout(location = 3) in vec4 vWhat;
layout(location = 4) in vec3 vEdges;
layout(location = 0) out vec4 fragColor;

#include "ribbon.glsl"
layout(binding = 1) uniform sampler2D heights; // the ribbon seen from the light: place on the track, height
layout(binding = 2) uniform sampler2D art;     // the icon's own drawing, without its plate

const int TAPS = 16;

// How much light gets past the strands above.
float light()
{
    vec2 at = vPosition.xy + SHIFT * vPosition.z;
    float covered = 0.;
    for (int k = 0; k < TAPS; ++k) {
        float a = float(k) * 2.39996, r = 9. * sqrt((float(k) + .5) / float(TAPS));
        vec4 t = texture(heights, (at + r * vec2(cos(a), sin(a))) / view);
        float along = (t.r * 255. * 256. + t.g * 255.) / 65535. * trackLength, z = t.b * 384. - 96.;
        // a strand doesn't shade itself, only the strands it passes over
        covered += t.a > .5 && z > vPosition.z + 3. && abs(along - vEdges.z) > 120. ? 1. : 0.;
    }
    return 1. - shadows * covered / float(TAPS);
}

vec3 satin(float x)
{
    x = clamp(x, 0., 1.) * 7.;
    int i = int(min(floor(x), 6.));
    return mix(ramp[i].rgb, ramp[i + 1].rgb, smoothstep(0., 1., x - float(i)));
}

float edge(float d) { return d / max(length(vec2(dFdx(d), dFdy(d))), 1e-4); }

void main()
{
    float cover = clamp(min(edge(vEdges.x), edge(vEdges.y)) + .5, 0., 1.);
    float sheen = vWhat.x, across = vWhat.y, halfWidth = vWhat.z, inMark = vWhat.w;

    vec3 n = normalize(vNormal + vAcross * across * .07); // a slight roll across the width
    vec3 toLight = normalize(vec3(-.46, -.62, .78)), glint = normalize(toLight + vec3(0., 0., 1.));
    float l = shadows > 0. ? light() : 1.;
    float x = (.16 + .66 * smoothstep(-.10, 1., dot(n, toLight)) + .30 * sheen * smoothstep(.55, 1., dot(n, glint))) * mix(.40, 1., l);
    float rim = smoothstep(halfWidth - 1.7, halfWidth - .6, abs(across) * halfWidth);
    vec3 col = pow(satin(x + rim * .14 * l), vec3(1. / 2.2));

    // inside the R the ribbon wears the icon's own drawing, so it lands as the icon and not as a likeness
    vec4 a = texture(art, (vPosition.xy - mark.xy) / mark.z + .5);
    a.rgb *= mark.w;
    float k = max(inMark, landing);
    vec4 o = k > .999 ? a : vec4(mix(col, a.rgb + col * (1. - a.a), k), 1.);
    fragColor = o * (landing > .999 ? 1. : cover) * qt_Opacity;
}
