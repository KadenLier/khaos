// The engine's shaders. A game can add its own; see docs/SHADERS.md.
//
// All drawing happens relative to the camera, which keeps precision on very large maps.
// Colours in textures and vertices are stored as square roots, so they are squared after reading.
cbuffer Frame : register(b0) {
    float4x4 view_proj;
    float4 cam;     // camera world position; w = fog density
    float4 sun;     // direction to the sun; w = time in seconds
    float4 right;   // camera axes; right and up are scaled by the field of view
    float4 up;
    float4 fwd;
    float4x4 shadow[3];
    float4 map;     // map size in metres, samples per side, exposure, colour strength
    float4 bones[198]; // three rows for each bone, for whatever the game wants to move
};
cbuffer Draw : register(b1) { float4 at; float grid; float view; };
Texture2D<float4> t_land : register(t0);        // height, normal x, normal z, and one number for the game
Texture2D<float4> t_mask : register(t1);        // how much is under trees, path and sand; alpha is for the game
Texture2DArray<float4> t_tex : register(t2);
Texture2DArray<float> t_shadow : register(t3);
Texture2D<float> t_font : register(t4);
// t5 and t6 are for the game; see `Native.extra`.
Texture2DArray<float4> t_skin : register(t7);   // detailed models: colour, metal
Texture2DArray<float2> t_skin_detail : register(t8); // two layers each: bumps, then roughness and shade
Texture2D<float4> t_flat : register(t9);        // the world, when it is drawn smaller than the window
SamplerState s_wrap : register(s0);
SamplerState s_map : register(s1);
SamplerState s_soft : register(s3); // like s_wrap but cheaper, for noise and other soft patterns
SamplerComparisonState s_shadow : register(s2);

// A game's own shader can define any of these before it includes this file.
#ifndef NOISE_LAYER
#define NOISE_LAYER 1       // the layer of `textures` that holds noise, for clouds, waves and worn panels
#endif
#ifndef ICON_LAYER
#define ICON_LAYER 32       // the first layer that `Ink.picture` shows
#endif
#ifndef GROUND_LAYER
#define GROUND_LAYER 2      // four layers of ground: open, under trees, paths and sand. Rock comes after them.
#endif
#ifndef SEABED_LAYER
#define SEABED_LAYER (GROUND_LAYER + 3)
#endif
#ifndef SUN_COLOUR
#define SUN_COLOUR float3(2.7, 2.43, 2.025)
#endif
#ifndef HAZE_COLOUR
#define HAZE_COLOUR float3(0.535, 0.59, 0.635)
#endif
#ifndef SKY_LOW
#define SKY_LOW float3(0.68, 0.73, 0.77)
#endif
#ifndef SKY_HIGH
#define SKY_HIGH float3(0.32, 0.395, 0.48)
#endif
#ifndef CLOUD_COVER
#define CLOUD_COVER 1.0     // 0 is a clear sky, 1 is overcast
#endif
static const float3 SUN = SUN_COLOUR;
static const float3 HAZE = HAZE_COLOUR;

float hash(uint2 q) {
    q *= uint2(1597334673u, 3812015801u);
    uint h = (q.x ^ q.y) * 1597334673u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    return h * (1.0 / 4294967296.0);
}
float3 tex(float layer, float2 uv) { float3 c = t_tex.Sample(s_wrap, float3(uv, layer)).rgb; return c * c; }
float2 map_uv(float2 w) { return (w / map.x * (map.y - 1) + 0.5) / map.y; }

float3 sky(float3 d) {
    float3 c = lerp(SKY_LOW, SKY_HIGH, pow(saturate(d.y), 0.6));
    float s = saturate(dot(d, sun.xyz));
    return c + float3(1.0, 0.86, 0.66) * (0.18 * pow(s, 5) + 0.36 * pow(s, 60));
}
float3 clouds(float3 d, float3 c) {
    float2 p = d.xz / max(d.y, 0.03) * 0.040 + sun.w * 0.0004;
    float a = t_tex.SampleLevel(s_wrap, float3(p, NOISE_LAYER), 0).r, b = t_tex.SampleLevel(s_wrap, float3(p * 2.7, NOISE_LAYER), 0).g;
    float n = a * 0.68 + b * 0.32;
    float3 lit = float3(0.88, 0.90, 0.915) * lerp(1.10, 0.52, smoothstep(0.39, 0.79, n)); // thick cloud is darker
    return lerp(c, lit, smoothstep(0.27, 0.52, n) * saturate(d.y * 7) * 0.94 * CLOUD_COVER);
}
// Cloud shadows drifting over the land: 1 in a sunny gap, low under cloud.
float gap(float2 w) {
    float2 p = w * 0.00115 + sun.w * float2(0.0011, 0.0007);
    float n = t_tex.SampleLevel(s_wrap, float3(p, NOISE_LAYER), 2).r * 0.75 + t_tex.SampleLevel(s_wrap, float3(p * 2.9, NOISE_LAYER), 2).g * 0.25;
    return lerp(1 - 0.70 * CLOUD_COVER, 1, smoothstep(0.38, 0.57, n));
}
float4 grade(float3 c, float a = 1) {
#ifdef KHAOS_BAKE_PROBE
    // Capture illumination BEFORE the display curve. Radiance 0..4 stored as sqrt(L/4).
    return float4(sqrt(saturate(c * 0.25)), a);
#else
    c *= 0.74 * map.z;
    float l = dot(c, float3(0.21, 0.72, 0.07));
    float top = max(c.r, max(c.g, c.b)), vivid = (top - min(c.r, min(c.g, c.b))) / max(top, 1e-4);
    c = lerp(l, c, map.w * 1.55 * lerp(1.08, 0.80, vivid));                          // muted, bright colours most of all
    c *= lerp(float3(0.94, 1.00, 1.05), float3(1.03, 1.00, 0.94), saturate(l * 1.6)); // cool shade, faintly warm light
    c = c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14);               // filmic curve
    return float4(pow(saturate(c), 1 / 2.2) * 0.89 + 0.035, a);               // softer blacks and whites
