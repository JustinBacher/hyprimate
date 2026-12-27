"""Generate the immutable meshes described by the Burn package manifest."""
from itertools import chain
from pathlib import Path
from struct import Struct, pack
import sys


def generate_meshes(out):
    out.mkdir(parents=True, exist_ok=True)
    grid = 96
    row = grid + 1
    corners = ((0, 0), (1, 0), (1, 1), (0, 0), (1, 1), (0, 1))
    flat_count = len(corners)
    debris_count = 9216

    # The flat quad precedes the grid and shares its interleaved vertex buffer.
    vertex = Struct('<14f')
    vertices = bytearray((flat_count + row * row) * vertex.size)
    grid_uvs = ((x / grid, y / grid) for y in range(row) for x in range(row))
    for i, (u, v) in enumerate(chain(corners, grid_uvs)):
        vertex.pack_into(vertices, i * vertex.size, 0, 0, 0, u, v, u, v, 0, 0, 1, 0, 1, 1, 0)

    cell = Struct('<6I')
    grid_indices = bytearray(grid * grid * cell.size)
    for y in range(grid):
        for x in range(grid):
            a = flat_count + y * row + x
            b = a + 1
            c = b + row
            d = a + row
            cell.pack_into(grid_indices, (y * grid + x) * cell.size, a, b, c, a, c, d)

    (out / 'sheet-vertices.f32le').write_bytes(vertices)
    (out / 'sheet-flat.u32le').write_bytes(pack(f'<{flat_count}I', *range(flat_count)))
    (out / 'sheet-grid.u32le').write_bytes(grid_indices)
    (out / 'debris-indices.u32le').write_bytes(pack(f'<{debris_count}I', *range(debris_count)))


if __name__ == '__main__':
    generate_meshes(Path(sys.argv[1]))
