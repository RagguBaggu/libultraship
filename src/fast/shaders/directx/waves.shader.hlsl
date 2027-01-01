// Waves on water, see fast/water_waves.h. The map is seen from above and repeats, so it can follow Link without being
// moved: a place in the world always has the same texel. The passes in order:
//
//   PSBank      where no water is: walls send the waves back, on beaches they run out
//   PSFlow      which way the water flows
//   PSCarry     in each step, first the water takes its waves with it,
//   PSStep      then they spread
//   PSSource    what moved through the water or fell into it since the last step
//   PSSlopes    how steep the water is, for shaders/directx/water.shader.hlsl and default.shader.hlsl
//   PSDrop      the drops of splashes, in the picture itself
//
// MAP, REACH and SOURCES are defined by gfx_direct3d11_waves.cpp. WavesConstants there has to stay in step with this:
cbuffer WavesCB : register(b0) {
    float4 here;  // the middle, x and z; how far the picture is between the last two steps, 0 to 1; strength
    float4 speed; // how much of the difference to its neighbours a texel makes up for in a step; seconds of a step; how
                  // much of the movement is left after it; how much neighbours carry each other along
    float4 to_picture[4];
    float4 eye;   // w = height of the view in pixels
    float4 light; // w = seconds at the end of the step
    float4 source[SOURCES * 2]; // x and z before, x and z now; radius, how high the water was there, and is, dent or body
}

static const float TEXEL = REACH / MAP; // in units of the world

float4 VSWhole(uint id : SV_VERTEXID) : SV_POSITION {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0); // one triangle over the whole target
}

float2 Corner(uint id) { // of two triangles
    return float2(id == 1 || id == 2 || id == 4 ? 1.0 : -1.0, id == 2 || id == 4 || id == 5 ? 1.0 : -1.0);
}

// A place near the middle of the map. What reaches over its edge comes in again on the other side: copy 1 to 3.
float4 OnMap(float2 world, float2 middle, uint copy) {
    float2 repeat = floor(middle / REACH);
    float2 at = middle / REACH - repeat;
    repeat -= float2(copy & 1, copy >> 1) * (at < 0.5 ? 1.0 : -1.0);
    float2 uv = world / REACH - repeat;
    return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}

float2 PlaceInWorld(float2 texel) {
    float2 d = texel * TEXEL - here.xy;
    return here.xy + d - REACH * round(d / REACH);
}

// From 1 in the middle to 0 at the edge of the part of the world that is on the map
float Rim(float2 texel) {
    float2 d = abs(PlaceInWorld(texel) - here.xy) / (REACH * 0.5);
    return 1.0 - smoothstep(0.82, 0.98, max(d.x, d.y));
}

// ---- The banks -----------------------------------------------------------------------------------------------------

struct Bank {
    float4 position : SV_POSITION;
    nointerpolation float free : FREE;
};

Bank VSBank(uint id : SV_VERTEXID, uint instance : SV_INSTANCEID, float4 ends : ENDS, float steep : STEEP) {
    Bank bank;
    float2 way = ends.zw - ends.xy;
    way /= max(length(way), 0.001);
    float2 corner = Corner(id);
    float wide = TEXEL * (steep > 0.5 ? 0.8 : 2.0);
    float2 at = (corner.x > 0.0 ? ends.zw : ends.xy) + way * corner.x * wide + float2(-way.y, way.x) * corner.y * wide;
    bank.position = OnMap(at, (ends.xy + ends.zw) * 0.5, instance % 4);
    bank.free = steep > 0.5 ? 0.0 : 0.6;
    return bank;
}

float4 PSBank(Bank bank) : SV_TARGET {
    return bank.free;
}

// ---- The flow ------------------------------------------------------------------------------------------------------

// This map doesn't repeat. Link is in its middle, too.
struct Flow {
    float4 position : SV_POSITION;
    nointerpolation float2 flow : FLOW;
};

Flow VSFlow(float2 place : PLACE, float2 flow : FLOW) {
    Flow f;
    float2 at = (place - here.xy) / (REACH * 0.5);
    f.position = float4(at.x, -at.y, 0.0, 1.0);
    f.flow = flow;
    return f;
}

float4 PSFlow(Flow f) : SV_TARGET { // They are added up. z = how many it were
    return float4(f.flow, 1.0, 0.0);
}

