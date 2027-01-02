// Khaos: window, input, Direct3D 12 and sound for Windows. Everything else in the engine is Blood.
// Every function returns 0 on success unless noted. Single-threaded: call from the main thread.
#include <windows.h>
#include <windowsx.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <xaudio2.h>
#include <xapo.h>
#include <xaudio2fx.h>
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FRAMES 2
#define SAMPLES 4
#define MAX_MESHES 4096
#define SHADOWS 3            // shadow maps, near to far; also the first views in a frame
#define SHADOW_SIZE 2048
#define MAX_INSTANCES 1048576
#define CONST_BYTES 4096
#define COLOR_FMT DXGI_FORMAT_R8G8B8A8_UNORM
#define DEPTH_FMT DXGI_FORMAT_D32_FLOAT
#define SAFE_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define TRY(e) do { HRESULT hr_ = (e); if (FAILED(hr_)) { \
    fprintf(stderr, "khaos: %s:%d failed 0x%08lx\n", __FILE__, __LINE__, (unsigned long)hr_); return -1; } } while (0)

// These structs mirror khaos.blood.
typedef struct { uint32_t keys[8]; float mouse_dx, mouse_dy; uint32_t width, height; float mouse_x, mouse_y, wheel; } EngInput;
typedef struct { float px, py, pz; uint32_t normal, color, uv; } EngVertex;
typedef struct { float x, y, z; uint32_t key; } EngInstance;
typedef struct { uint32_t view, pipe, mesh, first, count; float x, y, z, w, grid; } EngDraw;
typedef struct { float x, y, z, r; } Ball;
// A big mesh is cut into runs of CHUNK indices, in the order they came, and only the runs in sight are drawn.
// Each run also has simpler versions, for when what they leave out is too small to see.
enum { CHUNK = 128 * 3, GROUP = 16, CHUNKED_FROM = 64 * CHUNK, LEVELS = 5 };
typedef struct { Ball ball; UINT first[LEVELS], count[LEVELS]; } Chunk;
typedef struct { ID3D12Resource *buf; D3D12_VERTEX_BUFFER_VIEW vbv; D3D12_INDEX_BUFFER_VIEW ibv; UINT count, chunks; Chunk *chunk; Ball *group; } Mesh;
// Points this close together become one, in metres.
static const float MERGE[LEVELS] = { 0, 0.01f, 0.025f, 0.06f, 0.16f };

enum { SRV_COUNT = 10, FLAT = 9, MAX_PIPES = 64 };
typedef struct { char vs[48], ps[48]; int flags; ID3D12PipelineState *pso; } Pipe;
static struct {
    HWND hwnd; bool quit, captured, grab, scan; uint32_t down[8], tapped[8]; LONG mdx, mdy; float wheel; RECT windowed;
    UINT w, h, frame; bool resized;
    ID3D12Device *dev; ID3D12CommandQueue *queue; IDXGISwapChain3 *swap;
    ID3D12CommandAllocator *alloc[FRAMES]; ID3D12GraphicsCommandList *list;
    ID3D12DescriptorHeap *rtv_heap, *dsv_heap; ID3D12Resource *back[FRAMES], *color, *depth, *flat; float scale; // `flat` is the world drawn at `scale`, before it is stretched
    ID3D12RootSignature *root; Pipe pipe[MAX_PIPES]; UINT pipes; char *shader; size_t shader_len;
    ID3D12DescriptorHeap *srv_heap; ID3D12Resource *shadow, *tex[SRV_COUNT], *stream[FRAMES]; uint8_t *stream_at[FRAMES];
    ID3D12QueryHeap *query; ID3D12Resource *query_buf; UINT64 tick_rate; float gpu_ms;
    ID3D12Fence *fence; HANDLE event; UINT64 next, pending[FRAMES];
    Mesh mesh[MAX_MESHES]; UINT mesh_count; char gpu[128];
} g;

static const char CORE[] = {
#embed "khaos.hlsl"
};
static const char CORE_ONLY[] = "#include \"khaos.hlsl\"\n"; // for a game without shaders of its own

// Keys and mouse buttons are Windows virtual key numbers, one bit each. A press is kept in `tapped` until the
// next `eng_pump`, so a quick tap between two frames still counts.
static void press(WPARAM k) { if (k < 256) { g.down[k / 32] |= 1u << (k % 32); g.tapped[k / 32] |= 1u << (k % 32); } }

// Hides the mouse and keeps it in the window, or gives it back.
static void capture(bool on) {
    if (on == g.captured) return;
    g.captured = on; ShowCursor(!on);
    RECT r; GetClientRect(g.hwnd, &r); MapWindowPoints(g.hwnd, NULL, (POINT *)&r, 2);
    ClipCursor(on ? &r : NULL);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: case WM_DESTROY: g.quit = true; return 0;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED && LOWORD(l) && HIWORD(l)) { g.w = LOWORD(l); g.h = HIWORD(l); g.resized = true; }
        return 0;
    case WM_LBUTTONDOWN:
        if (g.grab && !g.captured) capture(true); // this click only takes hold of the mouse
        else { press(VK_LBUTTON); SetCapture(h); }
        return 0;
    case WM_LBUTTONUP:
        g.down[0] &= ~(1u << VK_LBUTTON); ReleaseCapture();
        return 0;
    case WM_RBUTTONDOWN: press(VK_RBUTTON); return 0;
    case WM_MBUTTONDOWN: press(VK_MBUTTON); return 0;
    case WM_XBUTTONDOWN: press(GET_XBUTTON_WPARAM(w) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2); return TRUE;
    case WM_MOUSEWHEEL: g.wheel += (float)GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA; return 0;
    case WM_SETFOCUS: g.scan = true; return 0; // keys may have been held down before this
    case WM_KILLFOCUS:
        capture(false); memset(g.down, 0, sizeof g.down);
        return 0;
    case WM_KEYDOWN: press(w); return 0;
    case WM_SYSKEYDOWN: // with Alt down. Alt+Tab and Alt+F4 are for Windows, not the game.
        if (w != VK_TAB && w != VK_F4) press(w);
        break;
    // Alt is a game key: don't let it open the window's menu, which would freeze the game.
    case WM_SYSCOMMAND: if ((w & 0xFFF0) == SC_KEYMENU) return 0; break;
    case WM_INPUT: {
        RAWINPUT ri; UINT n = sizeof ri;
        if (g.captured && GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &n, sizeof(RAWINPUTHEADER)) != (UINT)-1
            && ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
            g.mdx += ri.data.mouse.lLastX; g.mdy += ri.data.mouse.lLastY;
        }
        break; }
    }
    return DefWindowProcW(h, m, w, l);
}

// In C, these two methods return their struct through a hidden pointer, which the header gets wrong.
typedef void (STDMETHODCALLTYPE *CpuStart)(ID3D12DescriptorHeap *, D3D12_CPU_DESCRIPTOR_HANDLE *);
typedef void (STDMETHODCALLTYPE *GpuStart)(ID3D12DescriptorHeap *, D3D12_GPU_DESCRIPTOR_HANDLE *);
static D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle(ID3D12DescriptorHeap *heap, UINT i, D3D12_DESCRIPTOR_HEAP_TYPE t) {
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    ((CpuStart)(void *)heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(heap, &h);
    h.ptr += (SIZE_T)i * ID3D12Device_GetDescriptorHandleIncrementSize(g.dev, t);
    return h;
}
static D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT i) { return cpu_handle(g.rtv_heap, i, D3D12_DESCRIPTOR_HEAP_TYPE_RTV); }
static D3D12_CPU_DESCRIPTOR_HANDLE dsv(UINT i) { return cpu_handle(g.dsv_heap, i, D3D12_DESCRIPTOR_HEAP_TYPE_DSV); }