#endif
}

float lit(float3 p, uint i) {
    float2 uv = p.xy * float2(0.5, -0.5) + 0.5; float s = 0;
    [unroll] for (int k = 0; k < 4; k++) {
        float2 o = float2((k & 1) ? 0.75 : -0.75, (k & 2) ? 0.75 : -0.75) / 2048;
        s += t_shadow.SampleCmpLevelZero(s_shadow, float3(uv + o, i), p.z);
    }
    return s * 0.25;
}
// Sunlight reaching a point: 1 lit, 0 in shadow. Past the shadow maps it returns `far_value`.
float sunlight(float3 rel, float3 n, float far_value) {
    float open = gap(rel.xz + cam.xz);
    far_value *= open;
    [loop] for (uint i = 0; i < 3; i++) {
        float3 p = mul(shadow[i], float4(rel + n * (0.03 + 0.12 * i), 1)).xyz;
        float edge = max(abs(p.x), abs(p.y));
        if (edge < 0.97) {
            float s = lit(p, i) * open, next = far_value, blend = smoothstep(0.75, 0.97, edge);
            // Each map melts into the next, so no line moves along with the player.
            [branch] if (i < 2 && blend > 0) next = lit(mul(shadow[i + 1], float4(rel + n * (0.15 + 0.12 * i), 1)).xyz, i + 1) * open;
            return lerp(s, next, blend);
        }
    }
    return far_value;
}
float3 ambient(float3 n) { return lerp(float3(0.34, 0.35, 0.32), float3(0.68, 0.75, 0.82), n.y * 0.5 + 0.5); }
// Haze thins out with height, so valleys fill and hilltops stand clear.
float3 fog(float3 c, float3 rel) {
    float d = length(rel), k = 1.0 / 48;
    float y0 = max(cam.y, 0) * k, y1 = max(cam.y + rel.y, 0) * k, dy = y1 - y0;
    float low = abs(dy) < 0.01 ? exp(-y0) : (exp(-y0) - exp(-y1)) / dy;
    float amount = 1 - exp(-max(d - 25, 0) * cam.w * (1 + 1.9 * low));
    float glow = pow(saturate(dot(rel / d, sun.xyz)), 5);
    return lerp(c, HAZE + float3(0.20, 0.145, 0.075) * glow, amount);
}
struct SkyV { float4 pos : SV_Position; float2 ndc : TEXCOORD0; };
SkyV sky_vs(uint id : SV_VertexID) {
    SkyV o; o.ndc = float2(id == 1 ? 3 : -1, id == 2 ? 3 : -1); o.pos = float4(o.ndc, 0, 1); return o;
}
float4 sky_ps(SkyV i) : SV_Target {
    float3 d = normalize(fwd.xyz + right.xyz * i.ndc.x + up.xyz * i.ndc.y);
    float3 c = clouds(d, sky(d));
    return grade(lerp(c, HAZE, exp(-max(d.y, 0) * 11) * 0.88)); // haze on the horizon
}

// ---- Terrain: one flat grid mesh, lifted by the height map. at = corner x, corner z, size, and the
// distance where a mesh half as fine takes over. Before that, every other vertex slides onto its
// neighbour, so the swap itself changes nothing.
struct LandV { float4 pos : SV_Position; float3 rel : TEXCOORD0; float2 w : TEXCOORD1; };
LandV land_vs(float3 p : POSITION) {
    LandV o; o.w = at.xy + p.xz * at.z;
    if (at.w > 0) {
        float y = t_land.SampleLevel(s_map, map_uv(o.w), 0).x;
        float fold = saturate((length(float3(o.w.x, y, o.w.y) - cam.xyz) - at.w + 140) / 75);
        p.xz -= frac(round(p.xz * grid) * 0.5) * 2 / grid * fold;
        o.w = at.xy + p.xz * at.z;
    }
    float h = t_land.SampleLevel(s_map, map_uv(o.w), 0).x + p.y * at.z * 0.2; // p.y is -1 on skirts
    o.rel = float3(o.w.x, h, o.w.y) - cam.xyz;
    o.pos = mul(view > 2.5 ? view_proj : shadow[(uint)view], float4(o.rel, 1)); return o;
}
// Tilts a normal by how brightness `h` changes across the screen, so painted detail catches light.
float3 bump(float3 n, float3 p, float h) {
    float3 dx = ddx(p), dy = ddy(p), a = cross(dy, n), b = cross(n, dx);
    float det = dot(dx, a);
    float3 g = sign(det) * (ddx(h) * a + ddy(h) * b);
    return normalize(abs(det) * n - g + n * 1e-9);
}
// Optional material path. scan_layers supplies two adjacent slices; coordinates
// are in material space, so moving geometry can keep the weave in its rest pose.
struct KScan { float3 colour; float roughness; float3 slope; };
KScan readScan(float layer, float2 uv) {
    float4 a = t_tex.Sample(s_wrap, float3(uv, layer));
    float3 b = t_tex.Sample(s_wrap, float3(uv, layer + 1)).xyz * 2 - 1;
    KScan m;
    m.colour = a.rgb * a.rgb;
    m.roughness = a.a;
    m.slope = normalize(float3(b.xy, max(b.z, .004)));
    return m;
}
// Cotangent frame from the deformed surface. Y follows increasing V (DirectX).
float3 scanNormal(float3 n, float3 rel, float2 uv, float3 slope, float strength) {
    float3 dx = ddx(rel), dy = ddy(rel);
    float2 u = ddx(uv), v = ddy(uv);
    float3 a = cross(dy,n), b = cross(n,dx);
    float3 T = a*u.x + b*v.x, B = a*u.y + b*v.y;
    float inv = rsqrt(max(1e-30, max(dot(T,T),dot(B,B))));
    return normalize(n * max(slope.z,.25) + (T*slope.x + B*slope.y) * (strength*inv));
}

