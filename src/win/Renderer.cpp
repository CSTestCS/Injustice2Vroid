#include "Renderer.h"

#include <d3dcompiler.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Util.h"

namespace i2v {

namespace {

template <class T>
void safeRelease(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

const char* kShader = R"HLSL(
cbuffer FrameCB : register(b0) {
    row_major float4x4 viewProj;
    row_major float4x4 world;
    float4 lightDir;    // xyz: towards light
    float4 lightColor;  // rgb, w: ambient
    float4 cameraPos;   // xyz
    float4 misc;        // x: outline pass
};
cbuffer MatCB : register(b1) {
    float4 baseColor;
    float4 shadeColor;
    float4 emissive;     // w: strength
    float4 rimColor;     // w: rim power
    float4 outlineColor; // w: outline width (world units)
    float4 params;       // x shadeShift, y shadeToony, z alphaCutoff, w alphaMode
    float4 params2;      // x unlit
};
struct BoneM { row_major float4x4 m; };
StructuredBuffer<BoneM> bones : register(t0);
Texture2D baseTex : register(t1);
Texture2D shadeTex : register(t2);
Texture2D emisTex : register(t3);
SamplerState samp : register(s0);

struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv : TEXCOORD0;
    uint4 j : BLENDINDICES;
    float4 w : BLENDWEIGHT;
};
struct PSIn {
    float4 pos : SV_Position;
    float3 wpos : TEXCOORD1;
    float3 nrm : NORMAL;
    float2 uv : TEXCOORD0;
};

PSIn VS(VSIn i) {
    float4x4 skin = bones[i.j.x].m * i.w.x + bones[i.j.y].m * i.w.y + bones[i.j.z].m * i.w.z + bones[i.j.w].m * i.w.w;
    float3 p = mul(skin, float4(i.pos, 1)).xyz;
    float3 n = mul((float3x3)skin, i.nrm);
    float4 wp = mul(world, float4(p, 1));
    float3 wn = normalize(mul((float3x3)world, n));
    if (misc.x > 0.5) wp.xyz += wn * outlineColor.w;
    PSIn o;
    o.pos = mul(viewProj, wp);
    o.wpos = wp.xyz;
    o.nrm = wn;
    o.uv = i.uv;
    return o;
}

float3 toGamma(float3 c) { return pow(saturate(c), 1.0 / 2.2); }

float4 PS(PSIn i, bool front : SV_IsFrontFace) : SV_Target {
    float4 base = baseColor * baseTex.Sample(samp, i.uv);
    if (params.w > 0.5 && params.w < 1.5 && base.a < params.z) discard;
    float alpha = params.w > 1.5 ? base.a : 1.0;
    if (misc.x > 0.5) return float4(toGamma(outlineColor.rgb * lerp(float3(1, 1, 1), base.rgb, 0.5) * lightColor.rgb), alpha);
    if (params2.x > 0.5) return float4(toGamma(base.rgb + emissive.rgb * emissive.w), alpha);
    float3 n = normalize(i.nrm);
    if (!front) n = -n;
    float3 L = normalize(lightDir.xyz);
    float3 V = normalize(cameraPos.xyz - i.wpos);
    float shading = dot(n, L) + params.x;
    float toony = saturate(params.y);
    shading = saturate((shading - (-1.0 + toony)) / max(1e-3, (1.0 - toony) - (-1.0 + toony)));
    float3 shade = shadeColor.rgb * shadeTex.Sample(samp, i.uv).rgb;
    float3 col = lerp(shade, base.rgb, shading) * lightColor.rgb;
    col += base.rgb * lightColor.w;  // ambient / GI approximation
    col *= 1.0 / (1.0 + lightColor.w);
    float rim = pow(saturate(1.0 - dot(n, V)), max(rimColor.w, 0.01));
    col += rimColor.rgb * rim;
    col += emissive.rgb * emissive.w * emisTex.Sample(samp, i.uv).rgb;
    return float4(toGamma(col), alpha);
}
)HLSL";

struct FrameCB {
    float viewProj[16];
    float world[16];
    float lightDir[4];
    float lightColor[4];
    float cameraPos[4];
    float misc[4];
};
struct MatCB {
    float base[4], shade[4], emissive[4], rim[4], outline[4], params[4], params2[4];
};

void copyMat(float* dst, const Mat4& m) { std::memcpy(dst, &m.m[0][0], 64); }

bool compile(const char* entry, const char* target, ID3DBlob** out, std::string& err) {
    static pD3DCompile fn = [] {
        HMODULE h = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!h) h = LoadLibraryW(L"d3dcompiler_43.dll");
        return h ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(h, "D3DCompile"))) : nullptr;
    }();
    if (!fn) { err = "d3dcompiler_47.dll not available"; return false; }
    ID3DBlob* errors = nullptr;
    HRESULT hr = fn(kShader, std::strlen(kShader), "i2v", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
    if (FAILED(hr)) {
        err = errors ? std::string((const char*)errors->GetBufferPointer(), errors->GetBufferSize()) : "shader compile failed";
        safeRelease(errors);
        return false;
    }
    safeRelease(errors);
    return true;
}

}  // namespace

