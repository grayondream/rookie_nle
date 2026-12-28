struct StickerParams {
    uint width;
    uint height;
    uint x0;
    uint y0;
    uint x1;
    uint y1;
    uint red;
    uint green;
    uint blue;
    uint alpha_byte;
    float alpha;
    float pad0;
};

[[vk::push_constant]] ConstantBuffer<StickerParams> pc;

StructuredBuffer<uint> input_pixels : register(t0);
RWStructuredBuffer<uint> output_pixels : register(u0);

uint blend_channel(uint base, uint overlay, float alpha) {
    float value = float(base) * (1.0 - alpha) + float(overlay) * alpha;
    float rounded = floor(value + 0.5);
    if (rounded <= 0.0) {
        return 0u;
    }
    if (rounded >= 255.0) {
        return 255u;
    }
    return (uint)rounded;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint index = id.x;
    uint total = pc.width * pc.height;
    if (index >= total) {
        return;
    }
    uint x = index % pc.width;
    uint y = index / pc.width;
    uint packed = input_pixels[index];
    if (x >= pc.x0 && x <= pc.x1 && y >= pc.y0 && y <= pc.y1) {
        uint r = packed & 255u;
        uint g = (packed >> 8u) & 255u;
        uint b = (packed >> 16u) & 255u;
        uint a = (packed >> 24u) & 255u;
        r = blend_channel(r, pc.red, pc.alpha);
        g = blend_channel(g, pc.green, pc.alpha);
        b = blend_channel(b, pc.blue, pc.alpha);
        a = max(a, pc.alpha_byte);
        packed = r | (g << 8u) | (b << 16u) | (a << 24u);
    }
    output_pixels[index] = packed;
}
