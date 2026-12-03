#include "Mod.h"

#include <algorithm>
#include <cmath>

#include "../../third_party/imgui/backends/imgui_impl_dx11.h"
#include "../../third_party/imgui/backends/imgui_impl_win32.h"
#include "../../third_party/imgui/imgui.h"
#include "../core/ReferenceSkeleton.h"
#include "DefaultConfig.h"
#include "Util.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace i2v {

namespace {

LRESULT CALLBACK hookedWndProc(HWND h, UINT m, WPARAM w, LPARAM l);
WNDPROC g_orig = nullptr;

LRESULT CALLBACK hookedWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    bool handled = false;
    LRESULT r = Mod::get().wndProc(h, m, w, l, handled);
    if (handled) return r;
    return CallWindowProcW(g_orig, h, m, w, l);
}

int keyFromName(const std::string& n) {
    if (n.size() >= 2 && (n[0] == 'F' || n[0] == 'f')) {
        int k = std::atoi(n.c_str() + 1);
        if (k >= 1 && k <= 12) return VK_F1 + k - 1;
    }
    if (n == "Insert") return VK_INSERT;
    if (n == "Home") return VK_HOME;
    if (n == "End") return VK_END;
    if (n == "PageUp") return VK_PRIOR;
    if (n == "PageDown") return VK_NEXT;
    return VK_F8;
}

Xform rigidFromMat(const Mat4& m) { return Xform(quatFromMatrix(m), m.translation()); }

}  // namespace

Mod& Mod::get() {
    static Mod m;
    return m;
}

// ------------------------------------------------------------------ config
void Mod::loadConfig() {
    configPath_ = modDir() + "config.json";
    std::string text;
    if (!readFileText(configPath_, text)) {
        text = kDefaultConfig;
        writeFileText(configPath_, text);
        logf("config: wrote defaults to %s", configPath_.c_str());
    }
    try {
        config_ = Json::parse(text);
    } catch (const std::exception& e) {
        logf("config: %s - using defaults", e.what());
        status_ = std::string("config.json has an error: ") + e.what();
        config_ = Json::parse(kDefaultConfig);
    }
    ensureDefaults();
    configStamp_ = fileTimestamp(configPath_);
    overlayKey_ = keyFromName(config_["overlayKey"].str("F8"));
    const Json& ls = config_["lipsync"];
    visemes_.settings.gain = ls["gain"].f(1.0f);
    visemes_.settings.minDb = ls["minDb"].f(-50.0f);
    visemes_.settings.maxDb = ls["maxDb"].f(-18.0f);
    if (crashGuardLevel() >= 1) {
        Json off = Json::parse("{\"enabled\": false}");
        adapter_.configure(off);
        status_ = "Safe mode: the last start did not exit cleanly, so game memory is not read this time (see log).";
    } else {
        adapter_.configure(config_["game"]);
    }
}

void Mod::ensureDefaults() {
    Json def = Json::parse(kDefaultConfig);
    for (auto& kv : def.members())
        if (!config_.has(kv.first)) config_.set(kv.first, kv.second);
    // A newer built-in memory layout replaces an older "game" section (e.g. the old placeholders).
    // To keep a hand-edited layout, set its "layoutVersion" at least as high as the built-in one.
    int have = config_["game"]["layoutVersion"].i(0), want = def["game"]["layoutVersion"].i(0);
    if (have < want) {
        config_.set("game", def["game"]);
        logf("config: game memory layout updated to version %d", want);
        saveConfig();
    }
}

void Mod::saveConfig() {
    if (writeFileText(configPath_, config_.dump(2) + "\n")) configStamp_ = fileTimestamp(configPath_);
    else status_ = "could not save config.json";
}

std::string Mod::absPath(const std::string& rel) const {
    if (rel.empty()) return rel;
    if (rel.size() > 1 && (rel[1] == ':' || (rel[0] == '\\' && rel[1] == '\\'))) return rel;
    return modDir() + rel;
}

std::string Mod::relPath(const std::string& abs) const {
    const std::string& d = modDir();
    if (abs.size() > d.size() && _strnicmp(abs.c_str(), d.c_str(), d.size()) == 0) return abs.substr(d.size());
    return abs;
}

std::string Mod::avatarFor(const std::string& character) const {
    const Json& per = config_["characterAvatars"];
    if (!character.empty() && per[character].isString() && !per[character].str().empty()) return absPath(per[character].str());
    return absPath(config_["defaultAvatar"].str());
}

