// SRWeaveDX11.dll - weave a DirectX 11 game's side-by-side back buffer with the SR SDK inside
// the game process, right before IDXGISwapChain::Present. Sits under TriDef 3D's DX11 output.
//
//   proxy    copy into the game folder as dxgi.dll or d3d11.dll (exports below forward to the
//            System32 originals; hooks are installed on the first factory/device call)
//   injected load under its own name (Tridef3D_Play --sr). A throw-away device+swapchain on a
//            hidden window yields the real IDXGISwapChain function addresses (cached in %TEMP%
//            as offsets into dxgi.dll; a rundll32 probe is the last resort - see ProbeTargets).
// Hooks are inline (MinHook) on the real dxgi.dll functions, so whatever TriDef installs sits on
// top and its SBS image is already in the back buffer when we run.
//
// upscale=1 (SRWeave.ini): the weave has to land 1:1 on the panel's pixels, so a game running
// fullscreen below the panel's resolution cannot be weaved into its own back buffer (the display
// would stretch the weaved picture and the lens pattern with it). DXGI has no additional swap
// chains like DX9, and a flip-model window takes only one, so the game's own swap chain is changed
// underneath it instead:
//   - CreateSwapChain / CreateSwapChainForHwnd / SetFullscreenState asking for exclusive
//     fullscreen below the monitor's resolution get a windowed swap chain with buffers of the
//     monitor's size; the game window is made borderless over the monitor;
//   - the game (and TriDef, which sits between it and dxgi.dll) get a "proxy" back buffer of the
//     size they asked for from GetBuffer, and GetDesc / GetDesc1 / GetFullscreenDesc /
//     GetFullscreenState report what they asked for. ResizeBuffers resizes the proxy and keeps the
//     real buffers at the monitor's size; ResizeTarget does not move the window;
//   - at Present the SBS picture in the proxy is weaved into the real back buffer.
// Calls from dxgi.dll and d3d11.dll themselves always see the real swap chain. The mouse is
// handled as in dx9.cpp (upscale.cpp).
#include <windows.h>
#include <intrin.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <map>
#include <mutex>
#include <string>

#include "MinHook.h"
#include "common.h"
#include "upscale.h"
#include "sr/management/srcontext.h"
#include "sr/weaver/dx11weaver.h"

#define SRW_WIDEN2(x) L##x
#define SRW_WIDEN(x) SRW_WIDEN2(x)
#define SRW_ARCH_W SRW_WIDEN(SRW_ARCH)

#ifndef DXGI_PRESENT_ALLOW_TEARING
#define DXGI_PRESENT_ALLOW_TEARING 0x00000200UL
#endif

using namespace srw;

namespace {

template <typename T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

// ---- real dxgi / d3d11 ---------------------------------------------------------------------

HMODULE g_dxgi = nullptr, g_d3d11 = nullptr;
std::once_flag g_realOnce;

void LoadReal()
{
    std::call_once(g_realOnce, [] {
        g_dxgi = LoadSystemDll(L"dxgi.dll");
        g_d3d11 = LoadSystemDll(L"d3d11.dll");
    });
}
template <typename T> T RealDxgi(const char* n) { LoadReal(); return g_dxgi ? (T)GetProcAddress(g_dxgi, n) : nullptr; }
template <typename T> T RealD3D11(const char* n) { LoadReal(); return g_d3d11 ? (T)GetProcAddress(g_d3d11, n) : nullptr; }

// ---- hooked functions ----------------------------------------------------------------------

typedef HRESULT(STDMETHODCALLTYPE* PFN_Present)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* PFN_Present1)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_ResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetBuffer)(IDXGISwapChain*, UINT, REFIID, void**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_SetFullscreenState)(IDXGISwapChain*, BOOL, IDXGIOutput*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetFullscreenState)(IDXGISwapChain*, BOOL*, IDXGIOutput**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetDesc)(IDXGISwapChain*, DXGI_SWAP_CHAIN_DESC*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_ResizeTarget)(IDXGISwapChain*, const DXGI_MODE_DESC*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetDesc1)(IDXGISwapChain1*, DXGI_SWAP_CHAIN_DESC1*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_GetFullscreenDesc)(IDXGISwapChain1*, DXGI_SWAP_CHAIN_FULLSCREEN_DESC*);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChain)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChainForHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                               const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);

PFN_Present                g_origPresent = nullptr;
PFN_Present1               g_origPresent1 = nullptr;
PFN_ResizeBuffers          g_origResizeBuffers = nullptr;
PFN_GetBuffer              g_origGetBuffer = nullptr;
PFN_SetFullscreenState     g_origSetFullscreenState = nullptr;
PFN_GetFullscreenState     g_origGetFullscreenState = nullptr;
PFN_GetDesc                g_origGetDesc = nullptr;
PFN_ResizeTarget           g_origResizeTarget = nullptr;
PFN_GetDesc1               g_origGetDesc1 = nullptr;
PFN_GetFullscreenDesc      g_origGetFullscreenDesc = nullptr;
PFN_CreateSwapChain        g_origCreateSwapChain = nullptr;
PFN_CreateSwapChainForHwnd g_origCreateSwapChainForHwnd = nullptr;

// ---- per-swapchain state -------------------------------------------------------------------

struct ScState {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    SR::IDX11Weaver1* weaver = nullptr;
    ID3D11Texture2D* tex = nullptr;          // SBS copy of the game's picture (the weaver's input)
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* texRtv = nullptr; // for the test pattern
    UINT w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;   // SRV/RTV format (typeless resolved)
    ID3D11RenderTargetView* bbRtv = nullptr;  // weave target: the swap chain's real back buffer
    ID3D11Texture2D* bbTex = nullptr;         // the texture bbRtv was made for (bbRtv keeps it alive)
    HWND hwnd = nullptr;
    bool failed = false;
    bool inputBound = false;
    unsigned frames = 0;
    // upscale
    bool fake = false;                 // the game asked for exclusive fullscreen; really windowed at the monitor's size
    IDXGIOutput* fsOut = nullptr;      // the output the game passed to SetFullscreenState
    ID3D11Texture2D* proxy = nullptr;  // the back buffer the game renders into while upscaling
    UINT gw = 0, gh = 0;               // the game's buffer size
    DXGI_FORMAT gfmt = DXGI_FORMAT_UNKNOWN;
    DXGI_SAMPLE_DESC gsd = { 1, 0 };
    DXGI_RATIONAL grefresh = { 0, 0 };
    UINT gusage = 0;
    UINT tw = 0, th = 0;               // the last ResizeTarget size
    unsigned upFrames = 0;
    bool loggedProxy = false;
    // plain stretch when not weaving
    ID3D11VertexShader* blitVs = nullptr;
    ID3D11PixelShader* blitPs = nullptr;
    ID3D11SamplerState* blitSamp = nullptr;
    bool blitFailed = false;
};
std::mutex g_scMutex;
std::map<IDXGISwapChain*, ScState> g_scs;
thread_local bool t_inPresent = false;
thread_local int t_inCreate = 0;

ScState& StateOf(IDXGISwapChain* sc)
{
    std::lock_guard<std::mutex> lk(g_scMutex);
    return g_scs[sc];
}

ScState* FindState(IDXGISwapChain* sc)
{
    std::lock_guard<std::mutex> lk(g_scMutex);
    auto it = g_scs.find(sc);
    return it == g_scs.end() ? nullptr : &it->second;
}

// Calls from dxgi.dll and d3d11.dll themselves (and from us) are told the truth; everyone else -
// the game, TriDef's wrapper, overlays - sees the swap chain the game asked for.
bool Foreign(const void* ret)
{
    return !AddrInModule(ret, g_dxgi) && !AddrInModule(ret, g_d3d11) && !AddrInModule(ret, g_self);
}

// The first call into each hook, with the caller (shows who sits above us).
void FirstCall(volatile LONG* flag, const char* name, const void* ret, const void* obj)
{
    if (InterlockedExchange(flag, 1) == 0) Log("first call: %s(%p) from %s", name, obj, ModuleOf(ret).c_str());
}

HRESULT RealGetBuffer(IDXGISwapChain* sc, ID3D11Texture2D** out)
{
    return g_origGetBuffer ? g_origGetBuffer(sc, 0, __uuidof(ID3D11Texture2D), (void**)out)
                           : sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)out);
}

HRESULT RealGetDesc(IDXGISwapChain* sc, DXGI_SWAP_CHAIN_DESC* d)
{
    return g_origGetDesc ? g_origGetDesc(sc, d) : sc->GetDesc(d);
}

DXGI_FORMAT ViewFormat(DXGI_FORMAT f, bool srgb)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return srgb ? DXGI_FORMAT_B8G8R8X8_UNORM_SRGB : DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return f;
    }
}