// Six square, overscanned faces: -Z, +X, +Z, -X, +Y, -Y. For +/-Y look
// straight up/down with yaw 0. Half-FOV tangent = 1.125. Capture without
// display grading by defining KHAOS_BAKE_PROBE; pack via probe_layer.
float3 probeRadiance(float face, float2 uv, float lod) {
    float3 c = t_tex.SampleLevel(s_wrap, float3(uv,face), lod).rgb;
    return 4*c*c;
}
float3 probeReflection(float first, float3 d, float rough) {
    float3 a = abs(d);
    float2 uv;
    float face;
    if (a.z >= max(a.x,a.y)) {
        face = d.z < 0 ? 0 : 2;
        uv = float2(d.z < 0 ? d.x : -d.x, -d.y) / max(a.z,1e-6);
    } else if (a.x >= a.y) {
        face = d.x > 0 ? 1 : 3;
        uv = float2(d.x > 0 ? d.z : -d.z, -d.y) / a.x;
    } else {
        face = d.y > 0 ? 4 : 5;
        uv = float2(d.x, d.y > 0 ? -d.z : d.z) / a.y;
    }
    uint w, h, count;
    t_tex.GetDimensions(w,h,count);
    // Stay inside the gutter even when bilinear filtering the next mip.
    float lod = max(0,log2(max(1.0, w*min(.03125, .28*rough*rough))));
    return probeRadiance(first+face, .5+uv*(.5/1.125), lod);
}
// Six-lobe approximation of reflected diffuse light from the probe, not live GI.
float3 probeDiffuse(float first, float3 n) {
    float3 w = n*n;
    return w.x*probeRadiance(first+(n.x > 0 ? 1 : 3), .5, 16) +
           w.y*probeRadiance(first+(n.y > 0 ? 4 : 5), .5, 16) +
           w.z*probeRadiance(first+(n.z > 0 ? 2 : 0), .5, 16);
}
// Fine local receiver filter. Use geometric normals for bias, not the scan.
float contactSun(float3 rel, float3 n, float farValue) {
    float bias = .006 + .009*(1-saturate(dot(n,sun.xyz)));
    float3 p = mul(shadow[0],float4(rel+n*bias,1)).xyz;
    float edge = max(abs(p.x),abs(p.y));
    float blend = max(smoothstep(.66,.83,edge),smoothstep(4,7,length(rel)));
    [branch] if (blend >= 1) return sunlight(rel,n,farValue);
    float2 uv = p.xy*float2(.5,-.5)+.5;
    float direct = t_shadow.SampleCmpLevelZero(s_shadow,float3(uv,0),p.z) * gap(rel.xz+cam.xz);
    [branch] if (blend > 0) return lerp(direct,sunlight(rel,n,farValue),blend);
    return direct;
}
// Soft grazing return from fibres. Inputs are linear albedo and unit vectors.
// Set fuzz=0 for a bare dielectric; use a small value for tightly woven cloth.
float3 fibreLight(float3 base, float3 n, float3 v, float3 l, float visibility,
                  float3 indirect, float3 reflected, float rough, float fuzz) {
    float nv = saturate(dot(n,v)), nl = saturate(dot(n,l));
    float3 h = (v+l)*rsqrt(max(dot(v+l,v+l),1e-6));
    float nh = saturate(dot(n,h));
    float power = max(2,2/max(.012,pow(rough,4))-2);
    float f = .035 + .965*pow(1-nv,5);
    float3 direct = SUN * visibility * nl;
    float3 glint = direct*(.035*(power+8)*.125*pow(nh,power));
    float3 sheen = sqrt(base)*fuzz*pow(1-nv,3)*(indirect + direct*.55);
    return base*(direct+indirect) + sheen + glint + reflected*f*(1-.87*rough);
}

// Ground from the four layers and rock on what is steep.
float4 land_ps(LandV i) : SV_Target {
    float4 l = t_land.Sample(s_map, map_uv(i.w)), m = t_mask.Sample(s_map, map_uv(i.w));
    float3 n = float3(l.y, sqrt(saturate(1 - l.y * l.y - l.z * l.z)), l.z), p = i.rel + cam.xyz;
    float2 v = t_tex.Sample(s_soft, float3(i.w * 0.05, NOISE_LAYER)).rg - 0.5;
    float2 turned = float2(i.w.x * 0.8 - i.w.y * 0.6, i.w.x * 0.6 + i.w.y * 0.8) * 0.21; // a second repeat hides the first
    float far = smoothstep(6, 70, length(i.rel));
    float3 c = lerp(tex(GROUND_LAYER, i.w * 0.4), tex(GROUND_LAYER, turned), 0.35 + 0.4 * far);
    float3 share = smoothstep(0.3, 0.7, m.rgb + v.rgr * 0.4);
    c = lerp(c, lerp(tex(GROUND_LAYER + 1, i.w * 0.4), tex(GROUND_LAYER + 1, turned), 0.35), share.r);
    c = lerp(c, tex(GROUND_LAYER + 3, i.w * 0.5), share.b);
    c = lerp(c, tex(GROUND_LAYER + 2, i.w * 0.4), share.g);
    float steep = smoothstep(0.76, 0.66, n.y + v.g * 0.2);
    [branch] if (steep > 0.01) {
        float3 k = pow(abs(n), 4); k /= k.x + k.y + k.z; // painted from three sides, so it never smears
        c = lerp(c, tex(GROUND_LAYER + 4, p.zy * 0.17) * k.x + tex(GROUND_LAYER + 4, p.xz * 0.17) * k.y + tex(GROUND_LAYER + 4, p.xy * 0.17) * k.z, steep);
    }
    c *= 0.9 + v.r * 0.5;
    n = normalize(lerp(n, bump(n, i.rel, c.g * 0.05), 1 - far));
    float s = sunlight(i.rel, n, lerp(1, 0.35, m.r));
    return grade(fog(c * (SUN * saturate(dot(n, sun.xyz)) * s + ambient(n)), i.rel));
}