bool Mod::slotReplaced(int slot) const {
    std::string r = config_["replace"].str("player1");
    if (r == "both") return true;
    if (r == "none") return false;
    return (r == "player2") == (slot == 1);
}

// ------------------------------------------------------------------ avatars
std::shared_ptr<Avatar> Mod::loadOriginal(const std::string& path, std::string& err) {
    auto it = originals_.find(path);
    if (it != originals_.end()) return it->second;
    auto av = std::make_shared<Avatar>();
    if (!loadVrmFile(path, *av, err)) {
        logf("avatar: %s: %s", path.c_str(), err.c_str());
        return nullptr;
    }
    logf("avatar: loaded '%s' (%s, VRM %d.x, %zu vertices, %zu materials)", path.c_str(), av->title.c_str(), av->vrmVersion,
         av->vertices.size(), av->materials.size());
    originals_[path] = av;
    return av;
}

AvatarProfile& Mod::profileFor(const std::string& path, const Avatar* avatar) {
    auto it = profiles_.find(path);
    if (it == profiles_.end()) {
        AvatarProfile p;
        std::string err;
        bool loaded = AvatarProfile::load(profilePathFor(path), p, err);
        if (avatar) {
            p.syncWithAvatar(*avatar);
            if (!loaded) {
                p.suggestClothing(*avatar);
                profileDirty_[path] = true;
            }
        }
        it = profiles_.emplace(path, p).first;
    } else if (avatar) {
        it->second.syncWithAvatar(*avatar);
    }
    return it->second;
}

bool Mod::fitInstance(AvatarInstance& inst, const std::string& path, const GameSkeleton& skel, uintptr_t key, const std::string& character) {
    AvatarProfile& prof = profileFor(path, nullptr);
    if (inst.ok && inst.vrmPath == path && inst.fittedFor == key && inst.fittedScale == prof.scale) return true;
    if (!inst.ok && inst.vrmPath == path && inst.fittedFor == key && inst.fittedScale == prof.scale) return false;  // failed before
    inst.vrmPath = path;
    inst.fittedFor = key;
    inst.fittedScale = prof.scale;
    inst.ok = false;
    inst.mesh.release();
    if (path.empty()) { inst.error = "no avatar selected"; return false; }
    std::string err;
    inst.original = loadOriginal(path, err);
    if (!inst.original) { inst.error = err; return false; }
    AvatarProfile& p = profileFor(path, inst.original.get());

    inst.fitted = *inst.original;
    float basis[9] = {0, 0, 1, -1, 0, 0, 0, 1, 0};
    jsonFloats(config_["basis"], basis, 9);
    inst.fitted.transformBasis(basis, config_["unitScale"].f(100.0f));

    HumanMap map = autoMapBones(skel.names, skel.parents);
    applyBoneOverrides(map, skel.names, config_["boneOverrides"]["*"]);
    if (!character.empty()) applyBoneOverrides(map, skel.names, config_["boneOverrides"][character]);

    RetargetOptions opt;
    opt.userScale = p.scale;
    opt.footIK = p.footIK;
    float up[3] = {0, 0, 1};
    jsonFloats(config_["up"], up, 3);
    opt.up = {up[0], up[1], up[2]};
    if (!inst.retarget.setup(inst.fitted, skel, map, opt, inst.fit, err)) {
        inst.error = err;
        logf("avatar: fit failed: %s", err.c_str());
        return false;
    }
    if (!inst.mesh.create(renderer_, inst.fitted, err)) { inst.error = "GPU upload failed: " + err; return false; }
    inst.springs.reset(inst.fitted);
    inst.springs.enabled = p.springBones;
    inst.morph.assign(inst.fitted.morphs.size(), 0.0f);
    if (inst.clothing.size() != p.clothing.size()) inst.clothing.reset(p.clothing.size());
    inst.ok = true;
    inst.error.clear();
    logf("avatar: fitted '%s' to %s: scale %.3f, height %.1f -> %.1f, %d humanoid bones mapped", relPath(path).c_str(),
         character.empty() ? "skeleton" : character.c_str(), inst.fit.scale, inst.fit.avatarHeight * inst.fit.scale, inst.fit.gameHeight,
         inst.fit.mappedBones);
    return true;
}

