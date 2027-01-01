// Lays reflections over water, see fast/water.h. The mirror image shows everything as seen from the same place, but
// upside down below a level surface. For water at that height the reflection of a pixel is simply there in the image.
// Everywhere else the pixel follows its line of sight through the image, from where it is reflected by the water:
// what stands in the way is what the water shows.
//
// WaterConstants in gfx_direct3d11_water.cpp has to stay in step with this:
cbuffer WaterPlaceCB : register(b7) { // only the start of it, for the vertex shader
    float4 place_to_picture[4];
}
cbuffer WaterCB : register(b0) {
    float4 to_picture[4]; // see IceMirrorDraw
    float4 to_world[4];
    float4 eye;  // w = height of the mirror
    float4 view; // left and top of the view in the picture, 1 / width and 1 / height, in pixels
    float4 size; // from pixels of the picture to a place in the image; in the picture z = size.z * w + size.w
    float4 look; // strength, how much the ripples bend, seconds, height of the view in pixels
    float4 fog;  // how it grows with the depth, and from where
    float4 waves_at; // 1 / size of the map or 0 for no waves; its middle, x and z; whether there is a mirror image
    float4 light;    // color of the light in the scene
}

Texture2D<float4> image : register(t0);
Texture2D<float> image_near : register(t1); // see PSNear in ice_mirror.shader.hlsl
Texture2D<float4> noise : register(t2);     // slopes in the first two channels
Texture2DMS<float> image_depth : register(t3);
Texture2D<float4> waves : register(t4); // see PSSlopes in waves.shader.hlsl

SamplerState around : register(s0); // repeats
SamplerState within : register(s1); // stops at the edge

struct Water {
    float4 position : SV_POSITION;
    float3 world : PLACE;
    float4 ripples : RIPPLES; // about in units of the world, for each of the two textures of the water
    float4 normal : NORMAL;   // w = strength
};

Water VSMain(float3 world : PLACE, float4 ripples : RIPPLES, float4 normal : NORMAL) {
    Water water;
    float4 at = float4(world, 1.0);
    water.position = float4(dot(at, place_to_picture[0]), dot(at, place_to_picture[1]),
                            dot(at, place_to_picture[2]), dot(at, place_to_picture[3]));
    water.world = world;
    water.ripples = ripples;
    water.normal = normal;
    return water;
}

static const float NEAR = 16.0; // as in PSNear
static const float3 TO_LIGHT = float3(0.45, 0.78, 0.43);
static const float FAR = 30000.0;

// In the image everything is upside down, on the other side of its mirror.
float3 Turned(float3 at) {
    return float3(at.x, 2.0 * eye.w - at.y, at.z);
}

float4 InPicture(float4 at) {
    return float4(dot(at, to_picture[0]), dot(at, to_picture[1]), dot(at, to_picture[2]), dot(at, to_picture[3]));
}

float2 ToPixel(float4 at) {
    return (at.xy / at.w * float2(0.5, -0.5) + 0.5) / view.zw + view.xy;
}

// How far away the surface is that the image shows for a pixel of the picture, as the w of the picture
float ReachInImage(float2 pixel) {
    float2 most = 1.0 / size.xy * 0.5 - 1.0; // the size of the image
    float depth = image_depth.Load(int2(clamp(pixel * 0.5, 0.0, most)), 0);
    return size.w / min(depth - size.z, -0.0000001);
}

float HeightInImage(float2 pixel) {
    float near = image_near.SampleLevel(within, pixel * size.xy, 1) * 4.0;
    for (int i = 0; i < 4; i++) {
        near += image_near.SampleLevel(within, (pixel + float2(i & 1, i >> 1) * 12.0 - 6.0) * size.xy, 2);
    }
    return 8.0 / near - NEAR;
}

// How far one can see from there in this direction, through the image
float Follow(float3 from, float3 direction) {
    float4 start = InPicture(float4(Turned(from), 1.0));
    float4 along = InPicture(float4(direction.x, -direction.y, direction.z, 0.0));
    float before = 0.0, now = 5.0;
    [loop] for (int i = 0; i < 26; i++) {
        float4 at = start + along * now;
        if (at.w > 1.0) {
            float behind = at.w - ReachInImage(ToPixel(at));
            // Something that is much closer stands before the line, not in its way.
            if (behind > 0.0 && behind < max(40.0, (now - before) * 1.5)) {
                [loop] for (int j = 0; j < 5; j++) {
                    float middle = (before + now) * 0.5;
                    at = start + along * middle;
                    if (at.w - ReachInImage(ToPixel(at)) > 0.0) {
                        now = middle;
                    } else {
                        before = middle;
                    }
                }
                return now;
            }
        }
        before = now;
        now *= 1.36;
    }
    return FAR;
}

