// Fog that lies on the floor and is stirred by whatever moves through it, see fast/floor_fog.h. The passes in order:
//
//   PSAir, PSPressure (several times), PSFlow, PSFog
//               a map seen from above that follows Link: how the air moves, where fog was pushed away, where it is
//               churned up. Whatever moves pushes it, and it calms down by itself.
//   PSDepth     how far away things are, at half the width and height of the picture
//   PSMarch     a few steps along every line of sight, through the layer on the floor, at that size
//   PSSmooth    takes away the grain of the few steps, without smearing across edges
//   PSBlend     lays the fog over the full picture, sharp at the edges of things
//
// SAMPLES (edge smoothing of the picture), MAP, REACH, BODIES and LAMPS are defined by gfx_direct3d11_floor_fog.cpp, and
// FloorFogConstants there has to stay in step with this:
cbuffer FloorFogCB : register(b0) {
    float4 to_world[4]; // see FloorFogDraw::toWorld
    float4 eye;         // w = time in seconds
    float4 room;        // corner x and z, 1 / width and 1 / depth
    float4 layer;       // lowest and highest floor, height of the fog, density
    float4 deep;        // colour of thick fog near the floor; w = height that the floor map starts from
    float4 pale;        // and of its top
    float4 view;        // left and top of the view in the picture, 1 / width and 1 / height, in pixels
    float4 half_size;   // 1 / width and 1 / height of the half picture; 1 / distance = depth * z + w
    float4 stir;        // where Link is, x and z; seconds since the last step; seconds until pushed fog has come back
    float4 counts;      // bodies, lamps, steps
    float4 lamp_at[LAMPS];
    float4 lamp_color[LAMPS];
    float4 body[BODIES]; // x and z now, x and z in the last step
    float4 move[BODIES]; // speed x and z, radius, how much of it is in the fog
}

SamplerState around : register(s0); // linear, repeats
SamplerState within : register(s1); // linear, stops at the edge

float4 VSMain(uint id : SV_VERTEXID) : SV_POSITION {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0); // one triangle over the whole target
}

// ---- The map of what is stirred ----------------------------------------------------------------------------------

Texture2D<float4> air_map : register(t0);
Texture2D<float4> pressure_map : register(t1);
Texture2D<float4> fog_map : register(t2);

static const float2 E = float2(1.0 / MAP, 0.0);

// The map repeats, so it can follow Link without being moved.
float2 Wrap(float2 d) {
    return d - REACH * round(d / REACH);
}

// From 1 in the middle to 0 at its rim
float Rim(float2 uv) {
    float2 d = abs(Wrap(uv * REACH - stir.xy)) / (REACH * 0.5);
    return 1.0 - smoothstep(0.8, 0.97, max(d.x, d.y));
}

float2 PlaceInWorld(float2 uv) {
    return stir.xy + Wrap(uv * REACH - stir.xy);
}

// 1 inside a body on its way since the last step, 0 away from it
float Near(uint i, float2 at) {
    float2 from = body[i].zw, way = body[i].xy - from;
    float size = dot(way, way);
    float d = distance(at, from + way * (size > 0.0 ? saturate(dot(at - from, way) / size) : 0.0));
    return (1.0 - smoothstep(move[i].z * 0.5, move[i].z * 2.1, d)) * move[i].w;
}

float Curl(float2 uv) {
    return air_map.SampleLevel(around, uv + E.xy, 0).y - air_map.SampleLevel(around, uv - E.xy, 0).y -
           air_map.SampleLevel(around, uv + E.yx, 0).x + air_map.SampleLevel(around, uv - E.yx, 0).x;
}