// ------------------------------------------------------------------ state backup
struct Renderer::StateBackup {
    ID3D11InputLayout* layout = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo{};
    ID3D11Buffer* vb[2] = {};
    UINT stride[2] = {}, offset[2] = {};
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFmt{};
    UINT ibOff = 0;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    ID3D11Buffer* vsCb[2] = {};
    ID3D11Buffer* psCb[2] = {};
    ID3D11ShaderResourceView* vsSrv[1] = {};
    ID3D11ShaderResourceView* psSrv[4] = {};
    ID3D11SamplerState* psSamp[1] = {};
    ID3D11RasterizerState* rs = nullptr;
    D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT nvp = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT sc[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT nsc = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ID3D11BlendState* blend = nullptr;
    float blendFactor[4]{};
    UINT sampleMask = 0;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
};

void Renderer::saveState() {
    if (!backup_) backup_ = new StateBackup();
    StateBackup& s = *backup_;
    s.nvp = s.nsc = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx_->IAGetInputLayout(&s.layout);
    ctx_->IAGetPrimitiveTopology(&s.topo);
    ctx_->IAGetVertexBuffers(0, 2, s.vb, s.stride, s.offset);
    ctx_->IAGetIndexBuffer(&s.ib, &s.ibFmt, &s.ibOff);
    ctx_->VSGetShader(&s.vs, nullptr, nullptr);
    ctx_->PSGetShader(&s.ps, nullptr, nullptr);
    ctx_->GSGetShader(&s.gs, nullptr, nullptr);
    ctx_->HSGetShader(&s.hs, nullptr, nullptr);
    ctx_->DSGetShader(&s.ds, nullptr, nullptr);
    ctx_->VSGetConstantBuffers(0, 2, s.vsCb);
    ctx_->PSGetConstantBuffers(0, 2, s.psCb);
    ctx_->VSGetShaderResources(0, 1, s.vsSrv);
    ctx_->PSGetShaderResources(0, 4, s.psSrv);
    ctx_->PSGetSamplers(0, 1, s.psSamp);
    ctx_->RSGetState(&s.rs);
    ctx_->RSGetViewports(&s.nvp, s.vp);
    ctx_->RSGetScissorRects(&s.nsc, s.sc);
    ctx_->OMGetBlendState(&s.blend, s.blendFactor, &s.sampleMask);
    ctx_->OMGetDepthStencilState(&s.dss, &s.stencilRef);
    ctx_->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtv, &s.dsv);
    ctx_->GSSetShader(nullptr, nullptr, 0);
    ctx_->HSSetShader(nullptr, nullptr, 0);
    ctx_->DSSetShader(nullptr, nullptr, 0);
}

