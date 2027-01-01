// What the game tells the renderer about grass, and which squares of it can be seen. See fast/grass.h

#include "fast/grass.h"

#include <algorithm>
#include <cmath>

namespace Fast {

GrassState gGrass;

namespace {
constexpr size_t MAX_CUTS = 200;
constexpr double LATE = 1.0;  // Seconds. Where no grass is drawn nobody takes the strokes.
constexpr double AHEAD = 1.0; // Seconds. What is further ahead belongs to a place that Link has left.

struct Plane {
    float x, y, z, w;
};

// The sides of what the camera sees. What is inside is above 0.
void FindPlanes(const GrassView& view, Plane (&planes)[5]) {
    const float(&m)[4][4] = view.toPicture;
    const auto plane = [&m](int row, float sign) {
        const Plane p = { m[3][0] + sign * m[row][0], m[3][1] + sign * m[row][1], m[3][2] + sign * m[row][2],
                          m[3][3] + sign * m[row][3] };
        const float length = std::max(std::hypot(p.x, p.y, p.z), 1e-9f);
        return Plane{ p.x / length, p.y / length, p.z / length, p.w / length };
    };
    planes[0] = plane(0, 1.0f);
    planes[1] = plane(0, -1.0f);
    planes[2] = plane(1, 1.0f);
    planes[3] = plane(1, -1.0f);
    const float length = std::max(std::hypot(m[2][0], m[2][1], m[2][2]), 1e-9f);
    planes[4] = { m[2][0] / length, m[2][1] / length, m[2][2] / length, m[2][3] / length };
}

struct Finder {
    const GrassView& view;
    const GrassCells& cells;
    std::vector<GrassSquare> (&squares)[GRASS_LEVELS];
    Plane planes[5];

    bool IsSeen(float x, float z, float width) const {
        const float around = view.height * 1.5f; // Blades lean over the edge.
        float lowest, highest;
        if (!cells.Find(x - around, z - around, x + width + around, z + width + around, lowest, highest)) {
            return false;
        }
        const float half = width / 2.0f + around, high = (highest - lowest + view.height) / 2.0f + 1.0f;
        const float middle[3] = { x + width / 2.0f, lowest - 1.0f + high, z + width / 2.0f };
        return std::none_of(std::begin(planes), std::end(planes), [&](const Plane& p) {
            return p.x * middle[0] + p.y * middle[1] + p.z * middle[2] + p.w <
                   -(std::fabs(p.x) + std::fabs(p.z)) * half - std::fabs(p.y) * high;
        });
    }

    // From the eye to the square, seen from above
    float Away(float x, float z, float width) const {
        return std::hypot(std::max({ x - view.eye[0], 0.0f, view.eye[0] - x - width }),
                          std::max({ z - view.eye[2], 0.0f, view.eye[2] - z - width }));
    }

    void Add(float x, float z, float width, int level) {
        const float away = Away(x, z, width);
        if (away > view.reach[GRASS_LEVELS - 1] || !IsSeen(x, z, width)) {
            return;
        }
        if (level == 0 || away >= view.reach[level - 1]) {
            squares[level].push_back(
                { std::round(x / view.space), std::round(z / view.space), (float)(1 << level), (float)level });
            return;
        }
        const float half = width / 2.0f;
        const int first_x = view.eye[0] > x + half ? 1 : 0, first_z = view.eye[2] > z + half ? 1 : 0;
        for (int i = 0; i < 4; i++) { // the nearest first: it hides what is behind it
            Add(x + (float)((i & 1) ^ first_x) * half, z + (float)((i >> 1) ^ first_z) * half, half, level - 1);
        }
    }
};

// Calls see(column, row, height) for the points of a grid that lie on a triangle, seen from above.
struct Grid {
    float first[2], step;
    int count[2];

