#version 440

layout(location = 0) in vec4 instanceRect;
layout(location = 1) in vec4 instanceUv;
layout(location = 2) in vec4 instanceColor;
layout(location = 3) in vec4 instanceMeta;

layout(std140, binding = 1) uniform FrameBlock {
    mat4 mvp;
    float opacity;
};

layout(location = 0) out vec2 vTexCoord;
layout(location = 1) out vec4 vColor;
layout(location = 2) flat out float vAtlasPage;
layout(location = 3) flat out float vFlags;

void main()
{
    const vec2 corners[4] = vec2[4](
        vec2(0.0, 0.0), vec2(0.0, 1.0),
        vec2(1.0, 0.0), vec2(1.0, 1.0));
    vec2 corner = corners[gl_VertexIndex];
    vec2 pos = mix(instanceRect.xy, instanceRect.zw, corner);
    vTexCoord = mix(instanceUv.xy, instanceUv.zw, corner);
    vColor = vec4(instanceColor.rgb, instanceColor.a * opacity);
    vAtlasPage = instanceMeta.x;
    vFlags = instanceMeta.z;
    gl_Position = mvp * vec4(pos, 0.0, 1.0);
}
