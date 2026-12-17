// VRENDER on the GPU: hand-off between the Nexus 3D driver and the frontend.
//
// In hardware mode the driver does not rasterise: it records what each frame
// draws, in order (triangles with the state they were drawn with, rectangle
// fills, the texture RAM and RGB layer words the CPU wrote in between),
// and the frontend replays that on the GPU (libretro/GlRenderer).
// The list is written by the emulation thread and taken by the frontend
// while the machine is parked at the frame gate.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

// One triangle corner. Everything but x and y is the same on the three
// corners: the triangle's set-up as draw_triangle computes it.
struct n3d_hw_vertex
{
	float x, y;          // screen position, pixels
	float g0[4];         // v0.x, v0.y, ds/dx, ds/dy
	float g1[4];         // dt/dx, dt/dy, u, v at v0
	float g2[4];         // u, v along s, then along t
	float c0[4];         // a r g b at v0
	float c1[4];         // along s
	float c2[4];         // along t
	uint32_t st[4];      // flags (1 textured, 2 keyed) | format << 4 | page << 8 | key << 16,
	                     // ox | oy << 16, width | height << 16 (words), CLUT row
};

struct n3d_hw_op
{
	enum : uint32_t { TRIS, FILL, TEX, RGB, TARGET };
	uint32_t type;
	uint32_t target;     // TRIS, FILL, TARGET (a state load): which of the 3D engine's two buffers
	uint32_t first;      // TRIS: first vertex; TEX: first 2 KB texture tile; RGB, TARGET: first row
	uint32_t count;      // TRIS: vertices; TEX: tiles; RGB, TARGET: rows of 640 words
	uint32_t data;       // TRIS: 0x400 | factors (0x30) when blending, else 0; FILL: RGB565;
	                     // TEX, RGB, TARGET: byte offset of the words in n3d_hw_list::data
	uint16_t x0, y0, x1, y1;   // FILL: the rectangle; TRIS: the bounding box (inclusive)
};

struct n3d_hw_list
{
	std::vector<n3d_hw_op> ops;
	std::vector<n3d_hw_vertex> verts;
	std::vector<uint16_t> cluts;   // 256 entries a row, rows referenced by the vertices
	std::vector<uint8_t> data;
	void clear() { ops.clear(); verts.clear(); cluts.clear(); data.clear(); }
};

struct n3d_hw_state
{
	bool enabled = false;                    // set by the frontend before the machine starts
	n3d_hw_list list;                        // being recorded
	int clut_row = -1;                       // row of list.cluts holding the current CLUT
	uint32_t display_base = 0x02000000;      // RGB layer: start address
	uint32_t color_key = 0;                  // bit 16 on, the RGB565 colour that lets the 3D target through
	uint32_t show_target = 0;                // 3D engine's buffer on show
	uint16_t const *texram = nullptr;        // 64 pages of 1024 x 1024 words
	uint16_t const *rgbram = nullptr;        // the RGB layer's two buffers, 960 rows of 640 words
	uint16_t *targets = nullptr;             // the 3D engine's two buffers: the GPU's copy goes there for a save state
	std::atomic<bool> full_upload { true };  // texture RAM and RGB layer changed wholesale (start, state load, reset)

	// Frontend side, machine parked: the frame's list, the recording restarts empty.
	void take(n3d_hw_list &out)
	{
		std::swap(out, list);
		list.clear();
		clut_row = -1;
	}
};

extern n3d_hw_state g_n3d_hw;