void Renderer::restoreState() {
    if (!backup_) return;
    StateBackup& s = *backup_;
    ctx_->IASetInputLayout(s.layout);
    ctx_->IASetPrimitiveTopology(s.topo);
    ctx_->IASetVertexBuffers(0, 2, s.vb, s.stride, s.offset);
    ctx_->IASetIndexBuffer(s.ib, s.ibFmt, s.ibOff);
    ctx_->VSSetShader(s.vs, nullptr, 0);
    ctx_->PSSetShader(s.ps, nullptr, 0);
    ctx_->GSSetShader(s.gs, nullptr, 0);
    ctx_->HSSetShader(s.hs, nullptr, 0);
    ctx_->DSSetShader(s.ds, nullptr, 0);
    ctx_->VSSetConstantBuffers(0, 2, s.vsCb);
    ctx_->PSSetConstantBuffers(0, 2, s.psCb);
    ctx_->VSSetShaderResources(0, 1, s.vsSrv);
    ctx_->PSSetShaderResources(0, 4, s.psSrv);
    ctx_->PSSetSamplers(0, 1, s.psSamp);
    ctx_->RSSetState(s.rs);
    ctx_->RSSetViewports(s.nvp, s.vp);
    ctx_->RSSetScissorRects(s.nsc, s.sc);
    ctx_->OMSetBlendState(s.blend, s.blendFactor, s.sampleMask);
    ctx_->OMSetDepthStencilState(s.dss, s.stencilRef);
    ctx_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtv, s.dsv);
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(s.layout);
    for (auto& b : s.vb) rel(b);
    rel(s.ib);
    rel(s.vs); rel(s.ps); rel(s.gs); rel(s.hs); rel(s.ds);
    for (auto& b : s.vsCb) rel(b);
    for (auto& b : s.psCb) rel(b);
    for (auto& v : s.vsSrv) rel(v);
    for (auto& v : s.psSrv) rel(v);
    for (auto& v : s.psSamp) rel(v);
    rel(s.rs); rel(s.blend); rel(s.dss);
    for (auto& r : s.rtv) rel(r);
    rel(s.dsv);
}

// ------------------------------------------------------------------ renderer
bool Renderer::init(IDXGISwapChain* swap, std::string& err) {
    swap_ = swap;
    if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device_)))) { err = "swap chain has no D3D11 device"; return false; }
    device_->GetImmediateContext(&ctx_);

    ID3DBlob *vsb = nullptr, *psb = nullptr;
    if (!compile("VS", "vs_5_0", &vsb, err) || !compile("PS", "ps_5_0", &psb, err)) { safeRelease(vsb); return false; }
    device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
    device_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_);
    D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 1, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    device_->CreateInputLayout(il, 5, vsb->GetBufferPointer(), vsb->GetBufferSize(), &layout_);
    safeRelease(vsb);
    safeRelease(psb);

    D3D11_BUFFER_DESC cb{};
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cb.ByteWidth = sizeof(FrameCB);
    device_->CreateBuffer(&cb, nullptr, &frameCb_);
    cb.ByteWidth = sizeof(MatCB);
    device_->CreateBuffer(&cb, nullptr, &matCb_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device_->CreateSamplerState(&sd, &sampler_);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.FrontCounterClockwise = TRUE;  // winding is normalised on load (see Avatar::transformBasis)
    rd.DepthClipEnable = TRUE;
    rd.CullMode = D3D11_CULL_BACK;
    device_->CreateRasterizerState(&rd, &rsBack_);
    rd.CullMode = D3D11_CULL_NONE;
    device_->CreateRasterizerState(&rd, &rsNone_);
    rd.CullMode = D3D11_CULL_FRONT;
    device_->CreateRasterizerState(&rd, &rsFront_);

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    device_->CreateBlendState(&bd, &blendOpaque_);
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    device_->CreateBlendState(&bd, &blendAlpha_);

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    device_->CreateDepthStencilState(&dd, &dsWrite_);
    dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
    device_->CreateDepthStencilState(&dd, &dsWriteRev_);
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    device_->CreateDepthStencilState(&dd, &dsReadRev_);
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    device_->CreateDepthStencilState(&dd, &dsRead_);

    Image w;
    uint32_t px = 0xFFFFFFFFu;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 1;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{&px, 4, 4};
    ID3D11Texture2D* t = nullptr;
    device_->CreateTexture2D(&td, &init, &t);
    if (t) { device_->CreateShaderResourceView(t, nullptr, &white_); t->Release(); }
    return vs_ && ps_ && layout_ && frameCb_ && matCb_;
}

void Renderer::shutdown() {
    releaseBackbuffer();
    safeRelease(ownDsv_); safeRelease(ownDepth_);
    safeRelease(previewSrv_); safeRelease(previewRtv_); safeRelease(previewTex_);
    safeRelease(previewDsv_); safeRelease(previewDepth_);
    safeRelease(vs_); safeRelease(ps_); safeRelease(layout_); safeRelease(frameCb_); safeRelease(matCb_);
    safeRelease(sampler_); safeRelease(rsBack_); safeRelease(rsNone_); safeRelease(rsFront_);
    safeRelease(blendOpaque_); safeRelease(blendAlpha_);
    safeRelease(dsWrite_); safeRelease(dsRead_); safeRelease(dsWriteRev_); safeRelease(dsReadRev_);
    safeRelease(white_);
    safeRelease(ctx_);
    safeRelease(device_);
    delete backup_;
    backup_ = nullptr;
}