void Mod::animateInstance(AvatarInstance& inst, const std::vector<Xform>& pose, const Xform& toWorld, float dt, bool talking) {
    if (!inst.ok) return;
    AvatarProfile& p = profileFor(inst.vrmPath, nullptr);
    inst.retarget.solve(pose, inst.globals);
    inst.springs.enabled = p.springBones;
    inst.springs.update(inst.fitted, inst.globals, toWorld, dt);

    std::vector<Mat4> skin(inst.globals.size());
    for (size_t b = 0; b < skin.size(); ++b) skin[b] = (inst.globals[b] * inst.fitted.bones[b].restGlobal.inverse()).toMat4();
    inst.mesh.setSkin(skin);

    // Expressions -> morph weights: visemes + blink.
    std::fill(inst.morph.begin(), inst.morph.end(), 0.0f);
    auto apply = [&](const char* expr, float w) {
        if (w <= 0) return;
        auto it = inst.fitted.expressions.find(expr);
        if (it == inst.fitted.expressions.end()) return;
        for (auto& b : it->second)
            if (b.morph >= 0 && size_t(b.morph) < inst.morph.size()) inst.morph[size_t(b.morph)] = std::min(1.0f, inst.morph[size_t(b.morph)] + w * b.weight);
    };
    if (talking) {
        const VisemeFrame& vf = visemes_.current();
        for (int v = 0; v < VisCount; ++v) apply(visemeExpression(v), std::min(1.0f, vf.weights[size_t(v)] * p.visemeGain));
    }
    if (p.blink) {
        inst.blinkTimer -= dt;
        if (inst.blinkTimer <= 0 && inst.blinkPhase < 0) inst.blinkPhase = 0;
        if (inst.blinkPhase >= 0) {
            inst.blinkPhase += dt;
            const float dur = 0.15f;
            float w = inst.blinkPhase < dur * 0.5f ? inst.blinkPhase / (dur * 0.5f) : 1.0f - (inst.blinkPhase - dur * 0.5f) / (dur * 0.5f);
            apply("blink", std::clamp(w, 0.0f, 1.0f));
            if (inst.blinkPhase >= dur) {
                inst.blinkPhase = -1;
                std::uniform_real_distribution<float> d(2.0f, 6.0f);
                inst.blinkTimer = d(rng_);
            }
        }
    }
    inst.mesh.setMorphWeights(inst.morph);
    if (inst.lastLostTimer > 0) inst.lastLostTimer -= dt;
}

std::vector<MaterialParams> Mod::materialParams(const AvatarInstance& inst) {
    std::vector<MaterialParams> out(inst.fitted.materials.size());
    auto pit = profiles_.find(inst.vrmPath);
    std::vector<bool> lost;
    if (pit != profiles_.end()) lost = inst.clothing.hiddenMaterials(pit->second, inst.fitted.materialNames());
    float outlineScale = config_["unitScale"].f(100.0f) * inst.fit.scale;
    for (size_t i = 0; i < out.size(); ++i) {
        const Material& src = inst.fitted.materials[i];
        MaterialParams& m = out[i];
        MaterialSettings s = MaterialSettings::fromMaterial(inst.original ? inst.original->materials[i] : src);
        if (pit != profiles_.end()) {
            auto ms = pit->second.materials.find(src.name);
            if (ms != pit->second.materials.end()) s = ms->second;
        }
        m.visible = s.visible && !(i < lost.size() && lost[i]);
        std::copy(s.baseColor, s.baseColor + 4, m.base);
        std::copy(s.shadeColor, s.shadeColor + 3, m.shade);
        std::copy(s.emissive, s.emissive + 3, m.emissive);
        m.emissiveStrength = s.emissiveStrength;
        std::copy(s.rimColor, s.rimColor + 3, m.rim);
        m.rimPower = s.rimPower;
        std::copy(s.outlineColor, s.outlineColor + 3, m.outline);
        m.outlineWidth = s.outlineWidth * outlineScale;
        m.shadeShift = s.shadeShift;
        m.shadeToony = s.shadeToony;
        m.alphaCutoff = s.alphaCutoff;
        m.alphaMode = int(src.alphaMode);
        m.doubleSided = s.doubleSided;
        m.unlit = src.unlit;
        m.renderQueue = src.renderQueue;
    }
    return out;
}

void Mod::loseClothing(AvatarInstance& inst) {
    AvatarProfile& p = profileFor(inst.vrmPath, nullptr);
    if (inst.clothing.size() != p.clothing.size()) inst.clothing.reset(p.clothing.size());
    int k = inst.clothing.loseRandomItem(rng_);
    if (k >= 0) {
        inst.lastLostItem = p.clothing[size_t(k)].name;
        inst.lastLostTimer = 3.0f;
        logf("clothing: lost '%s'", inst.lastLostItem.c_str());
    }
}

