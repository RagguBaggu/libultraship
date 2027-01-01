@prism(type='hlsl', name='Fast3D HLSL Shader', version='1.0.0', description='Ported shader to prism', author='Emill & Prism Team')

@if(o_root_signature)
    @if(o_textures[0])
        #define RS "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | DENY_VERTEX_SHADER_ROOT_ACCESS), CBV(b0, visibility = SHADER_VISIBILITY_PIXEL), DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_PIXEL), DescriptorTable(Sampler(s0), visibility = SHADER_VISIBILITY_PIXEL)"
    @end
    @if(o_textures[1])
        #define RS "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | DENY_VERTEX_SHADER_ROOT_ACCESS), CBV(b0, visibility = SHADER_VISIBILITY_PIXEL), DescriptorTable(SRV(t1), visibility = SHADER_VISIBILITY_PIXEL), DescriptorTable(Sampler(s1), visibility = SHADER_VISIBILITY_PIXEL)"
    @end
@end

struct PSInput {
    float4 position : SV_POSITION;
@for(i in 0..2)
    @if(o_textures[i])
        float2 uv@{i} : TEXCOORD@{i};
        @{update_floats(2)}
        @for(j in 0..2)
            @if(o_clamp[i][j])
                @if(j == 0)
                    float texClampS@{i} : TEXCLAMPS@{i};
                @else
                    float texClampT@{i} : TEXCLAMPT@{i};
                @end
                @{update_floats(1)}
            @end
        @end
    @end
@end

@if(o_fog)
float4 fog : FOG;
@{update_floats(4)}
@end
@if(o_grayscale)
float4 grayscale : GRAYSCALE;
@{update_floats(4)}
@end

@for(i in 0..o_inputs)
    @if(o_alpha)
        float4 input@{i + 1} : INPUT@{i};
        @{update_floats(4)}
    @else
        float3 input@{i + 1} : INPUT@{i};
        @{update_floats(3)}
    @end
@end
@if(o_sun_shadows || o_point_lights)
    float3 world : WORLDPOS;
@end
@if(o_sun_shadows)
    float3 sun : SUNLIGHT; // what the vertex colour loses in the shadow
@end
@if(o_point_lights)
    float3 shade : SHADE; // the vertex colour
    float3 facing : FACING; // the normal in the world
@end
};

@if(o_textures[0]) 
    Texture2D g_texture0 : register(t0);
    SamplerState g_sampler0 : register(s0);
@end
@if(o_textures[1]) 
    Texture2D g_texture1 : register(t1);
    SamplerState g_sampler1 : register(s1);
@end

@if(o_masks[0]) Texture2D g_textureMask0 : register(t2);
@if(o_masks[1]) Texture2D g_textureMask1 : register(t3);

@if(o_blend[0]) Texture2D g_textureBlend0 : register(t4);
@if(o_blend[1]) Texture2D g_textureBlend1 : register(t5);

cbuffer PerFrameCB : register(b0) {
    uint noise_frame;
    float noise_scale;
}

// Meshes kept on the graphics card: VSStatic does what the interpreter otherwise does for every vertex on the CPU.
// The constants are StaticMeshConstants from gfx_rendering_api.h.
// Where the constants are, in float4s:
//    0 clip x, y, z, w        4 fog z                 5 fog parameters       6 fog colour
//    7 grayscale              8 texture scale, offset 10 texture clamp       12 combiner inputs
//   19 inputs that are shade 26 ambient light         27 light directions    35 light colours
//   43 to world x, y, z      46 shadows, lights      47 moving things
cbuffer StaticMeshCB : register(b4) {
    float4 static_mesh[48];
}

// Shadows of the sun or moon. The constants are ShadowConstants from gfx_rendering_api.h.
@if(o_sun_shadows)
cbuffer SunShadowCB : register(b5) {
    float4 sun_shadows[17];
}
Texture2DArray<float> sun_map : register(t6);
Texture2DArray<float> moving_sun_map : register(t7); // the same for what moves, only in the first three maps

float SunDepth(int2 texel, uint map, bool moving, float closer) {
    float depth = sun_map.Load(int4(texel, map, 0));
    [branch] if (moving) {
        depth = min(depth, moving_sun_map.Load(int4(texel, map, 0)) + closer);
    }
    return depth;
}

