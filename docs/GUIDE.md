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

To change the shape of a mesh later, send as many points as it was made with: `khaos.Native.reshape(crate, g.verts)`. That
waits for the graphics card, so do it now and then, not in every frame. A mesh of 8192 triangles or more is drawn in pieces,
and a piece is left out when its first place is out of view, so keep those points near where they were.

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
is room for 66 bones. Draw it with `stage.add`, once for each shadow map with `.ShadowBody` and once with `.Body`.

### Recorded movement

Make the movements in Blender 4.5, each as an action of one armature. The model faces +Y there. Then save them all:

    blender -b --disable-autoexec body.blend --python-exit-code 1 -P khaos/assets/motion.py -- OUTPUT_FOLDER

Only the first bone moves and the others just turn, unless the armature has a property `free` of 1. The top of [`motion.py`](../khaos/assets/motion.py) says how to set the
order of the bones, and which clips loop. A `Skeleton` says where the joints are in the rest pose and what each bone
hangs from:

```blood
let body = khaos.Skeleton { joints: [hips, chest, head], parents: [0, 0, 1] }
let clips: Vec<khaos.Clip> = []
for name in ["idle", "wave"] { clips.push(khaos.Clip.read(std.sys.Fs.read("$name.motion")?).get()?) }
let now = khaos.Playback {}          // starts with the first clip

// every frame
if waved { now.play(1, 0.25) }       // goes over to the second clip in a quarter of a second
now.step(dt, 1.0)
if now.done(clips) { now.play(0, 0.25) }
let turn = math.Quat.from_rotation_y(yaw)
stage.bones = khaos.bone_rows(body.place(now.stance(clips), khaos.Placed { turn, shift: feet.sub(cam.pos) }))
```

Drive a walk by distance and not by time, so that feet don't slide: `clip.at(walked / clip.travel)`. For a speed between
two clips, start both with the same foot and use `walk.at(k).mix(run.at(k), 0.5)`. `clip.at` gives a `Stance` whose
`turns` can be changed before `place`, for a head that looks around.

**`Pipe.Gear`** draws a model with pictures from `Native.skins`: BC7 for colour, with metal in alpha, and two BC5 layers
for each model, bumps first and then roughness and shade. In its vertices the normal's fourth byte is the picture's number
and the colour holds the tangent. The comments beside `eng_skins` in
[`native_win.c`](../khaos/native/native_win.c) and `gear_vs` in [`khaos.hlsl`](../khaos/native/khaos.hlsl) have the
details.

## 10. Solid things and walking

Put everything solid in one `Space`: the ground as a `Field` of heights, and boxes and posts that stand on it.

```blood
let blocks: Vec<khaos.Block> = [khaos.Block.box(base, size, yaw), khaos.Block.post(base, 0.3, 4.0)]
let space = khaos.Space.new(khaos.Field { heights, size: 512.0, samples: 257 }, blocks)

if space.ray(eye, target) is .Some(hit) { /* hit.at, hit.normal, hit.block */ }
if space.clear(eye, target) { /* nothing in between */ }
```

`khaos.Field {}` is flat ground at height 0. `sweep` is a ray with a thickness, for cameras and thrown things.

A `Walker` is a body that slides along walls, takes stairs and slopes, and falls off edges. Give it the speed to walk at:

```blood
let me = khaos.Walker { at: start }
let hard = me.walk(space, want, if jump { 4.8 } else { 0.0 }, dt)   // how hard it landed, or 0
```

`Steps` cuts uneven frames into steps of one length, so a game plays the same on every PC.

There are no rolling barrels or ragdolls: things in a `Space` stay where they are.

## 11. Enemies and animals

**Finding a way.** `Paths.new` looks once at where a body fits, and `find` gives the corners to walk to. It knows doors,
stairs and floors above each other.

```blood
let paths = khaos.Paths.new(space, low, high, khaos.Agent {}, 0.25)   // cells of 25 cm
let search = khaos.Search {}                                         // keep it; it saves memory work
let route = paths.find(mut search, space, from, to)
```

When there is no way, `route.whole` is false and the route leads as near as it can. `close` shuts a door. Making the paths
for a yard of 60 by 60 metres takes about 40 ms, so do it while loading. A search right across it took 0.8 ms on average
on our PC, so let each enemy look for a new way a few times a second, and not all of them in the same frame.

**Seeing and hearing.** A `Mind` is what one of them knows about one target.

```blood
mind.look(khaos.Sight {}, space, eye, facing, target, dt)
let _ = mind.hear(space, ear, noise_at, 30.0)             // a noise that carries 30 metres
match mind.alert { .Calm => .., .Unsure => .., .Sees => .., .Searching => .. }   // go to mind.last
```

They notice slowly at a distance and quickly up close, lose you behind walls, and search where they last knew you were.

The [`hunt`](../examples/hunt/hunt.blood) example has all of this in one file.

## 12. Staying fast

- **See where the time goes.** `stats.begin(Native.gpu_ms())` each frame, `stats.start("animals")` and `stats.stop()` around
  a part, and `stats.draw(mut ink, 20.0, 20.0)`. "slowest 1%" is what stutter feels like.
- **Let the picture get coarser instead of slower.** `Native.scale(pace.next(Native.gpu_ms()))` with a `khaos.Pace {}` draws the
  world with fewer pixels when the graphics card can't keep up, and goes back when it can. Text stays sharp. How much it
  helps depends on the scene: it does nothing for shadows or for what the processor does.
- **Leave out what walls hide.** `stage.cover = khaos.Cover.new(space, cam.pos)` after `stage.begin`. It helps in towns and
  indoors and costs a little in the open, so measure. Only use blocks that are drawn solid.
- **Put what never moves into one big mesh.** From 8192 triangles on, the engine cuts a mesh into small runs and only draws
  those in sight, with less detail where that is smaller than about half a pixel. It works for a mesh drawn once with a
  pipe whose vertex shader is `model_vs`, such as `.Solid`. Add things that stand together one after the other, so that
  each run stays small.
- **Far shadows wait.** A `Stage` draws the near shadow map every frame and the two far ones only when they are due. In the
  far ones, moving things take up to 0.04 and 0.3 seconds to show.

## 13. Going further

- **Skip `Stage`** when you want full control. Fill a list of `khaos.Draw`, sorted by view, and call `Native.render`.
  `Camera.eye` and `Camera.shadow_eye` tell you what each view can see. For far shadows that wait, keep a `khaos.Shades`:
  call `follow` each frame, give its `eyes` to `Camera.constants` and its `kept()` to `Native.keep`, and only draw into
  the maps that `draws` says. `Native.hide(cover.planes())` leaves out the parts of big meshes behind walls.
- **Call `Native.warm()`** after loading, so nothing is prepared in the middle of play.
- **Test with pictures.** `stage.finish([], "frame.bmp")` saves the frame. With `khaos.open(title, width, height, true)` no window
  shows. The same input gives the same picture on the same PC.
- **Limits:** 4096 meshes, 1048576 instances a frame, 64 pipes, 128 sounds and 8 loops. They are at the top of each part
  of `native_win.c`.
