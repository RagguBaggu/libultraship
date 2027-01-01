// Grass, see fast/grass.h. gfx_direct3d11_grass.cpp puts these in front: MAP (texels of the map of the ground), REACH and
// BEND_MAP (size of the map around Link in the world and in texels), BODIES, CUTS, SIDE (blades along a square),
// CLUMP_TILE and CLUMP_MAP (after so many units the clumps repeat, and the texels for that).

// ---- The floor that sounds like grass, seen from above --------------------------------------------------------------

cbuffer GrassFloorCB : register(b0) {
    float4 floor_place; // 1 / width of the map, its middle (x and z), its highest place
    float4 floor_gap;   // 1 / (highest - lowest); what lies between so far above the grass keeps it away; w = the
                        // second layer starts so far below the first one
}
Texture2D<float> floor_depth : register(t0);
Texture2D<float> below_depth : register(t1);

float4 VSFloor(float3 corner : CORNER) : SV_Position {
    float2 at = (corner.xz - floor_place.yz) * floor_place.x * 2.0;
    return float4(at.x, -at.y, (floor_place.w - corner.y) * floor_gap.x, 1.0);
}

// The second layer: the highest floor with grass that lies well below the first one, and that one where there is none
void PSBelow(float4 at : SV_Position) {
    if (at.z - floor_depth.Load(int3(at.xy, 0)) < floor_gap.w) {
        discard;
    }
}

float PSJoin(float4 at : SV_Position) : SV_Depth {
    float below = below_depth.Load(int3(at.xy, 0));
    return below < 1.0 ? below : floor_depth.Load(int3(at.xy, 0));
}

float4 PSCover(float4 at : SV_Position) : SV_Target {
    float above = floor_depth.Load(int3(at.xy, 0)) - at.z;
    if (above < floor_gap.y || above > floor_gap.z) {
        discard;
    }
    return 0.0;
}

// ---- What happens to the grass around Link --------------------------------------------------------------------------

cbuffer GrassStirCB : register(b0) {
    float4 stir_here;  // where Link is, and where he was at the step before
    float4 stir_step;  // its length in seconds, number of bodies, number of cuts
    float4 bodies[BODIES * 2]; // x and z now and before; radius, how much of it is in the grass
    float4 cuts[CUTS * 2];     // x and z of both ends; radius, seconds since the blast, its strength (0 = a stroke)
}
Texture2D<float4> last_bend : register(t0); // where the grass leans to (0 = straight up, 1 = flat), and how fast it moves
Texture2D<float4> last_mark : register(t1); // how much is cut off, where trodden grass lies, how burnt it is

