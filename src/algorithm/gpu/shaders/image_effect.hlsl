struct ImageEffectParams {
    uint width;
    uint height;
    uint op;
    uint seed;
    uint frame;
    uint pad0;
    uint pad1;
    uint pad2;
    float p0;
    float p1;
    float p2;
    float p3;
    float p4;
    float p5;
    float p6;
    float p7;
    float4 color;
};

[[vk::push_constant]] ConstantBuffer<ImageEffectParams> pc;

StructuredBuffer<uint> input_pixels : register(t0);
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

float4 fetch_pixel(int x, int y) {
    if (x < 0 || y < 0 || x >= (int)pc.width || y >= (int)pc.height) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint index = (uint)y * pc.width + (uint)x;
    return unpack_pixel(input_pixels[index]);
}

float4 sample_bilinear(float source_x, float source_y) {
    float tx = source_x - 0.5;
    float ty = source_y - 0.5;
    float x0_float = floor(tx);
    float y0_float = floor(ty);
    float fx = tx - x0_float;
    float fy = ty - y0_float;
    const float epsilon = 0.0001;
    if (fx < epsilon) {
        fx = 0.0;
    } else if (fx > 1.0 - epsilon) {
        x0_float += 1.0;
        fx = 0.0;
    }
    if (fy < epsilon) {
        fy = 0.0;
    } else if (fy > 1.0 - epsilon) {
        y0_float += 1.0;
        fy = 0.0;
    }
    int x0 = (int)x0_float;
    int y0 = (int)y0_float;
    float4 c00 = fetch_pixel(x0, y0);
    float4 c10 = fetch_pixel(x0 + 1, y0);
    float4 c01 = fetch_pixel(x0, y0 + 1);
    float4 c11 = fetch_pixel(x0 + 1, y0 + 1);
    float4 top = c00 * (1.0 - fx) + c10 * fx;
    float4 bottom = c01 * (1.0 - fx) + c11 * fx;
    return top * (1.0 - fy) + bottom * fy;
}