// Everything the weaver's own draw might clobber. Games and TriDef set their state each frame
// anyway, but be polite.
struct SavedState {
    ID3D11RenderTargetView* rtv[8] = {}; ID3D11DepthStencilView* dsv = nullptr;
    UINT nvp = 16; D3D11_VIEWPORT vp[16] = {};
    UINT nsc = 16; D3D11_RECT sc[16] = {};
    ID3D11RasterizerState* rs = nullptr;
    ID3D11BlendState* bs = nullptr; float bf[4] = {}; UINT sm = 0;
    ID3D11DepthStencilState* dss = nullptr; UINT sref = 0;
    ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr; ID3D11DomainShader* ds = nullptr; ID3D11ComputeShader* cs = nullptr;
    ID3D11InputLayout* il = nullptr; D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer* vb[2] = {}; UINT vbs[2] = {}, vbo[2] = {};
    ID3D11Buffer* ib = nullptr; DXGI_FORMAT ibf = DXGI_FORMAT_UNKNOWN; UINT ibo = 0;
    ID3D11ShaderResourceView* psSrv[8] = {}; ID3D11SamplerState* psSamp[4] = {};
    ID3D11Buffer* vsCb[4] = {}; ID3D11Buffer* psCb[4] = {};

    void Capture(ID3D11DeviceContext* c) {
        c->OMGetRenderTargets(8, rtv, &dsv);
        c->RSGetViewports(&nvp, vp);
        c->RSGetScissorRects(&nsc, sc);
        c->RSGetState(&rs);
        c->OMGetBlendState(&bs, bf, &sm);
        c->OMGetDepthStencilState(&dss, &sref);
        c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); c->GSGetShader(&gs, nullptr, nullptr);
        c->HSGetShader(&hs, nullptr, nullptr); c->DSGetShader(&ds, nullptr, nullptr); c->CSGetShader(&cs, nullptr, nullptr);
        c->IAGetInputLayout(&il); c->IAGetPrimitiveTopology(&topo);
        c->IAGetVertexBuffers(0, 2, vb, vbs, vbo); c->IAGetIndexBuffer(&ib, &ibf, &ibo);
        c->PSGetShaderResources(0, 8, psSrv); c->PSGetSamplers(0, 4, psSamp);
        c->VSGetConstantBuffers(0, 4, vsCb); c->PSGetConstantBuffers(0, 4, psCb);
    }
    void Restore(ID3D11DeviceContext* c) {
        c->OMSetRenderTargets(8, rtv, dsv);
        c->RSSetViewports(nvp, vp);
        c->RSSetScissorRects(nsc, sc);
        c->RSSetState(rs);
        c->OMSetBlendState(bs, bf, sm);
        c->OMSetDepthStencilState(dss, sref);
        c->VSSetShader(vs, nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(gs, nullptr, 0);
        c->HSSetShader(hs, nullptr, 0); c->DSSetShader(ds, nullptr, 0); c->CSSetShader(cs, nullptr, 0);
        c->IASetInputLayout(il); c->IASetPrimitiveTopology(topo);
        c->IASetVertexBuffers(0, 2, vb, vbs, vbo); c->IASetIndexBuffer(ib, ibf, ibo);
        c->PSSetShaderResources(0, 8, psSrv); c->PSSetSamplers(0, 4, psSamp);
        c->VSSetConstantBuffers(0, 4, vsCb); c->PSSetConstantBuffers(0, 4, psCb);
        for (auto& p : rtv) SafeRelease(p);
        SafeRelease(dsv); SafeRelease(rs); SafeRelease(bs); SafeRelease(dss);
        SafeRelease(vs); SafeRelease(ps); SafeRelease(gs); SafeRelease(hs); SafeRelease(ds); SafeRelease(cs);
        SafeRelease(il); for (auto& p : vb) SafeRelease(p); SafeRelease(ib);
        for (auto& p : psSrv) SafeRelease(p); for (auto& p : psSamp) SafeRelease(p);
        for (auto& p : vsCb) SafeRelease(p); for (auto& p : psCb) SafeRelease(p);
    }
};

// Everything that refers to the swap chain's buffers; must go before ResizeBuffers.
void ReleaseSizeObjects(ScState& s)
{
    SafeRelease(s.srv); SafeRelease(s.texRtv); SafeRelease(s.tex); SafeRelease(s.bbRtv);
    s.bbTex = nullptr;
    s.w = s.h = 0;
    s.inputBound = false;
}

bool EnsureDevice(IDXGISwapChain* sc, ScState& s)
{
    if (s.dev) return true;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&s.dev)) || !s.dev) {
        s.dev = nullptr;
        s.failed = true;
        Log("swapchain %p has no D3D11 device", (void*)sc);
        return false;
    }
    s.dev->GetImmediateContext(&s.ctx);
    return true;
}

bool EnsureWeaver(IDXGISwapChain* sc, ScState& s)
{
    if (s.weaver) return true;
    if (s.failed || !SrEnsureContext()) return false;
    if (!s.hwnd) {
        DXGI_SWAP_CHAIN_DESC d = {};
        RealGetDesc(sc, &d);
        s.hwnd = d.OutputWindow ? d.OutputWindow : GetForegroundWindow();
    }
    WeaverErrorCode code = WeaverErrorCode::WeaverSuccess;
    try {
        code = SR::CreateDX11Weaver(g_sr.ctx, s.ctx, s.hwnd, &s.weaver);
    } catch (const std::exception& e) {
        Log("CreateDX11Weaver threw: %s", e.what());
        s.weaver = nullptr;
    } catch (...) {
        Log("CreateDX11Weaver threw (unknown)");
        s.weaver = nullptr;
    }
    if (code != WeaverErrorCode::WeaverSuccess || !s.weaver) {
        Log("CreateDX11Weaver failed (code %d) - weaving disabled for swapchain %p", (int)code, sc);
        s.weaver = nullptr;
        s.failed = true;
        return false;
    }
    try {
        s.weaver->setLatencyInFrames((uint64_t)g_cfg.latencyFrames);
        s.weaver->setContext(s.ctx);
    } catch (...) {}
    LogVpcProbes();
    Log("DX11 weaver created for swapchain %p (hwnd %p)", sc, s.hwnd);
    SrFinishInit();
    SrSetLens(g_cfg.lens && g_cfg.weave);
    return true;
}

// The weaver's input: a single-sample copy of `src` (the SBS picture) with a view of it.
bool EnsureInput(ScState& s, const D3D11_TEXTURE2D_DESC& sd)
{
    DXGI_FORMAT vf = ViewFormat(sd.Format, g_cfg.srgb);
    if (s.tex && s.w == sd.Width && s.h == sd.Height && s.fmt == vf) return true;
    SafeRelease(s.srv); SafeRelease(s.texRtv); SafeRelease(s.tex);
    s.w = s.h = 0;
    s.inputBound = false;
    D3D11_TEXTURE2D_DESC td = sd;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = 0; td.CPUAccessFlags = 0; td.Usage = D3D11_USAGE_DEFAULT;
    td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
    HRESULT hr = s.dev->CreateTexture2D(&td, nullptr, &s.tex);
    if (FAILED(hr)) { Log("CreateTexture2D %ux%u fmt %d failed 0x%08lx", sd.Width, sd.Height, (int)sd.Format, hr); s.tex = nullptr; return false; }
    D3D11_SHADER_RESOURCE_VIEW_DESC srd = {};
    srd.Format = vf; srd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; srd.Texture2D.MipLevels = 1;
    hr = s.dev->CreateShaderResourceView(s.tex, &srd, &s.srv);
    if (FAILED(hr)) { Log("CreateShaderResourceView failed 0x%08lx", hr); s.srv = nullptr; SafeRelease(s.tex); return false; }
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.Format = vf; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(s.dev->CreateRenderTargetView(s.tex, &rd, &s.texRtv))) s.texRtv = nullptr;
    s.w = sd.Width; s.h = sd.Height; s.fmt = vf;
    Log("SBS texture %ux%u view fmt %d (source fmt %d, msaa %u)", s.w, s.h, (int)vf, (int)sd.Format, sd.SampleDesc.Count);
    return true;
}

// The weave target: a view of the swap chain's real back buffer.
bool EnsureTarget(ScState& s, ID3D11Texture2D* bb, const D3D11_TEXTURE2D_DESC& bd)
{
    if (s.bbRtv && s.bbTex == bb) return true;
    SafeRelease(s.bbRtv);
    s.bbTex = nullptr;
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.Format = ViewFormat(bd.Format, g_cfg.srgb);
    rd.ViewDimension = bd.SampleDesc.Count > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
    HRESULT hr = s.dev->CreateRenderTargetView(bb, &rd, &s.bbRtv);
    if (FAILED(hr)) { Log("CreateRenderTargetView(back buffer) failed 0x%08lx", hr); s.bbRtv = nullptr; return false; }
    s.bbTex = bb;
    return true;
}

