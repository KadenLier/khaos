# Making a game with Khaos

This goes from an empty folder to something you can walk around in. The finished examples are in
[`examples`](../examples).

## 1. Start

```powershell
blood new mygame
cd mygame
blood pkg add github:KadenLier/khaos@v0.1.0 --path khaos --allow-ffi
blood pkg add math
```

`main` provides `khaos.Native`, the engine's C side. Functions that use it say `needs { khaos.Native }`.

```blood
pub fn main() -> u8 needs { std.sys.Host } {
    provide { khaos.Native } { run() }
}

fn run() -> u8 needs { khaos.Native } {
    if !khaos.open("My game", 1280, 720) { return 1 }
    defer khaos.Native.close()
    // load things here
    let input = khaos.Input {}
    while khaos.Native.pump(mut input) != 0 {
        // one frame
    }
    0
}
```

Call everything in `Native` from the main thread. Calls that return `i32` give a number below zero when they fail, and
usually print why.

## 2. Things to draw

The world is in metres. +Y is up, and a camera with no turn looks along -Z. Front faces are counter-clockwise.

Build a mesh once, send it, and keep the number:

```blood
let g = khaos.Geometry {}
g.block(math.Vec3.ZERO, math.Vec3.new(1.0, 2.0, 1.0), 0.0, khaos.Paint { color: math.Vec3.new(0.5, 0.2, 0.1) })
let crate = khaos.Native.mesh(g.verts, g.indices).to_u32()
```

`Geometry` also has `vertex`, `triangle`, `face`, `quad`, `roof` and `limb`. A `Paint` has a colour, a texture number and
`sway`, how far the wind moves it.

## 3. A frame

A `Stage` puts things in the picture and in the shadow maps:

```blood
let sky = khaos.Weather { sun: math.Vec3.new(-0.5, 0.6, 0.6).normalize_or_zero(), fog: 0.0008, time }
stage.begin(cam, sky, input)
stage.place(.Solid, crate, places, 2.0)
stage.sky()
stage.finish()
```

`places` is a list of `khaos.Instance.new(position, turns, scale, tint)`. One `place` call draws them all together, so
prefer one call with a thousand places to a thousand calls. The last number is how far the mesh reaches from its middle,
in metres. The engine uses it to skip what can't be seen.

| Pipe | For |
|---|---|
| `.Solid` | Most things |
| `.Leaf` | Leaves and grass: light comes through, and the texture's alpha cuts holes |
| `.Card` | A flat picture that turns to face you, for trees far away |
| `.Gear` | A detailed model with its own pictures; see below |

Drawing is cheapest when near things come first, with the sky last.

## 4. Input

```blood
if input.held(.W) { ... }
cam.look(input.mouse_dx, input.mouse_dy)
```

`held` is also true for a tap that began and ended between two frames. `Native.grab(true)` hides the pointer and lets the
mouse steer; `Native.grab(false)` gives it back for menus, where `input.mouse_x` and `input.mouse_y` say where it is.

Multiply movement by the time since the last frame, as the examples do, so the game runs at the same speed on every PC.

## 5. Textures

All textures are square, the same size, and go up together:

```blood
let pixels: Vec<u32> = []
for c in move canvases { pixels.append_copy(khaos.pack(khaos.mips(c))) }
khaos.Native.textures(pixels, 256, count)
```

Paint them with `Canvas` and `khaos.surface`, or fill a canvas from a file. The engine expects a few in fixed places:

| Number | What goes there |
|---|---|
| 0 | White, for things that only have a colour |
| 1 | `khaos.noise_layer(size, seed)`, for clouds, waves and ground |
| 2 to 6 | Ground: open, under trees, path, sand, rock. Only for terrain. Water uses the sand |
| 32 and up | Icons for `Ink.picture` |

Everything else is yours. A shader of your own can [move these](SHADERS.md#settings). Without any textures, things are
drawn in their plain colours.

## 6. Terrain and water

`Native.map(land, mask, samples)` takes a square height map. For each point, `land` has the height, the normal's x and z,
and one number that is free for your game. `mask` has four bytes: how much of the point is under trees, path and sand,
and one that is free.

Give the stage the same size, then draw the ground in squares and the sea at height 0:

```blood
let stage = khaos.Stage { map_size: 512.0, map_samples: 257 }
stage.land(grid, 32, x, z, 64.0)   // grid is khaos.grid_mesh(32)
stage.sea(water, cam)              // water is khaos.sea_mesh()
```

The heights live in your game too, so you can ask how high the ground is under the player. See `Land.height` in
[`valley`](../examples/valley/valley.blood).

## 7. Words and shapes

```blood
let ink = match khaos.Ink.load("Segoe UI") { .Some(k) => k, .None => return 1 }

ink.clear(input.width, input.height)
ink.panel(20.0, 20.0, 260.0, 60.0, 0.15, 0.6)
ink.text(36.0, 34.0, 24.0, "Hello", 1.0, 1.0)
stage.finish(ink.draws)
```

Positions are in pixels from the top left. The last two numbers are brightness and how solid it is. There are also
`rect`, `ring`, `sign`, `picture`, `smoke`, `flash` and `scope`.

## 8. Sound

A sound is a list of samples from -1 to 1, 48000 a second, one channel.

```blood
let step = khaos.Native.sound(samples).to_u32()
khaos.Native.hear(step, 0.8, 1.0, -0.3, 1.0)   // loudness, pitch, left or right, muffled or clear
khaos.Native.ambient(0, wind, 0.5, 1.0)        // goes round and round in slot 0
```

A PC without speakers stays quiet, and nothing fails.

## 9. Bodies and detailed models

**`Pipe.Body`** bends a mesh with bones. Each point follows two of them. In the vertex's `uv`, the lower 16 bits hold the
first bone plus 256 times the second, and the upper 16 how much the second matters. Put three rows of four numbers for
each bone in `stage.bones` after `begin`: the rows of the bone's matrix, with its position relative to the camera. There
is room for 32 bones. Draw it with `stage.add`, once for each shadow map with `.ShadowBody` and once with `.Body`.

**`Pipe.Gear`** draws a model with pictures from `Native.skins`: BC7 for colour, with metal in alpha, and two BC5 layers
for each model, bumps first and then roughness and shade. In its vertices the normal's fourth byte is the picture's number
and the colour holds the tangent. The comments beside `eng_skins` in
[`native_win.c`](../khaos/native/native_win.c) and `gear_vs` in [`khaos.hlsl`](../khaos/native/khaos.hlsl) have the
details.

## 10. Going further

- **Skip `Stage`** when you want full control. Fill a list of `khaos.Draw`, sorted by view, and call `Native.render`.
  `Camera.eye` and `Camera.shadow_eye` tell you what each view can see.
- **Call `Native.warm()`** after loading, so nothing is prepared in the middle of play.
- **Test with pictures.** `stage.finish([], "frame.bmp")` saves the frame. With `khaos.open(title, width, height, true)` no window
  shows. The same input gives the same picture on the same PC.
- **Limits:** 4096 meshes, 1048576 instances a frame, 64 pipes, 128 sounds and 8 loops. They are at the top of each part
  of `native_win.c`.