// ---- Water: rings of triangles around the camera, moved by waves that roll in from the open sea.
float sea_depth(float2 w) {
    return all(w > 0) && all(w < map.x) ? -t_land.SampleLevel(s_map, map_uv(w), 0).x : 9;
}
// Height of the sea, and its slope in `s`. Short waves fade out with distance.
float swell(float2 w, float depth, float dist, out float2 s) {
    static const float4 W[6] = { // direction, length and height in metres
        float4(0.10, -0.995, 34, 0.25), float4(-0.34, -0.94, 21, 0.15), float4(0.45, -0.89, 13, 0.090),
        float4(-0.62, -0.78, 7.7, 0.050), float4(0.80, -0.60, 4.9, 0.030), float4(0.15, -0.99, 3.1, 0.018) };
    float calm = lerp(0.18, 1, saturate(depth / 3.5)), y = 0; s = 0;
    for (int i = 0; i < 6; i++) {
        float k = 6.2831853 / W[i].z, a = W[i].w * calm * saturate(2 - dist / (W[i].z * 22));
        float f = dot(w, W[i].xy) * k - sun.w * sqrt(9.8 * k), c = sin(f);
        y += a * (exp(c - 1) * 2 - 0.9);              // sharp crests, wide troughs
        s += W[i].xy * (a * k * 2 * exp(c - 1) * cos(f));
    }
    // The edge of the sea washes up the beach and slides back.
    return y + 0.11 * sin(sun.w * 0.75 + w.x * 0.045) * saturate(1.6 - depth);
}
LandV water_vs(float3 p : POSITION) {
    LandV o; float2 s; o.w = p.xz + cam.xz;
    o.rel = float3(p.x, at.y + swell(o.w, sea_depth(o.w), length(p.xz), s), p.z);
    o.pos = mul(view_proj, float4(o.rel, 1)); return o;
}
// The slope of small ripples: how the noise changes from one spot to the next.
float2 ripples(float2 uv, float2 drift, float gap) {
    uv += drift * sun.w;
    float h = t_tex.Sample(s_soft, float3(uv, NOISE_LAYER)).r;
    return float2(t_tex.Sample(s_soft, float3(uv + float2(gap, 0), NOISE_LAYER)).r, t_tex.Sample(s_soft, float3(uv + float2(0, gap), NOISE_LAYER)).r) - h;
}
float4 water_ps(LandV i) : SV_Target {
    float3 v = normalize(-i.rel); float t = sun.w, dist = length(i.rel);
    float bed = sea_depth(i.w); float2 s;
    float y = swell(i.w, bed, dist, s), depth = max(bed + y, 0);
    float2 a = t_tex.Sample(s_soft, float3(i.w * 0.031 + t * float2(0.006, -0.030), NOISE_LAYER)).rg + t_tex.Sample(s_soft, float3(i.w.yx * 0.117 + t * float2(-0.085, 0.020), NOISE_LAYER)).rg - 1;
    float2 b = ripples(i.w * float2(0.09, 0.15), float2(0.012, -0.055), 0.006) * 2.4 + ripples(i.w.yx * float2(0.31, 0.21), float2(-0.10, 0.03), 0.006) * 1.5;
    float3 n = normalize(float3(-s.x + a.x * 0.05 - b.x, 1, -s.y + a.y * 0.05 - b.y));
    float3 floor_c = tex(SEABED_LAYER, i.w * 0.53 + n.xz * 0.05) * 0.45;
    float3 body = lerp(floor_c, float3(0.030, 0.062, 0.066), 1 - exp(-depth * 1.1));
    body += float3(0.02, 0.05, 0.045) * saturate(y * 1.6);  // light through the crests
    float fres = 0.02 + 0.98 * pow(1 - saturate(dot(n, v)), 5);
    float3 r = reflect(-v, n); r.y = abs(r.y);
    float3 c = lerp(body, sky(r) * 0.85, fres * saturate(depth * 5));
    c += SUN * 0.35 * pow(saturate(dot(r, sun.xyz)), 260) * gap(i.w);
    // Breakers: lines of foam that move towards the shore, broken up by noise, and a lacy edge.
    // Foam is stringy: it gathers where two drifting noises cross their middle value.
    float2 q = i.w * 0.16 + a * 0.06 + t * float2(0.004, -0.016);
    float web = abs(t_tex.Sample(s_soft, float3(q, NOISE_LAYER)).r - 0.5) + 0.6 * abs(t_tex.Sample(s_soft, float3(q.yx * 2.3 + 0.4, NOISE_LAYER)).g - 0.5);
    float lace = 1 - smoothstep(0.02, 0.17, web);
    float line_ = frac(bed * 0.55 + t * 0.085 + a.x * 0.13 + i.w.x * 0.004);
    float surf = smoothstep(0.62, 0.97, line_) * smoothstep(1.0, 0.97, line_) * smoothstep(1.7, 0.4, bed) * (0.15 + 0.85 * lace);
    float edge = smoothstep(0.14, 0.01, depth) * (0.35 + 0.65 * lace);
    float caps = smoothstep(0.42, 0.62, y + a.y * 0.16) * lace * saturate(1 - dist / 300);
    return grade(fog(lerp(c, float3(0.95, 0.98, 0.98), saturate(max(max(surf, edge), caps * 0.6)) * 0.8), i.rel));
}

