# Optional surface library

These textures are [CC0 assets by Poly Haven contributors](https://polyhaven.com/license).
The asset pages below are listed in array order. This pack contains only the
compressed maps, not previews, site content, or third-party renders.

- https://polyhaven.com/a/wood_peeling_paint_weathered
- https://polyhaven.com/a/damaged_plaster
- https://polyhaven.com/a/wood_floor_worn
- https://polyhaven.com/a/rough_wood
- https://polyhaven.com/a/rusty_metal_sheet
- https://polyhaven.com/a/brick_wall_005
- https://polyhaven.com/a/old_wood_floor
- https://polyhaven.com/a/worn_tile_floor
- https://polyhaven.com/a/rough_plaster_broken
- https://polyhaven.com/a/leaves_forest_ground
- https://polyhaven.com/a/leafy_grass
- https://polyhaven.com/a/gravelly_sand

## Rebuild

Use the 1K JPG downloads: Diffuse, Rough and Normal (DirectX), **not** OpenGL.
In a local folder, name them `<asset>-Diffuse.jpg`, `<asset>-Rough.jpg` and
`<asset>-nor_dx.jpg`. `sources.sha256` records the input hashes. From the
repository root, with Pillow 13.0.0:

```text
python khaos/assets/pack.py INPUT_FOLDER [OUTPUT_FILE]
```

By default this regenerates `finishes.bc` next to the script. It is a headerless
array: first 12 BC3 layers (sRGB albedo, linear roughness in alpha), then
12 BC5 layers (tangent normal X/Y). Each layer stores 9 mips from 1024 to 4
inclusive in descending order. No Python, downloads or decoding are needed at
runtime; pass the two planes to the renderer separately. Output SHA-256:
`cdcfac6bb93842ec515a1ee716663e7f3004368a09128b960a7b0a7ac8c37128`.

## Furniture and small objects

The procedural meshes need no downloaded textures. Use metres, +Y up, +Z forward
and yaw in radians. Each mesh appends to the supplied geometry. For example,
inside a function that uses `khaos`:

```blood
let g = khaos.Geometry {}
let k = khaos.Interior { base: math.Vec3.ZERO }
k.table(mut g,1.31,0.86)
k.offset(0.0,0.785,0.0,0.0).kettle(mut g)
```

`offset` moves the bottom-centre anchor in the parent's local axes. Set `tipped`
only for a chair lying on its back. Supply `timber`, `glaze`, `paper`, `cloth`
and `photo` layer IDs for your material shader; they default to zero. These
are **not** hardwired to indices in the surface array. The optional HLSL
functions in `details.hlsl` add printed pages, landscape prints and a woven
pattern. Compile them before the shader that calls them. Collision and
interaction are left to the caller.

To bake indirect light, create one `LightGrid` per floor. Mark wall cells
with `box`, leave apertures open, seed them with `source`, then call `spread`
once. Sample `light` and `contact` while building the mesh. This approximation
does not trace rays or update when a door moves. `tuft_mesh()` provides a
separate bent, UV-mapped clump for instanced vegetation.
