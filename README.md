# Khaos

**The game engine for [Blood](https://github.com/anomalyco/blood).** Open a window, fill it with a world, and ship one
small `.exe`.

![A valley with trees and the sea, drawn by the valley example](docs/valley.jpg)

That valley is [one file of about 240 lines](examples/valley/valley.blood). It has no art files: the
ground, leaves, noise and wind are all made in code.

Khaos is small on purpose. Its core is Blood, one C file and one shader file, short enough to read in an evening and
change to suit your game. There is no editor and no scene format, and nothing runs that you didn't ask for.

## What you get

- **Terrain, sea and sky:** a height map with four kinds of ground plus rock on slopes, moving waves, clouds and haze
- **Light:** a sun with three shadow maps, from your feet to the far hills
- **Many things at once:** thousands of trees or rocks in one draw, swaying in the wind
- **Detailed models:** pictures for colour, metal, roughness and bumps, and bodies that bend with two bones per point
- **Recorded movement:** clips saved from Blender, played, mixed and faded into each other
- **Real materials:** scanned cloth, leather and metal that hold up near and far, and reflections of the surroundings
- **Your own shaders:** write a few lines of HLSL on top of the engine's light, shadows and fog
- **On-screen text and shapes:** any installed Windows font, panels, progress rings and icons
- **Sound:** up to 40 at once, placed left or right and muffled, plus loops for wind and rain
- **Input:** keyboard, mouse and wheel, with quick taps never lost
- **Walking and collision:** bodies that take stairs, slopes and jumps, and rays that say what is in the way
- **Enemies that hunt:** routes through doors and up stairs, and eyes and ears that notice, remember and forget
- **Speed tools:** a picture that gets coarser instead of slower, skipping what walls hide, and a timer on the screen
- **Helpers:** build meshes and paint textures in code, and save any frame as a picture for tests

It is quick. The valley takes the graphics card about 0.4 ms a frame at 1600 x 900 on an RTX 4080 SUPER.

## Is it ready?

It's early. Know this before you start:

- **Windows 10 and 11 only**, with a graphics card that supports Direct3D 12.
- **The interface will change** between versions, and so will Blood. Khaos 0.1.0 is made for Blood 0.0.28.
- **Not included yet:** physics for things that roll and tumble, model importers, gamepads, networking and an editor.
- It has mainly been run on one PC. Reports from other machines are very welcome.

## Try it

You need:

- [Blood 0.0.28](https://github.com/anomalyco/blood/releases)
- [Clang](https://github.com/llvm/llvm-project/releases) 19 or newer (but not 23.1.0 to 23.1.6, which have a bug that affects this code)
- [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) with "Desktop development with C++", which
  includes the Windows SDK

Then, in PowerShell:

```powershell
git clone https://github.com/KadenLier/khaos
cd khaos
$env:BLOOD_CC = "C:\Program Files\LLVM\bin\clang.exe"   # where your Clang is
mkdir build
blood build valley.main -o build/valley.exe
.\build\valley.exe
```

Click the window to look around. `W` `A` `S` `D` walks, `Shift` runs, `Space` jumps and `Esc` leaves.

| Example | Shows |
|---|---|
| [`hello`](examples/hello/hello.blood) | The smallest game: boxes, a camera and shadows |
| [`valley`](examples/valley/valley.blood) | Terrain, trees, water, walking, text and sound |
| [`shader`](examples/shader/shader.blood) | A look of your own |
| [`hunt`](examples/hunt/hunt.blood) | Something that sees, hears and hunts you through a yard and a house |

![The hello and shader examples](docs/examples.jpg)

![The hunt example from above: the hunter follows its route to a noise in the house](docs/hunt.jpg)

## Use it in your game

```powershell
blood pkg add github:KadenLier/khaos@v0.1.0 --path khaos --allow-ffi
```

`--allow-ffi` is needed because the part that talks to Windows is C. The heart of a game looks like this:

```blood
stage.begin(cam, sky, input)
stage.place(.Solid, rocks, places, 2.0)   // drawn, with shadows, wherever they can be seen
stage.sky()
stage.finish()
```

- [**Guide**](docs/GUIDE.md): make a game step by step
- [**Shaders**](docs/SHADERS.md): change how things look
- `blood map 'khaos.*' --docs` lists everything with its description

## How it's laid out

| File | What it does |
|---|---|
| [`khaos/khaos.blood`](khaos/khaos.blood) | The window, input, and the calls into C |
| [`khaos/stage.blood`](khaos/stage.blood) | The easy way to draw a frame |
| [`khaos/camera.blood`](khaos/camera.blood) | The camera, the sun, and what each can see |
| [`khaos/motion.blood`](khaos/motion.blood) | Recorded movement |
| [`khaos/space.blood`](khaos/space.blood) | What is solid, and rays |
| [`khaos/walker.blood`](khaos/walker.blood) | Bodies that walk |
| [`khaos/paths.blood`](khaos/paths.blood) | Finding a way |
| [`khaos/senses.blood`](khaos/senses.blood) | Seeing, hearing and remembering |
| [`khaos/cover.blood`](khaos/cover.blood) | Leaving out what walls hide |
| [`khaos/pace.blood`](khaos/pace.blood) | Keeping the frame rate, and even steps |
| [`khaos/stats.blood`](khaos/stats.blood) | Times on the screen |
| [`khaos/geometry.blood`](khaos/geometry.blood) | Building meshes |
| [`khaos/interior.blood`](khaos/interior.blood) | Furniture, [keepsakes](khaos/keepsakes.blood) and [draped cloth](khaos/drapery.blood) |
| [`khaos/light_grid.blood`](khaos/light_grid.blood) | Baking daylight from openings and contact shade into meshes |
| [`khaos/assets`](khaos/assets/README.md) | Optional scanned materials, shader helpers and setup |
| [`khaos/canvas.blood`](khaos/canvas.blood) | Painting textures |
| [`khaos/surface.blood`](khaos/surface.blood) | Scanned surfaces and reflections |
| [`khaos/ink.blood`](khaos/ink.blood) | Text and shapes on the screen |
| [`khaos/native/native_win.c`](khaos/native/native_win.c) | Windows, Direct3D 12 and sound |
| [`khaos/native/khaos.hlsl`](khaos/native/khaos.hlsl) | The shaders |

## Taking part

Khaos grows alongside a real game, and what that game needs from the engine lands here. Bug reports, questions and pull
requests are welcome. Before sending a change, run `blood check`, `blood test`, and build the examples. Each example takes
`--shot FILE.bmp`, which saves a picture without opening a window, so you can compare before and after.

## Licence

[MIT](LICENSE). Use it for anything, including games you sell. Just keep the licence text with it.
The optional [Poly Haven texture pack](khaos/assets/README.md) is CC0.