uint hash_u32(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float hash01(uint x) {
    return float(hash_u32(x) & 0x00ffffffu) / 16777215.0;
}

float4 apply_starlight(float4 source, int x, int y) {
    if (pc.p2 <= 0.0 || pc.p0 <= 0.0) {
        return source;
    }
    float width = float(pc.width);
    float height = float(pc.height);
    float min_dimension = min(width, height);
    float radius = max(1.0, pc.p1 * min_dimension);
    float cell = max(2.0, radius * 1.5);
    float2 pixel = float2(float(x) + 0.5, float(y) + 0.5);
    float extent = max(radius * 2.5, 1.5);
    int min_cx = (int)floor((pixel.x - extent) / cell);
    int max_cx = (int)floor((pixel.x + extent) / cell);
    int min_cy = (int)floor((pixel.y - extent) / cell);
    int max_cy = (int)floor((pixel.y + extent) / cell);
    float energy = 0.0;
    float thin = max(1.0, radius * 0.18);
    for (int cy = min_cy; cy <= max_cy; ++cy) {
        for (int cx = min_cx; cx <= max_cx; ++cx) {
            uint cell_key = (uint)cx * 0x9e3779b1u ^ (uint)cy * 0x85ebca77u ^
                            pc.seed * 0xc2b2ae3du;
            uint cell_seed = hash_u32(cell_key);
            if (hash01(cell_seed) >= pc.p0) {
                continue;
            }
            float center_x = (float(cx) + hash01(cell_seed ^ 0x11111111u)) * cell;
            float center_y = (float(cy) + hash01(cell_seed ^ 0x22222222u)) * cell;
            float dx = pixel.x - center_x;
            float dy = pixel.y - center_y;
            float distance = sqrt(dx * dx + dy * dy);
            if (distance >= extent) {
                continue;
            }
            float core = saturate(1.0 - distance / radius);
            core = core * core;
            float flare_x = saturate(1.0 - abs(dx) / (radius * 2.5)) *
                            saturate(1.0 - abs(dy) / thin);
            float flare_y = saturate(1.0 - abs(dy) / (radius * 2.5)) *
                            saturate(1.0 - abs(dx) / thin);
            float star = core + 0.65 * (flare_x + flare_y);
            if (star <= 0.0) {
                continue;
            }
            float phase = hash01(cell_seed ^ 0x33333333u) * 6.2831853;
            float speed_scale = 0.7 + 1.3 * hash01(cell_seed ^ 0x44444444u);
            float twinkle = 0.5 + 0.5 * sin(float(pc.frame) * pc.p3 * speed_scale +
                                            phase);
            energy += star * (0.35 + 0.65 * twinkle);
        }
    }
    if (energy <= 0.0) {
        return source;
    }
    float amount = energy * pc.p2 * 255.0;
    float4 result = source;
    result.r += pc.color.r * amount;
    result.g += pc.color.g * amount;
    result.b += pc.color.b * amount;
    return result;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint index = id.x;
    uint total = pc.width * pc.height;
    if (index >= total) {
        return;
    }
    int x = (int)(index % pc.width);
    int y = (int)(index / pc.width);
    float4 source = unpack_pixel(input_pixels[index]);
    float4 result = source;
    if (pc.op == 0u) {
        float delta = pc.p0;
        result.r = source.r + delta;
        result.g = source.g + delta;
        result.b = source.b + delta;
    } else if (pc.op == 1u) {
        float factor = pc.p0;
        result.r = (source.r - 128.0) * factor + 128.0;
        result.g = (source.g - 128.0) * factor + 128.0;
        result.b = (source.b - 128.0) * factor + 128.0;
    } else if (pc.op == 2u) {
        float factor = pc.p0;
        float gray = 0.299 * source.r + 0.587 * source.g + 0.114 * source.b;
        result.r = gray + (source.r - gray) * factor;
        result.g = gray + (source.g - gray) * factor;
        result.b = gray + (source.b - gray) * factor;
    } else if (pc.op == 3u) {
        float amount = pc.p0;
        result.r = source.r * (1.0 - amount) + (255.0 - source.r) * amount;
        result.g = source.g * (1.0 - amount) + (255.0 - source.g) * amount;
        result.b = source.b * (1.0 - amount) + (255.0 - source.b) * amount;
    } else if (pc.op == 4u) {
        uint sums[3] = {0u, 0u, 0u};
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                int sx = clamp(x + dx, 0, (int)pc.width - 1);
                int sy = clamp(y + dy, 0, (int)pc.height - 1);
                uint neighbor = input_pixels[(uint)sy * pc.width + (uint)sx];
                sums[0] += neighbor & 255u;
                sums[1] += (neighbor >> 8u) & 255u;
                sums[2] += (neighbor >> 16u) & 255u;
            }
        }
        result.r = float(sums[0] / 9u);
        result.g = float(sums[1] / 9u);
        result.b = float(sums[2] / 9u);
    } else if (pc.op == 5u) {
        float center_x = pc.p2 * float(pc.width);
        float center_y = pc.p3 * float(pc.height);
        float px = float(x) + 0.5;
        float py = float(y) + 0.5;
        float source_x = center_x + (px - center_x) / pc.p0;
        float source_y = center_y + (py - center_y) / pc.p1;
        result = sample_bilinear(source_x, source_y);
    } else if (pc.op == 6u) {
        float center_x = pc.p1 * float(pc.width);
        float center_y = pc.p2 * float(pc.height);
        float dx = float(x) + 0.5 - center_x;
        float dy = float(y) + 0.5 - center_y;
        float cosine = cos(pc.p0);
        float sine = sin(pc.p0);
        float source_x = center_x + cosine * dx + sine * dy;
        float source_y = center_y - sine * dx + cosine * dy;
        result = sample_bilinear(source_x, source_y);
    } else if (pc.op == 7u) {
        float amount = pc.p0;
        float gray = 0.299 * source.r + 0.587 * source.g + 0.114 * source.b;
        result.r = source.r * (1.0 - amount) + gray * amount;
        result.g = source.g * (1.0 - amount) + gray * amount;
        result.b = source.b * (1.0 - amount) + gray * amount;
    } else if (pc.op == 8u) {
        result = apply_starlight(source, x, y);
    } else if (pc.op == 9u) {
        result = source;
    }
    output_pixels[index] = pack_pixel(result);
}