// How much of the light arrives, 0 to 1. A further map takes over softly near the edge of the one before.
// The loops are not unrolled: the compiler would need ten times as long, and the game waits for it.
float SunVisibility(float3 world, float3 along_x, float3 along_y) { // the latter: how it changes from pixel to pixel
    float3 to_light = sun_shadows[12].xyz;
    float3 normal = normalize(cross(along_x, along_y));
    normal *= dot(normal, to_light) < 0.0 ? -1.0 : 1.0;
    float visible = 0.0;
    float left = 1.0;
    [loop] for (int c = 0; c < 4; c++) {
        // Looking up a little above the surface keeps it from shading itself.
        float4 pos = float4(world + (normal * 1.5 + to_light) * sun_shadows[13][c], 1.0);
        float4 row_x = sun_shadows[c * 3];
        float4 row_y = sun_shadows[c * 3 + 1];
        float4 row_z = sun_shadows[c * 3 + 2];
        float3 at = float3(dot(pos, row_x), dot(pos, row_y), min(dot(pos, row_z), 1.0));
        float2 edge = min(at.xy, 1.0 - at.xy);
        float weight = left * saturate((min(edge.x, edge.y) - 0.005) * 12.0);
        [branch] if (weight > 0.0) {
            // The size of this pixel in texels decides how to smooth the edge of the shadow.
            float size = sun_shadows[12].w;
            float2 step_x = float2(dot(along_x, row_x.xyz), dot(along_x, row_y.xyz)) * size;
            float2 step_y = float2(dot(along_y, row_x.xyz), dot(along_y, row_y.xyz)) * size;
            float fine = saturate(sqrt(max(dot(step_x, step_x), dot(step_y, step_y))) * 4.0 - 4.0);
            float4 part = sun_shadows[14 + min(c, 2)];
            bool moving = c < 3 && all(at.xy > part.xy) && all(at.xy < part.zw);
            float closer = -dot(to_light, row_z.xyz) * static_mesh[47].x;
            float2 texel = at.xy * size;
            float lit = 0.0;
            [branch] if (fine < 1.0) {
                // Texels larger than pixels: 4 by 4 of them with the weights of a cubic B-spline, which hides them.
                float2 f = frac(texel - 0.5);
                float2 g = 1.0 - f;
                float4 wx = float4(g.x * g.x * g.x, 4.0 - 3.0 * f.x * f.x * (1.0 + g.x), 4.0 - 3.0 * g.x * g.x * (1.0 + f.x), f.x * f.x * f.x);
                float4 wy = float4(g.y * g.y * g.y, 4.0 - 3.0 * f.y * f.y * (1.0 + g.y), 4.0 - 3.0 * g.y * g.y * (1.0 + f.y), f.y * f.y * f.y);
                float sum = 0.0;
                [loop] for (int y = 0; y < 4; y++) {
                    float4 depth;
                    [unroll] for (int x = 0; x < 4; x++) {
                        depth[x] = SunDepth(int2(floor(texel - 0.5)) + int2(x - 1, y - 1), c, moving, closer);
                    }
                    sum += wy[y] * dot(wx, step(at.z, depth));
                }
                lit += (1.0 - fine) * sum / 36.0;
            }
            [branch] if (fine > 0.0) {
                // Pixels larger than texels: 16 spots spread over this pixel and half of each neighbour, or its edge
                // would be jagged. No two spots share a row or a column. The depth follows the slope of the surface.
                float2 deeper = float2(dot(along_x, row_z.xyz), dot(along_y, row_z.xyz));
                float sum = 0.0;
                [loop] for (int i = 0; i < 16; i++) {
                    float2 spot = (float2(i, i * 3 % 16) - 7.5) / 8.0;
                    float2 there = texel + step_x * spot.x + step_y * spot.y;
                    sum += step(at.z + dot(deeper, spot), SunDepth(int2(floor(there)), c, moving, closer));
                }
                lit += fine * sum / 16.0;
            }
            visible += weight * lit;
        }
        left -= weight;
    }
    return visible + left; // beyond the last map everything is lit
}
@end

// Torches and other lights near this draw. The constants are PointLightConstants from gfx_rendering_api.h.
@if(o_point_lights)
cbuffer PointLightCB : register(b6) {
    float4 point_lights[117];
}
Texture2DArray<float> point_map : register(t8); // six for each light with shadows, see PointShadowMap
Texture2DArray<float> moving_point_map : register(t9); // the same for what moves