Texture2D<float4> flows : register(t3);
SamplerState smooth : register(s0);

float2 FlowAt(float2 world) { // units per second. Without such a map: 0
    float4 sum = flows.SampleLevel(smooth, (world - here.xy) / REACH + 0.5, 0.0);
    return sum.z > 0.001 ? sum.xy / sum.z : 0.0;
}

// ---- The waves -----------------------------------------------------------------------------------------------------

Texture2D<float2> waves : register(t0);  // height, and how fast it rises
Texture2D<float2> before : register(t1); // a step ago
Texture2D<float> banks : register(t2);   // 0 = no water, 1 = water, between: waves run out here

int3 Wrap(int2 texel) {
    return int3(texel & (int(MAP) - 1), 0);
}

// Between the texels, on a smooth curve through four of them each way. With straight lines the waves would wear off.
float4 PSCarry(float4 position : SV_POSITION) : SV_TARGET {
    float2 flow = FlowAt(PlaceInWorld(position.xy));
    [branch] if (dot(flow, flow) == 0.0) {
        return float4(waves.Load(int3(position.xy, 0)), 0.0, 0.0);
    }
    float2 from = position.xy - 0.5 - flow * speed.y / TEXEL;
    int2 first = int2(floor(from));
    float2 t = from - floor(from);
    float2 share[4] = { ((2.0 - t) * t - 1.0) * t * 0.5, ((3.0 * t - 5.0) * t * t + 2.0) * 0.5,
                        ((4.0 - 3.0 * t) * t + 1.0) * t * 0.5, (t - 1.0) * t * t * 0.5 };
    float2 sum = 0.0;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            sum += waves.Load(Wrap(first + int2(x, y) - 1)) * share[x].x * share[y].y;
        }
    }
    return float4(sum, 0.0, 0.0);
}

float2 Difference(int2 there, float2 own) {
    return banks.Load(Wrap(there)) > 0.0 ? waves.Load(Wrap(there)) - own : 0.0;
}

float4 PSStep(float4 position : SV_POSITION) : SV_TARGET {
    int2 at = int2(position.xy);
    float free = banks.Load(int3(at, 0));
    [branch] if (free == 0.0) {
        return 0.0;
    }
    float2 now = waves.Load(int3(at, 0));
    float2 pull = 0.5 * (Difference(at + int2(1, 0), now) + Difference(at - int2(1, 0), now) +
                         Difference(at + int2(0, 1), now) + Difference(at - int2(0, 1), now)) +
                  0.25 * (Difference(at + int2(1, 1), now) + Difference(at - int2(1, 1), now) +
                          Difference(at + int2(1, -1), now) + Difference(at - int2(1, -1), now));
    float rises = (now.y + pull.x * speed.x / speed.y + pull.y * speed.w) * speed.z;
    float height = (now.x + rises * speed.y) * lerp(1.0, speed.z, 0.4);
    float left = free * lerp(0.8, 1.0, Rim(position.xy));
    height = abs(height) < 0.00002 ? 0.0 : height; // The rest would never end.
    return float4(clamp(float2(height, rises) * left, -300.0, 300.0), 0.0, 0.0);
}

struct Source {
    float4 position : SV_POSITION;
    float2 world : PLACE;
    nointerpolation float4 way : WAY;
    nointerpolation float2 height : HEIGHT; // before and now
    nointerpolation uint number : NUMBER;
};

// A current is never quite even, so neither is the wake of who stands in it.
float Restless(float seconds, uint number) {
    return 0.1 * sin(seconds * 9.1 + number * 2.4) + 0.07 * sin(seconds * 14.7 + number * 1.3);
}

Source VSSource(uint id : SV_VERTEXID, uint instance : SV_INSTANCEID) {
    Source s;
    s.number = instance / 4;
    float4 way = source[s.number * 2], what = source[s.number * 2 + 1];
    float2 flow = what.w > 0.5 ? 0.0 : FlowAt(way.xy);
    float fast = min(length(flow) / 100.0, 1.0);
    way.xy += flow * speed.y; // The water has taken along what the body did to it.
    s.way = way;
    s.height = what.yz * (1.0 + fast * float2(Restless(light.w - speed.y, s.number), Restless(light.w, s.number)));
    float wide = what.x * 2.6;
    float2 corner = Corner(id);
    s.world = (corner > 0.0 ? max(way.xy, way.zw) : min(way.xy, way.zw)) + corner * wide;
    s.position = OnMap(s.world, (way.xy + way.zw) * 0.5, instance % 4);
    return s;
}

