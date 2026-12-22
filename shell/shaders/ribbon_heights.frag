#version 440

layout(location = 0) in vec2 vWhere;
layout(location = 0) out vec4 fragColor;

void main()
{
    float along = clamp(vWhere.x, 0., 1.) * 65535., high = floor(along / 256.);
    fragColor = vec4(high / 255., (along - high * 256.) / 255., clamp(vWhere.y, 0., 1.), 1.);
}