static const float2 SPOTS[5] = { float2(0.0, 0.0), float2(0.35, -0.7), float2(-0.35, 0.7), float2(0.5, 0.35),
                                 float2(-0.5, -0.35) };

// Ripples too small to see draw things out, more so up and down
float3 Blurred(float2 pixel, float wide) {
    float level = clamp(log2(max(wide, 1.0)) - 1.0, 0.0, 5.0);
    float3 sum = 0.0;
    for (int i = 0; i < 5; i++) {
        sum += image.SampleLevel(within, (pixel + SPOTS[i] * wide * float2(0.8, 2.0)) * size.xy, level).rgb;
    }
    return sum / 5.0;
}

float2 Slopes(float2 at, float2 turned, float size) {
    return noise.Sample(around, float2(dot(at, turned), dot(at, float2(-turned.y, turned.x))) / size).xy - 0.5;
}

// Ripples move as the pictures on the water do. The noise repeats, but never in all of the layers at once: they are
// turned, and no size is a multiple of another. Wind makes some places rougher than others.
float2 Ripples(float2 a, float2 b) {
    float2 fine = Slopes(a, float2(0.940, 0.342), 233.0) * 0.45 + Slopes(b, float2(-0.530, 0.848), 171.0) * 0.4;
    float2 wide = Slopes(a, float2(0.208, -0.978), 719.0) * 0.35 + Slopes(b, float2(0.755, 0.656), 1130.0) * 0.3;
    float wind = noise.Sample(around, (a + b) / 3700.0).z;
    return fine * lerp(0.45, 1.55, smoothstep(0.35, 0.65, wind)) + wide;
}

// Slopes of the waves along x and z, and how much they bulge
float3 WavesAt(float2 world) {
    float2 at = world * waves_at.x, along_x = ddx(at), along_y = ddy(at);
    float2 away = abs(world - waves_at.yz) * waves_at.x * 2.0;
    [branch] if (waves_at.x == 0.0 || max(away.x, away.y) > 0.97) {
        return 0.0;
    }
    return waves.SampleGrad(around, at, along_x, along_y).xyz;
}

float4 PSMain(Water water) : SV_TARGET {
    float3 see = water.world - eye.xyz;
    float reach = length(see);
    see /= reach;
    float3 up = normalize(water.normal.xyz);
    float facing = -dot(see, up);
    if (facing <= 0.0) {
        discard;
    }

    float3 wave = WavesAt(water.world.xz);
    float3 waved = normalize(up - float3(wave.x, 0.0, wave.y));
    // Seen from here, the side towards the light is brighter, and the other one darker.
    float shade = (dot(waved, TO_LIGHT) - dot(up, TO_LIGHT)) * water.normal.w;
    float crest = smoothstep(0.03, 0.3, wave.z) * water.normal.w;
    float4 lit = float4(light.rgb * (max(shade, 0.0) * 0.7 + crest * 0.16), max(-shade, 0.0) * 0.6);
    [branch] if (waves_at.w == 0.0) {
        return lit;
    }

    float2 ripple = Ripples(water.ripples.xy, water.ripples.zw);
    float3 bent = normalize(waved + float3(ripple.x, 0.0, ripple.y) * look.y * 2.0);

    // What a smooth surface would show, and how far away that is
    float3 on = reflect(see, up);
    float4 straight = InPicture(float4(on.x, -on.y, on.z, 0.0));
    float away;
    if (abs(water.world.y - eye.w) < 0.75 && up.y > 0.9998) {
        away = max(HeightInImage(water.position.xy), 0.0) / max(on.y, 0.02);
    } else {
        away = Follow(water.world, on);
    }
    away = min(away, FAR);

    // The same place by way of the bent surface. What is close to the water is hardly shifted.
    float3 other = reflect(see, bent);
    other.y = max(other.y, 0.004);
    float4 there = InPicture(float4(Turned(water.world), 1.0)) +
                   InPicture(float4(other.x, -other.y, other.z, 0.0)) * away;
    if (there.w < 1.0) {
        there = straight.w > 0.0 ? straight : float4(0.0, 0.0, 0.0, 1.0);
    }
    float share = away / (away + reach);
    float3 color = Blurred(ToPixel(there), 1.0 + look.y * look.w * 0.3 * share);

    // More where one looks along the water
    float along = 1.0 - saturate(-dot(see, normalize(lerp(up, bent, 0.5))));
    float strength = look.x * lerp(0.14, 1.0, along * along * sqrt(along)) * water.normal.w;
    if (fog.x != 0.0) {
        strength *= 1.0 - saturate(((water.position.z * 2.0 - 1.0) * fog.x + fog.y) / 255.0);
    }
    strength = saturate(strength);
    // The water keeps some of its own color where it reflects something dark, such as a rock face
    return lit + float4(color * strength * (1.0 - lit.a), strength * 0.75 * (1.0 - lit.a));
}