static int wait_for(UINT64 v) {
    if (ID3D12Fence_GetCompletedValue(g.fence) < v) {
        TRY(ID3D12Fence_SetEventOnCompletion(g.fence, v, g.event));
        if (WaitForSingleObject(g.event, 10000) != WAIT_OBJECT_0) { fprintf(stderr, "khaos: GPU timed out\n"); return -1; }
    }
    return 0;
}
static int submit(UINT64 *mark) {
    TRY(ID3D12GraphicsCommandList_Close(g.list));
    ID3D12CommandList *l[] = { (ID3D12CommandList *)g.list };
    ID3D12CommandQueue_ExecuteCommandLists(g.queue, 1, l);
    TRY(ID3D12CommandQueue_Signal(g.queue, g.fence, ++g.next));
    *mark = g.next;
    return 0;
}
static int begin(void) {
    if (wait_for(g.pending[g.frame])) return -1;
    if (g.query_buf && g.pending[g.frame]) {
        UINT64 *t = NULL; D3D12_RANGE rd = { g.frame * 16, g.frame * 16 + 16 }, none = { 0, 0 };
        TRY(ID3D12Resource_Map(g.query_buf, 0, &rd, (void **)&t));
        t += g.frame * 2;
        if (t[1] > t[0]) g.gpu_ms = (float)((double)(t[1] - t[0]) * 1000.0 / (double)g.tick_rate);
        ID3D12Resource_Unmap(g.query_buf, 0, &none);
    }
    TRY(ID3D12CommandAllocator_Reset(g.alloc[g.frame]));
    TRY(ID3D12GraphicsCommandList_Reset(g.list, g.alloc[g.frame], NULL));
    return 0;
}
static void barrier(ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x = { .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b } };
    ID3D12GraphicsCommandList_ResourceBarrier(g.list, 1, &x);
}
static int make_buffer(UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES st, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES hp = { .Type = type };
    D3D12_RESOURCE_DESC d = { .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = size, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = { 1, 0 }, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR };
    TRY(ID3D12Device_CreateCommittedResource(g.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, st, NULL, &IID_ID3D12Resource, (void **)out));
    return 0;
}
static int make_target(DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flag, D3D12_RESOURCE_STATES st, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES hp = { .Type = D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC d = { .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = g.w, .Height = g.h,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = f, .SampleDesc = { SAMPLES, 0 }, .Flags = flag };
    D3D12_CLEAR_VALUE cv = { .Format = f }; // colour black, depth 0 = far (reversed depth)
    TRY(ID3D12Device_CreateCommittedResource(g.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, st, &cv, &IID_ID3D12Resource, (void **)out));
    return 0;
}
static int make_targets(void) {
    for (UINT i = 0; i < FRAMES; i++) {
        TRY(IDXGISwapChain3_GetBuffer(g.swap, i, &IID_ID3D12Resource, (void **)&g.back[i]));
    }
    if (make_target(COLOR_FMT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &g.color)) return -1;
    if (make_target(DEPTH_FMT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, &g.depth)) return -1;
    ID3D12Device_CreateRenderTargetView(g.dev, g.color, NULL, rtv(0));
    ID3D12Device_CreateDepthStencilView(g.dev, g.depth, NULL, dsv(0));
    return 0;
}
static int resize(void) {
    if (wait_for(g.next)) return -1;
    for (UINT i = 0; i < FRAMES; i++) SAFE_RELEASE(g.back[i]);
    SAFE_RELEASE(g.color); SAFE_RELEASE(g.depth); SAFE_RELEASE(g.flat);
    TRY(IDXGISwapChain3_ResizeBuffers(g.swap, FRAMES, g.w, g.h, COLOR_FMT, 0));
    g.resized = false;
    return make_targets();
}
// Lets a game's shader say `#include "khaos.hlsl"`.
static HRESULT STDMETHODCALLTYPE include_open(ID3DInclude *me, D3D_INCLUDE_TYPE t, LPCSTR name, LPCVOID parent, LPCVOID *data, UINT *bytes) {
    (void)me; (void)t; (void)parent;
    if (strcmp(name, "khaos.hlsl")) return E_FAIL;
    *data = CORE; *bytes = sizeof CORE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE include_close(ID3DInclude *me, LPCVOID data) { (void)me; (void)data; return S_OK; }
static ID3DIncludeVtbl INCLUDE_CALLS = { include_open, include_close };
static ID3DInclude INCLUDE = { &INCLUDE_CALLS };

static int compile(const char *entry, const char *target, ID3DBlob **out) {
    ID3DBlob *err = NULL;
    HRESULT hr = D3DCompile(g.shader ? g.shader : CORE_ONLY, g.shader ? g.shader_len : sizeof CORE_ONLY - 1, "game.hlsl", NULL, &INCLUDE, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
    if (FAILED(hr)) fprintf(stderr, "khaos: shader %s: %s\n", entry, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
    SAFE_RELEASE(err);
    return FAILED(hr) ? -1 : 0;
}
enum { DEPTH_WRITE = 1, INSTANCED = 2, CUTOUT = 4, SHADOW = 8, NO_MESH = 16, BLEND = 32 };
// The order matches `khaos.Pipe`. They are compiled when they are first used.
static const struct { const char *vs, *ps; int flags; } PIPES[] = {
    { "land_vs", "land_ps", DEPTH_WRITE },
    { "model_vs", "solid_ps", DEPTH_WRITE | INSTANCED },
    { "model_vs", "leaf_ps", DEPTH_WRITE | INSTANCED | CUTOUT },
    { "card_vs", "card_ps", DEPTH_WRITE | INSTANCED | CUTOUT },
    { "water_vs", "water_ps", DEPTH_WRITE },
    { "sky_vs", "sky_ps", NO_MESH },
    { "land_vs", NULL, DEPTH_WRITE | SHADOW },
    { "model_vs", NULL, DEPTH_WRITE | SHADOW | INSTANCED },
    { "model_vs", "cut_ps", DEPTH_WRITE | SHADOW | INSTANCED | CUTOUT },
    { "card_vs", "cut_ps", DEPTH_WRITE | SHADOW | INSTANCED | CUTOUT },
    { "body_vs", "body_ps", DEPTH_WRITE },
    { "body_vs", NULL, DEPTH_WRITE | SHADOW },
    { "ink_vs", "ink_ps", NO_MESH | BLEND },
    { "gear_vs", "skin_ps", DEPTH_WRITE | INSTANCED },
    { "gear_vs", NULL, DEPTH_WRITE | SHADOW | INSTANCED },
    { "sky_vs", "stretch_ps", NO_MESH },
};
enum { STRETCH = sizeof PIPES / sizeof *PIPES - 1 };
enum { BUILT_IN = sizeof PIPES / sizeof *PIPES };

static int make_pipeline(UINT k) {
    Pipe *me = &g.pipe[k]; int fl = me->flags; ID3DBlob *v = NULL, *p = NULL;
    if (compile(me->vs, "vs_5_1", &v)) return -1;
    if (*me->ps && compile(me->ps, "ps_5_1", &p)) { SAFE_RELEASE(v); return -1; }
    static const D3D12_INPUT_ELEMENT_DESC il[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R8G8B8A8_SNORM, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "INST_POS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
        { "INST_KEY", 0, DXGI_FORMAT_R32_UINT, 1, 12, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 } };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = { .pRootSignature = g.root,
        .VS = { ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v) },
        .SampleMask = UINT_MAX, .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
        .DSVFormat = DEPTH_FMT, .SampleDesc = { fl & SHADOW ? 1 : SAMPLES, 0 } };
    if (p) d.PS = (D3D12_SHADER_BYTECODE){ ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p) };
    if (!(fl & SHADOW)) { d.NumRenderTargets = 1; d.RTVFormats[0] = COLOR_FMT; d.BlendState.AlphaToCoverageEnable = (fl & CUTOUT) != 0; }
    if (fl & BLEND) d.BlendState.RenderTarget[0] = (D3D12_RENDER_TARGET_BLEND_DESC){ .BlendEnable = TRUE,
        .SrcBlend = D3D12_BLEND_SRC_ALPHA, .DestBlend = D3D12_BLEND_INV_SRC_ALPHA, .BlendOp = D3D12_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D12_BLEND_ZERO, .DestBlendAlpha = D3D12_BLEND_ONE, .BlendOpAlpha = D3D12_BLEND_OP_ADD };
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.RasterizerState = (D3D12_RASTERIZER_DESC){ .FillMode = D3D12_FILL_MODE_SOLID,
        .CullMode = fl & (CUTOUT | NO_MESH) ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK, .FrontCounterClockwise = TRUE,
        .DepthBias = fl & SHADOW ? 40 : 0, .SlopeScaledDepthBias = fl & SHADOW ? 1.8f : 0,
        .DepthClipEnable = !(fl & SHADOW), .MultisampleEnable = !(fl & SHADOW) };
    if (!(fl & NO_MESH)) d.InputLayout = (D3D12_INPUT_LAYOUT_DESC){ il, fl & INSTANCED ? 6 : 4 };
    d.DepthStencilState = (D3D12_DEPTH_STENCIL_DESC){ .DepthEnable = TRUE,
        .DepthWriteMask = fl & DEPTH_WRITE ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = fl & SHADOW ? D3D12_COMPARISON_FUNC_LESS : D3D12_COMPARISON_FUNC_GREATER_EQUAL };
    HRESULT hr = ID3D12Device_CreateGraphicsPipelineState(g.dev, &d, &IID_ID3D12PipelineState, (void **)&me->pso);
    SAFE_RELEASE(v); SAFE_RELEASE(p);
    TRY(hr);
    return 0;
}
static int make_root(void) {
    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, SRV_COUNT, 0, 0, 0 };
    D3D12_ROOT_PARAMETER rp[] = {
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .Descriptor = { 0, 0 } },
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = { 1, 0, 6 } },
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = { 1, &range } } };
    D3D12_STATIC_SAMPLER_DESC ss[4] = {
        { .Filter = D3D12_FILTER_ANISOTROPIC, .MaxAnisotropy = 8, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP },
        { .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_MIRROR, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_MIRROR },
        { .Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
        { .Filter = D3D12_FILTER_ANISOTROPIC, .MaxAnisotropy = 2, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP } };
    for (UINT i = 0; i < 4; i++) {
        ss[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; ss[i].MaxLOD = D3D12_FLOAT32_MAX; ss[i].ShaderRegister = i;
        ss[i].ComparisonFunc = i == 2 ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_NEVER;
    }
    D3D12_ROOT_SIGNATURE_DESC rs = { 3, rp, 4, ss, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ID3DBlob *blob = NULL;
    TRY(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
    HRESULT hr = ID3D12Device_CreateRootSignature(g.dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&g.root);
    SAFE_RELEASE(blob);
    TRY(hr);
    return 0;
}
static void make_view(UINT slot, ID3D12Resource *r, DXGI_FORMAT f, UINT layers, UINT mips) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d = { .Format = f, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING };
    if (layers) { d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY; d.Texture2DArray.MipLevels = mips; d.Texture2DArray.ArraySize = layers; }
    else { d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; d.Texture2D.MipLevels = mips; }
    ID3D12Device_CreateShaderResourceView(g.dev, r, &d, cpu_handle(g.srv_heap, slot, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV));
}
static int make_frame_data(void) {
    D3D12_HEAP_PROPERTIES hp = { .Type = D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC d = { .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = SHADOW_SIZE, .Height = SHADOW_SIZE,
        .DepthOrArraySize = SHADOWS, .MipLevels = 1, .Format = DXGI_FORMAT_R32_TYPELESS, .SampleDesc = { 1, 0 }, .Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL };
    D3D12_CLEAR_VALUE cv = { .Format = DEPTH_FMT, .DepthStencil = { 1, 0 } };
    TRY(ID3D12Device_CreateCommittedResource(g.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv, &IID_ID3D12Resource, (void **)&g.shadow));
    for (UINT i = 0; i < SHADOWS; i++) {
        D3D12_DEPTH_STENCIL_VIEW_DESC v = { .Format = DEPTH_FMT, .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY, .Texture2DArray = { 0, i, 1 } };
        ID3D12Device_CreateDepthStencilView(g.dev, g.shadow, &v, dsv(1 + i));
    }
    make_view(3, g.shadow, DXGI_FORMAT_R32_FLOAT, SHADOWS, 1);
    D3D12_RANGE none = { 0, 0 };
    for (UINT i = 0; i < FRAMES; i++) { // constants first, then this frame's instances
        if (make_buffer(CONST_BYTES + MAX_INSTANCES * sizeof(EngInstance), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &g.stream[i])) return -1;
        TRY(ID3D12Resource_Map(g.stream[i], 0, &none, (void **)&g.stream_at[i]));
    }
    D3D12_QUERY_HEAP_DESC q = { .Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = FRAMES * 2 };
    TRY(ID3D12Device_CreateQueryHeap(g.dev, &q, &IID_ID3D12QueryHeap, (void **)&g.query));
    if (make_buffer(FRAMES * 16, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, &g.query_buf)) return -1;
    TRY(ID3D12CommandQueue_GetTimestampFrequency(g.queue, &g.tick_rate));
    return 0;
}
static int make_device(IDXGIFactory4 *f) {
    // Adapter 0 can be the integrated GPU, so take the hardware adapter with the most video memory.
    IDXGIAdapter1 *best = NULL, *a = NULL; SIZE_T mem = 0;
    for (UINT i = 0; IDXGIFactory4_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > mem) {
            mem = d.DedicatedVideoMemory; SAFE_RELEASE(best); best = a;
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, g.gpu, sizeof g.gpu, NULL, NULL);
        } else SAFE_RELEASE(a);
    }
    if (!best) { fprintf(stderr, "khaos: no hardware GPU found\n"); return -1; }
    HRESULT hr = D3D12CreateDevice((IUnknown *)best, D3D_FEATURE_LEVEL_12_0, &IID_ID3D12Device, (void **)&g.dev);
    SAFE_RELEASE(best);
    TRY(hr);
    return 0;
}

static void set_pipe(Pipe *p, const char *vs, const char *ps, int flags) {
    snprintf(p->vs, sizeof p->vs, "%s", vs); snprintf(p->ps, sizeof p->ps, "%s", ps ? ps : ""); p->flags = flags;
}
static int make_stand_ins(void);

int32_t eng_open(const uint8_t *title, size_t len, uint32_t w, uint32_t h, bool visible) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t name[128] = { 0 };
    MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)(len < 127 ? len : 127), name, 127);
    WNDCLASSW wc = { .lpfnWndProc = wndproc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"KhaosWindow",
        .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW) };
    RegisterClassW(&wc);
    RECT r = { 0, 0, (LONG)w, (LONG)h };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g.w = w; g.h = h;
    g.hwnd = CreateWindowW(L"KhaosWindow", name, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (!g.hwnd) return -1;
    RAWINPUTDEVICE rid = { 1, 2, 0, g.hwnd };
    RegisterRawInputDevices(&rid, 1, sizeof rid);

    IDXGIFactory4 *f = NULL; IDXGISwapChain1 *sc = NULL;
    TRY(CreateDXGIFactory2(0, &IID_IDXGIFactory4, (void **)&f));
    if (make_device(f)) return -1;
    D3D12_COMMAND_QUEUE_DESC qd = { .Type = D3D12_COMMAND_LIST_TYPE_DIRECT };
    TRY(ID3D12Device_CreateCommandQueue(g.dev, &qd, &IID_ID3D12CommandQueue, (void **)&g.queue));
    DXGI_SWAP_CHAIN_DESC1 sd = { .Width = g.w, .Height = g.h, .Format = COLOR_FMT, .SampleDesc = { 1, 0 },
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = FRAMES, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD };
    TRY(IDXGIFactory4_CreateSwapChainForHwnd(f, (IUnknown *)g.queue, g.hwnd, &sd, NULL, NULL, &sc));
    TRY(IDXGISwapChain1_QueryInterface(sc, &IID_IDXGISwapChain3, (void **)&g.swap));
    SAFE_RELEASE(sc); SAFE_RELEASE(f);
    D3D12_DESCRIPTOR_HEAP_DESC rh = { .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1 };
    D3D12_DESCRIPTOR_HEAP_DESC dh = { .Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1 + SHADOWS };
    D3D12_DESCRIPTOR_HEAP_DESC sh = { .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = SRV_COUNT, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
    TRY(ID3D12Device_CreateDescriptorHeap(g.dev, &sh, &IID_ID3D12DescriptorHeap, (void **)&g.srv_heap));
    TRY(ID3D12Device_CreateDescriptorHeap(g.dev, &rh, &IID_ID3D12DescriptorHeap, (void **)&g.rtv_heap));
    TRY(ID3D12Device_CreateDescriptorHeap(g.dev, &dh, &IID_ID3D12DescriptorHeap, (void **)&g.dsv_heap));
    TRY(ID3D12Device_CreateFence(g.dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&g.fence));
    g.event = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (UINT i = 0; i < FRAMES; i++)
        TRY(ID3D12Device_CreateCommandAllocator(g.dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&g.alloc[i]));
    TRY(ID3D12Device_CreateCommandList(g.dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.alloc[0], NULL, &IID_ID3D12GraphicsCommandList, (void **)&g.list));
    TRY(ID3D12GraphicsCommandList_Close(g.list));

    if (make_root() || make_frame_data() || make_stand_ins()) return -1;
    for (UINT i = 0; i < BUILT_IN; i++) set_pipe(&g.pipe[i], PIPES[i].vs, PIPES[i].ps, PIPES[i].flags);
    g.pipes = BUILT_IN;
    if (make_targets()) return -1;
    if (visible) ShowWindow(g.hwnd, SW_SHOW);
    return 0;
}

// The game's own shaders, as HLSL that includes "khaos.hlsl". Call this before anything is drawn.
int32_t eng_shader(const uint8_t *text, size_t n) {
    char *copy = malloc(n + 1);
    if (!copy) return -1;
    memcpy(copy, text, n); copy[n] = 0;
    free(g.shader); g.shader = copy; g.shader_len = n;
    return 0;
}

// Adds a pipe, or changes number `at` when that is below the count. Compiles it at once. An empty `ps` draws depth
// only. The flags are the ones above `PIPES`. Returns the pipe's number, or -1.
int32_t eng_pipe(uint32_t at, const uint8_t *vs, size_t nv, const uint8_t *ps, size_t np, uint32_t flags) {
    if (at >= g.pipes) at = g.pipes;
    if (at == MAX_PIPES || !nv || nv >= sizeof g.pipe[0].vs || np >= sizeof g.pipe[0].ps) return -1;
    char v[48] = { 0 }, p[48] = { 0 };
    memcpy(v, vs, nv); if (np) memcpy(p, ps, np);
    if (wait_for(g.next)) return -1;
    SAFE_RELEASE(g.pipe[at].pso);
    set_pipe(&g.pipe[at], v, p, (int)flags);
    if (make_pipeline(at)) return -1;
    if (at == g.pipes) g.pipes++;
    return (int32_t)at;
}

int32_t eng_warm(void) {
    for (UINT i = 0; i < g.pipes; i++) if (!g.pipe[i].pso && make_pipeline(i)) return -1;
    return 0;
}

// The name of the graphics card. Returns its length.
int32_t eng_card(uint8_t *out, size_t n) {
    size_t len = strlen(g.gpu); if (len > n) len = n;
    memcpy(out, g.gpu, len); return (int32_t)len;
}

// Returns 1 while the window is open, 0 once it should close.
int32_t eng_pump(EngInput *in) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    bool front = GetForegroundWindow() == g.hwnd;
    if (!front) memset(g.down, 0, sizeof g.down);
    // Only keys that went down are asked about, and a key let go while another window had the focus never sticks.
    for (UINT i = 1; front && i < 255; i++) {
        uint32_t bit = 1u << (i % 32);
        if (i == VK_LBUTTON || !(g.scan || g.down[i / 32] & bit)) continue;
        if (GetAsyncKeyState((int)i) & 0x8000) g.down[i / 32] |= bit; else g.down[i / 32] &= ~bit;
    }
    if (front) g.scan = false;
    POINT p = { 0, 0 };
    if (GetCursorPos(&p)) ScreenToClient(g.hwnd, &p);
    *in = (EngInput){ .mouse_dx = (float)g.mdx, .mouse_dy = (float)g.mdy, .width = g.w, .height = g.h, .mouse_x = (float)p.x, .mouse_y = (float)p.y, .wheel = g.wheel };
    for (int i = 0; i < 8; i++) in->keys[i] = g.down[i] | g.tapped[i];
    g.mdx = g.mdy = 0; g.wheel = 0; memset(g.tapped, 0, sizeof g.tapped);
    return !g.quit;
}

