# Your own shaders

Khaos draws with one HLSL file, [`khaos.hlsl`](../khaos/native/khaos.hlsl). Your game can add to it, and can replace parts
of it. The [`shader`](../examples/shader/shader.blood) example does this in a few lines.

## The idea

Write HLSL that includes the engine's, and hand it over before anything is drawn:

```hlsl
#include "khaos.hlsl"

float4 stripes_ps(ModelV i) : SV_Target {
    float3 n = normalize(i.n);
    float3 c = i.col * (frac(i.rel.y + cam.y) < 0.5 ? 1 : 0.4);
    return grade(light(c, n, i.rel, sunlight(i.rel, n, i.far_sun), 0));
}
```

```blood
khaos.Native.shader(std.bytes.of_str(HLSL))
let stripes = khaos.add_pipe("model_vs", "stripes_ps", khaos.Look { placed: true })
```

`add_pipe` compiles the two functions and returns a number to use as `pipe` in a `Draw`. If it can't, it returns `.None`
and prints the compiler's message.

To change how one of the engine's own pipes looks everywhere, use `reshade`:

```blood
khaos.reshade(.Solid, "model_vs", "stripes_ps", khaos.Look { placed: true })
```

`Look` says how the pipe works. Set `placed` for `model_vs`, `card_vs` and `gear_vs`. Set `cut` when the pixel shader's
alpha makes holes. Set `shadow` when it only draws into the shadow maps.

The text can come from a file, so you can change a look without building again.

## Settings

Define these before the include:

| Name | Normally | What it does |
|---|---|---|
| `SUN_COLOUR` | `float3(2.7, 2.43, 2.025)` | The sunlight's colour and strength |
| `SKY_LOW`, `SKY_HIGH` | pale grey, blue grey | The sky near the horizon and overhead |
| `HAZE_COLOUR` | `float3(0.535, 0.59, 0.635)` | What far things fade into |
| `CLOUD_COVER` | `1.0` | 0 is clear, 1 is overcast |
| `NOISE_LAYER` | `1` | The texture with noise |
| `GROUND_LAYER` | `2` | The first of the five ground textures |
| `SEABED_LAYER` | `GROUND_LAYER + 3` | What shows through shallow water |
| `ICON_LAYER` | `32` | The first icon for `Ink.picture` |

## What you can use

Colours are linear light. `i.rel` is the point's place relative to the camera; add `cam.xyz` for its place in the world.

| Name | What it gives |
|---|---|
| `tex(layer, uv)` | A texture's colour |
| `s_wrap`, `s_soft` | Samplers for `t_tex`. `s_soft` is cheaper and a little softer at flat angles: use it for noise |
| `light(colour, normal, rel, sun, leaf)` | The colour lit by sun and sky, with haze |
| `sunlight(rel, normal, far)` | 1 in the sun, 0 in shadow, and `far` beyond the shadow maps |
| `ambient(normal)` | Light from the sky and ground |
| `sky(direction)` | The sky's colour |
| `fog(colour, rel)` | Haze over distance |
| `bump(normal, position, height)` | A normal tilted by a height you work out |
| `grade(colour, alpha)` | Turns light into what the screen shows. Do this last |
| `hash(uint2)` | A random number from 0 to 1 |
| `cam`, `sun`, `right`, `up`, `fwd` | The camera and the sun. `sun.w` is the time in seconds |
| `at`, `grid` | The `x y z w` and `grid` of the `Draw` |
| `bones` | Whatever you put in `stage.bones` |

Two more texture arrays, `t5` and `t6`, are only for you. Fill them with `Native.extra` and declare them yourself:

```hlsl
Texture2DArray<float4> t_mine : register(t5);
```

## Scanned surfaces

Photographed materials, such as the free (CC0) ones from [Poly Haven](https://polyhaven.com), look right from near and far
when their colour, bumps and roughness are made smaller together. `scan_layers` does that, and gives two layers for
`Native.textures`:

```blood
// `data` is three square pictures one after the other: colour (3 bytes a pixel), bumps (3, DirectX style), roughness (1).
let cloth = khaos.scan_layers(data, 512)
pixels.append_copy(cloth)       // empty when the size doesn't fit
```

All layers in `Native.textures` have the same size, so use that size here too. Then, in a pixel shader, where `LAYER` is
the first of the two:

```hlsl
float2 uv = i.uv.xy;
KScan m = readScan(LAYER, uv);
float3 n = scanNormal(normalize(i.n), i.rel, uv, m.slope, 1);
```

| Name | What it gives |
|---|---|
| `readScan(layer, uv)` | `colour`, `roughness` and `slope` (the bumps) |
| `scanNormal(normal, rel, uv, slope, strength)` | The normal with the bumps on it |
| `contactSun(rel, normal, far)` | Like `sunlight`, but crisper within a few metres. Give it the normal without bumps |
| `fibreLight(colour, normal, view, sun, visible, indirect, reflected, roughness, fuzz)` | Light on cloth. `fuzz` is the soft shine at the edges; use 0 for smooth things. `view` points to the camera. Finish with `grade(fog(colour, i.rel))` |

## Reflections

A probe is six pictures of the surroundings, taken once from one place. Metal and glass near it can then reflect them.

1. Define `KHAOS_BAKE_PROBE` before including `khaos.hlsl`, so that `grade` keeps plain light.
2. Take six square pictures from the same spot, towards -Z, +X, +Z, -X, +Y and -Y, with a field of view of
   `2.0 * std.f32.atan(1.125)`. Leave out what will use the probe.
3. Turn each into a layer with `khaos.probe_layer(data, side)` (3 bytes a pixel) and add the six after each other.

| Name | What it gives |
|---|---|
| `probeReflection(first, direction, roughness)` | What a surface reflects, blurred when it is rough. `first` is the first of the six layers |
| `probeDiffuse(first, normal)` | Soft light from all around |

It is a picture of one place at one time: it doesn't follow moving things, and looks wrong far from where it was taken.

## Wind

`model_vs` sways a model by its normal's fourth byte. If you use that byte for something else, give the `Draw` a `grid`
below zero to keep it still.
