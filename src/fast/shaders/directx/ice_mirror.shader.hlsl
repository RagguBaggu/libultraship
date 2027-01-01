// Lays the mirror image of a room onto its floor, see fast/ice_mirror.h. The image shows the room as seen from the same
// place, but upside down below the floor, at half the size of the picture. The passes in order:
//
//   PSNear   how close to the mirror the things in the image are
//   PSLay    lays the image over the floor
//
// SAMPLES (edge smoothing of the picture), ABOVE and BELOW are defined by gfx_direct3d11_ice_mirror.cpp, and
// LayConstants there has to stay in step with this:
cbuffer IceMirrorCB : register(b0) {
    float4 to_world[4];   // see IceMirrorDraw
    float4 to_picture[4];
    float4 eye;           // w = height of the mirror
    float4 middle;        // x and z of the middle of the floor, how far the ice reaches from there or 0
    float4 look;          // strength, blur as pixels in the picture, unevenness
    float4 color;
    float4 view;          // left and top of the view in the picture, 1 / width and 1 / height, in pixels
    float4 size;          // from pixels of the picture to a place in the image
}

#if SAMPLES > 1
Texture2DMS<float, SAMPLES> picture_depth : register(t0);
#define DEPTH(at, i) picture_depth.Load(at, i)
#else
Texture2D<float> picture_depth : register(t0);
#define DEPTH(at, i) picture_depth.Load(int3(at, 0))
#endif
Texture2D<float4> image : register(t1);
Texture2D<float> image_near : register(t2); // from PSNear
Texture2D<float4> noise : register(t3);     // slopes, large patches, fine grain
Texture2DMS<float> image_depth : register(t4);

SamplerState around : register(s0); // linear, repeats
SamplerState within : register(s1); // linear, stops at the edge

float4 VSMain(uint id : SV_VERTEXID) : SV_POSITION {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0); // one triangle over the whole view
}

static const float2 SPOTS[6] = { float2(0.0, 0.3),     float2(0.85, 0.1),  float2(-0.75, 0.45),
                                 float2(-0.35, -0.75), float2(0.45, -0.65), float2(0.15, 0.95) };

// The image around a pixel of the picture, blurred over about so many pixels
float3 Blurred(float2 pixel, float wide) {
    if (wide < 1.5) {
        return image.SampleLevel(within, pixel * size.xy, 0).rgb;
    }
    float level = clamp(log2(wide) - 1.0, 0.0, 7.0);
    float3 sum = 0.0;
    for (int i = 0; i < 6; i++) {
        sum += image.SampleLevel(within, (pixel + SPOTS[i] * wide * 0.5) * size.xy, level).rgb;
    }
    return sum / 6.0;
}

// Where a pixel lies in the view: -1 to 1, up and to the right
float2 InView(float2 pixel) {
    return (pixel - view.xy) * view.zw * float2(2.0, -2.0) + float2(-1.0, 1.0);
}

// 1 / (this + how high above the mirror something is). Of the average of several such numbers, near things make up the
// larger part: characters stay as clear as they should be where the wall behind them begins.
static const float NEAR = 16.0;

float PSNear(float4 position : SV_POSITION) : SV_TARGET {
    float4 at = float4(InView(position.xy * 2.0), image_depth.Load(int2(position.xy), 0), 1.0);
    float height = eye.w - dot(at, to_world[1]) / dot(at, to_world[3]); // It is as far below the floor there.
    return 1.0 / (NEAR + clamp(height, 0.0, 10000.0));
}

float HeightInImage(float2 pixel) {
    float near = image_near.SampleLevel(within, pixel * size.xy, 1) * 4.0;
    for (int i = 0; i < 4; i++) {
        near += image_near.SampleLevel(within, (pixel + float2(i & 1, i >> 1) * 12.0 - 6.0) * size.xy, 2);
    }
    return 8.0 / near - NEAR;
}

struct Laid {
    float4 color : SV_TARGET;
    uint covered : SV_COVERAGE; // the samples of this pixel that show the floor
};

Laid PSLay(float4 position : SV_POSITION) {
    float2 place = InView(position.xy);
    float4 start = float4(place, 0.0, 1.0);
    float y = dot(start, to_world[1]), w = dot(start, to_world[3]);
    Laid laid;
    laid.covered = 0;
    for (int i = 0; i < SAMPLES; i++) {
        float depth = DEPTH(int2(position.xy), i);
        float above = (y + depth * to_world[1].z) / (w + depth * to_world[3].z) - eye.w;
        laid.covered |= above > -BELOW && above < ABOVE ? 1u << i : 0u;
    }
    // Where the line of sight meets the ice
    float4 far_end = float4(place, 1.0, 1.0);
    float3 see = float3(dot(far_end, to_world[0]), dot(far_end, to_world[1]), dot(far_end, to_world[2])) /
                     dot(far_end, to_world[3]) - eye.xyz;
    float reach = (eye.w - eye.y) / min(see.y, -0.0001);
    float3 at = eye.xyz + see * reach;
    float rim = middle.z > 0.0 ? smoothstep(middle.z, middle.z * 0.972, distance(at.xz, middle.xy)) : 1.0;
    if (laid.covered == 0 || see.y >= 0.0 || rim <= 0.0) {
        discard;
    }
    reach *= length(see); // how far away that is
    see = normalize(see);

    // Worn patches, where the ice reflects less, and gentle waves
    float2 along_x = ddx(at.xz), along_y = ddy(at.xz);
    float4 a = noise.SampleGrad(around, at.xz / 610.0, along_x / 610.0, along_y / 610.0);
    float4 b = noise.SampleGrad(around, at.zx / 143.0, along_x.yx / 143.0, along_y.yx / 143.0);
    float4 c = noise.SampleGrad(around, at.xz / 37.0, along_x / 37.0, along_y / 37.0);
    float worn = clamp(0.86 + (a.z - 0.5) * 1.5 + (b.z - 0.5) * 0.8 + (c.w - 0.5) * 0.35, 0.22, 1.1);
    float2 wave = (a.xy - 0.5) * 0.5 + (b.xy - 0.5) * 0.35 + (c.xy - 0.5) * 0.15;
    float flatness = 1.0 + see.y;
    float strength = clamp(look.x * worn * lerp(0.4, 1.12, flatness * flatness), 0.0, 0.95) * rim;

    // What is far behind the ice is blurred and shifted more than what stands on it.
    float behind = max(HeightInImage(position.xy), 0.0) / max(-see.y, 0.05);
    float share = 1.0 / (reach + behind);
    float3 shifted = at + float3(wave.x, 0.0, wave.y) * look.z * 2.0 * min(behind, 900.0) * reach * share;
    float4 there = float4(shifted, 1.0);
    float2 pixel = float2(dot(there, to_picture[0]), dot(there, to_picture[1])) / dot(there, to_picture[3]);
    pixel = (pixel * float2(0.5, -0.5) + 0.5) / view.zw + view.xy;
    laid.color = float4(Blurred(pixel, behind * look.y * share) * color.rgb, strength);
    return laid;
}