// How much of the light arrives, 0 to 1. from_light is the way from the light to the spot. only_moving leaves out the
// shadows of the room.
float PointVisibility(uint number, float3 from_light, float3 flat_normal, bool only_moving) {
    // Turned so that x is the direction this side of the cube looks in
    float3 size = abs(from_light);
    uint axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
    float3 spot = axis == 0 ? from_light : (axis == 1 ? from_light.yzx : from_light.zxy);
    float3 normal = axis == 0 ? flat_normal : (axis == 1 ? flat_normal.yzx : flat_normal.zxy);
    uint side = axis * 2 + (spot.x < 0.0 ? 1 : 0);
    uint map = number * 6 + side;
    bool moving = (uint(point_lights[65 + number].y) >> side & 1) != 0;

    const float SIZE = 1024.0; // POINT_SHADOW_MAP_SIZE
    const float HALF = SIZE / (SIZE - 8.0); // half the width of a map at distance 1
    const float NEAR = 8.0; // POINT_SHADOW_NEAR
    float depth = max(abs(spot.x), 0.01);
    float2 at = spot.yz / depth;
    float2 texel = (at / HALF * 0.5 + 0.5) * SIZE;

    // 1 / distance changes evenly over a flat surface, so it is known how far away the surface is at each of the texels
    // around the spot. That keeps it from shading itself. Things have to be a little closer than that.
    float above = -dot(flat_normal, from_light);
    above = max(above, 0.03 * length(from_light));
    float2 slope = -NEAR * normal.yz / above * (2.0 * HALF / SIZE);
    if (static_mesh[47].x > 0.0) {
        slope = 0.0; // The body of a character is round, and what is near doesn't shade it anyway, see movingShadows.
    }
    float expected = NEAR / depth;

    // 4 by 4 texels with the weights of a cubic B-spline, which hides them and makes the edge soft
    float2 f = frac(texel - 0.5);
    float2 g = 1.0 - f;
    int2 corner = int2(floor(texel - 0.5)) - 1;
    float4 wx = float4(g.x * g.x * g.x, 4.0 - 3.0 * f.x * f.x * (1.0 + g.x), 4.0 - 3.0 * g.x * g.x * (1.0 + f.x), f.x * f.x * f.x);
    float4 wy = float4(g.y * g.y * g.y, 4.0 - 3.0 * f.y * f.y * (1.0 + g.y), 4.0 - 3.0 * g.y * g.y * (1.0 + f.y), f.y * f.y * f.y);
    float sum = 0.0;
    [loop] for (int y = 0; y < 4; y++) {
        float4 nearest;
        [unroll] for (int x = 0; x < 4; x++) {
            nearest[x] = only_moving ? 0.0 : point_map.Load(int4(corner + int2(x, y), map, 0));
            [branch] if (moving) {
                float moves = moving_point_map.Load(int4(corner + int2(x, y), map, 0));
                nearest[x] = max(nearest[x], moves * NEAR / (NEAR + static_mesh[47].x * moves)); // see movingShadows
            }
        }
        float4 surface = expected + slope.x * (float4(-1.0, 0.0, 1.0, 2.0) - f.x) + slope.y * (float(y - 1) - f.y);
        sum += wy[y] * dot(wx, step(nearest, max(surface, expected * 0.5) * 1.01));
    }
    return sum / 36.0;
}

// The light of a window at this place in its beam (across and up the window, -1 to 1), 0 beside it. shape is a
// LightBeamShape.
float3 WindowLight(float2 at, uint shape) {
    const float SOFT = 0.08;
    float2 size = abs(at);
    float edge = shape == 0 ? max(size.x, size.y) : length(at);
    if (shape == 2) {
        // The arch begins at a third of the height above the middle.
        edge = max(size.y, size.x / max(sqrt(saturate((1.0 - at.y) / 0.67)), 0.1));
    }
    float3 light = 1.0 - smoothstep(1.0 - SOFT, 1.0 + SOFT, edge);
    [branch] if (shape == 3) {
        // Green, white and blue petals, narrower ones inside, and clear glass in the middle, as on the floor below it
        float turn = frac(atan2(at.y, at.x) / 6.2831853) * 12.0;
        float petal = edge < 0.6 ? turn * 2.0 : turn;
        float3 colors[3] = { float3(0.55, 1.2, 0.89), float3(1.2, 1.25, 1.22), float3(0.68, 0.96, 1.3) };
        float3 color = colors[uint(petal) % 3];
        light *= edge < 0.3 ? float3(1.35, 1.45, 1.5) : color;
    }
    return light;
}