// ---- Instanced models. An instance is a world position plus packed yaw, scale and tint. at = the
// distances where this level of detail starts and finishes appearing, then disappearing.
struct Model { float3 p : POSITION; float4 n : NORMAL; float4 col : COLOR; float2 uv : TEXCOORD; float3 at : INST_POS; uint k : INST_KEY; };
struct ModelV { float4 pos : SV_Position; float3 rel : TEXCOORD0; float3 n : NORMAL; float3 col : COLOR; float3 uv : TEXCOORD1; float far_sun : TEXCOORD2; nointerpolation float2 fade : TEXCOORD3; };
ModelV emit(float3 rel, float3 n, float3 col, float3 uv, float far_sun) {
    ModelV o; o.rel = rel; o.n = n; o.col = col; o.uv = uv; o.far_sun = far_sun; o.fade = float2(1, 0);
    o.pos = mul(view > 2.5 ? view_proj : shadow[(uint)view], float4(rel, 1)); return o;
}
ModelV faded(ModelV o, float3 where) {
    float d = length(where - cam.xyz);
    if (view > 2.5) o.fade = float2(at.y > 0 ? saturate((d - at.x) / (at.y - at.x)) : 1, at.w > 0 ? saturate((d - at.z) / (at.w - at.z)) : 0);
    return o;
}
// Drops a growing share of pixels as a model fades. The next level of detail fills exactly those.
void dissolve(ModelV i) {
    float n = frac(52.9829189 * frac(dot(floor(i.pos.xy), float2(0.06711056, 0.00583715))));
    if (n >= i.fade.x || n < i.fade.y) discard;
}
float3 tinted(float4 col, uint k) {
    float t = (k >> 22) / 1023.0;
    return col.rgb * col.rgb * lerp(float3(0.80, 0.88, 0.85), float3(1.22, 1.08, 0.92), t);
}
ModelV model_vs(Model i) {
    float yaw = (i.k & 1023) * (6.2831853 / 1024), scale = ((i.k >> 10) & 4095) / 1024.0, s, c;
    sincos(yaw, s, c);
    float3 p = i.p * scale;
    p = float3(p.x * c + p.z * s, p.y, p.z * c - p.x * s);
    float3 n = float3(i.n.x * c + i.n.z * s, i.n.y, i.n.z * c - i.n.x * s);
    float gust = sin(sun.w * 1.1 + i.at.x * 0.05 + i.at.z * 0.03) * 0.6 + sin(sun.w * 2.7 + dot(p, 0.9) + i.at.x) * 0.4;
    // Negative grid opts out of wind when the packed normal carries other data.
    if (grid >= 0) p.xz += float2(0.8, 0.6) * gust * saturate(i.n.w) * 0.16;
    return faded(emit(p + i.at - cam.xyz, n, tinted(i.col, i.k), float3(i.uv * 16, i.col.a * 255), 0.55), i.at);
}
// Distant trees: one picture of the tree, always turned towards the viewer (or the sun, for shadows).
ModelV card_vs(Model i) {
    float scale = ((i.k >> 10) & 4095) / 1024.0;
    float3 rel = i.at - cam.xyz;
    float2 d = view > 2.5 ? normalize(rel.xz + 1e-3) : -normalize(sun.xz);
    float3 side = float3(-d.y, 0, d.x);
    float3 p = side * i.p.x * scale + float3(0, i.p.y * scale, 0);
    float x = i.uv.x * 32 - 1;
    float3 n = normalize(side * x * 0.8 - float3(d.x, 0, d.y) * 0.5 + float3(0, 0.45, 0));
    float forest = t_mask.SampleLevel(s_map, map_uv(i.at.xz), 0).r;
    float low = 1 - i.uv.y * 16;
    return faded(emit(rel + p, n, tinted(i.col, i.k), float3(i.uv * 16 * 0.984 + 0.008, i.col.a * 255), lerp(1, lerp(0.35, 1, low), forest)), i.at);
}
float3 light(float3 c, float3 n, float3 rel, float s, float leaf) {
    float ndl = dot(n, sun.xyz), v = saturate(dot(normalize(rel), sun.xyz));
    float direct = lerp(saturate(ndl), saturate(ndl * 0.65 + 0.35), leaf);
    float3 through = float3(1.1, 1.15, 0.5) * leaf * pow(v, 4) * 0.55;
    return fog(c * (SUN * s * (direct + through) + ambient(n) * (1 + leaf * 0.35)), rel);
}
float4 solid_ps(ModelV i) : SV_Target {
    dissolve(i);
    float3 n = normalize(i.n);
    return grade(light(tex(i.uv.z, i.uv.xy) * i.col, n, i.rel, sunlight(i.rel, n, i.far_sun), 0));
}
float cut(float a, float3 uv) { // keeps leaves from thinning out with distance
    a *= 1 + 0.28 * t_tex.CalculateLevelOfDetail(s_wrap, uv.xy);
    return saturate((a - 0.5) / max(fwidth(a), 0.02) + 0.5);
}
float4 leaf_ps(ModelV i) : SV_Target {
    dissolve(i);
    float4 t = t_tex.Sample(s_wrap, i.uv);
    float a = cut(t.a, i.uv);
    if (a < 0.06) discard;
    float3 n = normalize(i.n);
    return grade(light(t.rgb * t.rgb * i.col, n, i.rel, sunlight(i.rel, n, i.far_sun), 1), a);
}
// A flat picture would shade half of itself, so it looks up shadows from the tree's sunny side.
float4 card_ps(ModelV i) : SV_Target {
    dissolve(i);
    float4 t = t_tex.Sample(s_wrap, i.uv);
    float a = cut(t.a, i.uv);
    if (a < 0.06) discard;
    float3 n = normalize(i.n);
    float s = sunlight(i.rel + sun.xyz * 5, n, i.far_sun) * lerp(0.55, 1, saturate(1.1 - i.uv.y));
    return grade(light(t.rgb * t.rgb * i.col, n, i.rel, s, 1), a);
}
void cut_ps(ModelV i) { if (t_tex.Sample(s_wrap, i.uv).a < 0.4) discard; }