    template <class T> void Visit(const GrassFloor& f, T see) const {
        const float(&c)[3][3] = f.corner;
        const float ax = c[1][0] - c[0][0], ay = c[1][1] - c[0][1], az = c[1][2] - c[0][2];
        const float bx = c[2][0] - c[0][0], by = c[2][1] - c[0][1], bz = c[2][2] - c[0][2];
        const float ny = az * bx - ax * bz;
        if (std::fabs(ny) < 1e-3f) {
            return;
        }
        const float dx = -(ay * bz - az * by) / ny, dz = -(ax * by - ay * bx) / ny;
        const auto [least, most] = std::minmax({ c[0][2], c[1][2], c[2][2] });
        const int to_row = std::min((int)std::floor((most - first[1]) / step), count[1] - 1);
        for (int row = std::max((int)std::ceil((least - first[1]) / step), 0); row <= to_row; row++) {
            const float z = first[1] + (float)row * step;
            float left = 1e9f, right = -1e9f;
            for (int i = 0; i < 3; i++) {
                const float(&p)[3] = c[i], (&q)[3] = c[(i + 1) % 3];
                if (p[2] != q[2] && std::min(p[2], q[2]) <= z && std::max(p[2], q[2]) >= z) {
                    const float x = p[0] + (q[0] - p[0]) * (z - p[2]) / (q[2] - p[2]);
                    left = std::min(left, x);
                    right = std::max(right, x);
                }
            }
            if (left > right) {
                continue;
            }
            const int to = std::min((int)std::floor((right - first[0]) / step), count[0] - 1);
            for (int column = std::max((int)std::ceil((left - first[0]) / step), 0); column <= to; column++) {
                const float x = first[0] + (float)column * step;
                see(column, row, c[0][1] + dx * (x - c[0][0]) + dz * (z - c[0][2]), std::fabs(dx) + std::fabs(dz));
            }
        }
    }
};
} // namespace

void GrassCells::Clear() {
    mCells.clear();
    mCount[0] = mCount[1] = 0;
}

void GrassCells::Build(const std::vector<GrassFloor>& floor) {
    Clear();
    float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
    for (const GrassFloor& f : floor) {
        for (int i = 0; i < 3 && f.kind == GRASS_FLOOR_GROWS; i++) {
            for (int axis = 0; axis < 2; axis++) {
                lo[axis] = std::min(lo[axis], f.corner[i][axis * 2]);
                hi[axis] = std::max(hi[axis], f.corner[i][axis * 2]);
            }
        }
    }
    if (lo[0] > hi[0]) {
        return;
    }
    for (int axis = 0; axis < 2; axis++) {
        mFirst[axis] = (int)std::floor(lo[axis] / SIZE);
        mCount[axis] = (int)std::floor(hi[axis] / SIZE) - mFirst[axis] + 1;
    }
    mCells.assign((size_t)mCount[0] * mCount[1], { 1e9f, -1e9f });
    for (const GrassFloor& f : floor) {
        if (f.kind != GRASS_FLOOR_GROWS) {
            continue;
        }
        const auto [y0, y1] = std::minmax({ f.corner[0][1], f.corner[1][1], f.corner[2][1] });
        int from[2], to[2];
        for (int axis = 0; axis < 2; axis++) {
            const auto [least, most] =
                std::minmax({ f.corner[0][axis * 2], f.corner[1][axis * 2], f.corner[2][axis * 2] });
            from[axis] = (int)std::floor(least / SIZE) - mFirst[axis];
            to[axis] = (int)std::floor(most / SIZE) - mFirst[axis];
        }
        // The plane of the triangle, for how high it is in each square. A steep one is taken as a whole.
        const float ax = f.corner[1][0] - f.corner[0][0], ay = f.corner[1][1] - f.corner[0][1],
                    az = f.corner[1][2] - f.corner[0][2];
        const float bx = f.corner[2][0] - f.corner[0][0], by = f.corner[2][1] - f.corner[0][1],
                    bz = f.corner[2][2] - f.corner[0][2];
        const float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        const bool flat = std::fabs(ny) > 1e-3f;
        for (int z = from[1]; z <= to[1]; z++) {
            for (int x = from[0]; x <= to[0]; x++) {
                const float left = (float)(x + mFirst[0]) * SIZE, top = (float)(z + mFirst[1]) * SIZE;
                float lowest = y0, highest = y1;
                if (flat) {
                    const float dx = -nx / ny, dz = -nz / ny;
                    const float middle = f.corner[0][1] + dx * (left + SIZE / 2.0f - f.corner[0][0]) +
                                         dz * (top + SIZE / 2.0f - f.corner[0][2]);
                    const float range = (std::fabs(dx) + std::fabs(dz)) * SIZE / 2.0f;
                    lowest = std::clamp(middle - range, y0, y1);
                    highest = std::clamp(middle + range, y0, y1);
                }
                Cell& cell = mCells[(size_t)z * mCount[0] + x];
                cell.lowest = std::min(cell.lowest, lowest);
                cell.highest = std::max(cell.highest, highest);
            }
        }
    }
}

void GrassCells::BuildBelow(const std::vector<GrassFloor>& floor, const GrassCells& all) {
    Clear();
    if (all.mCells.empty()) {
        return;
    }
    constexpr size_t MOST = 4000000;
    int side = 8; // points along a cell
    while (side > 1 && all.mCells.size() * side * side > MOST) {
        side /= 2;
    }
    Grid grid = {};
    grid.step = SIZE / (float)side;
    for (int axis = 0; axis < 2; axis++) {
        grid.first[axis] = (float)all.mFirst[axis] * SIZE + grid.step * 0.5f;
        grid.count[axis] = all.mCount[axis] * side;
    }
    std::vector<float> top((size_t)grid.count[0] * grid.count[1], -1e9f);
    for (const GrassFloor& f : floor) {
        if (f.kind == GRASS_FLOOR_GROWS) {
            grid.Visit(f, [&](int column, int row, float height, float) {
                float& highest = top[(size_t)row * grid.count[0] + column];
                highest = std::max(highest, height);
            });
        }
    }
    std::vector<Cell> cells(all.mCells.size(), { 1e9f, -1e9f });
    bool found = false;
    for (const GrassFloor& f : floor) {
        if (f.kind == GRASS_FLOOR_GROWS) {
            grid.Visit(f, [&](int column, int row, float height, float steep) {
                if (top[(size_t)row * grid.count[0] + column] - height > GRASS_BELOW) {
                    Cell& cell = cells[(size_t)(row / side) * all.mCount[0] + column / side];
                    cell.lowest = std::min(cell.lowest, height - steep * grid.step);
                    cell.highest = std::max(cell.highest, height + steep * grid.step);
                    found = true;
                }
            });
        }
    }
    if (found) {
        std::copy_n(all.mFirst, 2, mFirst);
        std::copy_n(all.mCount, 2, mCount);
        mCells = std::move(cells);
    }
}

bool GrassCells::Find(float x0, float z0, float x1, float z1, float& lowest, float& highest) const {
    const int from_x = std::max((int)std::floor(x0 / SIZE) - mFirst[0], 0);
    const int from_z = std::max((int)std::floor(z0 / SIZE) - mFirst[1], 0);
    const int to_x = std::min((int)std::floor(x1 / SIZE) - mFirst[0], mCount[0] - 1);
    const int to_z = std::min((int)std::floor(z1 / SIZE) - mFirst[1], mCount[1] - 1);
    lowest = 1e9f;
    highest = -1e9f;
    for (int z = from_z; z <= to_z; z++) {
        for (int x = from_x; x <= to_x; x++) {
            const Cell& cell = mCells[(size_t)z * mCount[0] + x];
            lowest = std::min(lowest, cell.lowest);
            highest = std::max(highest, cell.highest);
        }
    }
    return lowest <= highest;
}

void FindGrassSquares(const GrassView& view, const GrassCells& cells,
                      std::vector<GrassSquare> (&squares)[GRASS_LEVELS]) {
    for (std::vector<GrassSquare>& level : squares) {
        level.clear();
    }
    Finder finder = { view, cells, squares };
    FindPlanes(view, finder.planes);
    const float width = GRASS_SIDE * view.space * (float)(1 << (GRASS_LEVELS - 1));
    const int around = (int)std::ceil(view.reach[GRASS_LEVELS - 1] / width);
    const int x = (int)std::floor(view.eye[0] / width), z = (int)std::floor(view.eye[2] / width);
    struct Root {
        float x, z, away;
    };
    std::vector<Root> roots;
    roots.reserve((size_t)(around * 2 + 1) * (around * 2 + 1));
    for (int j = -around; j <= around; j++) {
        for (int i = -around; i <= around; i++) {
            const float left = (float)(x + i) * width, top = (float)(z + j) * width;
            roots.push_back({ left, top, finder.Away(left, top, width) });
        }
    }
    std::sort(roots.begin(), roots.end(), [](const Root& a, const Root& b) { return a.away < b.away; });
    for (const Root& root : roots) {
        finder.Add(root.x, root.z, width, GRASS_LEVELS - 1);
    }
}

} // namespace Fast