// The brightness of a surface with these lights, if it has the brightness shade without them: 1 shows a texture as it is,
// 2 is about the most. What is painted black stays black: it hides the end of a passage. without_shadows is the same for a spot
// where nothing stands in the way of these lights.
float3 WithPointLights(float3 world, float3 normal, float3 along_x, float3 along_y, float3 shade,
                       out float3 without_shadows) {
    // Both sides of a surface can be seen. The light has to be on the camera's side.
    float3 to_eye = point_lights[64].xyz - world;
    float3 flat_normal = cross(along_x, along_y);
    flat_normal *= dot(flat_normal, to_eye) < 0.0 ? -1.0 : 1.0;
    bool lit = dot(normal, normal) >= 0.01; // by the game. Otherwise its colours are light that is painted on
    bool moves = static_mesh[47].x > 0.0;
    normal = lit ? normalize(normal) : normalize(flat_normal);
    normal *= dot(normal, flat_normal) < 0.0 ? -1.0 : 1.0;
    flat_normal = normalize(flat_normal);

    float3 sum = float3(0.0, 0.0, 0.0);
    float3 shadowed = float3(0.0, 0.0, 0.0);
    float unblocked = 1.0; // how much of the painted light of windows is left where something stands in it
    uint which = uint(static_mesh[46].z) | uint(static_mesh[46].w) << 16;
    [loop] for (uint i = 0; which != 0; i++) {
        uint number = uint(point_lights[32 + i].w) & 15;
        uint beam = uint(point_lights[32 + i].w) >> 4;
        [branch] if ((which & 1) != 0 && beam != 0) {
            float4 row = float4(world, 1.0);
            uint first = 69 + (beam - 1) * 4;
            float way = dot(row, point_lights[first + 2]);
            float3 light = WindowLight(float2(dot(row, point_lights[first]), dot(row, point_lights[first + 1])),
                                       uint(point_lights[first + 3].w));
            light *= way > 0.0 && way < point_lights[i].w ? 1.0 : 0.0;
            [branch] if (max(light.r, max(light.g, light.b)) > 0.002) {
                float direct = moves ? saturate((0.2 - dot(normal, point_lights[first + 3].xyz)) / 1.2) : 1.0;
                float blocked = 0.0;
                [branch] if (number != 0 && direct > 0.0) {
                    blocked = 1.0 - PointVisibility(number - 1, world - point_lights[i].xyz, flat_normal, !moves);
                    blocked *= 0.85 * point_lights[64 + number].x;
                }
                if (moves) {
                    light *= point_lights[32 + i].rgb * direct;
                    sum += light;
                    shadowed += light * blocked;
                } else {
                    unblocked *= 1.0 - blocked * saturate(max(light.r, max(light.g, light.b)));
                }
            }
        }
        [branch] if ((which & 1) != 0 && beam == 0) {
            float3 to_light = point_lights[i].xyz - world;
            float d2 = dot(to_light, to_light);
            float x2 = d2 / (point_lights[i].w * point_lights[i].w);
            [branch] if (x2 < 1.0) {
                float edge = 1.0 - x2 * x2;
                // A flame is no point, and its light comes back from all the surfaces around: so it also reaches what
                // it only grazes, such as the floor, and a little of it gets everywhere.
                float towards = dot(normal, to_light) / sqrt(max(d2, 1.0) + static_mesh[47].y * static_mesh[47].y);
                float direct = 0.9 * saturate((towards + 0.5) / 1.5);
                float3 light = point_lights[32 + i].rgb * (edge * edge / (1.0 + 7.0 * x2));
                [branch] if (number != 0) {
                    float soft = moves ? 0.3 : 0.05; // characters are round
                    float visible = smoothstep(-soft, soft, towards);
                    [branch] if (visible > 0.0) {
                        visible *= PointVisibility(number - 1, -to_light, flat_normal, false);
                    }
                    // Some light comes back from the walls into the shadow.
                    shadowed += light * (direct * 0.8 * point_lights[64 + number].x * (1.0 - visible));
                }
                sum += light * (0.1 + direct);
            }
        }
        which >>= 1;
    }
    // A character in the dark is no passage.
    float painted = moves && lit ? 1.0 : smoothstep(0.0, 0.04, max(shade.r, max(shade.g, shade.b)));
    // The same for all three colours, or white light on blue snow would come out yellow where the moon doesn't shine
    float room = max(2.0 - static_mesh[47].z - dot(shade, 1.0 / 3.0), 0.0);
    without_shadows = shade + room * (1.0 - exp(-0.5 * painted * sum));
    return (shade + room * (1.0 - exp(-0.5 * painted * (sum - shadowed)))) * unblocked;
}
@end

float random(in float3 value) {
    float random = dot(value, float3(12.9898, 78.233, 37.719));
    return frac(sin(random) * 143758.5453);
}

// 3 point texture filtering
// Original author: ArthurCarvalho
// Based on GLSL implementation by twinaphex, mupen64plus-libretro project.

@if(o_three_point_filtering && (o_textures[0] || o_textures[1]))
cbuffer PerDrawCB : register(b1) {
    struct {
        uint width;
        uint height;
        bool linear_filtering;
    } textures[2];
}

#define TEX_OFFSET(tex, tSampler, texCoord, off, texSize) tex.Sample(tSampler, texCoord - off / texSize)

float4 tex2D3PointFilter(in Texture2D tex, in SamplerState tSampler, in float2 texCoord, in float2 texSize) {
    float2 offset = frac(texCoord * texSize - float2(0.5, 0.5));
    offset -= step(1.0, offset.x + offset.y);
    float4 c0 = TEX_OFFSET(tex, tSampler, texCoord, offset, texSize);
    float4 c1 = TEX_OFFSET(tex, tSampler, texCoord, float2(offset.x - sign(offset.x), offset.y), texSize);
    float4 c2 = TEX_OFFSET(tex, tSampler, texCoord, float2(offset.x, offset.y - sign(offset.y)), texSize);
    return c0 + abs(offset.x)*(c1-c0) + abs(offset.y)*(c2-c0);
}
@end

@if(o_water)
// Water without the pattern of a texture that repeats: every pixel mixes up to three pieces of the same texture, which
// were cut out at random places. The pieces lie on a grid of triangles, about half as large as the texture, and move
// with it.
cbuffer WaterTexturesCB : register(b7) {
    int4 water_moved[2]; // see WaterTextures; [0].w = whether there are waves
    float4 water_to_world[4]; // see IceMirrorDraw
    float4 water_view;  // left and top of the view in the picture, 1 / width and 1 / height, in pixels
    float4 water_waves; // 1 / size of the map of the waves, and its middle, x and z
}
Texture2D<float4> water_slopes : register(t10); // see PSSlopes in waves.shader.hlsl
SamplerState water_repeats : register(s10);