float4 VSWhole(uint corner : SV_VertexID) : SV_Position {
    return float4(corner == 1 ? 3.0 : -1.0, corner == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

struct Stirred {
    float4 bend : SV_Target0;
    float4 mark : SV_Target1;
};

// The map repeats. This is the place closest to Link that belongs to a texel.
float2 PlaceOf(float2 texel, float2 link_at) {
    float2 off = texel / BEND_MAP * REACH - link_at;
    return link_at + off - REACH * round(off / REACH);
}

// A sixtieth of a second: grass swings back like a spring, trodden grass gets up slowly, cut grass grows.
Stirred PSStir(float4 at : SV_Position) {
    float4 a = last_bend.Load(int3(at.xy, 0));
    float4 b = last_mark.Load(int3(at.xy, 0));
    float2 p = PlaceOf(at.xy, stir_here.xy);
    if (distance(p, PlaceOf(at.xy, stir_here.zw)) > 1.0) {
        a = b = 0.0; // It has just come onto the map.
    }
    float dt = stir_step.x;
    float2 bend = a.xy, speed = a.zw;
    float2 lies = b.yz * exp(-dt / 4.5);
    float cut = max(b.x - dt / 60.0, 0.0);
    float burnt = max(b.w - dt / 25.0, 0.0);
    speed += (-(bend - lies) * 95.0 - speed * 5.0) * dt;
    bend += speed * dt;
    [loop] for (int i = 0; i < int(stir_step.y); i++) {
        float2 to = bodies[i * 2].xy, from = bodies[i * 2].zw, way = to - from;
        float radius = bodies[i * 2 + 1].x;
        float length2 = dot(way, way);
        float2 off = p - from - way * (length2 > 0.0 ? saturate(dot(p - from, way) / length2) : 1.0);
        float away = length(off);
        [branch] if (away < radius * 2.0) {
            float push = (1.0 - smoothstep(radius * 0.6, radius * 1.9, away)) * bodies[i * 2 + 1].y;
            float2 to_side = normalize(off + (length2 > 0.0001 ? normalize(way) * radius * 0.6 : 0.0) + 0.0001);
            bend = lerp(bend, to_side * 0.96, push * 0.6);
            speed *= 1.0 - push;
            lies = lerp(lies, to_side * 0.8, push * push * 0.35);
        }
    }
    [loop] for (int j = 0; j < int(stir_step.z); j++) {
        float2 from = cuts[j * 2].xy, way = cuts[j * 2].zw - from;
        float4 how = cuts[j * 2 + 1];
        float length2 = dot(way, way);
        float2 off = p - from - way * (length2 > 0.0 ? saturate(dot(p - from, way) / length2) : 0.0);
        float away = length(off);
        if (how.z <= 0.0) {
            cut = max(cut, 0.95 * (1.0 - smoothstep(how.x * 0.8, how.x * 1.15, away)));
        } else {
            // A ring of wind runs outwards, and what stood close by is gone.
            float ring = (away - 40.0 - 1050.0 * how.y) / 75.0;
            speed += off / (away + 0.01) * exp(-ring * ring - away / 330.0) * 300.0 * how.z * dt;
            if (how.y < 0.1) {
                float turn = atan2(off.y, off.x);
                float ragged = away / (1.0 + 0.16 * sin(turn * 7.0) + 0.1 * sin(turn * 17.0 + 2.0));
                float gone = 1.0 - smoothstep(how.x * 0.75, how.x * 1.1, ragged);
                cut = max(cut, 1.25 * gone);
                burnt = max(burnt, gone);
            }
        }
    }
    float big = length(bend);
    bend *= big > 0.97 ? 0.97 / big : 1.0;
    Stirred result;
    result.bend = float4(bend, speed);
    result.mark = float4(cut, lies, burnt);
    return result;
}

// ---- The blades -----------------------------------------------------------------------------------------------------

cbuffer GrassCB : register(b0) {
    float4 to_picture[4]; // x, y, z and w
    float4 fog_z;
    float4 eye;         // w = size of a pixel at distance 1
    float4 map_place;   // as floor_place
    float4 map_high;    // highest - lowest; how far the grass has come out of the ground, 0 to 1; 1 = second layer
    float4 look;        // space between two blades, height, width
    float4 reach;       // of the three levels; w = 1 / that of the last one
    float4 wind;        // where it blows to, its strength (z), seconds (w)
    float4 link_place;  // x and z
    float4 fog;         // as fogParams of StaticMeshConstants; w = 0: none
    float4 fog_color;
    float4 ambient;     // from here on as in StaticMeshConstants
    float4 light_dir[8];
    float4 light_color[8];
    float4 sun;
    float4 lamps;
    float4 sun_way;     // towards the sun or moon; w = 0: there is none
}

// See default.shader.hlsl
cbuffer SunShadowCB : register(b5) {
    float4 sun_shadows[17];
}
cbuffer PointLightCB : register(b6) {
    float4 point_lights[117];
}
Texture2D<float4> ground_colors : register(t0);  // times how much of the spot belongs to the ground; w = that
Texture2D<float> ground_depth : register(t1);
Texture2D<float4> ground_normals : register(t2); // w = 0: its light is painted on
Texture2D<float4> bend_map : register(t3);
Texture2D<float4> mark_map : register(t4);
Texture2D<float4> noise : register(t5);
Texture2DArray<float> sun_map : register(t6);
Texture2DArray<float> moving_sun_map : register(t7);
Texture2D<float4> clumps : register(t8); // middle of the clump a place belongs to, and two random numbers for it
Texture2D<float> first_floor : register(t9); // of the first layer
SamplerState ends : register(s0);
SamplerState repeats : register(s1);

// Numbers that look random, always the same ones for the same place. This is pcg4d from "Hash Functions for GPU
// Rendering" by Mark Jarzynski and Marc Olano, Journal of Computer Graphics Techniques 9 (3), 2020.
// Copyright 2020 Mark Jarzynski & Marc Olano, MIT license: https://github.com/markjarzynski/PCG3D/blob/master/LICENSE
uint4 Mixed(int2 p) {
    uint4 v = uint4(p.x, p.y, p.x ^ p.y, p.x + p.y * 7) * 1664525u + 1013904223u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v ^= v >> 16;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    return v;
}
float4 Random(int2 p) {
    return float4(Mixed(p) >> 8) / 16777216.0;
}

// How much a colour looks like grass, 0 to 1: more green than red, and not too pale. Earth, stone, sand, hay and snow
// don't, moss and dark forest ground do.
float LooksGreen(float3 color) {
    float green = 4.0 * (color.g / max(color.r, 0.004) - 1.0);
    float pale = color.b / max(color.g, 0.004);
    return smoothstep(0.0, 0.12, green + 0.6 - pale) * smoothstep(0.02, 0.05, color.g);
}

// How much of the light of the sun arrives, see SunVisibility in default.shader.hlsl. Four texels are enough here.
float SunArrives(float3 world, float3 normal) {
    float3 to_light = sun_shadows[12].xyz;
    float visible = 1.0;
    bool found = false;
    [loop] for (int c = 0; c < 4 && !found; c++) {
        float4 pos = float4(world + (normal * 1.5 + to_light) * sun_shadows[13][c], 1.0);
        float3 at = float3(dot(pos, sun_shadows[c * 3]), dot(pos, sun_shadows[c * 3 + 1]),
                           min(dot(pos, sun_shadows[c * 3 + 2]), 1.0));
        float2 edge = min(at.xy, 1.0 - at.xy);
        [branch] if (min(edge.x, edge.y) > 0.01) {
            found = true;
            float4 part = sun_shadows[14 + min(c, 2)];
            bool moving = c < 3 && all(at.xy > part.xy) && all(at.xy < part.zw);
            float2 texel = at.xy * sun_shadows[12].w - 0.5;
            int2 corner = int2(floor(texel));
            float2 f = frac(texel);
            float4 depth;
            [unroll] for (int i = 0; i < 4; i++) {
                int4 there = int4(corner + int2(i & 1, i >> 1), c, 0);
                depth[i] = sun_map.Load(there);
                [branch] if (moving) {
                    depth[i] = min(depth[i], moving_sun_map.Load(there));
                }
            }
            visible = dot(step(at.z, depth), float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y));
        }
    }
    return visible;
}

// The light of torches, Navi and so on, see WithPointLights in default.shader.hlsl. Without shadows
float3 LampLight(float3 world, float3 normal) {
    float3 sum = 0.0;
    uint which = uint(sun.z) | uint(sun.w) << 16;
    [loop] for (uint i = 0; which != 0; i++) {
        [branch] if ((which & 1) != 0 && uint(point_lights[32 + i].w) < 16) {
            float3 to_light = point_lights[i].xyz - world;
            float d2 = dot(to_light, to_light);
            float x2 = d2 / (point_lights[i].w * point_lights[i].w);
            [branch] if (x2 < 1.0) {
                float edge = 1.0 - x2 * x2;
                float towards = dot(normal, to_light) / sqrt(max(d2, 1.0) + lamps.y * lamps.y);
                sum += point_lights[32 + i].rgb * (edge * edge / (1.0 + 7.0 * x2)) * (0.1 + 0.9 * saturate((towards + 0.5) / 1.5));
            }
        }
        which >>= 1;
    }
    return sum;
}

// How bright the ground is at a place, the same as in VSStatic and PSMain
float3 LightOnGround(float3 world, float4 normal) {
    float3 shade = 1.0;
    float3 from_sun = 0.0;
    [branch] if (normal.w > 0.5 && ambient.w > 0.5) {
        shade = ambient.rgb;
        for (int l = 0; l < int(ambient.w) - 1; l++) {
            shade += max(dot(normal.xyz * 127.0, light_dir[l].xyz), 0.0) * light_color[l].rgb;
        }
        [branch] if (sun.y > 0.0) {
            int s = int(sun.x);
            float3 without = shade - max(dot(normal.xyz * 127.0, light_dir[s].xyz), 0.0) * light_color[s].rgb;
            from_sun = (min(shade, 255.0) - clamp(without, 0.0, 255.0)) / 255.0 * sun.y;
        }
        shade = min(shade, 255.0) / 255.0;
        [branch] if (max(from_sun.r, max(from_sun.g, from_sun.b)) > 0.002) {
            from_sun *= 1.0 - SunArrives(world, normal.xyz);
        } else {
            from_sun = 0.0;
        }
    }
    float3 sum = LampLight(world, normal.xyz);
    float room = max(2.0 - lamps.z - dot(shade, 1.0 / 3.0), 0.0);
    return max(shade + room * (1.0 - exp(-0.5 * sum)) - from_sun, 0.0);
}

struct Blade {
    float3 color : COLOR;
    float edge : EDGE;
    float4 position : SV_Position;
};

Blade VSBlade(uint number : SV_VertexID, float4 square : SQUARE) {
    Blade result;
    result.color = 0.0;
    result.edge = 0.0;
    result.position = float4(0.0, 0.0, -9.0, 1.0); // nowhere

    uint level = uint(square.w);
    uint corners = level == 0 ? 7 : (level == 1 ? 5 : 3);
    uint k = number % corners;
    uint blade = number / corners;
    int2 along = int2(blade % SIDE, blade / SIDE);
    int2 id = int2(square.xy) + along * int(square.z);
    float4 r = Random(id);
    float4 s = Random(id + 7919);

    // The blades that are left in the distance stand further from their places, or one would see rows.
    int odd = (id.x | id.y) & 3;
    float loose = odd == 0 ? 3.6 : (odd == 2 ? 1.9 : 1.0);
    float2 p = (float2(id) + (r.xy - 0.5) * loose) * look.x;

    // Clumps: every blade moves a little towards the middle of its clump and leans away from it.
    float2 in_tile = frac(p / CLUMP_TILE) * CLUMP_TILE;
    float4 clump = clumps.Load(int3(in_tile / CLUMP_TILE * CLUMP_MAP, 0));
    float2 to_middle = clump.xy - in_tile;
    to_middle -= CLUMP_TILE * round(to_middle / CLUMP_TILE);
    p += to_middle * 0.42;

    float far = distance(p, eye.xz);
    float fade = smoothstep(0.55, 0.97, far / reach[level]);
    bool stays = level < 2 && (along.x & 1) == 0 && (along.y & 1) == 0;
    float left = stays ? 1.0 : 1.0 - fade;
    float2 spot = (p - map_place.yz) * map_place.x + 0.5;
    if (left <= 0.0 || any(abs(spot - 0.5) > 0.495)) {
        return result;
    }

    // What the ground looks like here, and whether it is a lawn
    float4 ground = ground_colors.SampleLevel(ends, spot, 1.7);
    float4 around = ground_colors.SampleLevel(ends, spot, 3.2);
    if (ground.a < 0.75) {
        return result;
    }
    ground.rgb /= ground.a;
    float grows = min(LooksGreen(ground.rgb), LooksGreen(around.rgb / max(around.a, 0.01)));
    grows *= smoothstep(0.7, 0.98, min(ground.a, around.a + 0.12));
    if (r.z > grows * 1.1 || grows < 0.2) {
        return result;
    }

    // Its height. Where the four texels are far apart is an edge.
    float2 texel = spot * MAP - 0.5;
    int2 corner = int2(floor(texel));
    float2 f = frac(texel);
    float4 high = float4(ground_depth.Load(int3(corner, 0)), ground_depth.Load(int3(corner + int2(1, 0), 0)),
                         ground_depth.Load(int3(corner + int2(0, 1), 0)), ground_depth.Load(int3(corner + 1, 0)));
    high = map_place.w - high * map_high.x;
    float2 slope = float2(high.y - high.x + high.w - high.z, high.z - high.x + high.w - high.y) * 0.5 * MAP * map_place.x;
    float3 up = normalize(float3(-slope.x, 1.0, -slope.y));
    if (up.y < 0.72) {
        return result;
    }
    float3 root = float3(p.x, lerp(lerp(high.x, high.y, f.x), lerp(high.z, high.w, f.x), f.y), p.y);

    if (map_high.z > 0.5 && map_place.w - first_floor.Load(int3(spot * MAP, 0)) * map_high.x - root.y < BELOW * 0.8) {
        return result; // It stands in the first layer already.
    }

    float2 on_map = p / REACH;
    float2 from_link = abs(p - link_place.xy) / REACH;
    float near_link = 1.0 - smoothstep(0.42, 0.49, max(from_link.x, from_link.y));
    float4 bent = bend_map.SampleLevel(repeats, on_map, 0.0) * near_link;
    float4 mark = mark_map.SampleLevel(repeats, on_map, 0.0) * near_link;

    float2 patches = noise.SampleLevel(repeats, p / 700.0, 0.0).xy;
    float tall = look.y * (0.5 + 0.55 * clump.z + 0.6 * patches.x * patches.x) * (0.72 + 0.5 * s.x);
    tall *= (0.45 + 0.55 * grows) * left * map_high.y;
    tall *= 1.0 - 0.86 * min(mark.x, 1.0);
    tall *= smoothstep(15.0, 100.0, distance(eye.xyz, root)); // not right in front of the camera
    if (tall < 0.4 || mark.x > 1.05) {
        return result;
    }

    // The wind comes in gusts that run over the meadow.
    float blows = noise.SampleLevel(repeats, (p - wind.xy * wind.w * 230.0) / 1100.0, 0.0).z * 0.7 +
                  noise.SampleLevel(repeats, (p - wind.xy * wind.w * 280.0) / 620.0, 0.0).w * 0.3;
    float gust = smoothstep(0.36, 0.72, blows);
    float flutter = sin(wind.w * (4.2 + s.y * 2.5) + s.y * 40.0 + dot(p, wind.xy) * 0.02);
    float2 lean = wind.xy * wind.z * (0.1 + 0.62 * gust + 0.1 * flutter * (0.4 + gust)) +
                  float2(-wind.y, wind.x) * wind.z * 0.13 * flutter;

    float2 side = float2(cos(r.w * 6.2831853), sin(r.w * 6.2831853));
    float2 out_of_clump = -to_middle / (length(to_middle) + 1.5);
    float2 calm = out_of_clump * (0.3 + 0.35 * s.z) + side * (0.1 + 0.18 * s.w); // without the wind
    float yields = 1.0 - 0.8 * min(length(bent.xy), 1.0);
    lean = (lean + calm) * yields + bent.xy * 1.05;
    calm = calm * yields + bent.xy * 1.05;
    calm /= max(1.0, length(calm) / 0.96);
    float big = length(lean);
    lean *= big > 0.96 ? 0.96 / big : 1.0;
    big = min(big, 0.96);

    // Its shape: narrow at the ground, widest a third of the way up, pointed
    float t = float(k / 2) / float((corners - 1) / 2);
    float edge = k == corners - 1 ? 0.0 : float(k & 1) * 2.0 - 1.0;
    float2 to_eye = normalize(eye.xz - p);
    float2 facing = float2(-to_eye.y, to_eye.x);
    float2 across = float2(-side.y, side.x);
    float turned = dot(across, facing);
    across = normalize(across + facing * 0.8 * turned / (abs(turned) + 0.1)); // rarely seen from its edge
    float wide = look.z * (0.7 + 0.6 * s.y) * (0.8 + 0.4 * clump.z) * pow(1.7, float(level)) * (stays ? 1.0 + 0.7 * fade : 1.0);
    wide = max(wide, far * eye.w * 0.6) * (0.72 + 1.15 * t - 1.72 * t * t) * (0.4 + 0.6 * left);
    float3 q = root;
    q.xz += lean * tall * pow(t, 1.6) + across * edge * wide * 0.5;
    q.y += tall * t * sqrt(1.0 - big * big * (0.25 + 0.7 * t)) - 0.6;

    // The light of the ground, a little different for each blade as long as it is near. The wind has no part in it, or
    // the blades would flicker as they sway: neither where the light is measured nor which way the blade faces. Both
    // sides of a blade are lit alike.
    float4 normal = ground_normals.Load(int3(spot * MAP, 0));
    normal.xyz = normal.w > 0.5 ? normalize(normal.xyz * 2.0 - 1.0) : up;
    float3 color = ground.rgb * LightOnGround(root + float3(0.0, tall * t * 0.8, 0.0), normal);
    float own = 1.0 - smoothstep(0.3, 0.95, far * reach.w);
    float bows = 1.6 * pow(max(t, 0.01), 0.6);
    float3 along_blade = normalize(float3(calm.x * bows, 1.05 - length(calm) * 0.8, calm.y * bows));
    float3 blade_normal = normalize(cross(float3(across.x, 0.0, across.y), along_blade));
    float3 to_sun = sun_way.w > 0.0 ? sun_way.xyz : float3(0.0, 1.0, 0.0);
    float faces = abs(dot(normalize(blade_normal + float3(across.x, 0.0, across.y) * edge * 0.35), to_sun)) - dot(up, to_sun) - 0.2;
    float3 to_camera = normalize(eye.xyz - q);
    float shines = pow(saturate(dot(-to_camera, to_sun)), 3.0) * t * sun_way.w;
    float tone = lerp(0.5, 1.34, pow(t, 0.8)) * (1.0 + 0.3 * faces) * (0.84 + 0.32 * clump.w) * (0.93 + 0.14 * s.x);
    tone *= 1.0 + 0.14 * gust * t * wind.z;
    float3 tint = lerp(float3(0.92, 1.0, 0.9), float3(1.13, 1.03, 0.92), clump.w * 0.6 + patches.y * 0.4);
    color *= lerp(1.0, tone * tint * (1.0 + 0.55 * shines), own);
    color *= 1.0 - 0.75 * min(mark.w, 1.0);
    color /= max(1.0, max(color.r, max(color.g, color.b)));

    float4 world = float4(q, 1.0);
    result.position = float4(dot(world, to_picture[0]), dot(world, to_picture[1]), dot(world, to_picture[2]),
                             dot(world, to_picture[3]));
    if (fog.w > 0.5) {
        float w = max(result.position.w, 0.001);
        color = lerp(color, fog_color.rgb, saturate((dot(world, fog_z) / w * fog.x + fog.y) / 255.0));
    }
    result.color = color;
    result.edge = edge * own;
    return result;
}

float4 PSBlade(Blade blade) : SV_Target {
    return float4(blade.color * (1.0 - 0.13 * abs(blade.edge)), 1.0);
}