// The air carries itself along, slows down and is pushed by bodies. Where it spins it gains a little.
float4 PSAir(float4 position : SV_POSITION) : SV_TARGET {
    float2 uv = position.xy / MAP;
    float dt = stir.z;
    float2 v = air_map.SampleLevel(around, uv, 0).xy;
    v = air_map.SampleLevel(around, uv - v * dt / REACH, 0).xy * exp(-dt * 0.75);
    float2 g = float2(abs(Curl(uv + E.xy)) - abs(Curl(uv - E.xy)), abs(Curl(uv + E.yx)) - abs(Curl(uv - E.yx)));
    v += float2(g.y, -g.x) / (length(g) + 4.0) * Curl(uv) * dt * 5.0;
    float2 at = PlaceInWorld(uv);
    [loop] for (uint i = 0; i < uint(counts.x); i++) {
        v = lerp(v, move[i].xy, Near(i, at) * 0.85);
    }
    return float4(clamp(v, -900.0, 900.0) * Rim(uv), 0.0, 1.0);
}

// So that air flows round a body and closes behind it instead of piling up
float4 PSPressure(float4 position : SV_POSITION) : SV_TARGET {
    float2 uv = position.xy / MAP;
    float d = air_map.SampleLevel(around, uv + E.xy, 0).x - air_map.SampleLevel(around, uv - E.xy, 0).x +
              air_map.SampleLevel(around, uv + E.yx, 0).y - air_map.SampleLevel(around, uv - E.yx, 0).y;
    float sum = pressure_map.SampleLevel(around, uv + E.xy, 0).x + pressure_map.SampleLevel(around, uv - E.xy, 0).x +
                pressure_map.SampleLevel(around, uv + E.yx, 0).x + pressure_map.SampleLevel(around, uv - E.yx, 0).x;
    return float4((sum - d * 0.5) * 0.25, 0.0, 0.0, 1.0);
}

float4 PSFlow(float4 position : SV_POSITION) : SV_TARGET {
    float2 uv = position.xy / MAP;
    float2 push =
        float2(pressure_map.SampleLevel(around, uv + E.xy, 0).x - pressure_map.SampleLevel(around, uv - E.xy, 0).x,
               pressure_map.SampleLevel(around, uv + E.yx, 0).x - pressure_map.SampleLevel(around, uv - E.yx, 0).x);
    return float4(air_map.SampleLevel(around, uv, 0).xy - 0.5 * push, 0.0, 1.0);
}

// x = pushed away, 0 to 1; y = churned up, 0 to 1; z and w = how far its wisps were carried
float4 PSFog(float4 position : SV_POSITION) : SV_TARGET {
    float2 uv = position.xy / MAP;
    float dt = stir.z;
    float2 v = air_map.SampleLevel(around, uv, 0).xy;
    float4 fog = fog_map.SampleLevel(around, uv - v * dt / REACH, 0);
    fog.x *= exp(-dt / stir.w);
    fog.y = lerp(fog.y, 1.0, 1.0 - exp(-dt * length(v) * 0.012)) * exp(-dt * 0.8);
    fog.zw = (fog.zw + v * dt) * exp(-dt * 0.35);
    float2 at = PlaceInWorld(uv);
    [loop] for (uint i = 0; i < uint(counts.x); i++) {
        fog.x = max(fog.x, Near(i, at) * (0.35 + 0.65 * min(length(move[i].xy) / 160.0, 1.0)));
    }
    return fog * Rim(uv);
}

// ---- The picture ---------------------------------------------------------------------------------------------------

#if SAMPLES > 1
Texture2DMS<float, SAMPLES> depth_map : register(t0);
float DepthAt(int2 at, uint number) {
    return depth_map.Load(at, number);
}
#else
Texture2D<float> depth_map : register(t0);
float DepthAt(int2 at, uint number) {
    return depth_map.Load(int3(at, 0));
}
#endif
Texture2D<float> half_depth : register(t1);
Texture2D<float2> ground : register(t3); // height of the floor, how much fog may lie there, 0 to 1
Texture3D<float2> noise : register(t4);  // x = large billows, y = fine wisps
Texture2D<float4> fog_picture : register(t5);

float Distance(float depth) {
    return 1.0 / max(depth * half_size.z + half_size.w, 0.00001);
}