// ---- Bodies that bend. Each vertex follows two bones; they arrive packed in uv. col.a is free for the game.
// grid = the first row of `bones` to use. Above 0 is a figure in front of the whole world with its own light,
// for menus.
struct BodyV { float4 pos : SV_Position; float3 rel : TEXCOORD0; float3 n : NORMAL; float3 b : TEXCOORD1; float3 bn : TEXCOORD2; nointerpolation float kind : TEXCOORD3; float3 dye : COLOR; };
BodyV body_vs(float3 p : POSITION, float4 n : NORMAL, float4 col : COLOR, float2 uv : TEXCOORD) {
    uint two = (uint)round(uv.x * 65535), a = (two & 255) * 3 + (uint)grid, b = (two >> 8) * 3 + (uint)grid;
    float4 r0 = lerp(bones[a], bones[b], uv.y), r1 = lerp(bones[a + 1], bones[b + 1], uv.y), r2 = lerp(bones[a + 2], bones[b + 2], uv.y);
    float4 q = float4(p, 1);
    BodyV o; o.rel = float3(dot(r0, q), dot(r1, q), dot(r2, q));
    o.n = float3(dot(r0.xyz, n.xyz), dot(r1.xyz, n.xyz), dot(r2.xyz, n.xyz));
    o.b = p; o.bn = n.xyz; o.kind = round(col.a * 255); o.dye = col.rgb * col.rgb;
    o.pos = mul(view > 2.5 ? view_proj : shadow[(uint)view], float4(o.rel, 1));
    if (grid > 0) o.pos.z = lerp(o.pos.z, o.pos.w, 0.9); // nearer than anything else, still sorted within itself
    return o;
}
float4 body_ps(BodyV i) : SV_Target {
    float3 n = normalize(i.n), l = grid > 0 ? normalize(normalize(up.xyz) * 0.7 - normalize(right.xyz) * 0.6 - fwd.xyz) : sun.xyz;
    float s = grid > 0 ? 0.8 : sunlight(i.rel, n, 1);
    return grade(fog(i.dye * (SUN * s * saturate(dot(n, l)) + ambient(n)), i.rel));
}

// ---- Detailed models with their own pictures. The normal's w is the layer, and the colour holds the tangent.
struct SkinV { float4 pos : SV_Position; float3 rel : TEXCOORD0; float3 n : NORMAL; float4 t : TANGENT; float2 uv : TEXCOORD1; nointerpolation float layer : TEXCOORD2; };
SkinV gear_vs(Model i) {
    float s, c; sincos((i.k & 1023) * (6.2831853 / 1024), s, c);
    float3x3 r = float3x3(c, 0, s, 0, 1, 0, -s, 0, c);
    SkinV o; o.rel = mul(r, i.p * (((i.k >> 10) & 4095) / 1024.0)) + i.at - cam.xyz;
    o.n = mul(r, i.n.xyz); o.t = float4(mul(r, i.col.rgb * 2 - 1), i.col.a * 2 - 1); o.uv = i.uv; o.layer = round(i.n.w * 127);
    o.pos = mul(view > 2.5 ? view_proj : shadow[(uint)view], float4(o.rel, 1)); return o;
}
float4 skin_ps(SkinV i) : SV_Target {
    float4 a = t_skin.Sample(s_wrap, float3(i.uv, i.layer));
    float2 b = t_skin_detail.Sample(s_wrap, float3(i.uv, i.layer * 2)) * 2 - 1, m = t_skin_detail.Sample(s_wrap, float3(i.uv, i.layer * 2 + 1));
    float3 flat_ = normalize(i.n), t = normalize(i.t.xyz - flat_ * dot(flat_, i.t.xyz)), v = normalize(-i.rel);
    float3 n = normalize(t * b.x + cross(flat_, t) * (i.t.w < 0 ? -1 : 1) * b.y + flat_ * sqrt(saturate(1 - dot(b, b))));
    float3 base = a.rgb * a.rgb, l = grid > 0 ? normalize(normalize(up.xyz) * 0.7 - normalize(right.xyz) * 0.6 - fwd.xyz) : sun.xyz;
    float metal = a.a, rough = clamp(m.x, 0.12, 1), shade = m.y, s = grid > 0 ? 0.8 : sunlight(i.rel, flat_, 1);
    float3 h = normalize(v + l), f0 = lerp(0.04, base, metal);
    float ndl = saturate(dot(n, l)), ndv = saturate(dot(n, v)) + 1e-3, ndh = saturate(dot(n, h)), a2 = rough * rough * rough * rough;
    // Light straight from the sun: a highlight that is wider on rough metal.
    float d = ndh * ndh * (a2 - 1) + 1, k = rough * rough * 0.5;
    float gloss = a2 / (4 * d * d * (ndl * (1 - k) + k) * (ndv * (1 - k) + k));
    float3 f = f0 + (1 - f0) * pow(1 - saturate(dot(v, h)), 5);
    // Light from all round, mirrored in the surface.
    float3 r = reflect(-v, n), around = lerp(sky(float3(r.x, abs(r.y), r.z)) * lerp(0.45, 1, saturate(r.y * 2 + 0.5)), ambient(r), saturate(rough * 1.4));
    float4 e = rough * float4(-1, -0.0275, -0.572, 0.022) + float4(1, 0.0425, 1.04, -0.04);
    float g = min(e.x * e.x, exp2(-9.28 * ndv)) * e.x + e.y; float2 fit = float2(-1.04, 1.04) * g + e.zw;
    float3 c = base * (1 - metal) * (SUN * s * ndl + ambient(n) * 0.98 * shade);
    c += SUN * s * ndl * gloss * f + around * (f0 * fit.x + fit.y) * shade;
    return grade(fog(c, i.rel));
}

