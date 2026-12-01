#version 450

layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform Push {
    uint outputHdr;
    uint sourceHdr;
    float exposure;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

vec3 linearToSrgb(vec3 c) {
    vec3 low = c * 12.92;
    vec3 high = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
    return mix(low, high, step(vec3(0.0031308), c));
}

vec3 pqEncode(vec3 linear) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 p = pow(max(linear, vec3(0.0)), vec3(m1));
    return pow((c1 + c2 * p) / (1.0 + c3 * p), vec3(m2));
}

void main() {
    vec3 c = texture(src, clamp(uv, 0.0, 1.0)).rgb * pc.exposure;
    if (pc.sourceHdr == 2u) {
        // VFG output is already display-encoded (PQ for HDR, sRGB for SDR).
        outColor = vec4(clamp(c, 0.0, 1.0), 1.0);
        return;
    }
    if (pc.outputHdr != 0u) {
        // SDR paper white sits at 100 nits in a 10000-nit PQ container.
        if (pc.sourceHdr == 0u) c *= 0.01;
        outColor = vec4(pqEncode(max(c, vec3(0.0))), 1.0);
    } else {
        if (pc.sourceHdr != 0u) {
            c = c / (c + vec3(1.0));
            c = pow(c, vec3(1.0 / 2.2));
        } else {
            c = linearToSrgb(c);
        }
        outColor = vec4(clamp(c, 0.0, 1.0), 1.0);
    }
}
