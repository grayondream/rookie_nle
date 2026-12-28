struct CompositorParams {
    uint width;
    uint height;
    uint mode;
    float opacity;
};

[[vk::push_constant]] ConstantBuffer<CompositorParams> pc;

StructuredBuffer<uint> bottom_pixels : register(t0);
StructuredBuffer<uint> top_pixels : register(t1);
RWStructuredBuffer<uint> output_pixels : register(u0);

float4 unpack_pixel(uint packed) {
    return float4(float(packed & 255u), float((packed >> 8u) & 255u),
                  float((packed >> 16u) & 255u), float((packed >> 24u) & 255u));
}

uint clamp_channel(float value) {
    if (value <= 0.0) {
        return 0u;
    }
    if (value >= 255.0) {
        return 255u;
    }
    return (uint)value;
}

uint pack_pixel(float4 value) {
    uint r = clamp_channel(value.r);
    uint g = clamp_channel(value.g);
    uint b = clamp_channel(value.b);
    uint a = clamp_channel(value.a);
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint index = id.x;
    uint total = pc.width * pc.height;
    if (index >= total) {
        return;
    }
    uint bottom = bottom_pixels[index];
    uint top = top_pixels[index];
    uint result = bottom;
    if (pc.mode == 0u) {
        result = bottom;
    } else if (pc.mode == 1u) {
        float4 value = unpack_pixel(top);
        value = float4(value.r * pc.opacity, value.g * pc.opacity,
                       value.b * pc.opacity, value.a * pc.opacity);
        result = pack_pixel(value);
    } else if (pc.mode == 2u) {
        result = top;
    } else {
        float4 top_value = unpack_pixel(top);
        float4 bottom_value = unpack_pixel(bottom);
        float top_alpha = pc.opacity * top_value.a / 255.0;
        float bottom_alpha = bottom_value.a / 255.0;
        float out_alpha = top_alpha + bottom_alpha * (1.0 - top_alpha);
        if (out_alpha <= 0.0) {
            result = 0u;
        } else {
            float inv_top = 1.0 - top_alpha;
            float r = (top_value.r * top_alpha + bottom_value.r * bottom_alpha *
                       inv_top) / out_alpha;
            float g = (top_value.g * top_alpha + bottom_value.g * bottom_alpha *
                       inv_top) / out_alpha;
            float b = (top_value.b * top_alpha + bottom_value.b * bottom_alpha *
                       inv_top) / out_alpha;
            result = pack_pixel(float4(r, g, b, out_alpha * 255.0));
        }
    }
    output_pixels[index] = result;
}