void Renderer::releaseBackbuffer() { safeRelease(bbRtv_); }

bool Renderer::ensureOwnDepth(UINT w, UINT h, UINT samples) {
    if (ownDsv_ && ownDepthW_ == w && ownDepthH_ == h) return true;
    safeRelease(ownDsv_);
    safeRelease(ownDepth_);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = samples;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &ownDepth_))) return false;
    if (FAILED(device_->CreateDepthStencilView(ownDepth_, nullptr, &ownDsv_))) return false;
    ownDepthW_ = w;
    ownDepthH_ = h;
    return true;
}

bool Renderer::beginBackbuffer(ID3D11DepthStencilView* gameDepth, bool reversedZ) {
    if (!bbRtv_) {
        ID3D11Texture2D* bb = nullptr;
        if (FAILED(swap_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb)))) return false;
        D3D11_TEXTURE2D_DESC d;
        bb->GetDesc(&d);
        bbWidth_ = d.Width;
        bbHeight_ = d.Height;
        bbSamples_ = d.SampleDesc.Count;
        D3D11_RENDER_TARGET_VIEW_DESC rvd{};
        // Shaders output gamma-encoded colour: write through a non-sRGB view.
        DXGI_FORMAT f = d.Format;
        if (f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) f = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) f = DXGI_FORMAT_B8G8R8A8_UNORM;
        rvd.Format = f;
        rvd.ViewDimension = bbSamples_ > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
        HRESULT hr = device_->CreateRenderTargetView(bb, &rvd, &bbRtv_);
        if (FAILED(hr)) hr = device_->CreateRenderTargetView(bb, nullptr, &bbRtv_);
        bb->Release();
        if (FAILED(hr)) return false;
    }
    saveState();
    ID3D11DepthStencilView* dsv = gameDepth;
    if (!dsv) {
        if (!ensureOwnDepth(bbWidth_, bbHeight_, bbSamples_)) { restoreState(); return false; }
        dsv = ownDsv_;
        ctx_->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, reversedZ ? 0.0f : 1.0f, 0);
    }
    ctx_->OMSetRenderTargets(1, &bbRtv_, dsv);
    D3D11_VIEWPORT vp{0, 0, float(bbWidth_), float(bbHeight_), 0, 1};
    ctx_->RSSetViewports(1, &vp);
    return true;
}

void Renderer::endBackbuffer() { restoreState(); }

bool Renderer::beginPreview(UINT w, UINT h) {
    if (w < 16 || h < 16) return false;
    if (!previewRtv_ || previewW_ != w || previewH_ != h) {
        safeRelease(previewSrv_); safeRelease(previewRtv_); safeRelease(previewTex_);
        safeRelease(previewDsv_); safeRelease(previewDepth_);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &previewTex_))) return false;
        device_->CreateRenderTargetView(previewTex_, nullptr, &previewRtv_);
        device_->CreateShaderResourceView(previewTex_, nullptr, &previewSrv_);
        td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        device_->CreateTexture2D(&td, nullptr, &previewDepth_);
        if (previewDepth_) device_->CreateDepthStencilView(previewDepth_, nullptr, &previewDsv_);
        previewW_ = w;
        previewH_ = h;
    }
    if (!previewRtv_ || !previewDsv_) return false;
    saveState();
    const float clear[4] = {0.16f, 0.17f, 0.2f, 1.0f};
    ctx_->ClearRenderTargetView(previewRtv_, clear);
    ctx_->ClearDepthStencilView(previewDsv_, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ctx_->OMSetRenderTargets(1, &previewRtv_, previewDsv_);
    D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    ctx_->RSSetViewports(1, &vp);
    return true;
}

void Renderer::endPreview() { restoreState(); }