// Uploads a mesh to video memory. Returns its id, or -1.
static Ball ball_of(const float lo[3], const float hi[3]) {
    float x = hi[0] - lo[0], y = hi[1] - lo[1], z = hi[2] - lo[2];
    return (Ball){ (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2, sqrtf(x * x + y * y + z * z) / 2 };
}
// Points in one square of a grid that face the same way and look the same become the first of them. Triangles that
// have shrunk to nothing are left out.
static UINT simplify(const EngVertex *v, const uint32_t *ix, UINT n, float cell, uint32_t *out) {
    static struct { int32_t x, y, z; uint32_t look, point, stamp; } seen[1024];
    static uint32_t stamp;
    stamp++;
    uint32_t to[CHUNK]; UINT kept = 0;
    for (UINT i = 0; i < n; i++) {
        const EngVertex *p = &v[ix[i]];
        uint32_t look = p->color >> 24;
        for (int k = 0; k < 3; k++) { int8_t c = (int8_t)(p->normal >> (8 * k)); look = look * 3 + (c > 48 ? 2u : c < -48 ? 1u : 0u); }
        int32_t x = (int32_t)floorf(p->px / cell), y = (int32_t)floorf(p->py / cell), z = (int32_t)floorf(p->pz / cell);
        uint32_t h = ((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u ^ look * 2654435761u); h ^= h >> 15;
        for (;; h++) {
            h &= 1023;
            if (seen[h].stamp != stamp) { seen[h].x = x; seen[h].y = y; seen[h].z = z; seen[h].look = look; seen[h].point = ix[i]; seen[h].stamp = stamp; break; }
            if (seen[h].x == x && seen[h].y == y && seen[h].z == z && seen[h].look == look) break;
        }
        to[i] = seen[h].point;
    }
    for (UINT i = 0; i + 2 < n; i += 3) {
        if (to[i] == to[i + 1] || to[i] == to[i + 2] || to[i + 1] == to[i + 2]) continue;
        for (int k = 0; k < 3; k++) out[kept++] = to[i + (UINT)k];
    }
    return kept;
}
// Fills in the runs, and `all` with the indices of every level.
static bool cut_up(Mesh *m, const EngVertex *v, size_t nv, const uint32_t *ix, uint32_t **all, UINT *total) {
    UINT n = (m->count + CHUNK - 1) / CHUNK, at = m->count;
    for (UINT i = 0; i < m->count; i++) if (ix[i] >= nv) return false;
    m->chunk = calloc(n, sizeof *m->chunk); m->group = calloc((n + GROUP - 1) / GROUP, sizeof *m->group);
    uint32_t *out = malloc((size_t)m->count * LEVELS * sizeof *out);
    if (!m->chunk || !m->group || !out) { free(m->chunk); free(m->group); free(out); m->chunk = NULL; m->group = NULL; return false; }
    memcpy(out, ix, m->count * sizeof *ix);
    float glo[3] = { 0 }, ghi[3] = { 0 };
    for (UINT c = 0; c < n; c++) {
        UINT first = c * CHUNK, count = m->count - first < CHUNK ? m->count - first : CHUNK;
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        for (UINT i = first; i < first + count; i++) {
            const float *p = &v[ix[i]].px;
            for (int k = 0; k < 3; k++) { if (p[k] < lo[k]) lo[k] = p[k]; if (p[k] > hi[k]) hi[k] = p[k]; }
        }
        for (int k = 0; k < 3; k++) { if (c % GROUP == 0 || lo[k] < glo[k]) glo[k] = lo[k]; if (c % GROUP == 0 || hi[k] > ghi[k]) ghi[k] = hi[k]; }
        m->chunk[c].ball = ball_of(lo, hi); m->group[c / GROUP] = ball_of(glo, ghi);
        m->chunk[c].first[0] = first; m->chunk[c].count[0] = count;
    }
    for (int l = 1; l < LEVELS; l++) for (UINT c = 0; c < n; c++) {
        Chunk *k = &m->chunk[c];
        k->first[l] = at; k->count[l] = simplify(v, ix + k->first[0], k->count[0], MERGE[l], out + at);
        at += k->count[l];
    }
    m->chunks = n; *all = out; *total = at;
    return true;
}

int32_t eng_mesh(const EngVertex *v, size_t nv, const uint32_t *ix, size_t ni) {
    if (g.mesh_count == MAX_MESHES || nv == 0 || ni == 0) return -1;
    Mesh m = { .count = (UINT)ni }; uint32_t *all = NULL; UINT total = 0;
    if (ni >= CHUNKED_FROM && ni < UINT32_MAX / LEVELS / 4 && cut_up(&m, v, nv, ix, &all, &total)) { ix = all; ni = total; }
    UINT64 vs = nv * sizeof *v, is = ni * sizeof *ix;
    if (vs + is > UINT32_MAX) { free(all); return -1; }
    ID3D12Resource *up = NULL;
    if (make_buffer(vs + is, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &up)) return -1;
    if (make_buffer(vs + is, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, &m.buf)) { SAFE_RELEASE(up); return -1; }
    uint8_t *p = NULL;
    D3D12_RANGE no_read = { 0, 0 };
    TRY(ID3D12Resource_Map(up, 0, &no_read, (void **)&p));
    memcpy(p, v, vs); memcpy(p + vs, ix, is); free(all);
    ID3D12Resource_Unmap(up, 0, NULL);
    if (begin()) return -1;
    ID3D12GraphicsCommandList_CopyBufferRegion(g.list, m.buf, 0, up, 0, vs + is);
    if (submit(&g.pending[g.frame]) || wait_for(g.next)) return -1;
    SAFE_RELEASE(up);
    D3D12_GPU_VIRTUAL_ADDRESS at = ID3D12Resource_GetGPUVirtualAddress(m.buf);
    m.vbv = (D3D12_VERTEX_BUFFER_VIEW){ at, (UINT)vs, sizeof *v };
    m.ibv = (D3D12_INDEX_BUFFER_VIEW){ at + vs, (UINT)is, DXGI_FORMAT_R32_UINT };
    g.mesh[g.mesh_count] = m;
    return (int32_t)g.mesh_count++;
}

// Gives the points of a mesh new values. There have to be as many as before, and they are joined up in the same way.
// Nothing may be half drawn, so it waits for the graphics card; do it when something changes, not in every frame.
int32_t eng_reshape(uint32_t mesh, const EngVertex *v, size_t nv) {
    if (mesh >= g.mesh_count || nv == 0 || nv * sizeof *v != g.mesh[mesh].vbv.SizeInBytes) return -1;
    UINT64 size = nv * sizeof *v;
    ID3D12Resource *up = NULL; uint8_t *p = NULL; D3D12_RANGE none = { 0, 0 };
    if (make_buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &up)) return -1;
    TRY(ID3D12Resource_Map(up, 0, &none, (void **)&p));
    memcpy(p, v, size);
    ID3D12Resource_Unmap(up, 0, NULL);
    if (wait_for(g.next) || begin()) return -1;
    ID3D12GraphicsCommandList_CopyBufferRegion(g.list, g.mesh[mesh].buf, 0, up, 0, size);
    if (submit(&g.pending[g.frame]) || wait_for(g.next)) return -1;
    SAFE_RELEASE(up);
    return 0;
}

// Creates texture `slot` from tightly packed pixels: for each layer, every mip from large to small.
// Block formats come in squares of 4 pixels, so there `bpp` is the bytes in a row of a pixel's width (4 a pixel).
static int upload_texture(UINT slot, DXGI_FORMAT f, UINT bpp, UINT size, UINT layers, UINT mips, const uint8_t *src) {
    D3D12_HEAP_PROPERTIES hp = { .Type = D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC d = { .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = size, .Height = size,
        .DepthOrArraySize = (UINT16)(layers ? layers : 1), .MipLevels = (UINT16)mips, .Format = f, .SampleDesc = { 1, 0 } };
    SAFE_RELEASE(g.tex[slot]);
    TRY(ID3D12Device_CreateCommittedResource(g.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&g.tex[slot]));
    // For BC textures bpp denotes bytes per block, not per texel.
    UINT block = (f == DXGI_FORMAT_BC3_UNORM || f == DXGI_FORMAT_BC7_UNORM || f == DXGI_FORMAT_BC5_UNORM) ? 4 : 1;
    UINT64 total = 0;
    for (UINT m = 0; m < mips; m++) {
        UINT rows = ((size >> m) + block - 1) / block;
        total += (((UINT64)(rows * bpp + 255) & ~255ull) * rows + 511) & ~511ull;
    }
    total *= d.DepthOrArraySize;
    ID3D12Resource *up = NULL; uint8_t *p = NULL; D3D12_RANGE none = { 0, 0 };
    if (make_buffer(total, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &up)) return -1;
    TRY(ID3D12Resource_Map(up, 0, &none, (void **)&p));
    if (begin()) return -1;
    UINT64 off = 0;
    for (UINT l = 0; l < d.DepthOrArraySize; l++) for (UINT m = 0; m < mips; m++) {
        UINT n = size >> m, rows = (n + block - 1) / block, pitch = (rows * bpp + 255) & ~255u;
        for (UINT y = 0; y < rows; y++, src += rows * bpp) memcpy(p + off + (UINT64)y * pitch, src, rows * bpp);
        D3D12_TEXTURE_COPY_LOCATION from = { .pResource = up, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = { off, { f, n, n, 1, pitch } } };
        D3D12_TEXTURE_COPY_LOCATION to = { .pResource = g.tex[slot], .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = l * mips + m };
        ID3D12GraphicsCommandList_CopyTextureRegion(g.list, &to, 0, 0, 0, &from, NULL);
        off += ((UINT64)pitch * rows + 511) & ~511ull;
    }
    barrier(g.tex[slot], D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    if (submit(&g.pending[g.frame]) || wait_for(g.next)) return -1;
    SAFE_RELEASE(up);
    make_view(slot, g.tex[slot], f, layers, mips);
    return 0;
}

// The terrain: `land` has four floats per sample (height, normal x, normal z, unused), `mask` one RGBA8.
int32_t eng_map(const float *land, size_t nl, const uint32_t *mask, size_t nm, uint32_t size) {
    if (nm != (size_t)size * size || nl != nm * 4) return -1;
    return upload_texture(0, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, size, 0, 1, (const uint8_t *)land)
        || upload_texture(1, DXGI_FORMAT_R8G8B8A8_UNORM, 4, size, 0, 1, (const uint8_t *)mask) ? -1 : 0;
}

// The texture array. `size` is a power of two and every layer has all its mips.
int32_t eng_textures(const uint32_t *px, size_t n, uint32_t size, uint32_t layers) {
    UINT mips = 0; size_t want = 0;
    for (UINT s = size; s; s >>= 1) { mips++; want += (size_t)s * s; }
    if (!layers || n != want * layers) return -1;
    return upload_texture(2, COLOR_FMT, 4, size, layers, mips, (const uint8_t *)px);
}

// The pictures wrapped round detailed models, already packed in blocks, with mips down to 4 pixels. `colour` is
// BC7 with metal in alpha. `detail` is BC5 with two layers for each of those: the bumps, then roughness and shade.
int32_t eng_skins(const uint8_t *colour, size_t nc, const uint8_t *detail, size_t nd, uint32_t size, uint32_t layers) {
    UINT mips = 0; size_t want = 0;
    for (UINT s = size; s >= 4; s >>= 1) { mips++; want += (size_t)s * s; }
    if (!layers || nc != want * layers || nd != nc * 2) return -1;
    return upload_texture(7, DXGI_FORMAT_BC7_UNORM, 16, size, layers, mips, colour)
        || upload_texture(8, DXGI_FORMAT_BC5_UNORM, 16, size, layers * 2, mips, detail) ? -1 : 0;
}

// Fills one of the two texture arrays that only the game's own shaders read, t5 and t6. `kind` is 0 for four bytes
// a pixel, 1 for BC3, 2 for BC5 and 3 for BC7. The packed ones have mips down to 4 pixels, the plain one down to 1.
int32_t eng_extra(uint32_t slot, uint32_t kind, const uint8_t *px, size_t n, uint32_t size, uint32_t layers) {
    static const DXGI_FORMAT F[] = { COLOR_FMT, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM };
    if (slot > 1 || kind > 3 || !layers) return -1;
    UINT mips = 0, bytes = kind ? 1 : 4; size_t want = 0;
    for (UINT s = size; s >= (kind ? 4u : 1u); s >>= 1) { mips++; want += (size_t)s * s * bytes; }
    if (!mips || n != want * layers) return -1;
    return upload_texture(5 + slot, F[kind], kind ? 16 : 4, size, layers, mips, px);
}

// Until a game loads its own: flat land, white textures (the second is dark, for a clear sky) and blank letters.
static int make_stand_ins(void) {
    static const float FLAT[4] = { 0 };
    static const uint32_t BARE = 0, PLAIN[2] = { 0xFFFFFFFF, 0xFF303030 };
    static const uint8_t BLOCK[32] = { 0 };
    return upload_texture(0, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 1, 0, 1, (const uint8_t *)FLAT) || upload_texture(1, COLOR_FMT, 4, 1, 0, 1, (const uint8_t *)&BARE)
        || upload_texture(2, COLOR_FMT, 4, 1, 2, 1, (const uint8_t *)PLAIN) || upload_texture(4, DXGI_FORMAT_R8_UNORM, 1, 1, 0, 1, BLOCK)
        || upload_texture(5, COLOR_FMT, 4, 1, 1, 1, BLOCK) || upload_texture(6, COLOR_FMT, 4, 1, 1, 1, BLOCK)
        || upload_texture(7, DXGI_FORMAT_BC7_UNORM, 16, 4, 1, 1, BLOCK) || upload_texture(8, DXGI_FORMAT_BC5_UNORM, 16, 4, 2, 1, BLOCK) ? -1 : 0;
}

// Draws the printable ASCII characters into texture 4, in 64-pixel cells, 16 to a row, starting at row 0
// with the space. Fills `widths` with how far each one moves the pen, as a share of the text size.
int32_t eng_font(const uint8_t *name, size_t len, float *widths, size_t n) {
    enum { SIDE = 1024, CELL = 64, EM = 44 };
    if (n != 95) return -1;
    wchar_t face[LF_FACESIZE] = { 0 };
    MultiByteToWideChar(CP_UTF8, 0, (const char *)name, (int)len, face, LF_FACESIZE - 1);
    BITMAPINFO bi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = SIDE, .biHeight = -SIDE, .biPlanes = 1, .biBitCount = 32 } };
    uint32_t *px = NULL; HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HFONT font = CreateFontW(-EM, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, face);
    int bad = -1;
    if (bmp && font) {
        HGDIOBJ old_bmp = SelectObject(dc, bmp), old_font = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        for (UINT i = 0; i < n; i++) {
            wchar_t c = (wchar_t)(32 + i);
            TextOutW(dc, (int)(i % 16 * CELL + 6), (int)(i / 16 * CELL + 2), &c, 1);
            INT w = 0; GetCharWidth32W(dc, c, c, &w); widths[i] = (float)w / EM;
        }
        GdiFlush();
        // Three sizes, each half the last, so small text stays smooth.
        static uint8_t out[SIDE * SIDE + SIDE * SIDE / 4 + SIDE * SIDE / 16];
        for (UINT i = 0; i < SIDE * SIDE; i++) out[i] = (uint8_t)(px[i] >> 8);
        uint8_t *from = out;
        for (UINT s = SIDE / 2; s >= SIDE / 4; s /= 2) {
            uint8_t *to = from + (size_t)s * s * 4;
            for (UINT y = 0; y < s; y++) for (UINT x = 0; x < s; x++) {
                const uint8_t *q = from + (size_t)y * 2 * s * 2 + x * 2;
                to[(size_t)y * s + x] = (uint8_t)((q[0] + q[1] + q[s * 2] + q[s * 2 + 1] + 2) / 4);
            }
            from = to;
        }
        bad = upload_texture(4, DXGI_FORMAT_R8_UNORM, 1, SIDE, 0, 3, out);
        SelectObject(dc, old_bmp); SelectObject(dc, old_font);
    }
    if (font) DeleteObject(font);
    if (bmp) DeleteObject(bmp);
    DeleteDC(dc);
    return bad;
}

// Whether the mouse steers the view (hidden, kept in the window) or is a normal pointer.
void eng_grab(bool on) {
    g.grab = on;
    capture(on && GetForegroundWindow() == g.hwnd);
}

// Fills the monitor with a borderless window, or goes back to a normal one.
void eng_fullscreen(bool on) {
    bool is = !(GetWindowLongPtrW(g.hwnd, GWL_STYLE) & WS_CAPTION);
    if (on == is) return;
    bool held = g.captured; capture(false);
    if (on) {
        MONITORINFO mi = { .cbSize = sizeof mi };
        GetWindowRect(g.hwnd, &g.windowed);
        GetMonitorInfoW(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(g.hwnd, HWND_TOP, g.windowed.left, g.windowed.top, g.windowed.right - g.windowed.left,
            g.windowed.bottom - g.windowed.top, SWP_FRAMECHANGED);
    }
    capture(held);
}

// The shadow maps to leave as they are in the next frame, one bit each. One that was never drawn is drawn anyway.
static uint32_t kept, drawn_once;
void eng_keep(uint32_t maps) { kept = maps & drawn_once; }
float eng_gpu_ms(void) { return g.gpu_ms; }

// How sharply the world is drawn from the next frame on, from 0.25 to 1 each way. Ink is always drawn at full size.
void eng_scale(float s) { g.scale = s >= 0.25f && s < 1 ? s : 1; }

static void area(UINT w, UINT h) {
    D3D12_VIEWPORT vp = { 0, 0, (float)w, (float)h, 0, 1 }; D3D12_RECT sr = { 0, 0, (LONG)w, (LONG)h };
    ID3D12GraphicsCommandList_RSSetViewports(g.list, 1, &vp);
    ID3D12GraphicsCommandList_RSSetScissorRects(g.list, 1, &sr);
}
static int make_flat(void) {
    if (g.flat) return 0;
    D3D12_HEAP_PROPERTIES hp = { .Type = D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC d = { .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = g.w, .Height = g.h,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = COLOR_FMT, .SampleDesc = { 1, 0 } };
    TRY(ID3D12Device_CreateCommittedResource(g.dev, &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL, &IID_ID3D12Resource, (void **)&g.flat));
    make_view(FLAT, g.flat, COLOR_FMT, 0, 1);
    return 0;
}
// Stretches the world from its corner of the picture over all of it. What is drawn after this is at full size.
static int stretch(UINT w, UINT h) {
    ID3D12GraphicsCommandList *l = g.list; D3D12_CPU_DESCRIPTOR_HANDLE ds = dsv(0);
    if (!g.pipe[STRETCH].pso && make_pipeline(STRETCH)) return -1;
    barrier(g.color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    barrier(g.flat, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    ID3D12GraphicsCommandList_ResolveSubresource(l, g.flat, 0, g.color, 0, COLOR_FMT);
    barrier(g.flat, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    barrier(g.color, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_ClearDepthStencilView(l, ds, D3D12_CLEAR_FLAG_DEPTH, 0, 0, 0, NULL);
    area(g.w, g.h);
    float k[6] = { (float)w, (float)h, (float)g.w, (float)g.h, 0, SHADOWS };
    ID3D12GraphicsCommandList_SetPipelineState(l, g.pipe[STRETCH].pso);
    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(l, 1, 6, k, 0);
    ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
    return 0;
}

static int save_bmp(ID3D12Resource *rb, UINT pitch, const char *path) {
    uint8_t *p = NULL;
    TRY(ID3D12Resource_Map(rb, 0, NULL, (void **)&p));
    BITMAPFILEHEADER fh = { .bfType = 0x4D42, .bfOffBits = sizeof fh + sizeof(BITMAPINFOHEADER) };
    BITMAPINFOHEADER ih = { .biSize = sizeof ih, .biWidth = (LONG)g.w, .biHeight = -(LONG)g.h, .biPlanes = 1, .biBitCount = 32 };
    fh.bfSize = fh.bfOffBits + g.w * g.h * 4;
    FILE *f = NULL;
    if (fopen_s(&f, path, "wb")) return -1;
    bool ok = fwrite(&fh, sizeof fh, 1, f) == 1 && fwrite(&ih, sizeof ih, 1, f) == 1;
    for (UINT y = 0; y < g.h && ok; y++) {
        uint8_t *row = p + (size_t)y * pitch;
        for (UINT x = 0; x < g.w; x++) { uint8_t t = row[x * 4]; row[x * 4] = row[x * 4 + 2]; row[x * 4 + 2] = t; }
        ok = fwrite(row, 4, g.w, f) == g.w;
    }
    ok = fclose(f) == 0 && ok;
    ID3D12Resource_Unmap(rb, 0, NULL);
    return ok ? 0 : -1;
}

// The sides of what a view can see, for things placed relative to the camera.
static void sides_of(const float *m, bool main, float side[5][4], int *n) {
    *n = main ? 5 : 4; // shadow maps keep what is in front of them and behind
    for (int k = 0; k < *n; k++) {
        int axis = k / 2; float sign = k % 2 ? 1.0f : -1.0f, len = 0;
        for (int c = 0; c < 4; c++) side[k][c] = m[c * 4 + 3] + sign * m[c * 4 + axis];
        if (k == 4) for (int c = 0; c < 4; c++) side[k][c] = m[c * 4 + 3];
        for (int c = 0; c < 3; c++) len += side[k][c] * side[k][c];
        len = 1 / sqrtf(len);
        for (int c = 0; c < 4; c++) side[k][c] *= len;
    }
}
static bool in_sight(float side[5][4], int n, float x, float y, float z, float r) {
    for (int k = 0; k < n; k++) if (side[k][0] * x + side[k][1] * y + side[k][2] * z + side[k][3] < -r) return false;
    return true;
}
// What is hidden behind walls: for each wall the number of its planes, and then the planes, which all face into
// what it hides. Runs of big meshes in there aren't drawn in the next frame.
enum { MAX_HIDE = 2048 };
static float hide[MAX_HIDE]; static size_t hides;
void eng_hide(const float *planes, size_t n) { hides = n <= MAX_HIDE ? n : 0; memcpy(hide, planes, hides * sizeof *hide); }
static bool hidden(float x, float y, float z, float r) {
    for (size_t i = 0; i < hides;) {
        size_t n = (size_t)hide[i++], k = 0;
        if (i + n * 4 > hides) return false;
        while (k < n && hide[i + k * 4] * x + hide[i + k * 4 + 1] * y + hide[i + k * 4 + 2] * z + hide[i + k * 4 + 3] >= r) k++;
        if (k == n) return true;
        i += n * 4;
    }
    return false;
}
// Draws the runs of a big mesh that are in sight, each as simple as can be without showing. `at` is its one copy and
// `tall` how many pixels the view has from top to bottom.
static UINT draw_chunks(const Mesh *m, const EngInstance *at, const float *frame, uint32_t view, UINT first, UINT tall) {
    const float *to = view == SHADOWS ? frame : frame + 36 + 16 * view;
    float side[5][4]; int n; bool main = view == SHADOWS;
    sides_of(to, main, side, &n);
    float yaw = (float)(at->key & 1023) * (6.2831853f / 1024), scale = (float)((at->key >> 10) & 4095) / 1024, s = sinf(yaw) * scale, c = cosf(yaw) * scale;
    float x = at->x - frame[16], y = at->y - frame[17], z = at->z - frame[18];
    // The size in pixels of a metre, one metre away or anywhere in a shadow map.
    float metre = sqrtf(to[1] * to[1] + to[5] * to[5] + to[9] * to[9]) * (float)tall / 2 * scale;
    UINT from = 0, count = 0, drawn = 0; // indices waiting to be drawn
    for (UINT k = 0; k < m->chunks; k++) {
        // Wind moves things by up to 0.16.
        if (k % GROUP == 0) {
            const Ball *b = &m->group[k / GROUP];
            if (!in_sight(side, n, b->x * c + b->z * s + x, b->y * scale + y, b->z * c - b->x * s + z, b->r * scale + 0.2f)
                || (main && hidden(b->x * c + b->z * s + at->x, b->y * scale + at->y, b->z * c - b->x * s + at->z, b->r * scale + 0.2f))) { k += GROUP - 1; continue; }
        }
        const Ball *b = &m->chunk[k].ball; float px = b->x * c + b->z * s + x, py = b->y * scale + y, pz = b->z * c - b->x * s + z;
        if (!in_sight(side, n, px, py, pz, b->r * scale + 0.2f) || (main && hidden(px + frame[16], py + frame[17], pz + frame[18], b->r * scale + 0.2f))) continue;
        float away = main ? sqrtf(px * px + py * py + pz * pz) - b->r * scale : 1; int l = LEVELS - 1;
        while (l > 0 && MERGE[l] * metre > 0.5f * away) l--;
        const Chunk *q = &m->chunk[k];
        if (q->first[l] != from + count) {
            if (count) { ID3D12GraphicsCommandList_DrawIndexedInstanced(g.list, count, 1, from, 0, first); drawn += count; }
            from = q->first[l]; count = 0;
        }
        count += q->count[l];
    }
    if (count) { ID3D12GraphicsCommandList_DrawIndexedInstanced(g.list, count, 1, from, 0, first); drawn += count; }
    return drawn;
}

// Draws must be sorted by view: the shadow maps first, then the main view.
// A non-empty `shot` path also saves this frame as a BMP.
int32_t eng_render(const float *frame, size_t nf, const EngDraw *draws, size_t nd, const EngInstance *inst, size_t ni,
    bool vsync, const uint8_t *shot, size_t shot_len) {
    char path[512] = { 0 };
    if (nf * 4 > CONST_BYTES || ni > MAX_INSTANCES || shot_len >= sizeof path) return -1;
    if (shot_len) memcpy(path, shot, shot_len);
    if (g.resized && resize()) return -1;
    UINT sw = g.w, sh = g.h; // how big the world is drawn
    if (g.scale > 0 && g.scale < 1) {
        sw = (UINT)((float)g.w * g.scale + 0.5f); sh = (UINT)((float)g.h * g.scale + 0.5f);
        if (!sw) sw = 1;
        if (!sh) sh = 1;
    }
    bool less = sw < g.w || sh < g.h;
    if (less && !g.flat && (wait_for(g.next) || make_flat())) return -1;
    if (begin()) return -1;
    memcpy(g.stream_at[g.frame], frame, nf * 4);
    if (ni) memcpy(g.stream_at[g.frame] + CONST_BYTES, inst, ni * sizeof *inst);
    D3D12_GPU_VIRTUAL_ADDRESS data = ID3D12Resource_GetGPUVirtualAddress(g.stream[g.frame]);
    ID3D12GraphicsCommandList *l = g.list;
    ID3D12GraphicsCommandList_EndQuery(l, g.query, D3D12_QUERY_TYPE_TIMESTAMP, g.frame * 2);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(l, 1, &g.srv_heap);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, g.root);
    ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0, data);
    D3D12_GPU_DESCRIPTOR_HANDLE table;
    ((GpuStart)(void *)g.srv_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(g.srv_heap, &table);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 2, table);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW iv = { data + CONST_BYTES, MAX_INSTANCES * sizeof(EngInstance), sizeof(EngInstance) };
    ID3D12GraphicsCommandList_IASetVertexBuffers(l, 1, 1, &iv);
    barrier(g.shadow, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    size_t i = 0;
    for (uint32_t view = 0; view <= SHADOWS; view++) {
        bool main = view == SHADOWS;
        D3D12_CPU_DESCRIPTOR_HANDLE rt = rtv(0), ds = dsv(main ? 0 : 1 + view);
        if (!main && kept >> view & 1) { while (i < nd && draws[i].view == view) i++; continue; }
        if (!main) drawn_once |= 1u << view;
        if (main) barrier(g.shadow, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        ID3D12GraphicsCommandList_OMSetRenderTargets(l, main ? 1 : 0, main ? &rt : NULL, FALSE, &ds);
        ID3D12GraphicsCommandList_ClearDepthStencilView(l, ds, D3D12_CLEAR_FLAG_DEPTH, main ? 0.0f : 1.0f, 0, 0, NULL);
        area(main ? sw : SHADOW_SIZE, main ? sh : SHADOW_SIZE);
        for (uint32_t pipe = UINT32_MAX, mesh = UINT32_MAX; i < nd && draws[i].view == view; i++) {
            const EngDraw *d = &draws[i];
            if (d->pipe >= g.pipes || (size_t)d->first + (g.pipe[d->pipe].flags & INSTANCED ? d->count : 0) > ni) return -1;
            if (main && less && g.pipe[d->pipe].flags & BLEND) { // the first ink
                if (stretch(sw, sh)) return -1;
                less = false; pipe = UINT32_MAX;
            }
            if (d->pipe != pipe) {
                pipe = d->pipe;
                if (!g.pipe[pipe].pso && make_pipeline(pipe)) return -1;
                ID3D12GraphicsCommandList_SetPipelineState(l, g.pipe[pipe].pso);
            }
            float k[6] = { d->x, d->y, d->z, d->w, d->grid, (float)view };
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(l, 1, 6, k, 0);
            if (g.pipe[pipe].flags & NO_MESH) { ID3D12GraphicsCommandList_DrawInstanced(l, g.pipe[pipe].flags & BLEND ? 6 : 3, 1, 0, 0); continue; }
            if (d->mesh >= g.mesh_count) return -1;
            const Mesh *m = &g.mesh[d->mesh];
            if (d->mesh != mesh) {
                ID3D12GraphicsCommandList_IASetVertexBuffers(l, 0, 1, &m->vbv);
                ID3D12GraphicsCommandList_IASetIndexBuffer(l, &m->ibv);
                mesh = d->mesh;
            }
            // Only `model_vs` is known to put things where their instance says.
            if (m->chunks && d->count == 1 && g.pipe[pipe].flags & INSTANCED && !strcmp(g.pipe[pipe].vs, "model_vs")) {
                UINT n = draw_chunks(m, &inst[d->first], frame, view, d->first, main ? sh : SHADOW_SIZE);
                continue;
            }
            ID3D12GraphicsCommandList_DrawIndexedInstanced(l, m->count, d->count, 0, 0, d->first);
        }
    }
    kept = 0; hides = 0;
    if (less && stretch(sw, sh)) return -1;
    ID3D12Resource *bb = g.back[IDXGISwapChain3_GetCurrentBackBufferIndex(g.swap)], *rb = NULL;
    UINT pitch = (g.w * 4 + 255) & ~255u;
    barrier(g.color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    ID3D12GraphicsCommandList_ResolveSubresource(l, bb, 0, g.color, 0, COLOR_FMT);
    barrier(g.color, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (shot_len) {
        if (make_buffer((UINT64)pitch * g.h, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, &rb)) return -1;
        barrier(bb, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src = { .pResource = bb, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        D3D12_TEXTURE_COPY_LOCATION dst = { .pResource = rb, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = { 0, { COLOR_FMT, g.w, g.h, 1, pitch } } };
        ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, NULL);
        barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    } else barrier(bb, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_PRESENT);
    ID3D12GraphicsCommandList_EndQuery(l, g.query, D3D12_QUERY_TYPE_TIMESTAMP, g.frame * 2 + 1);
    ID3D12GraphicsCommandList_ResolveQueryData(l, g.query, D3D12_QUERY_TYPE_TIMESTAMP, g.frame * 2, 2, g.query_buf, g.frame * 16);
    if (submit(&g.pending[g.frame])) return -1;
    int bad = 0;
    if (rb) { bad = wait_for(g.next) || save_bmp(rb, pitch, path); SAFE_RELEASE(rb); }
    TRY(IDXGISwapChain3_Present(g.swap, vsync ? 1 : 0, 0));
    g.frame = (g.frame + 1) % FRAMES;
    return bad ? -1 : 0;
}

// ---- Sound. Without a sound device the game runs silently.
#define VOICES 96
#define CLIPS 512
#define LOOPS 8
static struct {
    IXAudio2 *dev; IXAudio2MasteringVoice *out; IXAudio2SubmixVoice *room; IXAudio2SourceVoice *voice[VOICES], *loop[LOOPS][2]; UINT next, clips; bool tried, com;
    float wet, seconds;
    struct { float *data; UINT32 bytes; bool dry; } clip[CLIPS];
} snd;

// Turns everything down together when sounds add up to more than the speakers can play, and changes nothing below that.
// The limiter that comes with Windows won't do: it also makes quiet sounds up to eight times louder.
// C has no types for writing an audio effect, so this is its table of calls by hand.
typedef struct { void *const *calls; float gain; UINT32 channels; } Limit;
static HRESULT STDMETHODCALLTYPE limit_query(Limit *l, const GUID *id, void **out) {
    static const GUID unknown = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }, effect = { 0xA410B984, 0x9839, 0x4819, { 0xA0, 0xBE, 0x28, 0x56, 0xAE, 0x6B, 0x3A, 0xDB } };
    bool known = !memcmp(id, &unknown, sizeof *id) || !memcmp(id, &effect, sizeof *id);
    *out = known ? l : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE limit_count(Limit *l) { (void)l; return 1; } // There is one, and it stays.
static HRESULT STDMETHODCALLTYPE limit_about(Limit *l, XAPO_REGISTRATION_PROPERTIES **out) {
    (void)l;
    XAPO_REGISTRATION_PROPERTIES *p = (XAPO_REGISTRATION_PROPERTIES *)CoTaskMemAlloc(sizeof *p);
    if (!p) return E_OUTOFMEMORY;
    memset(p, 0, sizeof *p);
    p->MajorVersion = 1;
    p->Flags = XAPO_FLAG_CHANNELS_MUST_MATCH | XAPO_FLAG_FRAMERATE_MUST_MATCH | XAPO_FLAG_BITSPERSAMPLE_MUST_MATCH | XAPO_FLAG_BUFFERCOUNT_MUST_MATCH | XAPO_FLAG_INPLACE_SUPPORTED | XAPO_FLAG_INPLACE_REQUIRED;
    p->MinInputBufferCount = p->MaxInputBufferCount = p->MinOutputBufferCount = p->MaxOutputBufferCount = 1;
    *out = p;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE limit_format(Limit *l, const WAVEFORMATEX *other, const WAVEFORMATEX *asked, WAVEFORMATEX **instead) { (void)l; (void)other; (void)asked; (void)instead; return S_OK; }
static HRESULT STDMETHODCALLTYPE limit_start(Limit *l, const void *data, UINT32 bytes) { (void)l; (void)data; (void)bytes; return S_OK; }
static void STDMETHODCALLTYPE limit_nothing(Limit *l) { (void)l; }
static HRESULT STDMETHODCALLTYPE limit_lock(Limit *l, UINT32 n, const XAPO_LOCKFORPROCESS_PARAMETERS *in, UINT32 m, const XAPO_LOCKFORPROCESS_PARAMETERS *out) {
    (void)n; (void)m; (void)out;
    l->channels = in->pFormat->nChannels;
    return S_OK;
}
static void STDMETHODCALLTYPE limit_run(Limit *l, UINT32 n, const XAPO_PROCESS_BUFFER_PARAMETERS *in, UINT32 m, XAPO_PROCESS_BUFFER_PARAMETERS *out, BOOL on) {
    (void)n; (void)m; (void)on;
    float *s = (float *)in->pBuffer;
    for (UINT32 i = 0; i < in->ValidFrameCount && in->BufferFlags == XAPO_BUFFER_VALID; i++, s += l->channels) {
        float high = 0.97f;
        for (UINT32 c = 0; c < l->channels; c++) high = fmaxf(high, fabsf(s[c]));
        // Down at once, and back up over about half a second.
        l->gain = fminf(l->gain + (1 - l->gain) * 0.0001f, 0.97f / high);
        for (UINT32 c = 0; c < l->channels; c++) s[c] *= l->gain;
    }
    out->ValidFrameCount = in->ValidFrameCount; out->BufferFlags = in->BufferFlags;
}
static UINT32 STDMETHODCALLTYPE limit_frames(Limit *l, UINT32 n) { (void)l; return n; }
static void *const limit_calls[] = { limit_query, limit_count, limit_count, limit_about, limit_format, limit_format, limit_start, limit_nothing, limit_lock, limit_nothing, limit_run, limit_frames, limit_frames };
static Limit limit = { limit_calls, 1, 2 };

static void open_sound(void) {
    if (snd.tried) return;
    snd.tried = true;
    snd.com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    if (FAILED(XAudio2Create(&snd.dev, 0, XAUDIO2_DEFAULT_PROCESSOR))) { snd.dev = NULL; return; }
    WAVEFORMATEX f = { WAVE_FORMAT_IEEE_FLOAT, 1, 48000, 48000 * 4, 4, 32, 0 };
    HRESULT r = IXAudio2_CreateMasteringVoice(snd.dev, &snd.out, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, NULL, NULL, AudioCategory_GameEffects);
    // The echo of a room is mixed once for all sounds. Without it everything still plays.
    IUnknown *echo = NULL;
    if (SUCCEEDED(r) && SUCCEEDED(CreateAudioReverb(&echo))) {
        XAUDIO2_EFFECT_DESCRIPTOR e = { echo, FALSE, 2 };
        XAUDIO2_EFFECT_CHAIN chain = { 1, &e };
        if (FAILED(IXAudio2_CreateSubmixVoice(snd.dev, &snd.room, 2, 48000, 0, 0, NULL, &chain))) snd.room = NULL;
        IUnknown_Release(echo);
    }
    XAUDIO2_SEND_DESCRIPTOR to[2] = { { 0, (IXAudio2Voice *)snd.out }, { 0, (IXAudio2Voice *)snd.room } };
    XAUDIO2_VOICE_SENDS sends = { snd.room ? 2 : 1, to };
    for (int i = 0; i < VOICES && SUCCEEDED(r); i++) r = IXAudio2_CreateSourceVoice(snd.dev, &snd.voice[i], &f, XAUDIO2_VOICE_USEFILTER, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, &sends, NULL);
    // Many loud sounds at once are turned down together instead of breaking up.
    if (SUCCEEDED(r)) {
        XAUDIO2_VOICE_DETAILS d;
        IXAudio2MasteringVoice_GetVoiceDetails(snd.out, &d);
        XAUDIO2_EFFECT_DESCRIPTOR e = { (IUnknown *)&limit, TRUE, d.InputChannels };
        XAUDIO2_EFFECT_CHAIN chain = { 1, &e };
        HRESULT bad = IXAudio2MasteringVoice_SetEffectChain(snd.out, &chain);
        if (FAILED(bad)) fprintf(stderr, "khaos: loud sounds are not limited (0x%08lx)\n", (unsigned long)bad);
    }
    if (FAILED(r)) { fprintf(stderr, "khaos: no sound (0x%08lx)\n", (unsigned long)r); IXAudio2_Release(snd.dev); snd.dev = NULL; }
}

// Keeps a copy of a sound. Returns its number, or -1.
int32_t eng_sound(const float *s, size_t n) {
    open_sound();
    if (snd.clips == CLIPS || n == 0 || n > 48000 * 60) return -1;
    float *d = malloc(n * sizeof *d);
    if (!d) return -1;
    memcpy(d, s, n * sizeof *d);
    snd.clip[snd.clips].data = d; snd.clip[snd.clips].bytes = (UINT32)(n * sizeof *d); snd.clip[snd.clips].dry = false;
    return (int32_t)snd.clips++;
}

// Sets which side a voice is on, from -1 to 1, and how clear it is, from 0 to 1.
static void place_voice(IXAudio2SourceVoice *v, float pan, float open) {
    XAUDIO2_VOICE_DETAILS info;
    IXAudio2MasteringVoice_GetVoiceDetails(snd.out, &info);
    pan = pan < -1 ? -1 : pan > 1 ? 1 : pan; open = open < 0 ? 0 : open > 1 ? 1 : open;
    if (info.InputChannels >= 2 && info.InputChannels <= 8) {
        // The first two channels are always front left and right.
        float gains[8] = { sqrtf(0.5f * (1 - pan)), sqrtf(0.5f * (1 + pan)) };
        IXAudio2SourceVoice_SetOutputMatrix(v, (IXAudio2Voice *)snd.out, 1, info.InputChannels, gains, XAUDIO2_COMMIT_NOW);
    }
    // From 250 to 8000 hertz. The filter lets everything through at its highest setting.
    XAUDIO2_FILTER_PARAMETERS f = { LowPassFilter, open > 0.98f ? XAUDIO2_MAX_FILTER_FREQUENCY : 2 * sinf(3.14159265f * 250 * powf(32, open) / 48000), 1 };
    if (f.Frequency > XAUDIO2_MAX_FILTER_FREQUENCY) f.Frequency = XAUDIO2_MAX_FILTER_FREQUENCY;
    IXAudio2SourceVoice_SetFilterParameters(v, &f, XAUDIO2_COMMIT_NOW);
}

// Keeps a sound out of the echo of rooms.
void eng_dry(uint32_t k) { if (k < snd.clips) snd.clip[k].dry = true; }

// How much of a room's echo to add, from 0 for none, and how many seconds it rings.
void eng_room(float wet, float seconds) {
    if (!snd.room) return;
    wet = wet < 0 ? 0 : wet > 1 ? 1 : wet; seconds = seconds < 0.1f ? 0.1f : seconds > 10 ? 10 : seconds;
    if ((wet > 0) != (snd.wet > 0)) {
        if (wet > 0) IXAudio2SubmixVoice_EnableEffect(snd.room, 0, XAUDIO2_COMMIT_NOW); else IXAudio2SubmixVoice_DisableEffect(snd.room, 0, XAUDIO2_COMMIT_NOW);
    }
    snd.wet = wet;
    if (fabsf(seconds - snd.seconds) < 0.02f) return;
    snd.seconds = seconds;
    XAUDIO2FX_REVERB_I3DL2_PARAMETERS room = XAUDIO2FX_I3DL2_PRESET_ROOM;
    XAUDIO2FX_REVERB_PARAMETERS p;
    room.DecayTime = seconds;
    ReverbConvertI3DL2ToNative(&room, &p, FALSE);
    p.WetDryMix = 100;
    IXAudio2SubmixVoice_SetEffectParameters(snd.room, 0, &p, sizeof p, XAUDIO2_COMMIT_NOW);
}

void eng_hear(uint32_t k, float volume, float pitch, float pan, float open) {
    if (!snd.dev || k >= snd.clips || !(volume > 0)) return;
    // A free voice, or else the one that has been going longest.
    UINT at = snd.next;
    for (UINT i = 0; i < VOICES; i++) {
        XAUDIO2_VOICE_STATE st; UINT j = (snd.next + i) % VOICES;
        IXAudio2SourceVoice_GetState(snd.voice[j], &st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (st.BuffersQueued == 0) { at = j; break; }
    }
    snd.next = (at + 1) % VOICES;
    IXAudio2SourceVoice *v = snd.voice[at];
    IXAudio2SourceVoice_Stop(v, 0, XAUDIO2_COMMIT_NOW);
    IXAudio2SourceVoice_FlushSourceBuffers(v);
    place_voice(v, pan, open);
    if (snd.room) {
        float w = snd.clip[k].dry ? 0 : snd.wet, side = pan < -1 ? -1 : pan > 1 ? 1 : pan;
        // An echo comes from all round, so it leans only a little to the side.
        float gains[2] = { w * sqrtf(0.5f * (1 - 0.4f * side)), w * sqrtf(0.5f * (1 + 0.4f * side)) };
        IXAudio2SourceVoice_SetOutputMatrix(v, (IXAudio2Voice *)snd.room, 1, 2, gains, XAUDIO2_COMMIT_NOW);
    }
    IXAudio2SourceVoice_SetVolume(v, volume > 1 ? 1 : volume, XAUDIO2_COMMIT_NOW);
    IXAudio2SourceVoice_SetFrequencyRatio(v, pitch < 0.5f ? 0.5f : pitch > 2 ? 2 : pitch, XAUDIO2_COMMIT_NOW);
    XAUDIO2_BUFFER b = { .Flags = XAUDIO2_END_OF_STREAM, .AudioBytes = snd.clip[k].bytes, .pAudioData = (const BYTE *)snd.clip[k].data };
    IXAudio2SourceVoice_SubmitSourceBuffer(v, &b, NULL);
    IXAudio2SourceVoice_Start(v, 0, XAUDIO2_COMMIT_NOW);
}

void eng_play(uint32_t k, float volume, float pitch) {
    eng_hear(k, volume, pitch, 0, 1);
}

// Two voices play the same sound from different places in it, one on each side, so it is all round the listener.
void eng_loop(uint32_t slot, uint32_t k, float volume, float open) {
    if (!snd.dev || slot >= LOOPS || k >= snd.clips) return;
    for (int i = 0; i < 2; i++) {
        IXAudio2SourceVoice **v = &snd.loop[slot][i];
        if (!*v) {
            if (!(volume > 0)) return;
            WAVEFORMATEX f = { WAVE_FORMAT_IEEE_FLOAT, 1, 48000, 48000 * 4, 4, 32, 0 };
            if (FAILED(IXAudio2_CreateSourceVoice(snd.dev, v, &f, XAUDIO2_VOICE_USEFILTER, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL))) { *v = NULL; return; }
            XAUDIO2_BUFFER b = { .AudioBytes = snd.clip[k].bytes, .pAudioData = (const BYTE *)snd.clip[k].data, .LoopCount = XAUDIO2_LOOP_INFINITE };
            b.PlayBegin = i ? snd.clip[k].bytes / 4 * 2 / 5 : 0;
            IXAudio2SourceVoice_SetVolume(*v, 0, XAUDIO2_COMMIT_NOW);
            IXAudio2SourceVoice_SubmitSourceBuffer(*v, &b, NULL);
            IXAudio2SourceVoice_Start(*v, 0, XAUDIO2_COMMIT_NOW);
        }
        place_voice(*v, i ? 0.75f : -0.75f, open);
        IXAudio2SourceVoice_SetVolume(*v, volume < 0 ? 0 : volume > 1 ? 1 : volume, XAUDIO2_COMMIT_NOW);
    }
}

static void close_sound(void) {
    if (snd.dev) {
        IXAudio2_StopEngine(snd.dev);
        for (int i = 0; i < VOICES; i++) if (snd.voice[i]) IXAudio2SourceVoice_DestroyVoice(snd.voice[i]);
        for (int i = 0; i < LOOPS; i++) for (int j = 0; j < 2; j++) if (snd.loop[i][j]) IXAudio2SourceVoice_DestroyVoice(snd.loop[i][j]);
        if (snd.room) IXAudio2SubmixVoice_DestroyVoice(snd.room);
        if (snd.out) IXAudio2MasteringVoice_DestroyVoice(snd.out);
        IXAudio2_Release(snd.dev);
    }
    if (snd.com) CoUninitialize();
    for (UINT i = 0; i < snd.clips; i++) free(snd.clip[i].data);
    memset(&snd, 0, sizeof snd);
}

void eng_close(void) {
    close_sound();
    if (g.fence) wait_for(g.next);
    for (UINT i = 0; i < g.mesh_count; i++) SAFE_RELEASE(g.mesh[i].buf);
    for (UINT i = 0; i < FRAMES; i++) { SAFE_RELEASE(g.back[i]); SAFE_RELEASE(g.alloc[i]); }
    SAFE_RELEASE(g.color); SAFE_RELEASE(g.depth); SAFE_RELEASE(g.root);
    for (UINT i = 0; i < g.pipes; i++) SAFE_RELEASE(g.pipe[i].pso);
    free(g.shader);
    for (UINT i = 0; i < SRV_COUNT; i++) SAFE_RELEASE(g.tex[i]);
    for (UINT i = 0; i < FRAMES; i++) SAFE_RELEASE(g.stream[i]);
    SAFE_RELEASE(g.shadow); SAFE_RELEASE(g.query); SAFE_RELEASE(g.query_buf); SAFE_RELEASE(g.srv_heap);
    SAFE_RELEASE(g.rtv_heap); SAFE_RELEASE(g.dsv_heap); SAFE_RELEASE(g.list); SAFE_RELEASE(g.fence);
    SAFE_RELEASE(g.swap); SAFE_RELEASE(g.queue); SAFE_RELEASE(g.dev);
    if (g.event) CloseHandle(g.event);
    if (g.hwnd) DestroyWindow(g.hwnd);
    memset(&g, 0, sizeof g);
}