// ---- Shapes and letters over the picture. at = left, top, width and height as shares of the screen.
// grid packs what to draw (0 is a plain box, 1 to 31 are icons, then letters), its shade, how solid it is and its hue.
struct InkV { float4 pos : SV_Position; float2 uv : TEXCOORD0; nointerpolation float4 ink : TEXCOORD1; };
InkV ink_vs(uint id : SV_VertexID) {
    float2 q = float2(id == 1 || id > 3, id == 2 || id == 3 || id == 5);
    uint code = (uint)grid; InkV o;
    o.pos = float4((at.xy + q * at.zw) * float2(2, -2) + float2(-1, 1), 1, 1);
    o.ink = float4(code & 255, (code >> 8 & 127) / 127.0, (code >> 15 & 63) / 63.0, code >> 21 & 3);
    if (code >> 23) q = float2(q.y, 1 - q.x); // turned a quarter clockwise
    uint cell = (code & 255) - 32; // 0 is a plain box, 1 a scope, 2 a flash, 3 smoke, letters start at 32 and icons at 128
    o.uv = o.ink.x < 32 || o.ink.x > 127 ? q : (float2(cell % 16, cell / 16) + q) / 16;
    return o;
}
// Looking through a rifle scope: thin crosshairs with thick outer bars, dim towards the rim.
float4 scope(float2 uv) {
    float2 px = (uv - 0.5) / max(fwidth(uv), 1e-6);               // pixels from the middle
    float tall = 1 / max(fwidth(uv.y), 1e-6), r = length(px) / (tall * 0.548); // 1 at the rim
    float2 a = abs(px); float thin = max(tall * 0.00055, 0.5), bar = tall * 0.0045;
    float hair = max(saturate(thin + 0.5 - a.x), saturate(thin + 0.5 - a.y));
    float thick = max(saturate(bar + 0.5 - a.x) * step(tall * 0.324, a.y), saturate(bar + 0.5 - a.y) * step(tall * 0.324, a.x));
    float rim = pow(smoothstep(0.80, 1.0, r), 1.6), dark = max(max(hair * 0.9, thick), max(rim * 0.92, smoothstep(0.996, 1.003, r)));
    float haze = 0.13;
    float al = 1 - (1 - haze) * (1 - dark);
    return float4(float3(0.50, 0.57, 0.66) * haze * (1 - dark) / al, al);
}
float4 ink_ps(InkV i) : SV_Target {
    if (i.ink.x == 1) return scope(i.uv);
    float a = i.ink.z;
    if (i.ink.x == 2) { // a burst with uneven points
        float2 q = i.uv * 2 - 1; float t = atan2(q.y, q.x);
        // A small white heart, thin streaks of different lengths and a faint glow round it all.
        float s = pow(abs(cos(t * 2.5 + i.ink.y * 9)), 9) * (0.55 + 0.45 * sin(t * 3 + i.ink.y * 31)), r = length(q);
        float v = saturate(1 - r / (0.26 + 0.66 * s)), glow = 0.30 * pow(saturate(1 - r), 2.5);
        return float4(lerp(float3(1, 0.50, 0.17), float3(1, 0.95, 0.80), saturate(v * 2)), a * saturate(v * 1.8 + glow));
    }
    if (i.ink.x == 4) { // a ring: a dark track, and a bright arc over the part that is done
        float2 q = i.uv * 2 - 1; float r = length(q), px = fwidth(r), turn = frac(atan2(q.x, -q.y) / 6.2831853 + 1);
        float band = saturate((0.045 - abs(r - 0.86)) / px + 0.5), track = saturate((0.115 - abs(r - 0.86)) / px + 0.5);
        float on = band * saturate((i.ink.y - turn) * 6.2831853 * r / px + 0.5) * (i.ink.y > 0.004);
        return float4(lerp(float3(0.01, 0.01, 0.01), float3(1, 0.985, 0.955), on), a * max(track * 0.55, on));
    }
    static const float3 HUES[4] = { float3(1, 0.965, 0.90), float3(0.80, 0.23, 0.15), float3(0.86, 0.60, 0.30), float3(0.46, 0.70, 0.86) };
    if (i.ink.x == 9) { // a worn plate: uneven, a few long scratches, and a thin edge
        float2 p = i.pos.xy;
        float n = t_tex.SampleLevel(s_wrap, float3(p / 460, NOISE_LAYER), 0).r + 0.5 * t_tex.SampleLevel(s_wrap, float3(p.yx / 97, NOISE_LAYER), 0).r;
        float cut = smoothstep(0.80, 0.90, t_tex.SampleLevel(s_wrap, float3(p.x / 900 + p.y / 5200, p.y / 23, NOISE_LAYER), 0).r);
        float2 e = min(i.uv, 1 - i.uv) / max(fwidth(i.uv), 1e-6); float edge = saturate(1.5 - min(e.x, e.y));
        return float4(HUES[(uint)i.ink.w & 3] * (i.ink.y * (0.55 + 0.65 * n) + 0.012 * cut + 0.055 * edge), a);
    }
    if (i.ink.x > 4 && i.ink.x < 9) { // signs, as the distance inside their outline
        float2 q = i.uv * 2 - 1, m = float2(abs(q.x), -q.y); float d;
        if (i.ink.x == 5) {
            float2 p = m * 1.25 - float2(0, 0.28); float h = atan2(p.x, p.y) / 3.14159, r = length(p);
            d = ((13 * h - 22 * h * h + 10 * h * h * h) / (6 - 5 * h)) * 1.05 - r;
        } else if (i.ink.x == 6) {
            float2 f = q - float2(-0.36, 0), k = q - float2(0.38, 0);
            float tines = min(0.055 - abs(abs(abs(f.x) - 0.10) - 0.10), min(f.y + 0.85, -0.35 - f.y)), root = min(0.255 - abs(f.x), 0.07 - abs(f.y + 0.32)), grip = min(0.075 - abs(f.x), min(f.y + 0.35, 0.85 - f.y));
            float blade = min(min(k.x + 0.08, 0.17 + 0.10 * k.y - k.x), min(k.y + 0.85, 0.12 - k.y)), haft = min(0.08 - abs(k.x), min(k.y - 0.05, 0.85 - k.y));
            d = max(max(max(tines, root), grip), max(blade, haft));
        } else if (i.ink.x == 7) d = max(0.50 - length(m - float2(0, -0.34)), min((0.90 - m.y) * 0.50 - m.x, m.y + 0.12) * 0.90);
        else d = 0.16 - abs(m.y + 0.35 - m.x * 0.62) - 9 * saturate(m.x - 0.80);
        return float4(i.ink.y * HUES[(uint)i.ink.w & 3], a * saturate(d / max(fwidth(q.x), 1e-6) + 0.5));
    }
    float letter = t_font.Sample(s_map, i.uv);
    float4 icon = t_tex.Sample(s_wrap, float3(i.uv, ICON_LAYER + max(i.ink.x - 128, 0)));
    float3 c = i.ink.y * HUES[(uint)i.ink.w & 3];
    if (i.ink.x == 3) a *= smoothstep(1, 0.05, length(i.uv * 2 - 1));
    if (i.ink.x > 127) { a *= saturate(icon.a * 1.5 - 0.2); c = icon.rgb / max(icon.a, 0.3) * i.ink.y; }
    else if (i.ink.x > 31) a *= letter;
    return float4(c, a);
}