void Mod::prescan() {
    try {
        Json def = Json::parse(kDefaultConfig);
        Json game = def["game"];
        std::string text;
        if (readFileText(modDir() + "config.json", text)) {
            Json user = Json::parse(text);
            if (user["game"]["layoutVersion"].i(0) >= def["game"]["layoutVersion"].i(0)) game = user["game"];
        }
        if (!game["enabled"].b(true)) return;
        DWORD t0 = GetTickCount();
        GameAdapter::prescan(game);
        logf("game: code patterns scanned in %lu ms", GetTickCount() - t0);
    } catch (const std::exception& e) {
        logf("prescan: %s", e.what());
    }
}

// ------------------------------------------------------------------ frame
bool Mod::initialize(IDXGISwapChain* swap) {
    logf("init: first frame - loading config");
    swap_ = swap;
    loadConfig();
    logf("init: config loaded, creating renderer");
    std::string err;
    if (!renderer_.init(swap, err)) {
        logf("renderer: init failed: %s", err.c_str());
        return false;
    }
    DXGI_SWAP_CHAIN_DESC sd;
    swap->GetDesc(&sd);
    hwnd_ = sd.OutputWindow;
    logf("init: renderer ready, starting editor UI");
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    static std::string iniPath = writableDir() + "imgui.ini";
    io.IniFilename = iniPath.c_str();
    ImGui::StyleColorsDark();
    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(renderer_.device(), renderer_.context());
    g_orig = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hookedWndProc)));
    origWndProc_ = g_orig;
    refSkeleton_ = makeReferenceSkeleton(180.0f);
    logf("init: editor ready, starting audio capture");
    if (config_["lipsync"]["mode"].str("auto") != "off") audio_.start();
    editPath_ = absPath(config_["defaultAvatar"].str());
    logf("Injustice2Vroid initialised (%ux%u). Press %s for the editor.", sd.BufferDesc.Width, sd.BufferDesc.Height,
         config_["overlayKey"].str("F8").c_str());
    status_ = "Press " + config_["overlayKey"].str("F8") + " to open the Injustice2Vroid editor";
    return true;
}

void Mod::updateAudio() {
    audioScratch_.clear();
    audio_.drain(audioScratch_);
    if (audio_.sampleRate() > 0) {
        static int lastRate = 0;
        if (lastRate != audio_.sampleRate()) { visemes_.setSampleRate(audio_.sampleRate()); lastRate = audio_.sampleRate(); }
    }
    if (!audioScratch_.empty()) visemes_.push(audioScratch_.data(), audioScratch_.size());
    else visemes_.silence();
}

void Mod::updateGame(float dt) {
    adapter_.update();
    std::string mode = config_["lipsync"]["mode"].str("auto");
    bool hide = config_["hideOriginal"].b(true);
    for (int s = 0; s < 2; ++s) {
        AvatarInstance& inst = slots_[s];
        const PlayerState& ps = adapter_.player(s);
        if (!slotReplaced(s) || !ps.valid) {
            adapter_.setOriginalHidden(s, false);
            continue;
        }
        std::string path = avatarFor(ps.character);
        if (!fitInstance(inst, path, ps.skeleton, ps.meshKey, ps.character)) {
            adapter_.setOriginalHidden(s, false);
            continue;
        }
        // Round loss -> lose clothing.
        if (ps.roundsKnown) {
            auto ev = inst.rounds.update(adapter_.inMatch(), ps.roundsLost);
            if (ev == RoundTracker::Event::NewMatch) inst.clothing.reset(profileFor(path, nullptr).clothing.size());
            else if (ev == RoundTracker::Event::RoundLost) loseClothing(inst);
        }
        bool talking = false;
        if (mode == "auto") talking = ps.speaking >= 0 ? ps.speaking == 1 : visemes_.current().voiced;
        else if (mode == "vad") talking = visemes_.current().voiced;
        animateInstance(inst, ps.pose, rigidFromMat(ps.componentToWorld), dt, talking);
        adapter_.setOriginalHidden(s, hide);
    }
}