extern "C" void gfx_set_grass(const GrassLook* look, const GrassBody* bodies, size_t count) {
    Fast::GrassState& state = Fast::gGrass;
    state.on = look != nullptr;
    if (look == nullptr) {
        state.bodies.clear();
        state.cuts.clear();
        return;
    }
    state.look = *look;
    state.bodies.assign(bodies, bodies + std::min(count, (size_t)GRASS_BODIES));
    const double now = look->seconds;
    std::erase_if(state.cuts, [now](const GrassCut& cut) {
        return cut.seconds < now - Fast::LATE || cut.seconds > now + Fast::AHEAD;
    });
}

extern "C" void gfx_set_grass_floor(const GrassFloor* triangles, size_t count) {
    Fast::GrassState& state = Fast::gGrass;
    state.floor.clear();
    state.lowest = 1e9f;
    state.highest = -1e9f;
    for (size_t i = 0; i < count; i++) {
        for (int j = 0; j < 3 && triangles[i].kind == GRASS_FLOOR_GROWS; j++) {
            state.lowest = std::min(state.lowest, triangles[i].corner[j][1]);
            state.highest = std::max(state.highest, triangles[i].corner[j][1]);
        }
    }
    if (state.lowest <= state.highest) {
        state.floor.assign(triangles, triangles + count);
    }
    state.cells[0].Build(state.floor);
    state.cells[1].BuildBelow(state.floor, state.cells[0]);
    state.cuts.clear();
    state.floorVersion++;
}

extern "C" void gfx_cut_grass(const GrassCut* cut) {
    if (Fast::gGrass.Grows() && Fast::gGrass.cuts.size() < Fast::MAX_CUTS) {
        Fast::gGrass.cuts.push_back(*cut);
    }
}