float4 PSSource(Source s) : SV_TARGET {
    float4 way = s.way, what = source[s.number * 2 + 1];
    float2 a = (s.world - way.xy) / what.x, b = (s.world - way.zw) / what.x;
    float height;
    if (what.w > 0.5) { // As much water comes up around the dent as is missing in it.
        height = s.height.y * (1.0 - dot(b, b)) * exp(-dot(b, b));
    } else { // The water flows to where the body was, and makes room where it is.
        height = s.height.y * exp(-dot(b, b) * 1.2) - s.height.x * exp(-dot(a, a) * 1.2);
    }
    return float4(height, 0.0, 0.0, 0.0);
}

float HeightAt(int2 there, float own) {
    float2 both = float2(before.Load(Wrap(there)).x, waves.Load(Wrap(there)).x);
    return banks.Load(Wrap(there)) > 0.0 ? lerp(both.x, both.y, here.z) : own;
}

// Slopes along x and z, how much the water bulges, height
float4 PSSlopes(float4 position : SV_POSITION) : SV_TARGET {
    int2 at = int2(position.xy);
    float own = HeightAt(at, 0.0);
    float right = HeightAt(at + int2(1, 0), own), left = HeightAt(at - int2(1, 0), own);
    float down = HeightAt(at + int2(0, 1), own), up = HeightAt(at - int2(0, 1), own);
    float2 slope = float2(right - left, down - up) / (2.0 * TEXEL);
    float bulge = (4.0 * own - right - left - up - down) / TEXEL;
    // Small waves can be seen from further away than they really could, and none gets too steep.
    slope *= here.w * Rim(position.xy) * 2.0;
    return float4(slope / (1.0 + 1.4 * length(slope)), bulge * here.w * Rim(position.xy), own);
}

// ---- Drops ---------------------------------------------------------------------------------------------------------

struct Drop {
    float4 position : SV_POSITION;
    float2 at : PLACE; // -1 to 1
    nointerpolation float2 look : LOOK; // cloud or drop, how much of it can be seen
};

// middle: w = size. way: where it flies, w = 1 for a cloud. left: how much of its flight is left, 0 to 1
Drop VSDrop(uint id : SV_VERTEXID, float4 middle : MIDDLE, float4 way : WAY, float left : LEFT) {
    Drop drop;
    bool cloud = way.w > 0.5;
    float2 corner = Corner(id);
    float3 see = normalize(middle.xyz - eye.xyz);
    float fast = length(way.xyz);
    float3 along = cloud || fast < 0.01 ? float3(0.0, 1.0, 0.0) : way.xyz / fast;
    float3 side = cross(see, along);
    side = length(side) < 0.05 ? float3(1.0, 0.0, 0.0) : normalize(side);
    along = cloud ? normalize(cross(side, see)) : along;
    float wide = middle.w * (cloud ? 1.8 - 0.8 * left : 1.0);
    float high = cloud ? wide : wide + fast * 0.016; // A moving drop is drawn out.
    float4 at = float4(middle.xyz + side * corner.x * wide + along * corner.y * high, 1.0);
    drop.position = float4(dot(at, to_picture[0]), dot(at, to_picture[1]), dot(at, to_picture[2]), dot(at, to_picture[3]));
    drop.at = corner;
    drop.look = float2(way.w, cloud ? left * left * 0.38 : saturate(left * 8.0) * 0.65);
    return drop;
}

float4 PSDrop(Drop drop) : SV_TARGET {
    float away = dot(drop.at, drop.at);
    float shape = drop.look.x > 0.5 ? saturate(1.0 - away) * saturate(1.0 - away) : 1.0 - smoothstep(0.35, 1.0, away);
    float alpha = shape * drop.look.y;
    // Bright where the sky shows in it, and see-through in the middle
    float bright = drop.look.x > 0.5 ? 0.85 : lerp(0.7, 1.15, saturate(0.5 - drop.at.y * -0.35 - drop.at.x * 0.35 + away * 0.3));
    return float4(light.rgb * float3(0.88, 0.96, 1.0) * bright * alpha, alpha);
}
