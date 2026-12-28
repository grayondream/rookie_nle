struct TransitionParams {
    uint width;
    uint pixel_count;
    uint kind;
    float progress;
};

[[vk::push_constant]] ConstantBuffer<TransitionParams> pc;

StructuredBuffer<uint> previous_pixels : register(t0);
StructuredBuffer<uint> next_pixels : register(t1);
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
    if (index >= pc.pixel_count) {
        return;
    }
    uint previous = previous_pixels[index];
    uint next = next_pixels[index];
    uint result = previous;
    if (pc.kind == 0u) {
        float p = pc.progress;
        float4 prev_value = unpack_pixel(previous);
        float4 next_value = unpack_pixel(next);
        result = pack_pixel(float4(prev_value.r * (1.0 - p) + next_value.r * p,
                                   prev_value.g * (1.0 - p) + next_value.g * p,
                                   prev_value.b * (1.0 - p) + next_value.b * p,
                                   prev_value.a * (1.0 - p) + next_value.a * p));
    } else if (pc.kind == 1u) {
        int x = (int)(index % pc.width);
        bool use_next = (float)x < pc.progress * (float)pc.width;
        result = use_next ? next : previous;
    } else {
        float p = pc.progress;
        float factor = p < 0.5 ? 1.0 - 2.0 * p : 2.0 * p - 1.0;
        uint source = p < 0.5 ? previous : next;
        float4 value = unpack_pixel(source);
        result = pack_pixel(float4(value.r * factor, value.g * factor,
                                   value.b * factor, value.a * factor));
    }
    output_pixels[index] = result;
}