// Copies `src` (resolving MSAA; eye swap / test pattern applied) into s.tex and hands it to the
// weaver once.
bool PrepareInput(ScState& s, ID3D11Texture2D* src, const D3D11_TEXTURE2D_DESC& sd)
{
    if (!EnsureInput(s, sd)) return false;
    const UINT w = s.w, h = s.h, hw = w / 2;
    ID3D11DeviceContext* c = s.ctx;
    if (g_cfg.test && s.texRtv) {
        ID3D11DeviceContext1* c1 = nullptr;
        if (SUCCEEDED(c->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&c1)) && c1) {
            const float red[4] = { 0.8f, 0, 0, 1 }, blue[4] = { 0, 0, 0.8f, 1 };
            D3D11_RECT L = { 0, 0, (LONG)hw, (LONG)h }, R = { (LONG)hw, 0, (LONG)w, (LONG)h };
            c1->ClearView(s.texRtv, red, &L, 1);
            c1->ClearView(s.texRtv, blue, &R, 1);
            c1->Release();
        } else {
            const float red[4] = { 0.8f, 0, 0, 1 };
            c->ClearRenderTargetView(s.texRtv, red);
        }
    } else if (sd.SampleDesc.Count > 1) {
        c->ResolveSubresource(s.tex, 0, src, 0, s.fmt);
    } else if (g_cfg.swapEyes) {
        D3D11_BOX L = { 0, 0, 0, hw, h, 1 }, R = { hw, 0, 0, w, h, 1 };
        c->CopySubresourceRegion(s.tex, 0, hw, 0, 0, src, 0, &L);
        c->CopySubresourceRegion(s.tex, 0, 0, 0, 0, src, 0, &R);
    } else {
        c->CopyResource(s.tex, src);
    }
    if (s.weaver && !s.inputBound) {
        try { s.weaver->setInputViewTexture(s.srv, (int)hw, (int)h, s.fmt); } catch (...) {}
        s.inputBound = true;
    }
    return true;
}

// Weaves s.tex into s.bbRtv (tw x th), keeping the game's state.
void DrawWeave(ScState& s, UINT tw, UINT th)
{
    ID3D11DeviceContext* c = s.ctx;
    SavedState st;
    st.Capture(c);
    ID3D11RenderTargetView* rt = s.bbRtv;
    c->OMSetRenderTargets(1, &rt, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)tw, (float)th, 0, 1 };
    c->RSSetViewports(1, &vp);
    D3D11_RECT full = { 0, 0, (LONG)tw, (LONG)th };
    c->RSSetScissorRects(1, &full);
    try {
        s.weaver->weave();
    } catch (const std::exception& e) {
        Log("weave() threw: %s - weaving disabled", e.what());
        s.failed = true;
    } catch (...) {
        Log("weave() threw (unknown) - weaving disabled");
        s.failed = true;
    }
    st.Restore(c);
}

// ---- plain stretch (upscale with weaving off or failed) -----------------------------------------

const char kBlitHlsl[] =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0) {\n"
    "  uv = float2((id << 1) & 2, id & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }\n";

typedef HRESULT(WINAPI* PFN_D3DCompile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                        ID3DBlob**, ID3DBlob**);

bool EnsureBlit(ScState& s)
{
    if (s.blitVs && s.blitPs && s.blitSamp) return true;
    if (s.blitFailed) return false;
    s.blitFailed = true;   // until it all worked
    static HMODULE comp = LoadSystemDll(L"d3dcompiler_47.dll");
    auto compile = comp ? (PFN_D3DCompile)GetProcAddress(comp, "D3DCompile") : nullptr;
    if (!compile) { Log("upscale: d3dcompiler_47.dll not available - no plain stretch when not weaving"); return false; }
    ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
    HRESULT hr = compile(kBlitHlsl, sizeof kBlitHlsl - 1, "srweave_blit", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, &err);
    if (SUCCEEDED(hr)) { SafeRelease(err); hr = compile(kBlitHlsl, sizeof kBlitHlsl - 1, "srweave_blit", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, &err); }
    if (FAILED(hr)) {
        Log("upscale: blit shader compile failed 0x%08lx %s", hr, err ? (const char*)err->GetBufferPointer() : "");
        SafeRelease(err); SafeRelease(vsb); SafeRelease(psb);
        return false;
    }
    s.dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &s.blitVs);
    s.dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &s.blitPs);
    SafeRelease(vsb); SafeRelease(psb); SafeRelease(err);
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    s.dev->CreateSamplerState(&sd, &s.blitSamp);
    if (!s.blitVs || !s.blitPs || !s.blitSamp) { Log("upscale: blit objects could not be created"); return false; }
    s.blitFailed = false;
    return true;
}

// Stretches s.tex over s.bbRtv (tw x th) with a linear filter.
void Blit(ScState& s, UINT tw, UINT th)
{
    if (!EnsureBlit(s)) return;
    ID3D11DeviceContext* c = s.ctx;
    SavedState st;
    st.Capture(c);
    ID3D11RenderTargetView* rt = s.bbRtv;
    c->OMSetRenderTargets(1, &rt, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)tw, (float)th, 0, 1 };
    c->RSSetViewports(1, &vp);
    c->RSSetState(nullptr);
    c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    c->OMSetDepthStencilState(nullptr, 0);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(s.blitVs, nullptr, 0);
    c->PSSetShader(s.blitPs, nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0); c->HSSetShader(nullptr, nullptr, 0); c->DSSetShader(nullptr, nullptr, 0);
    ID3D11ShaderResourceView* srv = s.srv;
    c->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState* smp = s.blitSamp;
    c->PSSetSamplers(0, 1, &smp);
    c->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    c->PSSetShaderResources(0, 1, &none);
    st.Restore(c);
}

// ---- normal path: weave into the game's own back buffer ------------------------------------------