ID3D11ShaderResourceView* Renderer::createTexture(const Image& img) {
    if (img.bytes.empty()) return nullptr;
    static IWICImagingFactory* wic = [] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IWICImagingFactory* f = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(&f));
        return f;
    }();
    if (!wic) return nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    do {
        if (FAILED(wic->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(img.bytes.data()), DWORD(img.bytes.size())))) break;
        if (FAILED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec))) break;
        if (FAILED(dec->GetFrame(0, &frame))) break;
        if (FAILED(wic->CreateFormatConverter(&conv))) break;
        if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) break;
        UINT w = 0, h = 0;
        conv->GetSize(&w, &h);
        if (!w || !h || w > 16384 || h > 16384) break;
        std::vector<uint8_t> px(size_t(w) * h * 4);
        if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(px.size()), px.data()))) break;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 0;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex))) {
            // Fallback: no mips
            td.MipLevels = 1;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.MiscFlags = 0;
            D3D11_SUBRESOURCE_DATA init{px.data(), w * 4, 0};
            if (FAILED(device_->CreateTexture2D(&td, &init, &tex))) break;
            device_->CreateShaderResourceView(tex, nullptr, &srv);
            tex->Release();
            break;
        }
        ctx_->UpdateSubresource(tex, 0, nullptr, px.data(), w * 4, 0);
        device_->CreateShaderResourceView(tex, nullptr, &srv);
        if (srv) ctx_->GenerateMips(srv);
        tex->Release();
    } while (false);
    safeRelease(conv);
    safeRelease(frame);
    safeRelease(dec);
    safeRelease(stream);
    return srv;
}

// ------------------------------------------------------------------ avatar mesh
bool AvatarMesh::create(Renderer& r, const Avatar& av, std::string& err) {
    release();
    avatar_ = &av;
    ID3D11Device* dev = r.device();
    struct StaticV { float n[3]; float uv[2]; uint16_t j[4]; float w[4]; };
    std::vector<StaticV> sv(av.vertices.size());
    basePos_.resize(av.vertices.size());
    for (size_t i = 0; i < av.vertices.size(); ++i) {
        const Vertex& v = av.vertices[i];
        StaticV& s = sv[i];
        s.n[0] = v.normal.x; s.n[1] = v.normal.y; s.n[2] = v.normal.z;
        s.uv[0] = v.uv[0]; s.uv[1] = v.uv[1];
        for (int k = 0; k < 4; ++k) { s.j[k] = v.joints[k]; s.w[k] = v.weights[k]; }
        basePos_[i] = v.pos;
    }
    curPos_ = basePos_;
    D3D11_BUFFER_DESC bd{};
    D3D11_SUBRESOURCE_DATA init{};
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.ByteWidth = UINT(sv.size() * sizeof(StaticV));
    init.pSysMem = sv.data();
    if (FAILED(dev->CreateBuffer(&bd, &init, &vbStatic_))) { err = "vertex buffer"; return false; }
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = UINT(basePos_.size() * sizeof(Vec3));
    init.pSysMem = basePos_.data();
    if (FAILED(dev->CreateBuffer(&bd, &init, &vbPos_))) { err = "position buffer"; return false; }
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.CPUAccessFlags = 0;
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bd.ByteWidth = UINT(av.indices.size() * 4);
    init.pSysMem = av.indices.data();
    if (FAILED(dev->CreateBuffer(&bd, &init, &ib_))) { err = "index buffer"; return false; }
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = 64;
    bd.ByteWidth = UINT(std::max<size_t>(1, av.bones.size()) * 64);
    if (FAILED(dev->CreateBuffer(&bd, nullptr, &bones_))) { err = "bone buffer"; return false; }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_UNKNOWN;
    sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sd.Buffer.NumElements = UINT(std::max<size_t>(1, av.bones.size()));
    if (FAILED(dev->CreateShaderResourceView(bones_, &sd, &bonesSrv_))) { err = "bone SRV"; return false; }
    for (auto& img : av.images) textures_.push_back(r.createTexture(img));
    skin_.assign(av.bones.size(), Mat4::identity());
    morphWeights_.assign(av.morphs.size(), 0.0f);
    skinDirty_ = posDirty_ = true;
    return true;
}

void AvatarMesh::release() {
    safeRelease(vbStatic_); safeRelease(vbPos_); safeRelease(ib_); safeRelease(bonesSrv_); safeRelease(bones_);
    for (auto& t : textures_) safeRelease(t);
    textures_.clear();
}

void AvatarMesh::setMorphWeights(const std::vector<float>& w) {
    if (w.size() != morphWeights_.size()) return;
    for (size_t i = 0; i < w.size(); ++i)
        if (std::fabs(w[i] - morphWeights_[i]) > 1e-4f) { posDirty_ = true; break; }
    morphWeights_ = w;
}