// Of four pixels the nearest or, in every other place, the furthest. So near an edge there is always a pixel for either
// side of it close by.
float PSDepth(float4 position : SV_POSITION) : SV_TARGET {
    int2 at = int2(position.xy) * 2;
    float4 z = float4(DepthAt(at, 0), DepthAt(at + int2(1, 0), 0), DepthAt(at + int2(0, 1), 0), DepthAt(at + 1, 0));
    z = at.x + 1 >= int(round(2.0 / half_size.x)) ? z.xxzz : z;
    bool nearest = ((int(position.x) ^ int(position.y)) & 1) == 0;
    return nearest ? min(min(z.x, z.y), min(z.z, z.w)) : max(max(z.x, z.y), max(z.z, z.w));
}

float4 PSMarch(float4 position : SV_POSITION) : SV_TARGET {
    float2 place = (position.xy * 2.0 - view.xy) * view.zw; // 0 to 1 across the view
    [branch] if (any(place != saturate(place))) {
        return 0.0;
    }
    float4 p = float4(place.x * 2.0 - 1.0, 1.0 - place.y * 2.0, half_depth.Load(int3(position.xy, 0)), 1.0);
    float3 seen = float3(dot(p, to_world[0]), dot(p, to_world[1]), dot(p, to_world[2])) / dot(p, to_world[3]);
    float3 ray = seen - eye.xyz;
    float end = length(ray);
    ray /= end;
    ray = abs(ray) < 0.00001 ? 0.00001 : ray;

    // The part of the line of sight that runs through the layer
    float3 lo = float3(room.x, layer.x - 2.0, room.y);
    float3 hi = float3(room.x + 1.0 / room.z, layer.y + layer.z * 1.5, room.y + 1.0 / room.w);
    float3 a = (lo - eye.xyz) / ray, b = (hi - eye.xyz) / ray, first = min(a, b), last = max(a, b);
    float t0 = max(max(first.x, first.y), max(first.z, 0.0));
    float t1 = min(min(last.x, last.y), min(last.z, end));
    [branch] if (t1 <= t0) {
        return 0.0;
    }

    // Sixteen different starting points in every 4 x 4 pixels. PSSmooth takes the mean of them.
    uint2 q = uint2(position.xy) & 3;
    uint x = q.x ^ q.y;
    float shift = (float((x & 1) << 3 | (q.y & 1) << 2 | (x & 2) | (q.y & 2) >> 1) + 0.5) / 16.0;
    float steps = counts.z, dt = (t1 - t0) / steps, clear = 1.0, time = eye.w;
    float3 sum = 0.0;
    [loop] for (float i = 0.0; i < steps && clear > 0.02; i++) {
        float3 at = eye.xyz + ray * (t0 + (i + shift) * dt);
        float2 floor_here = ground.SampleLevel(within, (at.xz - room.xy) * room.zw, 0);
        float h = at.y - floor_here.x - deep.w;
        [branch] if (floor_here.y > 0.02 && h < layer.z * 1.5) {
            float4 fog = fog_map.SampleLevel(around, at.xz / REACH, 0);
            float3 w = float3(at.x - fog.z, h * 1.5, at.z - fog.w);
            float big = noise.SampleLevel(around, w * 0.0021 + time * float3(0.010, 0.006, -0.007), 0).x;
            float fine = noise.SampleLevel(around, w * 0.0078 + time * float3(-0.021, -0.018, 0.016), 0).y;
            // Where it ends it gets lower and falls apart into wisps.
            float less = 1.0 - floor_here.y;
            float high = layer.z * (0.30 + 1.15 * big + 0.45 * fog.y) * (1.0 - 0.8 * fog.x) * (1.0 - 0.7 * less);
            float k = saturate(1.0 - h / high);
            float thick = saturate(k * (1.5 + fog.y * 0.5) - fine * (1.05 - k * 0.5) - less * (0.25 + 0.5 * big)) *
                          (1.0 - 0.88 * fog.x) * floor_here.y;
            [branch] if (thick > 0.0) {
                float bright = saturate(h / layer.z * 0.55 + fine * 0.95 - 0.1 + fog.y * 0.15);
                float3 lit = lerp(deep.rgb, pale.rgb, bright);
                float3 lamps = 0.0;
                [loop] for (uint l = 0; l < uint(counts.y); l++) {
                    // The brightness falls off as in WithPointLights in default.shader.hlsl.
                    float3 to_lamp = lamp_at[l].xyz - at;
                    float x2 = min(dot(to_lamp, to_lamp) / (lamp_at[l].w * lamp_at[l].w), 1.0);
                    float edge = 1.0 - x2 * x2;
                    lamps += lamp_color[l].rgb * (edge * edge / (1.0 + 7.0 * x2));
                }
                lit += (0.35 + 0.80 * bright) * (1.0 - exp(-lamps));
                float keep = exp(-thick * layer.w * dt);
                sum += clear * (1.0 - keep) * lit;
                clear *= keep;
            }
        }
    }
    return float4(sum, 1.0 - clear);
}