// How far waves shift what is painted on the water or shows through it, in units of the world. along_x and along_y:
// how the place on the water changes from pixel to pixel.
float2 WaveShift(float4 pixel, out float2 along_x, out float2 along_y) {
    float4 at = float4((pixel.xy - water_view.xy) * water_view.zw * float2(2.0, -2.0) + float2(-1.0, 1.0), pixel.z, 1.0);
    float2 world = float2(dot(at, water_to_world[0]), dot(at, water_to_world[2])) / dot(at, water_to_world[3]);
    along_x = ddx(world);
    along_y = ddy(world);
    float2 away = abs(world - water_waves.yz) * water_waves.x * 2.0;
    float2 slope = water_slopes.SampleGrad(water_repeats, world * water_waves.x, along_x * water_waves.x,
                                           along_y * water_waves.x).xy;
    return max(away.x, away.y) < 0.97 ? slope * 16.0 : 0.0;
}

// The same shift for texture coordinates that change like this from pixel to pixel
float2 OnTexture(float2 shift, float2 along_x, float2 along_y, float2 at_x, float2 at_y) {
    float area = along_x.x * along_y.y - along_y.x * along_x.y;
    float2 pixels = float2(shift.x * along_y.y - shift.y * along_y.x, shift.y * along_x.x - shift.x * along_x.y);
    return abs(area) < 0.000001 ? 0.0 : (at_x * pixels.x + at_y * pixels.y) / area;
}

float2 RandomPlace(int2 number) {
    uint2 a = asuint(number) * uint2(1597334677u, 3812015801u);
    uint b = (a.x ^ a.y) * 1597334677u;
    b ^= b >> 15;
    b *= 2246822519u;
    b ^= b >> 13;
    return float2(b & 0xFFFF, b >> 16) / 65536.0;
}

float4 VariedTexture(Texture2D tex, SamplerState repeats, float2 at, int2 moved, float2 shift, float2 world_x,
                     float2 world_y) {
    float2 along_x = ddx(at);
    float2 along_y = ddy(at);
    at += OnTexture(shift, world_x, world_y, along_x, along_y);
    // The way back by whole repeats doesn't change the texture, but the grid would jump. As a whole number it stays exact.
    float2 grid = float2(at.x, at.x + at.y);
    float2 corner = floor(grid);
    float2 in_cell = grid - corner;
    int2 first = int2(corner) + int2(moved.x, moved.x + moved.y);
    bool right = in_cell.x > in_cell.y;
    float large = max(in_cell.x, in_cell.y);
    float small = min(in_cell.x, in_cell.y);
    float3 weights = float3(1.0 - large, large - small, small);
    weights *= weights;
    weights *= weights; // narrow seams: a mixture has less contrast
    weights /= weights.x + weights.y + weights.z;
    float4 a = tex.SampleGrad(repeats, at + RandomPlace(first), along_x, along_y);
    float4 b = tex.SampleGrad(repeats, at + RandomPlace(first + (right ? int2(1, 0) : int2(0, 1))), along_x, along_y);
    float4 c = tex.SampleGrad(repeats, at + RandomPlace(first + 1), along_x, along_y);
    // Gives the seams the contrast of the texture again
    float4 mean = tex.SampleLevel(repeats, at, 16.0);
    float4 mixed = (a - mean) * weights.x + (b - mean) * weights.y + (c - mean) * weights.z;
    return saturate(mean + mixed / sqrt(dot(weights, weights)));
}
@end

@if(o_prim_depth)
cbuffer PerPrimDepthCB : register(b2) {
    float prim_depth;
    float3 _pad; // pad to 16-byte cbuffer alignment
}
@end

PSInput VSMain(
    float4 position : POSITION
@for(i in 0..2)
    @if(o_textures[i])
        , float2 uv@{i} : TEXCOORD@{i}
    @end
    @for(j in 0..2)
        @if(o_clamp[i][j])
            @if(j == 0)
                , float texClampS@{i} : TEXCLAMPS@{i}
            @else
                , float texClampT@{i} : TEXCLAMPT@{i}
            @end
        @end
    @end
@end
@if(o_fog)
    , float4 fog : FOG
@end
@if(o_grayscale)
    , float4 grayscale : GRAYSCALE
@end
@for(i in 0..o_inputs)
    @if(o_alpha)
        , float4 input@{i + 1} : INPUT@{i}
    @else
        , float3 input@{i + 1} : INPUT@{i}
    @end
@end
@if(o_sun_shadows || o_point_lights)
    , float3 world : WORLDPOS
    , float3 sun : SUNLIGHT
@end
@if(o_point_lights)
    , float3 shade : SHADE
    , float3 lamps : LAMPS // what the game's own point lights add to it
    , float3 facing : FACING
@end
) {
    PSInput result;
    result.position = position;
    @for(i in 0..2)
        @if(o_textures[i])
            result.uv@{i} = uv@{i};
            @for(j in 0..2)
                @if(o_clamp[i][j])
                    @if(j == 0)
                        result.texClampS@{i} = texClampS@{i};
                    @else
                        result.texClampT@{i} = texClampT@{i};
                    @end
                @end
            @end
        @end
    @end

    @if(o_fog)
        result.fog = fog;
    @end

    @if(o_grayscale)
        result.grayscale = grayscale;
    @end

    @for(i in 0..o_inputs)
        @if(o_alpha)
            result.input@{i + 1} = input@{i + 1};
        @else
            result.input@{i + 1} = float4(input@{i + 1}, 1.0);
        @end
        @if(o_point_lights)
            result.input@{i + 1}.rgb -= static_mesh[@{19 + i}].rgb * lamps;
        @end
    @end
    @if(o_sun_shadows || o_point_lights)
        result.world = world;
    @end
    @if(o_sun_shadows)
        result.sun = sun;
    @end
    @if(o_point_lights)
        result.shade = shade;
        result.facing = facing;
    @end

    return result;
}