void Weave(IDXGISwapChain* sc, ScState& s)
{
    if (s.failed) return;
    if (PollHotkeys()) SrSetLens(g_cfg.lens && g_cfg.weave);
    if (!g_cfg.weave) return;
    if (!EnsureDevice(sc, s)) return;
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(RealGetBuffer(sc, &bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC bd = {};
    bb->GetDesc(&bd);
    if (bd.Width < 2 || !EnsureWeaver(sc, s) || !PrepareInput(s, bb, bd) || !EnsureTarget(s, bb, bd)) { bb->Release(); return; }
    DrawWeave(s, bd.Width, bd.Height);
    bb->Release();
    if (++s.frames == 1) Log("first weaved frame: %ux%u", bd.Width, bd.Height);
}

// ---- upscale ---------------------------------------------------------------------------------

// A fullscreen request of w x h on hwnd's monitor: true (and the monitor's size in real pixels)
// if it should be turned into a windowed swap chain of the monitor's size.
bool WantUpscale(HWND hwnd, UINT w, UINT h, const char* where, UINT* nw, UINT* nh)
{
    RECT seen;
    if (!g_cfg.upscale || !hwnd || !w || !h || !MonitorPixels(hwnd, nw, nh, &seen)) return false;
    if ((UINT)(seen.right - seen.left) != *nw || (UINT)(seen.bottom - seen.top) != *nh) {
        // DPI-virtualized: Windows would stretch whatever we present to this window, weave included
        Log("upscale: %s - the game sees the %ux%u monitor as %ldx%ld (DPI scaling of a non-DPI-aware process); not upscaling. "
            "Set the exe's compatibility option \"Override high DPI scaling behavior: Application\".",
            where, *nw, *nh, seen.right - seen.left, seen.bottom - seen.top);
        return false;
    }
    if (w >= *nw && h >= *nh) {
        Log("upscale: %s at %ux%u is the monitor's resolution already - nothing to do", where, w, h);
        return false;
    }
    return true;
}

// The real swap chain behind what a creation call returned (TriDef may have wrapped it already).
IDXGISwapChain* RealSwapChain(IDXGISwapChain* sc)
{
    void** vt = *(void***)sc;
    if (AddrInModule(vt, g_dxgi) || AddrInModule(vt[0], g_dxgi)) return sc;
    void** innerVt = nullptr;
    int field = 1;
    while (void* cand = FindInnerBySlots(sc, g_dxgi, 18, 12, &innerVt, &field)) {
        IDXGISwapChain* asSc = nullptr;
        if (SUCCEEDED(((IUnknown*)cand)->QueryInterface(__uuidof(IDXGISwapChain), (void**)&asSc)) && asSc) {
            asSc->Release();
            Log("swap chain %p wraps the real one %p", (void*)sc, cand);
            return (IDXGISwapChain*)cand;
        }
    }
    return sc;
}

// A new swap chain at this address: anything left from an old one that lived there goes.
ScState& FreshState(IDXGISwapChain* sc, HWND hwnd)
{
    std::lock_guard<std::mutex> lk(g_scMutex);
    auto it = g_scs.find(sc);
    if (it != g_scs.end()) {
        ScState& o = it->second;
        ReleaseSizeObjects(o);
        SafeRelease(o.proxy); SafeRelease(o.fsOut);
        SafeRelease(o.blitVs); SafeRelease(o.blitPs); SafeRelease(o.blitSamp);
        SafeRelease(o.ctx); SafeRelease(o.dev);
        g_scs.erase(it);   // a weaver of an old swap chain is left alone, not destroyed
    }
    ScState& s = g_scs[sc];
    s.hwnd = hwnd;
    return s;
}

void DropProxy(ScState& s)
{
    if (!s.proxy) return;
    SafeRelease(s.proxy);
    s.loggedProxy = false;
    g_up.active = false;
    Log("upscale: proxy back buffer released");
}

// The back buffer the game gets while upscaling: what it asked for, single texture.
bool MakeProxy(IDXGISwapChain* sc, ScState& s)
{
    if (!EnsureDevice(sc, s)) return false;
    SafeRelease(s.proxy);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = s.gw; td.Height = s.gh; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = s.gfmt;
    td.SampleDesc = s.gsd;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if ((s.gusage & DXGI_USAGE_UNORDERED_ACCESS) && s.gsd.Count <= 1) td.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = s.dev->CreateTexture2D(&td, nullptr, &s.proxy);
    if (FAILED(hr)) {
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        hr = s.dev->CreateTexture2D(&td, nullptr, &s.proxy);
    }
    if (FAILED(hr) || !s.proxy) {
        Log("upscale: proxy back buffer %ux%u fmt %d msaa %u failed 0x%08lx", s.gw, s.gh, (int)s.gfmt, s.gsd.Count, hr);
        s.proxy = nullptr;
        return false;
    }
    Log("upscale: proxy back buffer %ux%u fmt %d msaa %u bind 0x%x for swap chain %p", s.gw, s.gh, (int)s.gfmt, s.gsd.Count, td.BindFlags, (void*)sc);
    return true;
}

// Real buffers to the monitor's size and a proxy of the game's. Fails (and changes nothing) while
// someone still holds a buffer; the game's own ResizeBuffers then does it.
bool SwitchBuffers(IDXGISwapChain* sc, ScState& s, UINT nw, UINT nh, const char* where)
{
    DXGI_SWAP_CHAIN_DESC d = {};
    RealGetDesc(sc, &d);
    ReleaseSizeObjects(s);
    HRESULT hr = g_origResizeBuffers(sc, d.BufferCount, nw, nh, DXGI_FORMAT_UNKNOWN, d.Flags);
    if (FAILED(hr)) {
        Log("upscale: %s - buffers still in use (0x%08lx); switching at the game's next ResizeBuffers", where, hr);
        return false;
    }
    Log("upscale: %s - real buffers now %ux%u", where, nw, nh);
    return MakeProxy(sc, s);
}

void PresentUpscaled(IDXGISwapChain* sc, ScState& s)
{
    if (PollHotkeys()) SrSetLens(g_cfg.lens && g_cfg.weave);
    if (!EnsureDevice(sc, s)) return;
    HWND hwnd = s.hwnd;
    RECT mr;
    if (hwnd && MonitorRectOf(hwnd, &mr) && !IsIconic(hwnd)) {
        g_up.hwnd = hwnd;
        EnsureUpscaleWindow(hwnd, mr, s.gw, s.gh);
        g_up.active = true;
    }
    if (g_cfg.diagInput && (s.upFrames == 5 || s.upFrames == 900)) DiagSpace("render thread (Present)", hwnd);
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(RealGetBuffer(sc, &bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC bd = {}, pd = {};
    bb->GetDesc(&bd);
    s.proxy->GetDesc(&pd);
    bool weaved = false, drawn = false;
    if (g_cfg.weave && !s.failed) EnsureWeaver(sc, s);
    if (EnsureTarget(s, bb, bd) && PrepareInput(s, s.proxy, pd)) {
        if (g_cfg.weave && s.weaver && !s.failed) { DrawWeave(s, bd.Width, bd.Height); weaved = !s.failed; }
        if (!weaved) Blit(s, bd.Width, bd.Height);
        drawn = true;
    }
    bb->Release();
    if (drawn && ++s.upFrames == 1)
        Log("first upscaled frame: %ux%u -> %ux%u (%s)", pd.Width, pd.Height, bd.Width, bd.Height, weaved ? "weaved" : "not weaved");
    if (weaved && ++s.frames == 1) Log("first weaved frame: %ux%u", bd.Width, bd.Height);
}

void OnPresent(IDXGISwapChain* sc, UINT* sync, UINT* flags)
{
    if (t_inPresent || !sc || (*flags & DXGI_PRESENT_TEST)) return;
    t_inPresent = true;
    ScState& s = StateOf(sc);
    if (s.proxy) {
        PresentUpscaled(sc, s);
        // The windowed swap chain underneath presents as fast as the game goes when the game
        // turned vsync off for its "fullscreen"; default: wait for the blank (see dx9.cpp).
        if (g_cfg.upscaleVsync > 0 && *sync == 0) { *sync = 1; *flags &= ~(UINT)DXGI_PRESENT_ALLOW_TEARING; }
        else if (g_cfg.upscaleVsync == 0) *sync = 0;
    } else {
        Weave(sc, s);
    }
    t_inPresent = false;
}

HRESULT STDMETHODCALLTYPE Hook_Present(IDXGISwapChain* sc, UINT sync, UINT flags)
{
    { static volatile LONG first = 0; FirstCall(&first, "Present", _ReturnAddress(), sc); }
    OnPresent(sc, &sync, &flags);
    return g_origPresent(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE Hook_Present1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* pp)
{
    { static volatile LONG first = 0; FirstCall(&first, "Present1", _ReturnAddress(), sc); }
    OnPresent(sc, &sync, &flags);
    return g_origPresent1(sc, sync, flags, pp);
}

HRESULT STDMETHODCALLTYPE Hook_ResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags)
{
    { static volatile LONG first = 0; FirstCall(&first, "ResizeBuffers", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    ScState* sp = FindState(sc);
    if (sp) ReleaseSizeObjects(*sp);   // our views of the real buffers go first
    if (!sp || !g_cfg.upscale || !Foreign(ret) || (!sp->fake && !sp->proxy)) {
        HRESULT hr = g_origResizeBuffers(sc, n, w, h, f, flags);
        Log("ResizeBuffers %ux%u fmt %d (from %s): 0x%08lx", w, h, (int)f, ModuleOf(ret).c_str(), hr);
        if (sp && SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC d = {};
            if (SUCCEEDED(RealGetDesc(sc, &d))) { sp->gw = d.BufferDesc.Width; sp->gh = d.BufferDesc.Height; sp->gfmt = d.BufferDesc.Format; }
        }
        return hr;
    }
    ScState& s = *sp;
    if (!s.fake) {
        // the game has left its fullscreen: its buffers are the real ones again
        HRESULT hr = g_origResizeBuffers(sc, n, w, h, f, flags);
        Log("upscale: ResizeBuffers %ux%u after leaving fullscreen (from %s): 0x%08lx", w, h, ModuleOf(ret).c_str(), hr);
        if (SUCCEEDED(hr)) DropProxy(s);
        return hr;
    }
    UINT gw = w, gh = h;
    if (!gw || !gh) { gw = s.tw ? s.tw : s.gw; gh = s.th ? s.th : s.gh; }   // fullscreen: the display mode's size
    const DXGI_FORMAT gf = (f != DXGI_FORMAT_UNKNOWN) ? f : s.gfmt;
    UINT nw = 0, nh = 0;
    RECT seen;
    if (!MonitorPixels(s.hwnd, &nw, &nh, &seen)) { nw = gw; nh = gh; }
    HRESULT hr = g_origResizeBuffers(sc, n, nw, nh, f, flags);
    Log("upscale: ResizeBuffers %ux%u fmt %d (from %s) -> real %ux%u: 0x%08lx", w, h, (int)f, ModuleOf(ret).c_str(), nw, nh, hr);
    if (FAILED(hr)) return hr;
    s.gw = gw; s.gh = gh; s.gfmt = gf;
    if (gw >= nw && gh >= nh) {
        DropProxy(s);   // the game itself renders at the monitor's resolution now
        Log("upscale: the game now renders %ux%u itself - weaving its own buffers", gw, gh);
    } else {
        MakeProxy(sc, s);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_GetBuffer(IDXGISwapChain* sc, UINT i, REFIID riid, void** out)
{
    { static volatile LONG first = 0; FirstCall(&first, "GetBuffer", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    if (out && Foreign(ret)) {
        ID3D11Texture2D* proxy = nullptr;
        bool first = false;
        {
            std::lock_guard<std::mutex> lk(g_scMutex);
            auto it = g_scs.find(sc);
            if (it != g_scs.end() && it->second.proxy) {
                proxy = it->second.proxy;
                proxy->AddRef();
                first = !it->second.loggedProxy;
                it->second.loggedProxy = true;
            }
        }
        if (proxy) {
            HRESULT hr = proxy->QueryInterface(riid, out);
            proxy->Release();
            if (first) Log("upscale: GetBuffer(%u) from %s -> proxy back buffer: 0x%08lx", i, ModuleOf(ret).c_str(), hr);
            return hr;
        }
    }
    return g_origGetBuffer(sc, i, riid, out);
}

HRESULT STDMETHODCALLTYPE Hook_GetDesc(IDXGISwapChain* sc, DXGI_SWAP_CHAIN_DESC* d)
{
    { static volatile LONG first = 0; FirstCall(&first, "GetDesc", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    HRESULT hr = g_origGetDesc(sc, d);
    if (SUCCEEDED(hr) && d && Foreign(ret)) {
        std::lock_guard<std::mutex> lk(g_scMutex);
        auto it = g_scs.find(sc);
        if (it != g_scs.end()) {
            const ScState& s = it->second;
            if (s.proxy) {
                d->BufferDesc.Width = s.gw; d->BufferDesc.Height = s.gh;
                d->BufferDesc.Format = s.gfmt; d->SampleDesc = s.gsd;
            }
            if (s.fake) { d->Windowed = FALSE; d->BufferDesc.RefreshRate = s.grefresh; }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_GetDesc1(IDXGISwapChain1* sc, DXGI_SWAP_CHAIN_DESC1* d)
{
    { static volatile LONG first = 0; FirstCall(&first, "GetDesc1", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    HRESULT hr = g_origGetDesc1(sc, d);
    if (SUCCEEDED(hr) && d && Foreign(ret)) {
        std::lock_guard<std::mutex> lk(g_scMutex);
        auto it = g_scs.find(sc);
        if (it != g_scs.end() && it->second.proxy) {
            const ScState& s = it->second;
            d->Width = s.gw; d->Height = s.gh; d->Format = s.gfmt; d->SampleDesc = s.gsd;
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_GetFullscreenDesc(IDXGISwapChain1* sc, DXGI_SWAP_CHAIN_FULLSCREEN_DESC* d)
{
    { static volatile LONG first = 0; FirstCall(&first, "GetFullscreenDesc", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    HRESULT hr = g_origGetFullscreenDesc(sc, d);
    if (SUCCEEDED(hr) && d && Foreign(ret)) {
        std::lock_guard<std::mutex> lk(g_scMutex);
        auto it = g_scs.find(sc);
        if (it != g_scs.end() && it->second.fake) { d->Windowed = FALSE; d->RefreshRate = it->second.grefresh; }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_GetFullscreenState(IDXGISwapChain* sc, BOOL* fs, IDXGIOutput** out)
{
    { static volatile LONG first = 0; FirstCall(&first, "GetFullscreenState", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    if (Foreign(ret)) {
        IDXGIOutput* o = nullptr;
        bool fake = false;
        {
            std::lock_guard<std::mutex> lk(g_scMutex);
            auto it = g_scs.find(sc);
            if (it != g_scs.end() && it->second.fake) { fake = true; o = it->second.fsOut; if (o) o->AddRef(); }
        }
        if (fake) {
            if (fs) *fs = TRUE;
            if (out) {
                if (o) { *out = o; o = nullptr; }
                else if (FAILED(sc->GetContainingOutput(out))) *out = nullptr;
            }
            SafeRelease(o);
            return S_OK;
        }
    }
    return g_origGetFullscreenState(sc, fs, out);
}

HRESULT STDMETHODCALLTYPE Hook_SetFullscreenState(IDXGISwapChain* sc, BOOL fs, IDXGIOutput* out)
{
    { static volatile LONG first = 0; FirstCall(&first, "SetFullscreenState", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    if (!g_cfg.upscale || !Foreign(ret)) return g_origSetFullscreenState(sc, fs, out);
    ScState& s = StateOf(sc);
    Log("SetFullscreenState(%d) on swap chain %p from %s%s", fs, (void*)sc, ModuleOf(ret).c_str(), s.fake ? " (upscaling)" : "");
    if (!fs) {
        if (!s.fake) return g_origSetFullscreenState(sc, fs, out);
        s.fake = false;
        g_up.forced = false;
        SafeRelease(s.fsOut);
        Log("upscale: the game left fullscreen");
        return S_OK;
    }
    if (s.fake) {
        if (out != s.fsOut) { SafeRelease(s.fsOut); s.fsOut = out; if (out) out->AddRef(); }
        return S_OK;
    }
    DXGI_SWAP_CHAIN_DESC d = {};
    if (FAILED(RealGetDesc(sc, &d)) || !d.Windowed) return g_origSetFullscreenState(sc, fs, out);
    UINT nw = 0, nh = 0;
    if (!WantUpscale(d.OutputWindow, d.BufferDesc.Width, d.BufferDesc.Height, "SetFullscreenState", &nw, &nh))
        return g_origSetFullscreenState(sc, fs, out);
    Log("upscale: SetFullscreenState %ux%u -> stays windowed at the monitor's %ux%u", d.BufferDesc.Width, d.BufferDesc.Height, nw, nh);
    s.fake = true;
    s.hwnd = d.OutputWindow;
    s.gw = d.BufferDesc.Width; s.gh = d.BufferDesc.Height;
    s.gfmt = d.BufferDesc.Format; s.gsd = d.SampleDesc; s.gusage = d.BufferUsage;
    if (!s.grefresh.Numerator) s.grefresh = d.BufferDesc.RefreshRate;
    s.fsOut = out;
    if (out) out->AddRef();
    g_up.forced = true;
    g_up.hwnd = d.OutputWindow;
    SwitchBuffers(sc, s, nw, nh, "SetFullscreenState");
    return S_OK;
}

HRESULT STDMETHODCALLTYPE Hook_ResizeTarget(IDXGISwapChain* sc, const DXGI_MODE_DESC* m)
{
    { static volatile LONG first = 0; FirstCall(&first, "ResizeTarget", _ReturnAddress(), sc); }
    const void* ret = _ReturnAddress();
    if (!g_cfg.upscale || !Foreign(ret)) return g_origResizeTarget(sc, m);
    ScState& s = StateOf(sc);
    if (m) {
        Log("ResizeTarget %ux%u @%u/%u from %s%s", m->Width, m->Height, m->RefreshRate.Numerator, m->RefreshRate.Denominator,
            ModuleOf(ret).c_str(), s.fake ? " - window stays over the monitor (upscale)" : "");
        if (m->Width && m->Height) { s.tw = m->Width; s.th = m->Height; }
        if (m->RefreshRate.Numerator) s.grefresh = m->RefreshRate;
    }
    if (s.fake) { g_up.lastFit = 0; return S_OK; }
    return g_origResizeTarget(sc, m);
}

void ClientSize(HWND hwnd, UINT* w, UINT* h)
{
    RECT r = {};
    if (hwnd && GetClientRect(hwnd, &r)) { *w = (UINT)r.right; *h = (UINT)r.bottom; }
}

HRESULT STDMETHODCALLTYPE Hook_CreateSwapChain(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out)
{
    { static volatile LONG first = 0; FirstCall(&first, "CreateSwapChain", _ReturnAddress(), f); }
    if (t_inCreate || !d || !out || !g_cfg.upscale) return g_origCreateSwapChain(f, dev, d, out);
    ++t_inCreate;
    const void* ret = _ReturnAddress();
    Log("CreateSwapChain %ux%u fmt %d %s @%u/%u, %u buffers, swap effect %d, msaa %u, usage 0x%x, flags 0x%x, window %p (from %s)",
        d->BufferDesc.Width, d->BufferDesc.Height, (int)d->BufferDesc.Format, d->Windowed ? "windowed" : "fullscreen",
        d->BufferDesc.RefreshRate.Numerator, d->BufferDesc.RefreshRate.Denominator, d->BufferCount, (int)d->SwapEffect,
        d->SampleDesc.Count, d->BufferUsage, d->Flags, (void*)d->OutputWindow, ModuleOf(ret).c_str());
    UINT w = d->BufferDesc.Width, h = d->BufferDesc.Height;
    if (!w || !h) ClientSize(d->OutputWindow, &w, &h);
    UINT nw = 0, nh = 0;
    HRESULT hr;
    if (!d->Windowed && WantUpscale(d->OutputWindow, w, h, "CreateSwapChain", &nw, &nh)) {
        DXGI_SWAP_CHAIN_DESC r = *d;
        r.Windowed = TRUE;
        r.BufferDesc.Width = nw; r.BufferDesc.Height = nh;
        r.BufferDesc.RefreshRate.Numerator = 0; r.BufferDesc.RefreshRate.Denominator = 0;
        r.SampleDesc.Count = 1; r.SampleDesc.Quality = 0;
        hr = g_origCreateSwapChain(f, dev, &r, out);
        if (SUCCEEDED(hr) && *out) {
            IDXGISwapChain* real = RealSwapChain(*out);
            ScState& s = FreshState(real, d->OutputWindow);
            s.fake = true;
            s.gw = w; s.gh = h; s.gfmt = d->BufferDesc.Format; s.gsd = d->SampleDesc;
            s.grefresh = d->BufferDesc.RefreshRate; s.gusage = d->BufferUsage;
            g_up.forced = true;
            g_up.hwnd = d->OutputWindow;
            Log("upscale: CreateSwapChain fullscreen %ux%u -> windowed %ux%u (swap chain %p)", w, h, nw, nh, (void*)real);
            MakeProxy(real, s);
        } else {
            Log("upscale: windowed %ux%u swap chain failed 0x%08lx - creating it as the game asked", nw, nh, hr);
            hr = g_origCreateSwapChain(f, dev, d, out);
        }
    } else {
        hr = g_origCreateSwapChain(f, dev, d, out);
        if (SUCCEEDED(hr) && *out) {
            ScState& s = FreshState(RealSwapChain(*out), d->OutputWindow);
            s.gw = w; s.gh = h; s.gfmt = d->BufferDesc.Format; s.gsd = d->SampleDesc;
            s.grefresh = d->BufferDesc.RefreshRate; s.gusage = d->BufferUsage;
        }
    }
    --t_inCreate;
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateSwapChainForHwnd(IDXGIFactory2* f, IUnknown* dev, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* d,
                                                      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* restrict, IDXGISwapChain1** out)
{
    { static volatile LONG first = 0; FirstCall(&first, "CreateSwapChainForHwnd", _ReturnAddress(), f); }
    if (t_inCreate || !d || !out || !g_cfg.upscale) return g_origCreateSwapChainForHwnd(f, dev, hwnd, d, fs, restrict, out);
    ++t_inCreate;
    const void* ret = _ReturnAddress();
    const bool full = fs && !fs->Windowed;
    Log("CreateSwapChainForHwnd %ux%u fmt %d %s, %u buffers, swap effect %d, msaa %u, usage 0x%x, flags 0x%x, window %p (from %s)",
        d->Width, d->Height, (int)d->Format, full ? "fullscreen" : "windowed", d->BufferCount, (int)d->SwapEffect,
        d->SampleDesc.Count, d->BufferUsage, d->Flags, (void*)hwnd, ModuleOf(ret).c_str());
    UINT w = d->Width, h = d->Height;
    if (!w || !h) ClientSize(hwnd, &w, &h);
    UINT nw = 0, nh = 0;
    HRESULT hr;
    if (full && WantUpscale(hwnd, w, h, "CreateSwapChainForHwnd", &nw, &nh)) {
        DXGI_SWAP_CHAIN_DESC1 r = *d;
        r.Width = nw; r.Height = nh;
        r.SampleDesc.Count = 1; r.SampleDesc.Quality = 0;
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC rf = *fs;
        rf.Windowed = TRUE;
        rf.RefreshRate.Numerator = 0; rf.RefreshRate.Denominator = 0;
        hr = g_origCreateSwapChainForHwnd(f, dev, hwnd, &r, &rf, restrict, out);
        if (SUCCEEDED(hr) && *out) {
            IDXGISwapChain* real = RealSwapChain(*out);
            ScState& s = FreshState(real, hwnd);
            s.fake = true;
            s.gw = w; s.gh = h; s.gfmt = d->Format; s.gsd = d->SampleDesc;
            s.grefresh = fs->RefreshRate; s.gusage = d->BufferUsage;
            g_up.forced = true;
            g_up.hwnd = hwnd;
            Log("upscale: CreateSwapChainForHwnd fullscreen %ux%u -> windowed %ux%u (swap chain %p)", w, h, nw, nh, (void*)real);
            MakeProxy(real, s);
        } else {
            Log("upscale: windowed %ux%u swap chain failed 0x%08lx - creating it as the game asked", nw, nh, hr);
            hr = g_origCreateSwapChainForHwnd(f, dev, hwnd, d, fs, restrict, out);
        }
    } else {
        hr = g_origCreateSwapChainForHwnd(f, dev, hwnd, d, fs, restrict, out);
        if (SUCCEEDED(hr) && *out) {
            ScState& s = FreshState(RealSwapChain(*out), hwnd);
            s.gw = w; s.gh = h; s.gfmt = d->Format; s.gsd = d->SampleDesc; s.gusage = d->BufferUsage;
            if (fs) s.grefresh = fs->RefreshRate;
        }
    }
    --t_inCreate;
    return hr;
}

// ---- hook installation ---------------------------------------------------------------------


bool ReadPtrSafe(const void* at, void** out)
{
    SIZE_T n = 0;
    return ReadProcessMemory(GetCurrentProcess(), at, out, sizeof(void*), &n) && n == sizeof(void*);
}

// Diagnostics: what an object's first fields point at (vtable module, slots in dxgi.dll).
void DumpFields(void* obj, int depth)
{
    for (int i = 0; i < 48; i++) {
        void* v = nullptr;
        if (!ReadPtrSafe((void**)obj + i, &v) || !v) continue;
        void* vt = nullptr;
        if (((ULONG_PTR)v & 7) || !ReadPtrSafe(v, &vt) || !vt || ((ULONG_PTR)vt & 7)) {
            Log("%*sfield %d = %p (%s)", depth * 2, "", i, v, ModuleOf(v).c_str());
            continue;
        }
        int inDxgi = 0, inD3d11 = 0;
        void* s0 = nullptr;
        ReadPtrSafe(vt, &s0);
        for (int k = 0; k < 18; k++) {
            void* f = nullptr;
            if (ReadPtrSafe((void**)vt + k, &f) && f && AddrInModule(f, g_dxgi)) inDxgi++;
            if (f && AddrInModule(f, g_d3d11)) inD3d11++;
        }
        Log("%*sfield %d = %p (%s) -> vt %p (%s), slot0 %p (%s), %d/18 slots in dxgi.dll, %d in d3d11.dll", depth * 2, "", i, v, ModuleOf(v).c_str(),
            vt, ModuleOf(vt).c_str(), s0, ModuleOf(s0).c_str(), inDxgi, inD3d11);
        if (depth < 1 && ModuleOf(vt).find("TriDef") != std::string::npos && v != obj) DumpFields(v, depth + 1);
    }
}

// See dx9.cpp: the real dxgi function behind a live (possibly TriDef-patched heap copy) vtable slot.
void* ResolveReal(const char* name, void** liveVt, int nMatch, int index)
{
    void* live = nullptr;
    if (liveVt) live = liveVt[index];
    if (live && AddrInModule(live, g_dxgi)) return live;
    Log("%s: live slot %p is in %s - recovering the original from disk", name, live, ModuleOf(live).c_str());
    return CleanVtableEntryByFingerprint(g_dxgi, L"dxgi.dll", liveVt, nMatch, index);
}

// Where a function that someone has already patched with a jump really goes: follows E9 rel32 and
// FF 25 [rip+disp32] (a few hops), returns the final address.
const void* FollowJumps(const void* p, int* hops)
{
    *hops = 0;
    for (int i = 0; i < 4 && p; i++) {
        const unsigned char* b = (const unsigned char*)p;
        unsigned char op[6] = {};
        SIZE_T n = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), b, op, 6, &n) || n != 6) break;
        if (op[0] == 0xE9) { p = b + 5 + *(const INT32*)(op + 1); ++*hops; continue; }
        if (op[0] == 0xFF && op[1] == 0x25) {
            void* dst = nullptr;
            if (!ReadPtrSafe(b + 6 + *(const INT32*)(op + 2), &dst)) break;
            p = dst; ++*hops; continue;
        }
        break;
    }
    return p;
}

void HookOne(const char* name, void* target, void* detour, void** orig)
{
    if (!target) { Log("%s: no target - not hooked", name); return; }
    const unsigned char* b = (const unsigned char*)target;
    int hops = 0;
    const void* dest = FollowJumps(target, &hops);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (hops)
        Log("hook %s @ %p (%s, already patched: jumps to %p in %s): %s", name, target, ModuleOf(target).c_str(), dest, ModuleOf(dest).c_str(),
            MH_StatusToString(st));
    else
        Log("hook %s @ %p (%s): %s", name, target, ModuleOf(target).c_str(), MH_StatusToString(st));
}

std::once_flag g_hookOnce;

typedef HRESULT(WINAPI* PFN_CreateDevSc)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
                                         const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

// The real dxgi.dll methods hooked here: IDXGISwapChain1 slots 0..22, IDXGIFactory2 slots 0..15.
struct DxgiTargets {
    void* sc[23] = {};
    void* fac[16] = {};
};

DWORD ImageStamp(HMODULE m, DWORD* size)
{
    auto* dos = (IMAGE_DOS_HEADER*)m;
    auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)m + dos->e_lfanew);
    if (size) *size = nt->OptionalHeader.SizeOfImage;
    return nt->FileHeader.TimeDateStamp;
}

// A throw-away device + swap chain on a hidden window (never released: see dx9.cpp).
IDXGISwapChain* TempSwapChain()
{
    auto pCreate = RealD3D11<PFN_CreateDevSc>("D3D11CreateDeviceAndSwapChain");
    if (!pCreate) { Log("system d3d11.dll not available"); return nullptr; }
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = g_self;
    wc.lpszClassName = L"SRWeaveDX11Tmp";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 64, 64, nullptr, nullptr, g_self, nullptr);
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 64; sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = pCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr) || !sc) { Log("temp D3D11CreateDeviceAndSwapChain failed 0x%08lx", hr); return nullptr; }
    return sc;
}

// Where the hooked methods sit inside dxgi.dll is kept in %TEMP% as offsets, keyed by dxgi.dll's
// time stamp and size, so a later game hooks at once - no throw-away device under TriDef (which
// once took 8 s at start-up and came back with a wrapper that held no swap chain) and no probe.
std::wstring CachePath()
{
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    return std::wstring(tmp) + L"SRWeaveDX11-dxgi-" SRW_ARCH_W L".txt";
}

bool ReadTargets(const std::wstring& path, DxgiTargets& t, int* count)
{
    FILE* f = _wfopen(path.c_str(), L"r");
    if (!f) return false;
    DWORD size = 0;
    const DWORD stamp = ImageStamp(g_dxgi, &size);
    bool same = false, end = false;
    int n = 0;
    char line[128], kind[16];
    unsigned long a = 0, b = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "end", 3) == 0) { end = true; break; }
        if (sscanf(line, "%15s %lx %lx", kind, &a, &b) != 3) continue;
        if (!strcmp(kind, "dxgi")) { same = (a == stamp && b == size); continue; }
        if (!same || b >= size) continue;
        if (!strcmp(kind, "sc") && a < 23) { t.sc[a] = (BYTE*)g_dxgi + b; n++; }
        else if (!strcmp(kind, "fac") && a < 16) { t.fac[a] = (BYTE*)g_dxgi + b; n++; }
    }
    fclose(f);
    *count = n;
    if (!same || !end || n == 0) { t = DxgiTargets(); return false; }
    return true;
}

bool CachedTargets(DxgiTargets& t)
{
    int n = 0;
    if (!ReadTargets(CachePath(), t, &n)) return false;
    Log("dxgi offsets: %d methods (cached)", n);
    return true;
}

// Writes the offsets of what was found (all of it, or nothing).
void WriteTargets(const DxgiTargets& t)
{
    static const int scNeeded[] = { 8, 9, 10, 11, 12, 13, 14, 18, 19, 22 };
    for (int i : scNeeded) if (!t.sc[i] || !AddrInModule(t.sc[i], g_dxgi)) return;
    if (!t.fac[10] || !t.fac[15] || !AddrInModule(t.fac[10], g_dxgi) || !AddrInModule(t.fac[15], g_dxgi)) return;
    const std::wstring path = CachePath();
    FILE* f = _wfopen(path.c_str(), L"w");
    if (!f) return;
    DWORD size = 0;
    const DWORD stamp = ImageStamp(g_dxgi, &size);
    fprintf(f, "dxgi %lx %lx\n", (unsigned long)stamp, (unsigned long)size);
    for (int i = 0; i < 23; i++)
        if (t.sc[i]) fprintf(f, "sc %x %lx\n", i, (unsigned long)((BYTE*)t.sc[i] - (BYTE*)g_dxgi));
    for (int i = 0; i < 16; i++)
        if (t.fac[i]) fprintf(f, "fac %x %lx\n", i, (unsigned long)((BYTE*)t.fac[i] - (BYTE*)g_dxgi));
    fprintf(f, "end\n");
    fclose(f);
}

// Last resort when TriDef's wrapper does not give the real swap chain away: a process without
// TriDef has nothing in the way, so rundll32 runs ProbeDxgiW from this DLL, which makes a swap
// chain and writes where its methods sit inside dxgi.dll - same file, same offsets here. This does
// not always help: TriDef can follow the game into the child process (seen in American Fugitive:
// the probe came back with nothing after 2-5 s).
bool ProbeTargets(DxgiTargets& t)
{
    wchar_t tmp[MAX_PATH] = {}, sys[MAX_PATH] = {}, self[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    GetSystemDirectoryW(sys, MAX_PATH);   // SysWOW64 in a 32-bit process: the matching rundll32
    GetModuleFileNameW(g_self, self, MAX_PATH);
    const std::wstring cache = CachePath();
    int n = 0;
    const std::wstring out = std::wstring(tmp) + L"srweave_dxgi_" + std::to_wstring(GetCurrentProcessId()) + L".txt";
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\rundll32.exe\" \"" + self + L"\",ProbeDxgi " + out;
    DeleteFileW(out.c_str());
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    const ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        Log("dxgi probe: rundll32 could not be started (%lu)", GetLastError());
        return false;
    }
    if (WaitForSingleObject(pi.hProcess, 15000) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        Log("dxgi probe: rundll32 did not finish");
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    const bool ok = ReadTargets(out, t, &n);
    Log("dxgi probe: %d methods in %llu ms%s", n, GetTickCount64() - t0,
        ok ? "" : " - no usable result (dxgi.dll differs from this process's, or the probe failed)");
    if (ok) MoveFileExW(out.c_str(), cache.c_str(), MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(out.c_str());
    return ok;
}

// A swap chain made here, seen through TriDef's wrapper. true when Present was found.
bool TempTargets(DxgiTargets& t)
{
    Log("creating the temp device and swap chain");
    IDXGISwapChain* sc = TempSwapChain();
    if (!sc) return false;
    void** vt = *(void***)sc;
    Log("temp swap chain %p vtable %p in %s", (void*)sc, (void*)vt, ModuleOf(vt).c_str());
    // TriDef's DXGI layer (TriDefDXGI64.dll) hands back a full wrapper - every slot in its own
    // module, nothing to fingerprint. Same trick as the DX9 device wrapper: the real
    // IDXGISwapChain is one of the wrapper's members; find it by how many of its vtable slots
    // point into dxgi.dll, confirm with QueryInterface.
    IUnknown* realSc = (IUnknown*)sc;
    void** realVt = vt;
    if (!AddrInModule(vt, g_dxgi)) {
        void** innerVt = nullptr;
        int field = 1;
        void* inner = nullptr;
        while (void* cand = FindInnerBySlots(sc, g_dxgi, 18, 12, &innerVt, &field)) {
            IDXGISwapChain* asSc = nullptr;
            HRESULT hq = ((IUnknown*)cand)->QueryInterface(__uuidof(IDXGISwapChain), (void**)&asSc);
            if (SUCCEEDED(hq) && asSc) { asSc->Release(); inner = cand; break; }
            Log("  object %p is not a swap chain (QI 0x%08lx) - keep looking", cand, hq);
        }
        if (inner) { realSc = (IUnknown*)inner; realVt = innerVt; }
        else { Log("no real swap chain found among the wrapper's fields:"); DumpFields(sc, 0); return false; }
    }
    static const char* const scNames[] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        "IDXGISwapChain::Present", "IDXGISwapChain::GetBuffer", "IDXGISwapChain::SetFullscreenState", "IDXGISwapChain::GetFullscreenState",
        "IDXGISwapChain::GetDesc", "IDXGISwapChain::ResizeBuffers", "IDXGISwapChain::ResizeTarget" };
    for (int i = 8; i <= 14; i++) t.sc[i] = ResolveReal(scNames[i], realVt, 18, i);
    IDXGISwapChain1* sc1 = nullptr;
    if (SUCCEEDED(realSc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1) {
        void** vt1 = *(void***)sc1;
        Log("real swap chain as IDXGISwapChain1 %p vtable %p in %s", (void*)sc1, (void*)vt1, ModuleOf(vt1).c_str());
        t.sc[18] = ResolveReal("IDXGISwapChain1::GetDesc1", vt1, 18, 18);
        t.sc[19] = ResolveReal("IDXGISwapChain1::GetFullscreenDesc", vt1, 18, 19);
        t.sc[22] = ResolveReal("IDXGISwapChain1::Present1", vt1, 18, 22);
    }
    // The factory that made the real swap chain is the real one (TriDef wraps the ones it hands out).
    IDXGIFactory* fac = nullptr;
    if (SUCCEEDED(((IDXGISwapChain*)realSc)->GetParent(__uuidof(IDXGIFactory), (void**)&fac)) && fac) {
        void** fvt = *(void***)fac;
        Log("real factory %p vtable %p in %s", (void*)fac, (void*)fvt, ModuleOf(fvt).c_str());
        t.fac[10] = ResolveReal("IDXGIFactory::CreateSwapChain", fvt, 14, 10);
        IDXGIFactory2* fac2 = nullptr;
        if (SUCCEEDED(fac->QueryInterface(__uuidof(IDXGIFactory2), (void**)&fac2)) && fac2) {
            t.fac[15] = ResolveReal("IDXGIFactory2::CreateSwapChainForHwnd", *(void***)fac2, 14, 15);
            fac2->Release();
        }
        fac->Release();
    }
    return t.sc[8] != nullptr;
}

void HookTargets(const DxgiTargets& t)
{
    HookOne("IDXGISwapChain::Present", t.sc[8], (void*)&Hook_Present, (void**)&g_origPresent);
    HookOne("IDXGISwapChain::ResizeBuffers", t.sc[13], (void*)&Hook_ResizeBuffers, (void**)&g_origResizeBuffers);
    HookOne("IDXGISwapChain1::Present1", t.sc[22], (void*)&Hook_Present1, (void**)&g_origPresent1);
    if (!g_cfg.upscale) return;
    HookOne("IDXGISwapChain::GetBuffer", t.sc[9], (void*)&Hook_GetBuffer, (void**)&g_origGetBuffer);
    HookOne("IDXGISwapChain::SetFullscreenState", t.sc[10], (void*)&Hook_SetFullscreenState, (void**)&g_origSetFullscreenState);
    HookOne("IDXGISwapChain::GetFullscreenState", t.sc[11], (void*)&Hook_GetFullscreenState, (void**)&g_origGetFullscreenState);
    HookOne("IDXGISwapChain::GetDesc", t.sc[12], (void*)&Hook_GetDesc, (void**)&g_origGetDesc);
    HookOne("IDXGISwapChain::ResizeTarget", t.sc[14], (void*)&Hook_ResizeTarget, (void**)&g_origResizeTarget);
    HookOne("IDXGISwapChain1::GetDesc1", t.sc[18], (void*)&Hook_GetDesc1, (void**)&g_origGetDesc1);
    HookOne("IDXGISwapChain1::GetFullscreenDesc", t.sc[19], (void*)&Hook_GetFullscreenDesc, (void**)&g_origGetFullscreenDesc);
    // fullscreen is turned into windowed-at-the-monitor's-size where the swap chain is made
    HookOne("IDXGIFactory::CreateSwapChain", t.fac[10], (void*)&Hook_CreateSwapChain, (void**)&g_origCreateSwapChain);
    HookOne("IDXGIFactory2::CreateSwapChainForHwnd", t.fac[15], (void*)&Hook_CreateSwapChainForHwnd, (void**)&g_origCreateSwapChainForHwnd);
    InstallInputHooks();
}

void InstallHooks()
{
    std::call_once(g_hookOnce, [] {
        LoadReal();
        if (!g_dxgi || !g_d3d11) { Log("system dxgi.dll / d3d11.dll not available - no hooks"); return; }
        Log("dxgi.dll %p (by name %p), d3d11.dll %p (by name %p)", (void*)g_dxgi, (void*)GetModuleHandleW(L"dxgi.dll"),
            (void*)g_d3d11, (void*)GetModuleHandleW(L"d3d11.dll"));
        if (MH_Initialize() != MH_OK) Log("MH_Initialize failed (already initialized?)");
        DxgiTargets t;
        if (!CachedTargets(t)) {
            if (TempTargets(t)) {
                WriteTargets(t);
            } else {
                t = DxgiTargets();
                ProbeTargets(t);
            }
        }
        HookTargets(t);
        MH_STATUS st = MH_EnableHook(MH_ALL_HOOKS);
        Log("MH_EnableHook: %s", MH_StatusToString(st));
    });
}

DWORD WINAPI HookThread(LPVOID)
{
    if (g_cfg.hookDelayMs > 0) Sleep((DWORD)g_cfg.hookDelayMs);
    InstallHooks();
    return 0;
}

}   // namespace

// ---- proxy exports (when renamed to dxgi.dll or d3d11.dll) ---------------------------------------

extern "C" {

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** out)
{
    InstallHooks();
    auto f = RealDxgi<HRESULT(WINAPI*)(REFIID, void**)>("CreateDXGIFactory");
    return f ? f(riid, out) : E_FAIL;
}
HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** out)
{
    InstallHooks();
    auto f = RealDxgi<HRESULT(WINAPI*)(REFIID, void**)>("CreateDXGIFactory1");
    return f ? f(riid, out) : E_FAIL;
}
HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** out)
{
    InstallHooks();
    auto f = RealDxgi<HRESULT(WINAPI*)(UINT, REFIID, void**)>("CreateDXGIFactory2");
    return f ? f(flags, riid, out) : E_FAIL;
}
HRESULT WINAPI DXGIDeclareAdapterRemovalSupport(void)
{
    auto f = RealDxgi<HRESULT(WINAPI*)(void)>("DXGIDeclareAdapterRemovalSupport");
    return f ? f() : E_FAIL;
}
HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** out)
{
    auto f = RealDxgi<HRESULT(WINAPI*)(UINT, REFIID, void**)>("DXGIGetDebugInterface1");
    return f ? f(flags, riid, out) : E_FAIL;
}
HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl,
                                 UINT sdk, ID3D11Device** dev, D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx)
{
    InstallHooks();
    typedef HRESULT(WINAPI* F)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    auto f = RealD3D11<F>("D3D11CreateDevice");
    return f ? f(a, t, sw, flags, fl, nfl, sdk, dev, outFl, ctx) : E_FAIL;
}
HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* a, D3D_DRIVER_TYPE t, HMODULE sw, UINT flags, const D3D_FEATURE_LEVEL* fl, UINT nfl,
                                             UINT sdk, const DXGI_SWAP_CHAIN_DESC* sd, IDXGISwapChain** sc, ID3D11Device** dev,
                                             D3D_FEATURE_LEVEL* outFl, ID3D11DeviceContext** ctx)
{
    InstallHooks();
    typedef HRESULT(WINAPI* F)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*,
                               IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    auto f = RealD3D11<F>("D3D11CreateDeviceAndSwapChain");
    return f ? f(a, t, sw, flags, fl, nfl, sdk, sd, sc, dev, outFl, ctx) : E_FAIL;
}

}   // extern "C"

// rundll32 SRWeaveDX11.dll,ProbeDxgi <file>: see ProbeTargets. Runs in a process of its own, where
// nothing wraps DXGI, and writes the offsets of the swap chain's and the factory's methods inside
// dxgi.dll to <file>.
extern "C" void CALLBACK ProbeDxgiW(HWND, HINSTANCE, LPWSTR cmd, int)
{
    std::wstring out = cmd ? cmd : L"";
    while (!out.empty() && (out.back() == L' ' || out.back() == L'"' || out.back() == L'\r' || out.back() == L'\n')) out.pop_back();
    while (!out.empty() && (out.front() == L' ' || out.front() == L'"')) out.erase(0, 1);
    FILE* f = _wfopen(out.c_str(), L"w");
    if (!f) return;
    LoadReal();
    IDXGISwapChain* sc = (g_dxgi && g_d3d11) ? TempSwapChain() : nullptr;
    if (sc) {
        DWORD size = 0;
        const DWORD stamp = ImageStamp(g_dxgi, &size);
        fprintf(f, "dxgi %lx %lx\n", (unsigned long)stamp, (unsigned long)size);
        auto put = [&](const char* kind, void** vt, int from, int to) {
            for (int i = from; i < to; i++)
                if (AddrInModule(vt[i], g_dxgi)) fprintf(f, "%s %x %lx\n", kind, i, (unsigned long)((BYTE*)vt[i] - (BYTE*)g_dxgi));
        };
        put("sc", *(void***)sc, 0, 18);
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&sc1)) && sc1) { put("sc", *(void***)sc1, 18, 23); sc1->Release(); }
        IDXGIFactory* fac = nullptr;
        if (SUCCEEDED(sc->GetParent(__uuidof(IDXGIFactory), (void**)&fac)) && fac) {
            put("fac", *(void***)fac, 0, 12);
            IDXGIFactory2* fac2 = nullptr;
            if (SUCCEEDED(fac->QueryInterface(__uuidof(IDXGIFactory2), (void**)&fac2)) && fac2) { put("fac", *(void***)fac2, 12, 16); fac2->Release(); }
            fac->Release();
        }
        fprintf(f, "end\n");
    }
    fclose(f);
}

bool HostIsRundll32()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* b = wcsrchr(exe, L'\\');
    return b && _wcsicmp(b + 1, L"rundll32.exe") == 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        if (HostIsRundll32()) { g_self = inst; return TRUE; }   // ProbeDxgiW only
        Init(inst, "SRWeaveDX11");
        if (g_cfg.upscale && g_cfg.upscaleDpi) MakeDpiAware();
        std::wstring n = SelfFileName();
        bool proxy = (n == L"dxgi.dll" || n == L"d3d11.dll");
        Log("mode: %s", proxy ? "proxy" : "injected");
        if (!proxy) {
            HANDLE t = CreateThread(nullptr, 0, HookThread, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
        }
    }
    return TRUE;
}