float4 PSSmooth(float4 position : SV_POSITION) : SV_TARGET {
    int2 at = int2(position.xy), most = int2(round(1.0 / half_size.xy)) - 1;
    float z = Distance(half_depth.Load(int3(at, 0))), weights = 0.0;
    float4 sum = 0.0;
    for (int y = -1; y <= 2; y++) {
        for (int x = -1; x <= 2; x++) {
            int3 q = int3(clamp(at + int2(x, y), 0, most), 0);
            float weight = 1.0 / (1.0 + abs(Distance(half_depth.Load(q)) - z) * 40.0 / z);
            weight *= weight;
            sum += fog_picture.Load(q) * weight;
            weights += weight;
        }
    }
    return sum / weights;
}

// The fog in front of something that is z away, from the four nearest places of the half picture
float4 FogBefore(float2 at, float z) {
    float2 p = at * 0.5 - 0.5, corner = floor(p), f = p - corner;
    int2 most = int2(round(1.0 / half_size.xy)) - 1;
    float4 sum = 0.0;
    float weights = 0.0;
    for (int i = 0; i < 4; i++) {
        int2 s = int2(i & 1, i >> 1);
        int3 q = int3(clamp(int2(corner) + s, 0, most), 0);
        float2 share = s == 0 ? 1.0 - f : f;
        float alike = 1.0 / (1.0 + abs(Distance(half_depth.Load(q)) - z) * 60.0 / z);
        float weight = (share.x * share.y + 0.02) * alike * alike;
        sum += fog_picture.Load(q) * weight;
        weights += weight;
    }
    return sum / weights;
}

float4 PSBlend(float4 position : SV_POSITION) : SV_TARGET {
    int2 at = int2(position.xy);
    float distances[SAMPLES];
    float nearest = 1000000.0, furthest = 0.0;
    uint i;
    [unroll] for (i = 0; i < SAMPLES; i++) {
        distances[i] = Distance(DepthAt(at, i));
        nearest = min(nearest, distances[i]);
        furthest = max(furthest, distances[i]);
    }
    float4 fog = FogBefore(position.xy, nearest);
#if SAMPLES > 1
    // On the edge of something: its share of the pixel gets the fog before it, the rest the fog before what is behind
    [branch] if (furthest > nearest * 1.04) {
        float middle = (nearest + furthest) * 0.5, share = 0.0;
        [unroll] for (i = 0; i < SAMPLES; i++) {
            share += distances[i] < middle ? 1.0 / SAMPLES : 0.0;
        }
        fog = lerp(FogBefore(position.xy, furthest), fog, share);
    }
#endif
    // Hides the steps between dark, soft colours. Interleaved gradient noise, from "Next Generation Post Processing in
    // Call of Duty: Advanced Warfare" by Jorge Jimenez, SIGGRAPH 2014
    float grain = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715)))) - 0.5;
    fog.rgb += fog.a > 0.0 ? grain / 255.0 : 0.0;
    return fog;
}