void Mod::renderGame() {
    const CameraState& cam = adapter_.camera();
    bool any = false;
    for (int s = 0; s < 2; ++s) any |= slotReplaced(s) && slots_[s].ok && adapter_.player(s).valid;
    if (!any || !cam.valid) return;
    std::string depthMode = config_["render"]["depth"].str("auto");
    ID3D11DepthStencilView* dsv = depthMode == "off" ? nullptr : frameDepth_;
    if (dsv) {
        // Only usable if it matches the back buffer.
        ID3D11Resource* res = nullptr;
        dsv->GetResource(&res);
        D3D11_TEXTURE2D_DESC d{};
        ID3D11Texture2D* t = nullptr;
        if (res && SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t)))) { t->GetDesc(&d); t->Release(); }
        if (res) res->Release();
        UINT w, h;
        renderer_.backbufferSize(w, h);
        if (w && (d.Width != w || d.Height != h || d.SampleDesc.Count != 1)) dsv = nullptr;
    }
    bool reversed = dsv ? reversedZ_ : false;
    if (!renderer_.beginBackbuffer(dsv, reversed)) return;
    UINT w, h;
    renderer_.backbufferSize(w, h);
    FrameParams fp;
    Mat4 view = viewFromRotator(cam.location, cam.pitch, cam.yaw, cam.roll);
    fp.viewProj = perspectiveLH(cam.fovDeg, h ? float(w) / float(h) : 1.777f, config_["render"]["near"].f(10.0f), 100000.0f, reversed) * view;
    fp.reversedZ = reversed;
    fp.cameraPos = cam.location;
    float ld[3] = {-0.4f, 0.6f, -0.7f}, lc[3] = {1, 1, 1};
    jsonFloats(config_["render"]["lightDir"], ld, 3);
    jsonFloats(config_["render"]["lightColor"], lc, 3);
    // Light direction is given in camera space (x right, y up, z forward).
    Vec3 lcam{ld[0], ld[1], ld[2]};
    fp.lightDir = {view.m[0][0] * lcam.x + view.m[1][0] * lcam.y + view.m[2][0] * lcam.z,
                   view.m[0][1] * lcam.x + view.m[1][1] * lcam.y + view.m[2][1] * lcam.z,
                   view.m[0][2] * lcam.x + view.m[1][2] * lcam.y + view.m[2][2] * lcam.z};
    fp.lightColor = {lc[0], lc[1], lc[2]};
    fp.ambient = config_["render"]["ambient"].f(0.4f);
    for (int s = 0; s < 2; ++s) {
        AvatarInstance& inst = slots_[s];
        if (!slotReplaced(s) || !inst.ok || !adapter_.player(s).valid) continue;
        inst.mesh.draw(renderer_, fp, adapter_.player(s).componentToWorld, materialParams(inst));
    }
    renderer_.endBackbuffer();
}

void Mod::renderPreview(float dt) {
    if (editPath_.empty()) return;
    bool talk = previewTalk_ || visemes_.current().voiced;
    auto pose = referenceIdlePose(refSkeleton_, time_, previewTalk_ ? 1.0f : 0.0f);
    if (!fitInstance(preview_, editPath_, refSkeleton_, 1, "")) return;
    if (previewTalk_) {
        // Synthetic speech for testing visemes without game audio.
        float t = time_ * 7.0f;
        std::vector<float> fake(800);
        static const float f1s[5] = {760, 300, 330, 500, 520}, f2s[5] = {1250, 2250, 1000, 1850, 880};
        int v = int(t) % 5;
        float ph = 0;
        for (size_t i = 0; i < fake.size(); ++i) {
            ph += 1.0f;
            float x = 0;
            for (int hmn = 1; hmn < 30; ++hmn) {
                float f = 120.0f * hmn;
                float g = 1.0f / (1 + std::pow((f - f1s[v]) / 120.0f, 2.0f)) + 0.7f / (1 + std::pow((f - f2s[v]) / 150.0f, 2.0f));
                x += g * std::sin(2 * 3.14159f * f * (float(i) / 48000.0f + time_));
            }
            fake[i] = 0.05f * x * (0.6f + 0.4f * std::sin(t * 3.14159f));
        }
        visemes_.push(fake.data(), fake.size());
    }
    animateInstance(preview_, pose, Xform(), dt, talk);
}