// ---- The world drawn at fewer pixels, made as big as the window. A cubic (Catmull-Rom) filter keeps edges crisp, and
// staying between the nearest four colours keeps it from drawing bright lines round them.
// at = the drawn part's width and height, then the window's.
float4 stretch_ps(SkyV i) : SV_Target {
    float2 p = i.pos.xy / at.zw * at.xy, c = floor(p - 0.5) + 0.5, f = p - c;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 xs[4] = { float2(-1, w0.x), float2(0, w1.x), float2(1, w2.x), float2(2, w3.x) };
    float2 ys[4] = { float2(-1, w0.y), float2(0, w1.y), float2(1, w2.y), float2(2, w3.y) };
    float3 sum = 0, low = 1, high = 0;
    [unroll] for (int y = 0; y < 4; y++) [unroll] for (int x = 0; x < 4; x++) {
        float3 s = t_flat.Load(int3(clamp(c + float2(xs[x].x, ys[y].x), 0, at.xy - 1), 0)).rgb;
        sum += s * xs[x].y * ys[y].y;
        if (x > 0 && x < 3 && y > 0 && y < 3) { low = min(low, s); high = max(high, s); }
    }
    return float4(clamp(sum, low, high), 1);
}

// KGS1: ordered per-instance IDs address a centre, local standard deviations,
// snorm orientation (XYZW) and straight display-space RGBA. No billboard texture.
Texture2D<uint4> t_cloud : register(t10);
struct GaussianV {
    float4 pos : SV_Position;
    float2 delta : TEXCOORD0;
    nointerpolation float4 rgba : COLOR0;
};
float3 gaussian_rotate(float4 q, float3 v) {
    return v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w*v);
}
GaussianV gaussian_vs(uint id : INST_KEY, uint vid : SV_VertexID) {
    uint w, h;
    t_cloud.GetDimensions(w,h);
    int3 coord = int3((2*id)%w, (2*id)/w, 0);
    float4 a = asfloat(t_cloud.Load(coord));
    float4 p = mul(view_proj,float4(a.xyz-cam.xyz,1));
    GaussianV o = (GaussianV)0;
    o.pos = float4(2,2,0,1);
    // Behind or well outside the view, the perspective differential diverges:
    // a point metres to the side of the eye could otherwise cover the screen.
    if (p.w < 0.1 || any(abs(p.xy) > 1.30*p.w)) return o;
    uint4 b = t_cloud.Load(coord + int3(1,0,0));
    float3 sigma = float3(a.w, asfloat(b.xy));
    int4 bits = int4(b.z<<24, b.z<<16, b.z<<8, b.z);
    float4 invQ = normalize(float4(bits >> 24)) * float4(-1,-1,-1,1);
    // Project covariance as J R S^2 R^T J^T, including the off-axis terms.
    float2 ndc = p.xy/p.w;
    float3 x = (right.xyz/dot(right.xyz,right.xyz) - ndc.x*fwd.xyz)/p.w;
    float3 y = (up.xyz/dot(up.xyz,up.xyz) - ndc.y*fwd.xyz)/p.w;
    x = gaussian_rotate(invQ,x)*sigma;
    y = gaussian_rotate(invQ,y)*sigma;
    float2 filterWidth = 0.42*at.yz;
    float xx = dot(x,x) + filterWidth.x*filterWidth.x;
    float yy = dot(y,y) + filterWidth.y*filterWidth.y;
    float xy = dot(x,y);
    // Triangular square root maps the unit Gaussian to its projected ellipse.
    float u = sqrt(xx), v = xy/u;
    float2 axisX = float2(u,v), axisY = float2(0,sqrt(max(yy-v*v,1e-12)));
    uint corner = vid < 3 ? vid : (vid == 3 ? 2 : (vid == 4 ? 1 : 3));
    o.delta = (float2(corner&1,corner>>1)*2-1)*2.75;
    o.pos = p;
    o.pos.xy += (axisX*o.delta.x + axisY*o.delta.y)*p.w;
    o.rgba = float4(uint4(b.w,b.w>>8,b.w>>16,b.w>>24)&255)/255.0;
    return o;
}
float4 gaussian_ps(GaussianV i) : SV_Target {
    float a = i.rgba.a * exp(-0.5 * dot(i.delta,i.delta));
    clip(a - 0.004);
    return float4(i.rgba.rgb,a);
}
