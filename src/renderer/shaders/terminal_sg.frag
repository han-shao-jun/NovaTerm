#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in float vAtlasPage;
layout(location = 3) flat in float vFlags;
layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2DArray glyphAtlas;

void main()
{
    // Qt Quick Scene Graph 期望 premultiplied alpha 输出。
    if (vAtlasPage < 0.0) {
        fragColor = vec4(vColor.rgb * vColor.a, vColor.a);
        return;
    }
    vec4 sampleColor = texture(glyphAtlas, vec3(vTexCoord, vAtlasPage));
    if (vFlags > 0.5) {
        float a = sampleColor.a * vColor.a;
        fragColor = vec4(sampleColor.rgb * a, a);
    } else {
        float a = vColor.a * sampleColor.a;
        fragColor = vec4(vColor.rgb * a, a);
    }
}