void Mod::onPresent(IDXGISwapChain* swap) {
    if (failed_) return;
    if (!initialized_) {
        initialized_ = true;
        if (!initialize(swap)) { failed_ = true; return; }
    }
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    float dt = lastQpc_ ? float(double(q.QuadPart - lastQpc_) / double(f.QuadPart)) : 1.0f / 60.0f;
    lastQpc_ = q.QuadPart;
    dt = std::clamp(dt, 0.0f, 0.1f);
    time_ += dt;

    // Hot reload config.json edited outside the game.
    reloadTimer_ -= dt;
    if (reloadTimer_ <= 0) {
        reloadTimer_ = 1.0f;
        if (fileTimestamp(configPath_) != configStamp_) {
            logf("config: reloading");
            adapter_.restoreAll();
            loadConfig();
            for (auto& s : slots_) s.fittedFor = 0;
            preview_.fittedFor = 0;
        }
    }

    bool down = (GetAsyncKeyState(overlayKey_) & 0x8000) != 0;
    if (down && !keyWasDown_) {
        overlayOpen_ = !overlayOpen_;
        if (!overlayOpen_) {
            // Autosave edits when the editor closes.
            for (auto& kv : profileDirty_)
                if (kv.second) {
                    std::string err;
                    if (profiles_[kv.first].save(profilePathFor(kv.first), err)) kv.second = false;
                }
        }
    }
    keyWasDown_ = down;

    updateAudio();
    updateGame(dt);
    renderGame();

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::GetIO().MouseDrawCursor = overlayOpen_;
    if (overlayOpen_) {
        renderPreview(dt);
        drawOverlay();
    } else {
        // Small notifications: clothing lost, errors.
        for (int s = 0; s < 2; ++s)
            if (slots_[s].lastLostTimer > 0) {
                ImGui::SetNextWindowPos(ImVec2(20, 80.0f + 40.0f * s), ImGuiCond_Always);
                ImGui::SetNextWindowBgAlpha(0.5f);
                ImGui::Begin(s ? "##lost2" : "##lost1", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize);
                ImGui::Text("P%d lost: %s", s + 1, slots_[s].lastLostItem.c_str());
                ImGui::End();
            }
        if (!status_.empty() && time_ < 12.0f) {
            ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(0.5f);
            ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize);
            ImGui::TextUnformatted(status_.c_str());
            ImGui::End();
        }
    }
    ImGui::Render();
    // ImGui draws to the back buffer through its own RTV binding.
    UINT w, h;
    renderer_.backbufferSize(w, h);
    if (renderer_.beginBackbuffer(nullptr, false)) {
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        renderer_.endBackbuffer();
    }

    if (frameDepth_) { frameDepth_->Release(); frameDepth_ = nullptr; }
    depthSeenThisFrame_ = false;
}

void Mod::onResizeBuffers() {
    renderer_.releaseBackbuffer();
    if (frameDepth_) { frameDepth_->Release(); frameDepth_ = nullptr; }
}

void Mod::onClearDepth(ID3D11DeviceContext*, ID3D11DepthStencilView* dsv, UINT flags, float depth) {
    if (!initialized_ || failed_ || depthSeenThisFrame_ || !(flags & D3D11_CLEAR_DEPTH) || !dsv) return;
    UINT w, h;
    renderer_.backbufferSize(w, h);
    ID3D11Resource* res = nullptr;
    dsv->GetResource(&res);
    if (!res) return;
    ID3D11Texture2D* t = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t)))) { t->GetDesc(&d); t->Release(); }
    res->Release();
    if (w && d.Width == w && d.Height == h) {
        frameDepth_ = dsv;
        frameDepth_->AddRef();
        reversedZ_ = depth < 0.5f;
        depthSeenThisFrame_ = true;
    }
}

void Mod::shutdown() {
    adapter_.restoreAll();
    audio_.stop();
    for (auto& kv : profileDirty_)
        if (kv.second) {
            std::string err;
            profiles_[kv.first].save(profilePathFor(kv.first), err);
        }
}

LRESULT Mod::wndProc(HWND h, UINT m, WPARAM w, LPARAM l, bool& handled) {
    if (!overlayOpen_ || !ImGui::GetCurrentContext()) return 0;
    ImGui_ImplWin32_WndProcHandler(h, m, w, l);
    ImGuiIO& io = ImGui::GetIO();
    bool mouse = m >= WM_MOUSEFIRST && m <= WM_MOUSELAST;
    bool key = (m >= WM_KEYFIRST && m <= WM_KEYLAST) || m == WM_CHAR;
    if ((mouse && io.WantCaptureMouse) || (key && io.WantCaptureKeyboard)) handled = true;
    return handled ? 1 : 0;
}

}  // namespace i2v
