// Direct3D 11 renderer for VRM avatars: GPU skinning, CPU morph targets,
// a simplified MToon (toon) shader with outlines, and an offscreen preview.
#pragma once
#include <d3d11.h>

#include <string>
#include <vector>

#include "../core/Avatar.h"
#include "../core/Math.h"

namespace i2v {

struct FrameParams {
    Mat4 viewProj;           // column-vector convention, world -> clip
    Vec3 cameraPos;
    Vec3 lightDir{0.3f, -0.5f, 0.8f};  // direction *towards* the light (world)
    Vec3 lightColor{1, 1, 1};
    float ambient = 0.35f;
    bool reversedZ = false;
};

// Final per-material shading values (avatar defaults + player's profile edits).
struct MaterialParams {
    bool visible = true;
    float base[4] = {1, 1, 1, 1};
    float shade[3] = {0.8f, 0.8f, 0.8f};
    float emissive[3] = {0, 0, 0};
    float emissiveStrength = 1;
    float rim[3] = {0, 0, 0};
    float rimPower = 5;
    float outline[3] = {0, 0, 0};
    float outlineWidth = 0;  // world units
    float shadeShift = 0, shadeToony = 0.9f, alphaCutoff = 0.5f;
    int alphaMode = 0;
    bool doubleSided = false;
    bool unlit = false;
    int renderQueue = 0;
};

class Renderer;

class AvatarMesh {
public:
    ~AvatarMesh() { release(); }
    bool create(Renderer& r, const Avatar& avatar, std::string& err);
    void release();
    bool valid() const { return ib_ != nullptr; }

    // skin[b] = animatedGlobal(b) * inverse(restGlobal(b)), component space.
    void setSkin(const std::vector<Mat4>& skin) { skin_ = skin; skinDirty_ = true; }
    void setMorphWeights(const std::vector<float>& w);
    void draw(Renderer& r, const FrameParams& fp, const Mat4& world, const std::vector<MaterialParams>& mats);

private:
    void upload(ID3D11DeviceContext* ctx);

    const Avatar* avatar_ = nullptr;
    ID3D11Buffer* vbStatic_ = nullptr;
    ID3D11Buffer* vbPos_ = nullptr;
    ID3D11Buffer* ib_ = nullptr;
    ID3D11Buffer* bones_ = nullptr;
    ID3D11ShaderResourceView* bonesSrv_ = nullptr;
    std::vector<ID3D11ShaderResourceView*> textures_;
    std::vector<Mat4> skin_;
    std::vector<float> morphWeights_;
    std::vector<Vec3> basePos_, curPos_;
    bool skinDirty_ = true, posDirty_ = true;
};

class Renderer {
public:
    bool init(IDXGISwapChain* swapChain, std::string& err);
    void shutdown();
    bool ready() const { return device_ != nullptr && vs_ != nullptr; }

    ID3D11Device* device() const { return device_; }
    ID3D11DeviceContext* context() const { return ctx_; }

    // Game-screen rendering into the back buffer. `gameDepth` may be null.
    bool beginBackbuffer(ID3D11DepthStencilView* gameDepth, bool reversedZ);
    void endBackbuffer();
    void releaseBackbuffer();  // before ResizeBuffers
    void backbufferSize(UINT& w, UINT& h) const { w = bbWidth_; h = bbHeight_; }

    // Offscreen preview (shown in the editor window).
    bool beginPreview(UINT w, UINT h);
    void endPreview();
    ID3D11ShaderResourceView* previewTexture() const { return previewSrv_; }

    ID3D11ShaderResourceView* createTexture(const Image& img);
    ID3D11ShaderResourceView* whiteTexture() const { return white_; }

    // Internal pipeline objects used by AvatarMesh.
    struct Pipeline {
        ID3D11VertexShader* vs;
        ID3D11PixelShader* ps;
        ID3D11InputLayout* layout;
        ID3D11Buffer* frameCb;
        ID3D11Buffer* matCb;
        ID3D11SamplerState* sampler;
        ID3D11RasterizerState* rsBack;
        ID3D11RasterizerState* rsNone;
        ID3D11RasterizerState* rsFront;
        ID3D11BlendState* blendOpaque;
        ID3D11BlendState* blendAlpha;
        ID3D11DepthStencilState* dsWrite;
        ID3D11DepthStencilState* dsRead;
        ID3D11DepthStencilState* dsWriteRev;
        ID3D11DepthStencilState* dsReadRev;
    };
    Pipeline pipeline() const {
        return {vs_, ps_, layout_, frameCb_, matCb_, sampler_, rsBack_, rsNone_, rsFront_, blendOpaque_, blendAlpha_, dsWrite_, dsRead_, dsWriteRev_, dsReadRev_};
    }

private:
    struct StateBackup;
    void saveState();
    void restoreState();
    bool ensureOwnDepth(UINT w, UINT h, UINT samples);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    IDXGISwapChain* swap_ = nullptr;
    ID3D11RenderTargetView* bbRtv_ = nullptr;
    UINT bbWidth_ = 0, bbHeight_ = 0, bbSamples_ = 1;
    ID3D11Texture2D* ownDepth_ = nullptr;
    ID3D11DepthStencilView* ownDsv_ = nullptr;
    UINT ownDepthW_ = 0, ownDepthH_ = 0;

    ID3D11Texture2D* previewTex_ = nullptr;
    ID3D11RenderTargetView* previewRtv_ = nullptr;
    ID3D11ShaderResourceView* previewSrv_ = nullptr;
    ID3D11Texture2D* previewDepth_ = nullptr;
    ID3D11DepthStencilView* previewDsv_ = nullptr;
    UINT previewW_ = 0, previewH_ = 0;

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11Buffer* frameCb_ = nullptr;
    ID3D11Buffer* matCb_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11RasterizerState *rsBack_ = nullptr, *rsNone_ = nullptr, *rsFront_ = nullptr;
    ID3D11BlendState *blendOpaque_ = nullptr, *blendAlpha_ = nullptr;
    ID3D11DepthStencilState *dsWrite_ = nullptr, *dsRead_ = nullptr, *dsWriteRev_ = nullptr, *dsReadRev_ = nullptr;
    ID3D11ShaderResourceView* white_ = nullptr;
    StateBackup* backup_ = nullptr;
};

// Camera helpers (Unreal conventions: X forward, Y right, Z up; degrees).
Mat4 viewFromRotator(const Vec3& location, float pitchDeg, float yawDeg, float rollDeg);
Mat4 perspectiveLH(float hfovDeg, float aspect, float zNear, float zFar, bool reversed);

}  // namespace i2v
