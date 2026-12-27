#pragma once

// The graph's root lattice and shell mask. The native view includes this code.
// build_graph_geometry.py compiles the same functions for the browser.
#ifndef NODUS_GEOMETRY_PUBLIC
#define NODUS_GEOMETRY_PUBLIC static inline
#define NODUS_GEOMETRY_LOCAL thread_local
#endif

enum { nodus_nucleus_cells = 1099, nodus_shell_longitudes = 180, nodus_shell_latitudes = 12 };

static inline int nodus_graph_floor(float x) {
    const int i = (int)x;
    return i - (x < (float)i);
}

static inline float nodus_graph_sqrt(float x) {
    if (x <= 0) return 0;
    float root = x > 1 ? x : 1;
    for (int i = 0; i < 12; ++i) root = (root + x / root) * .5f;
    return root;
}

NODUS_GEOMETRY_PUBLIC int nodus_graph_nucleus_count(void) {
    return nodus_nucleus_cells;
}

NODUS_GEOMETRY_PUBLIC float nodus_graph_nucleus_point(int index, int axis) {
    static NODUS_GEOMETRY_LOCAL signed char points[nodus_nucleus_cells][3];
    static NODUS_GEOMETRY_LOCAL int ready;
    if (!ready) {
        int i = 0;
        for (int d = 0; d <= 108; d += 2)
            for (int z = -6; z <= 6; ++z)
                for (int y = -6; y <= 6; ++y)
                    for (int x = -6; x <= 6; ++x)
                        if (x*x + y*y + z*z == d) {
                            points[i][0] = (signed char)x;
                            points[i][1] = (signed char)y;
                            points[i][2] = (signed char)z;
                            ++i;
                        }
        ready = 1;
    }
    return index >= 0 && index < nodus_nucleus_cells && axis >= 0 && axis < 3
        ? points[index][axis] * 1.414213562373095f : 0.f;
}

NODUS_GEOMETRY_PUBLIC float nodus_graph_nucleus_radius(int count, float ball_radius) {
    if (count < 1) return 0;
    const int last = (count < nodus_nucleus_cells ? count : nodus_nucleus_cells) - 1;
    const float x = nodus_graph_nucleus_point(last, 0);
    const float y = nodus_graph_nucleus_point(last, 1);
    const float z = nodus_graph_nucleus_point(last, 2);
    return .94f * ball_radius * .06f / (1 + .96f * nodus_graph_sqrt(x*x + y*y + z*z));
}

static inline int nodus_graph_shell_cell(float at, float start, float step, int count) {
    const int cell = nodus_graph_floor((at - start) / step);
    return cell < 0 ? 0 : cell >= count ? count - 1 : cell;
}

static inline void nodus_graph_shell_mark(unsigned char* mask, float x0, float x1, float y0, float y1, float band) {
    if (band <= 0) return;
    const int nx = nodus_shell_longitudes, ny = nodus_shell_latitudes;
    const float start = -1.5707963267948966f, dx = 6.283185307179586f / nx, dy = 2 * band / ny;
    const int cx = nodus_graph_shell_cell((x0 + x1) / 2, start, dx, nx);
    const int cy = nodus_graph_shell_cell((y0 + y1) / 2, -band, dy, ny);
    mask[cx * ny + cy] = 1;
    const int left = -nodus_graph_floor(.5f - (x0 - start) / dx);
    const int lower = -nodus_graph_floor(.5f - (y0 + band) / dy);
    for (int x = left < 0 ? 0 : left; x < nx && start + ((float)x + .5f) * dx < x1; ++x)
        for (int y = lower < 0 ? 0 : lower; y < ny && -band + ((float)y + .5f) * dy < y1; ++y)
            mask[x * ny + y] = 1;
}
