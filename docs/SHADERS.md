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
