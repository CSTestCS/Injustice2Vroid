// Ties everything together; driven from the swap chain's Present hook.
#pragma once
#include <d3d11.h>
#include <dxgi.h>

#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../core/Avatar.h"
#include "../core/BoneMap.h"
#include "../core/Json.h"
#include "../core/Profile.h"
#include "../core/Retarget.h"
#include "../core/Visemes.h"
#include "AudioCapture.h"
#include "GameAdapter.h"
#include "Renderer.h"

namespace i2v {

// One VRM avatar fitted to one skeleton (a game character, or the preview rig).
struct AvatarInstance {
    std::string vrmPath;
    std::shared_ptr<Avatar> original;  // as loaded (shared between instances)
    Avatar fitted;                     // converted to game space and fitted
    Retargeter retarget;
    FitReport fit;
    SpringBoneSim springs;
    AvatarMesh mesh;
    ClothingState clothing;
    RoundTracker rounds;
    std::vector<Xform> globals;
    std::vector<float> morph;
    uintptr_t fittedFor = 0;           // skeleton identity this instance was fitted to
    float fittedScale = 0;
    bool ok = false;
    std::string error;
    float blinkTimer = 2.0f, blinkPhase = -1.0f;
    std::string lastLostItem;
    float lastLostTimer = 0;
};

class Mod {
public:
    static Mod& get();

    void onPresent(IDXGISwapChain* swap);
    void onResizeBuffers();
    void onClearDepth(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT flags, float depth);
    void shutdown();
    LRESULT wndProc(HWND, UINT, WPARAM, LPARAM, bool& handled);

private:
    Mod() = default;
    bool initialize(IDXGISwapChain* swap);
public:
    // Scans the game code for the configured patterns (worker thread, before hooking).
    void prescan();
private:
    void loadConfig();
    void saveConfig();
    void ensureDefaults();

    // Avatars
    std::shared_ptr<Avatar> loadOriginal(const std::string& path, std::string& err);
    AvatarProfile& profileFor(const std::string& path, const Avatar* avatar);
    bool fitInstance(AvatarInstance& inst, const std::string& path, const GameSkeleton& skel, uintptr_t key, const std::string& character);
    void animateInstance(AvatarInstance& inst, const std::vector<Xform>& pose, const Xform& toWorld, float dt, bool talking);
    std::vector<MaterialParams> materialParams(const AvatarInstance& inst);
    std::string avatarFor(const std::string& character) const;
    bool slotReplaced(int slot) const;
    void loseClothing(AvatarInstance& inst);

    // Frame steps
    void updateAudio();
    void updateGame(float dt);
    void renderGame();
    void renderPreview(float dt);

    // Overlay (Overlay.cpp)
    void drawOverlay();
    void tabAvatar();
    void tabMaterials();
    void tabClothing();
    void tabLipSync();
    void tabBones();
    void tabGame();
    std::vector<std::string> listAvatars() const;
    std::string relPath(const std::string& abs) const;
    std::string absPath(const std::string& rel) const;

    bool initialized_ = false, failed_ = false;
    IDXGISwapChain* swap_ = nullptr;
    HWND hwnd_ = nullptr;
    WNDPROC origWndProc_ = nullptr;
    Renderer renderer_;
    GameAdapter adapter_;
    AudioCapture audio_;
    VisemeAnalyzer visemes_;
    std::vector<float> audioScratch_;
    std::mt19937 rng_{std::random_device{}()};

    Json config_;
    std::string configPath_;
    long long configStamp_ = 0;
    float reloadTimer_ = 0;

    std::map<std::string, std::shared_ptr<Avatar>> originals_;
    std::map<std::string, AvatarProfile> profiles_;
    std::map<std::string, bool> profileDirty_;
    AvatarInstance slots_[2];
    AvatarInstance preview_;
    std::string editPath_;  // avatar being edited in the overlay
    GameSkeleton refSkeleton_;
    float time_ = 0;
    long long lastQpc_ = 0;

    // Depth buffer captured from the game for occlusion.
    ID3D11DepthStencilView* frameDepth_ = nullptr;
    bool reversedZ_ = false;
    bool depthSeenThisFrame_ = false;

    // Overlay state
    bool overlayOpen_ = false;
    bool keyWasDown_ = false;
    int overlayKey_ = VK_F8;
    int selectedMaterial_ = 0;
    float previewYaw_ = 200, previewPitch_ = 5, previewDist_ = 260;
    bool previewTalk_ = false;
    std::string status_;
};

}  // namespace i2v