void AvatarMesh::upload(ID3D11DeviceContext* ctx) {
    D3D11_MAPPED_SUBRESOURCE ms;
    if (skinDirty_ && SUCCEEDED(ctx->Map(bones_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, skin_.data(), skin_.size() * 64);
        ctx->Unmap(bones_, 0);
        skinDirty_ = false;
    }
    if (posDirty_) {
        curPos_ = basePos_;
        for (size_t m = 0; m < morphWeights_.size(); ++m) {
            float w = morphWeights_[m];
            if (w <= 1e-4f) continue;
            for (const MorphDelta& d : avatar_->morphs[m].deltas)
                if (d.vertex < curPos_.size()) curPos_[d.vertex] += d.dpos * w;
        }
        if (SUCCEEDED(ctx->Map(vbPos_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, curPos_.data(), curPos_.size() * sizeof(Vec3));
            ctx->Unmap(vbPos_, 0);
            posDirty_ = false;
        }
    }
}

void AvatarMesh::draw(Renderer& r, const FrameParams& fp, const Mat4& world, const std::vector<MaterialParams>& mats) {
    if (!valid()) return;
    ID3D11DeviceContext* ctx = r.context();
    Renderer::Pipeline P = r.pipeline();
    upload(ctx);

    auto setFrame = [&](bool outline) {
        D3D11_MAPPED_SUBRESOURCE ms;
        if (FAILED(ctx->Map(P.frameCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
        FrameCB cb{};
        copyMat(cb.viewProj, fp.viewProj);
        copyMat(cb.world, world);
        Vec3 l = normalize(fp.lightDir);
        cb.lightDir[0] = l.x; cb.lightDir[1] = l.y; cb.lightDir[2] = l.z;
        cb.lightColor[0] = fp.lightColor.x; cb.lightColor[1] = fp.lightColor.y; cb.lightColor[2] = fp.lightColor.z;
        cb.lightColor[3] = fp.ambient;
        cb.cameraPos[0] = fp.cameraPos.x; cb.cameraPos[1] = fp.cameraPos.y; cb.cameraPos[2] = fp.cameraPos.z;
        cb.misc[0] = outline ? 1.0f : 0.0f;
        std::memcpy(ms.pData, &cb, sizeof cb);
        ctx->Unmap(P.frameCb, 0);
    };
    auto setMat = [&](const MaterialParams& m) {
        D3D11_MAPPED_SUBRESOURCE ms;
        if (FAILED(ctx->Map(P.matCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
        MatCB cb{};
        std::memcpy(cb.base, m.base, 16);
        std::memcpy(cb.shade, m.shade, 12);
        std::memcpy(cb.emissive, m.emissive, 12);
        cb.emissive[3] = m.emissiveStrength;
        std::memcpy(cb.rim, m.rim, 12);
        cb.rim[3] = m.rimPower;
        std::memcpy(cb.outline, m.outline, 12);
        cb.outline[3] = m.outlineWidth;
        cb.params[0] = m.shadeShift; cb.params[1] = m.shadeToony; cb.params[2] = m.alphaCutoff; cb.params[3] = float(m.alphaMode);
        cb.params2[0] = m.unlit ? 1.0f : 0.0f;
        std::memcpy(ms.pData, &cb, sizeof cb);
        ctx->Unmap(P.matCb, 0);
    };

    ID3D11Buffer* vbs[2] = {vbPos_, vbStatic_};
    UINT strides[2] = {12, 44}, offs[2] = {0, 0};
    ctx->IASetVertexBuffers(0, 2, vbs, strides, offs);
    ctx->IASetIndexBuffer(ib_, DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetInputLayout(P.layout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(P.vs, nullptr, 0);
    ctx->PSSetShader(P.ps, nullptr, 0);
    ID3D11Buffer* cbs[2] = {P.frameCb, P.matCb};
    ctx->VSSetConstantBuffers(0, 2, cbs);
    ctx->PSSetConstantBuffers(0, 2, cbs);
    ctx->VSSetShaderResources(0, 1, &bonesSrv_);
    ctx->PSSetSamplers(0, 1, &P.sampler);
    const float bf[4] = {0, 0, 0, 0};

    const Avatar& av = *avatar_;
    auto texOr = [&](int i) { return i >= 0 && size_t(i) < textures_.size() && textures_[size_t(i)] ? textures_[size_t(i)] : r.whiteTexture(); };
    auto drawPrim = [&](const Primitive& p, const MaterialParams& m, const Material& src) {
        ID3D11ShaderResourceView* srvs[3] = {texOr(src.baseTex), texOr(src.shadeTex >= 0 ? src.shadeTex : src.baseTex), texOr(src.emissiveTex)};
        if (src.emissiveTex < 0) srvs[2] = r.whiteTexture();
        ctx->PSSetShaderResources(1, 3, srvs);
        setMat(m);
        ctx->DrawIndexed(p.indexCount, p.indexStart, 0);
    };

    // Opaque + cutout
    setFrame(false);
    ctx->OMSetBlendState(P.blendOpaque, bf, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(fp.reversedZ ? P.dsWriteRev : P.dsWrite, 0);
    std::vector<size_t> blended;
    for (size_t i = 0; i < av.primitives.size(); ++i) {
        const Primitive& p = av.primitives[i];
        const MaterialParams& m = mats[size_t(p.material)];
        if (!m.visible) continue;
        if (m.alphaMode == 2) { blended.push_back(i); continue; }
        ctx->RSSetState(m.doubleSided ? P.rsNone : P.rsBack);
        drawPrim(p, m, av.materials[size_t(p.material)]);
    }
    // Outlines (inverted hull)
    bool anyOutline = false;
    for (size_t i = 0; i < av.primitives.size(); ++i) {
        const MaterialParams& m = mats[size_t(av.primitives[i].material)];
        if (m.visible && m.outlineWidth > 0 && m.alphaMode != 2) { anyOutline = true; break; }
    }
    if (anyOutline) {
        setFrame(true);
        ctx->RSSetState(P.rsFront);
        for (size_t i = 0; i < av.primitives.size(); ++i) {
            const Primitive& p = av.primitives[i];
            const MaterialParams& m = mats[size_t(p.material)];
            if (!m.visible || m.outlineWidth <= 0 || m.alphaMode == 2) continue;
            drawPrim(p, m, av.materials[size_t(p.material)]);
        }
        setFrame(false);
    }
    // Transparent, ordered by render queue
    std::stable_sort(blended.begin(), blended.end(), [&](size_t a, size_t b) {
        return mats[size_t(av.primitives[a].material)].renderQueue < mats[size_t(av.primitives[b].material)].renderQueue;
    });
    ctx->OMSetBlendState(P.blendAlpha, bf, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(fp.reversedZ ? P.dsReadRev : P.dsRead, 0);
    for (size_t i : blended) {
        const Primitive& p = av.primitives[i];
        const MaterialParams& m = mats[size_t(p.material)];
        ctx->RSSetState(m.doubleSided ? P.rsNone : P.rsBack);
        drawPrim(p, m, av.materials[size_t(p.material)]);
    }
}

// ------------------------------------------------------------------ cameras
Mat4 viewFromRotator(const Vec3& loc, float pitch, float yaw, float roll) {
    const float d2r = 3.14159265f / 180.0f;
    float cp = std::cos(pitch * d2r), sp = std::sin(pitch * d2r), cy = std::cos(yaw * d2r), sy = std::sin(yaw * d2r);
    Vec3 F{cp * cy, cp * sy, sp};
    Vec3 R{-sy, cy, 0};
    Vec3 U = normalize(cross(F, R));
    if (std::fabs(roll) > 1e-3f) {
        Quat q = Quat::axisAngle(F, roll * d2r);
        R = q.rotate(R);
        U = q.rotate(U);
    }
    Mat4 v;
    const Vec3 rows[3] = {R, U, F};
    for (int r = 0; r < 3; ++r) {
        v.m[r][0] = rows[r].x;
        v.m[r][1] = rows[r].y;
        v.m[r][2] = rows[r].z;
        v.m[r][3] = -dot(rows[r], loc);
    }
    return v;
}

Mat4 perspectiveLH(float hfov, float aspect, float n, float f, bool reversed) {
    float sx = 1.0f / std::tan(hfov * 3.14159265f / 360.0f);
    float sy = sx * aspect;
    Mat4 p;
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) p.m[r][c] = 0;
    p.m[0][0] = sx;
    p.m[1][1] = sy;
    p.m[3][2] = 1;
    if (reversed) {
        p.m[2][3] = n;  // infinite far plane, depth = n / z
    } else {
        p.m[2][2] = f / (f - n);
        p.m[2][3] = -n * f / (f - n);
    }
    return p;
}

}  // namespace i2v