struct StaticVSOutput {
    PSInput v;
    float far_clip : SV_ClipDistance0;
};

StaticVSOutput VSStatic(float3 aPos : POSITION, float2 aUv : TEXCOORD0, float4 aColor : COLOR0, float4 aNormal : NORMAL) {
    StaticVSOutput result;
    float4 pos = float4(aPos, 1.0);
    float4 clip = float4(dot(pos, static_mesh[0]), dot(pos, static_mesh[1]), dot(pos, static_mesh[2]),
                         dot(pos, static_mesh[3]));
    result.v.position = clip;
    // Depth is clamped rather than clipped, so what lies behind the far plane is left out here.
    result.far_clip = clip.w - clip.z;

    @if(o_sun_shadows || o_point_lights)
        result.v.world = float3(dot(pos, static_mesh[43]), dot(pos, static_mesh[44]), dot(pos, static_mesh[45]));
    @end
    @if(o_sun_shadows) result.v.sun = float3(0.0, 0.0, 0.0);

    float4 shade = aColor;
    float3 surface = aNormal.xyz;
    if (static_mesh[26].w > 0.5) {
        // The colour bytes are a normal, as signed bytes. Every light is rounded down like GfxSpVertex does.
        float3 normal = floor(aColor.rgb * 255.0 + 0.5);
        normal -= 256.0 * step(128.0, normal);
        surface = normal / 127.0;
        shade.rgb = static_mesh[26].rgb;
        for (int l = 0; l < int(static_mesh[26].w) - 1; l++) {
            shade.rgb = floor(shade.rgb + max(dot(normal, static_mesh[27 + l].xyz), 0.0) * static_mesh[35 + l].rgb);
        }
        @if(o_sun_shadows)
            int s = int(static_mesh[46].x);
            float3 without = shade.rgb - max(dot(normal, static_mesh[27 + s].xyz), 0.0) * static_mesh[35 + s].rgb;
            result.v.sun = (min(shade.rgb, 255.0) - clamp(without, 0.0, 255.0)) / 255.0 * static_mesh[46].y;
        @end
        shade.rgb = min(shade.rgb, 255.0) / 255.0;
    } else {
        // The brightness of the scene, then more light for dark colours, but not for black, see AdjustPaintedLight
        float painted = max(shade.r, max(shade.g, shade.b));
        float level = exp2(static_mesh[26].y * (1.0 - painted * painted));
        shade.rgb = min(shade.rgb * level, 1.0);
        float largest = min(painted * level, 1.0);
        shade.rgb += static_mesh[26].x * (1.0 - shade.rgb) * (0.5 + 0.5 * shade.rgb / max(largest, 0.001)) *
                     smoothstep(0.0, 0.04, painted);
    }
    @if(o_point_lights)
        result.v.shade = shade.rgb;
        result.v.facing = float3(dot(surface, static_mesh[43].xyz), dot(surface, static_mesh[44].xyz),
                                 dot(surface, static_mesh[45].xyz));
    @end
    if (static_mesh[5].z > 0.5) {
        float w = abs(clip.w) < 0.001 ? 0.001 : clip.w;
        float winv = w < 0.0 ? 32767.0 : 1.0 / w;
        shade.a = floor(clamp(dot(pos, static_mesh[4]) * winv * static_mesh[5].x + static_mesh[5].y, 0.0, 255.0)) / 255.0;
    }

    @for(i in 0..2)
        @if(o_textures[i])
            result.v.uv@{i} = aUv * static_mesh[@{8 + i}].xy + static_mesh[@{8 + i}].zw;
            @if(o_clamp[i][0]) result.v.texClampS@{i} = static_mesh[@{10 + i}].x;
            @if(o_clamp[i][1]) result.v.texClampT@{i} = static_mesh[@{10 + i}].y;
        @end
    @end
    @if(o_fog) result.v.fog = float4(static_mesh[6].rgb, static_mesh[5].w > 0.5 ? shade.a : static_mesh[6].a);
    @if(o_grayscale) result.v.grayscale = static_mesh[7];
    @for(i in 0..o_inputs)
        @if(o_alpha)
            result.v.input@{i + 1} = static_mesh[@{12 + i}] + static_mesh[@{19 + i}] * shade;
        @else
            result.v.input@{i + 1} = static_mesh[@{12 + i}].rgb + static_mesh[@{19 + i}].rgb * shade.rgb;
        @end
    @end
    return result;
}

@if(o_root_signature)
    [RootSignature(RS)]
@end

@if(srgb_mode)
    float4 fromLinear(float4 linearRGB){
        bool3 cutoff = linearRGB.rgb < float3(0.0031308, 0.0031308, 0.0031308);
        float3 higher = 1.055 * pow(linearRGB.rgb, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - float3(0.055, 0.055, 0.055);
        float3 lower = linearRGB.rgb * float3(12.92, 12.92, 12.92);
        return float4(lerp(higher, lower, cutoff), linearRGB.a);
    }
@end

#define MOD(x, y) ((x) - (y) * floor((x)/(y)))
#define WRAP(x, low, high) MOD((x)-(low), (high)-(low)) + (low)

struct PSOutput {
    float4 color : SV_TARGET;
    @if(o_prim_depth)
    float depth : SV_Depth;
    @end
};

PSOutput PSMain(PSInput input, float4 screenSpace : SV_Position) {
    @if(o_sun_shadows || o_point_lights)
        float3 along_x = ddx(input.world);
        float3 along_y = ddy(input.world);
        float3 change = float3(0.0, 0.0, 0.0); // of the vertex colour
        @if(o_sun_shadows)
            [branch] if (max(input.sun.r, max(input.sun.g, input.sun.b)) > 0.002) { // else it faces away from the light
                change -= input.sun * (1.0 - SunVisibility(input.world, along_x, along_y));
            }
        @end
        @if(o_point_lights)
            float3 without_shadows;
            float3 bright = WithPointLights(input.world, input.facing, along_x, along_y, saturate(input.shade),
                                            without_shadows);
            bright = max(bright + change, 0.0); // the shadow of the sun takes away as much as without these lights
            without_shadows /= max(bright, 0.001);
            change = min(bright, 1.0) - input.shade;
            bright = max(bright, 1.0); // The combiner can't take more than 1, so this part comes after it.
        @end
        @for(i in 0..o_inputs)
            input.input@{i + 1}.rgb += static_mesh[@{19 + i}].rgb * change;
        @end
    @end
    @if(o_water)
        float2 wave_shift = 0.0, wave_x = 0.0, wave_y = 0.0;
        [branch] if (water_moved[0].w != 0) {
            wave_shift = WaveShift(screenSpace, wave_x, wave_y);
        }
    @end
    @for(i in 0..2)
        @if(o_textures[i])
            float2 tc@{i} = input.uv@{i};
            @{s = o_clamp[i][0]}
            @{t = o_clamp[i][1]}
            @if(s || t)
                int2 texSize@{i};
                g_texture@{i}.GetDimensions(texSize@{i}.x, texSize@{i}.y);
                @if(s && t)
                    tc@{i} = clamp(tc@{i}, 0.5 / texSize@{i}, float2(input.texClampS@{i}, input.texClampT@{i}));
                @elseif(s)
                    tc@{i} = float2(clamp(tc@{i}.x, 0.5 / texSize@{i}.x, input.texClampS@{i}), tc@{i}.y);
                @else
                    tc@{i} = float2(tc@{i}.x, clamp(tc@{i}.y, 0.5 / texSize@{i}.y, input.texClampT@{i}));
                @end
            @end

            @if(o_water && !s && !t && !o_masks[i])
                float4 texVal@{i} = VariedTexture(g_texture@{i}, g_sampler@{i}, tc@{i}, water_moved[@{i}].xy, wave_shift, wave_x, wave_y);
            @elseif(o_three_point_filtering)
                float4 texVal@{i};
                if (textures[@{i}].linear_filtering) {
                    @if(o_masks[i])
                        texVal@{i} = tex2D3PointFilter(g_texture@{i}, g_sampler@{i}, tc@{i}, float2(textures[@{i}].width, textures[@{i}].height));
                        float2 maskSize@{i};
                        g_textureMask@{i}.GetDimensions(maskSize@{i}.x, maskSize@{i}.y);
                        float4 maskVal@{i} = tex2D3PointFilter(g_textureMask@{i}, g_sampler@{i}, tc@{i}, maskSize@{i});
                        @if(o_blend[i])
                            float4 blendVal@{i} = tex2D3PointFilter(g_textureBlend@{i}, g_sampler@{i}, tc@{i}, float2(textures[@{i}].width, textures[@{i}].height));
                        @else
                            float4 blendVal@{i} = float4(0, 0, 0, 0);
                        @end

                        texVal@{i} = lerp(texVal@{i}, blendVal@{i}, maskVal@{i}.a);
                    @else
                        texVal@{i} = tex2D3PointFilter(g_texture@{i}, g_sampler@{i}, tc@{i}, float2(textures[@{i}].width, textures[@{i}].height));
                    @end
                } else {
                    texVal@{i} = g_texture@{i}.Sample(g_sampler@{i}, tc@{i});
                    @if(o_masks[i])
                        @if(o_blend[i])
                            float4 blendVal@{i} = g_textureBlend@{i}.Sample(g_sampler@{i}, tc@{i});
                        @else
                            float4 blendVal@{i} = float4(0, 0, 0, 0);
                        @end
                        texVal@{i} = lerp(texVal@{i}, blendVal@{i}, g_textureMask@{i}.Sample(g_sampler@{i}, tc@{i}).a);
                    @end
                }
            @else
                float4 texVal@{i} = g_texture@{i}.Sample(g_sampler@{i}, tc@{i});
                @if(o_masks[i])
                    @if(o_blend[i])
                        float4 blendVal@{i} = g_textureBlend@{i}.Sample(g_sampler@{i}, tc@{i});
                    @else
                        float4 blendVal@{i} = float4(0, 0, 0, 0);
                    @end
                    texVal@{i} = lerp(texVal@{i}, blendVal@{i}, g_textureMask@{i}.Sample(g_sampler@{i}, tc@{i}).a);
                @end
            @end
        @end
    @end

    @if(o_alpha) 
        float4 texel;
    @else
        float3 texel;
    @end

    @if(o_2cyc)
        @{f_range = 2}
    @else
        @{f_range = 1}
    @end

    @for(c in 0..f_range)
        @if(c == 1)
            @if(o_alpha)
                @if(o_c[c][1][2] == SHADER_COMBINED)
                    texel.a = WRAP(texel.a, -1.01, 1.01);
                @else
                    texel.a = WRAP(texel.a, -0.51, 1.51);
                @end
            @end

            @if(o_c[c][0][2] == SHADER_COMBINED)
                texel.rgb = WRAP(texel.rgb, -1.01, 1.01);
            @else
                texel.rgb = WRAP(texel.rgb, -0.51, 1.51);
            @end
        @end

        @if(!o_color_alpha_same[c] && o_alpha)
            texel = float4(@{
            append_formula(o_c[c], o_do_single[c][0],
                           o_do_multiply[c][0], o_do_mix[c][0], false, false, true, c == 0)
            }, @{append_formula(o_c[c], o_do_single[c][1],
                           o_do_multiply[c][1], o_do_mix[c][1], true, true, true, c == 0)
            });
        @else
            texel = @{append_formula(o_c[c], o_do_single[c][0],
                           o_do_multiply[c][0], o_do_mix[c][0], o_alpha, false,
                           o_alpha, c == 0)};
        @end
    @end

    @if(o_texture_edge && o_alpha)
        if (texel.a > 0.19) texel.a = 1.0; else discard;
    @end

    texel = WRAP(texel, -0.51, 1.51);
    texel = clamp(texel, 0.0, 1.0);
    // TODO discard if alpha is 0?

    @if(o_point_lights)
        float3 lit = texel.rgb;
        @for(i in 0..o_inputs)
            texel.rgb *= lerp(float3(1.0, 1.0, 1.0), bright, static_mesh[@{19 + i}].rgb);
            lit *= lerp(float3(1.0, 1.0, 1.0), bright * without_shadows, static_mesh[@{19 + i}].rgb);
        @end
        // The brightest spots keep their hue. A spot in the shadow gets just as much darker as it would be outside, or
        // the shadow would be the brighter one of the two.
        texel.rgb /= max(1.0, max(lit.r, max(lit.g, lit.b)));
    @end
    @if(o_fog)
        @if(o_alpha)
            texel = float4(lerp(texel.rgb, input.fog.rgb, input.fog.a), texel.a);
        @else
            texel = lerp(texel, input.fog.rgb, input.fog.a);
        @end
    @end

    @if(o_grayscale)
        float intensity = (texel.r + texel.g + texel.b) / 3.0;
        float3 new_texel = input.grayscale.rgb * intensity;
        texel.rgb = lerp(texel.rgb, new_texel, input.grayscale.a);
    @end

    @if(o_alpha && o_noise)
        float2 coords = screenSpace.xy * noise_scale;
        texel.a *= round(saturate(random(float3(floor(coords), noise_frame)) + texel.a - 0.5));
    @end

    @if(o_alpha)
        @if(o_alpha_threshold)
            if (texel.a < 8.0 / 256.0) discard;
        @end
        @if(o_invisible)
            texel.a = 0.0;
        @end
    @end

    PSOutput output;
    @if(o_alpha)
        @if(srgb_mode)
            output.color = fromLinear(texel);
        @else
            output.color = texel;
        @end
    @else
        @if(srgb_mode)
            output.color = fromLinear(float4(texel, 1.0));
        @else
            output.color = float4(texel, 1.0);
        @end
    @end
    @if(o_prim_depth)
        output.depth = prim_depth;
    @end
    return output;
}
