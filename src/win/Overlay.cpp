// In-game editor (ImGui): avatar choice, material adjustments, clothing
// items, lip sync tuning, bone mapping and game-hook diagnostics.
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../../third_party/imgui/imgui.h"
#include "../core/ReferenceSkeleton.h"
#include "Mod.h"
#include "Util.h"

namespace i2v {

namespace {

bool inputString(const char* label, std::string& s, size_t cap = 128) {
    std::vector<char> buf(cap, 0);
    std::strncpy(buf.data(), s.c_str(), cap - 1);
    if (ImGui::InputText(label, buf.data(), cap)) { s = buf.data(); return true; }
    return false;
}

std::string fileName(const std::string& p) {
    size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? p : p.substr(s + 1);
}

}  // namespace

std::vector<std::string> Mod::listAvatars() const {
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    std::wstring pattern = widen(modDir() + "avatars\\*.vrm");
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(modDir() + "avatars\\" + narrow(fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

void Mod::drawOverlay() {
    ImGui::SetNextWindowSize(ImVec2(900, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Injustice2Vroid", &overlayOpen_)) {
        ImGui::End();
        return;
    }
    // Left: preview. Right: tabs.
    ImGui::BeginChild("preview", ImVec2(330, 0), true);
    ImGui::TextDisabled("Preview (drag to orbit, wheel to zoom)");
    ImVec2 avail = ImGui::GetContentRegionAvail();
    UINT pw = UINT(std::max(64.0f, avail.x)), ph = UINT(std::max(64.0f, avail.y - 70));
    if (preview_.ok && renderer_.beginPreview(pw, ph)) {
        FrameParams fp;
        float d2r = 3.14159265f / 180.0f;
        Vec3 target{0, 0, 95};
        Vec3 eye = target + Vec3{std::cos(previewYaw_ * d2r) * std::cos(previewPitch_ * d2r), std::sin(previewYaw_ * d2r) * std::cos(previewPitch_ * d2r),
                                 std::sin(previewPitch_ * d2r)} * previewDist_;
        Vec3 dir = normalize(target - eye);
        float yaw = std::atan2(dir.y, dir.x) / d2r, pitch = std::asin(dir.z) / d2r;
        Mat4 view = viewFromRotator(eye, pitch, yaw, 0);
        fp.viewProj = perspectiveLH(50.0f, float(pw) / float(ph), 5.0f, 5000.0f, false) * view;
        fp.cameraPos = eye;
        Vec3 l{-0.4f, 0.6f, -0.7f};
        fp.lightDir = {view.m[0][0] * l.x + view.m[1][0] * l.y + view.m[2][0] * l.z, view.m[0][1] * l.x + view.m[1][1] * l.y + view.m[2][1] * l.z,
                       view.m[0][2] * l.x + view.m[1][2] * l.y + view.m[2][2] * l.z};
        fp.ambient = config_["render"]["ambient"].f(0.4f);
        preview_.mesh.draw(renderer_, fp, Mat4::identity(), materialParams(preview_));
        renderer_.endPreview();
        ImGui::Image(reinterpret_cast<ImTextureID>(renderer_.previewTexture()), ImVec2(float(pw), float(ph)));
        if (ImGui::IsItemHovered()) {
            ImGuiIO& io = ImGui::GetIO();
            if (ImGui::IsMouseDown(0)) { previewYaw_ -= io.MouseDelta.x * 0.5f; previewPitch_ = std::clamp(previewPitch_ + io.MouseDelta.y * 0.3f, -60.0f, 60.0f); }
            previewDist_ = std::clamp(previewDist_ * (1.0f - io.MouseWheel * 0.1f), 60.0f, 800.0f);
        }
    } else {
        ImGui::Dummy(ImVec2(float(pw), float(ph)));
        if (editPath_.empty()) ImGui::TextWrapped("Pick an avatar in the Avatar tab.");
        else if (!preview_.error.empty()) ImGui::TextWrapped("Error: %s", preview_.error.c_str());
    }
    ImGui::Checkbox("Talk test", &previewTalk_);
    ImGui::SameLine();
    if (ImGui::Button("Lose clothing")) loseClothing(preview_);
    ImGui::SameLine();
    if (ImGui::Button("Redress")) preview_.clothing.reset(profileFor(preview_.vrmPath, nullptr).clothing.size());
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("tabs");
    if (!status_.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%s", status_.c_str());
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Avatar")) { tabAvatar(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Materials")) { tabMaterials(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Clothing")) { tabClothing(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Lip sync")) { tabLipSync(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Bone map")) { tabBones(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Game")) { tabGame(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    ImGui::End();
}

void Mod::tabAvatar() {
    auto avatars = listAvatars();
    ImGui::TextWrapped("Put .vrm files (exported from VRoid Studio) in:");
    ImGui::TextDisabled("%savatars", modDir().c_str());
    if (ImGui::Button("Open avatars folder"))
        ShellExecuteW(nullptr, L"open", widen(modDir() + "avatars").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::Separator();

    auto avatarCombo = [&](const char* label, std::string current, std::string& chosen) {
        bool changed = false;
        std::string shown = current.empty() ? "(none - keep game character)" : fileName(current);
        if (ImGui::BeginCombo(label, shown.c_str())) {
            if (ImGui::Selectable("(none - keep game character)", current.empty())) { chosen = ""; changed = true; }
            for (auto& a : avatars)
                if (ImGui::Selectable(fileName(a).c_str(), a == current)) { chosen = a; changed = true; }
            ImGui::EndCombo();
        }
        return changed;
    };

    std::string chosen;
    if (avatarCombo("Default avatar", absPath(config_["defaultAvatar"].str()), chosen)) {
        config_.set("defaultAvatar", relPath(chosen));
        saveConfig();
        editPath_ = chosen;
        for (auto& s : slots_) s.fittedFor = 0;
    }
    for (int s = 0; s < 2; ++s) {
        const PlayerState& ps = adapter_.player(s);
        if (!ps.valid || ps.character.empty()) continue;
        std::string cur = config_["characterAvatars"][ps.character].str();
        std::string label = "Avatar for " + ps.character + " (P" + std::to_string(s + 1) + ")";
        if (avatarCombo(label.c_str(), absPath(cur), chosen)) {
            Json& per = config_.at("characterAvatars");
            if (chosen.empty()) per.erase(ps.character);
            else per.set(ps.character, relPath(chosen));
            saveConfig();
            slots_[s].fittedFor = 0;
            if (!chosen.empty()) editPath_ = chosen;
        }
    }
    static const char* replaceItems[] = {"player1", "player2", "both", "none"};
    std::string rep = config_["replace"].str("player1");
    int ri = 0;
    for (int i = 0; i < 4; ++i) if (rep == replaceItems[i]) ri = i;
    if (ImGui::Combo("Replace", &ri, "Player 1\0Player 2\0Both players\0Nobody (disabled)\0")) {
        config_.set("replace", replaceItems[ri]);
        saveConfig();
    }

    ImGui::Separator();
    if (avatarCombo("Edit avatar", editPath_, chosen)) { editPath_ = chosen; preview_.fittedFor = 0; }
    if (editPath_.empty()) return;
    std::string err;
    auto original = loadOriginal(editPath_, err);
    if (!original) { ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", err.c_str()); return; }
    AvatarProfile& p = profileFor(editPath_, original.get());
    ImGui::Text("%s  (VRM %d.x, %zu vertices, %zu materials)", original->title.c_str(), original->vrmVersion, original->vertices.size(), original->materials.size());
    if (preview_.ok)
        ImGui::Text("Height match: avatar scaled x%.3f (uniform, no stretching)", preview_.fit.scale);
    bool dirty = false;
    dirty |= ImGui::SliderFloat("Extra scale", &p.scale, 0.7f, 1.3f, "%.3f");
    if (ImGui::Checkbox("Foot IK (plant feet)", &p.footIK)) { dirty = true; for (auto& s : slots_) s.fittedFor = 0; preview_.fittedFor = 0; }
    dirty |= ImGui::Checkbox("Hair / skirt physics", &p.springBones);
    dirty |= ImGui::Checkbox("Blink", &p.blink);
    dirty |= ImGui::SliderFloat("Mouth movement", &p.visemeGain, 0.0f, 2.0f);
    if (dirty) profileDirty_[editPath_] = true;
    if (ImGui::Button("Save avatar settings")) {
        if (p.save(profilePathFor(editPath_), err)) profileDirty_[editPath_] = false;
        else status_ = err;
    }
    if (profileDirty_[editPath_]) { ImGui::SameLine(); ImGui::TextDisabled("(unsaved - saved automatically when the editor closes)"); }
}

void Mod::tabMaterials() {
    if (editPath_.empty()) { ImGui::TextDisabled("No avatar selected."); return; }
    std::string err;
    auto original = loadOriginal(editPath_, err);
    if (!original) return;
    AvatarProfile& p = profileFor(editPath_, original.get());
    auto& mats = original->materials;
    selectedMaterial_ = std::clamp(selectedMaterial_, 0, int(mats.size()) - 1);
    ImGui::BeginChild("matlist", ImVec2(220, 0), true);
    for (int i = 0; i < int(mats.size()); ++i) {
        bool vis = p.materials[mats[size_t(i)].name].visible;
        std::string label = (vis ? "" : "[hidden] ") + mats[size_t(i)].name + "##m" + std::to_string(i);
        if (ImGui::Selectable(label.c_str(), selectedMaterial_ == i)) selectedMaterial_ = i;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("matedit");
    const Material& src = mats[size_t(selectedMaterial_)];
    MaterialSettings& s = p.materials[src.name];
    ImGui::TextWrapped("%s", src.name.c_str());
    ImGui::TextDisabled("%s%s", src.alphaMode == AlphaMode::Blend ? "transparent" : src.alphaMode == AlphaMode::Mask ? "cutout" : "opaque",
                        src.baseTex >= 0 ? ", textured" : "");
    bool d = false;
    d |= ImGui::Checkbox("Visible", &s.visible);
    d |= ImGui::ColorEdit4("Base colour", s.baseColor, ImGuiColorEditFlags_Float);
    d |= ImGui::ColorEdit3("Shade colour", s.shadeColor, ImGuiColorEditFlags_Float);
    d |= ImGui::SliderFloat("Shade shift", &s.shadeShift, -1.0f, 1.0f);
    d |= ImGui::SliderFloat("Toony", &s.shadeToony, 0.0f, 1.0f);
    d |= ImGui::ColorEdit3("Emission", s.emissive, ImGuiColorEditFlags_Float);
    d |= ImGui::SliderFloat("Emission strength", &s.emissiveStrength, 0.0f, 5.0f);
    d |= ImGui::ColorEdit3("Rim colour", s.rimColor, ImGuiColorEditFlags_Float);
    d |= ImGui::SliderFloat("Rim power", &s.rimPower, 0.1f, 20.0f);
    float widthMm = s.outlineWidth * 1000.0f;
    if (ImGui::SliderFloat("Outline (mm)", &widthMm, 0.0f, 10.0f)) { s.outlineWidth = widthMm / 1000.0f; d = true; }
    d |= ImGui::ColorEdit3("Outline colour", s.outlineColor, ImGuiColorEditFlags_Float);
    if (src.alphaMode == AlphaMode::Mask) d |= ImGui::SliderFloat("Alpha cutoff", &s.alphaCutoff, 0.0f, 1.0f);
    d |= ImGui::Checkbox("Double sided", &s.doubleSided);
    if (ImGui::Button("Reset to VRM defaults")) { s = MaterialSettings::fromMaterial(src); d = true; }
    if (d) profileDirty_[editPath_] = true;
    ImGui::EndChild();
}

void Mod::tabClothing() {
    if (editPath_.empty()) { ImGui::TextDisabled("No avatar selected."); return; }
    std::string err;
    auto original = loadOriginal(editPath_, err);
    if (!original) return;
    AvatarProfile& p = profileFor(editPath_, original.get());
    ImGui::TextWrapped("Clothing items can be lost: each time the player loses a round (health bar), one random item that is "
                       "still worn disappears. Clothing comes back at the start of the next match. An item is a group of materials.");
    bool d = false;
    int remove = -1;
    for (size_t i = 0; i < p.clothing.size(); ++i) {
        ImGui::PushID(int(i));
        ClothingItem& item = p.clothing[i];
        bool open = ImGui::CollapsingHeader((item.name + "###hdr").c_str(), ImGuiTreeNodeFlags_DefaultOpen);
        if (open) {
            d |= inputString("Name", item.name);
            ImGui::TextDisabled("Materials in this item:");
            for (auto& m : original->materials) {
                bool in = std::find(item.materials.begin(), item.materials.end(), m.name) != item.materials.end();
                if (ImGui::Checkbox(m.name.c_str(), &in)) {
                    if (in) item.materials.push_back(m.name);
                    else item.materials.erase(std::remove(item.materials.begin(), item.materials.end(), m.name), item.materials.end());
                    d = true;
                }
            }
            if (ImGui::Button("Delete item")) remove = int(i);
        }
        ImGui::PopID();
    }
    if (remove >= 0) { p.clothing.erase(p.clothing.begin() + remove); d = true; }
    if (ImGui::Button("Add clothing item")) { p.clothing.push_back({"Item " + std::to_string(p.clothing.size() + 1), {}}); d = true; }
    ImGui::SameLine();
    if (ImGui::Button("Suggest from material names")) {
        p.clothing.clear();
        p.suggestClothing(*original);
        d = true;
    }
    if (d) {
        profileDirty_[editPath_] = true;
        preview_.clothing.reset(p.clothing.size());
        for (auto& s : slots_) if (s.vrmPath == editPath_) s.clothing.reset(p.clothing.size());
    }
    ImGui::Separator();
    for (int s = 0; s < 2; ++s) {
        if (slots_[s].vrmPath != editPath_ || !slots_[s].ok) continue;
        ImGui::Text("P%d in game: %zu of %zu items worn", s + 1, slots_[s].clothing.visibleCount(), slots_[s].clothing.size());
        ImGui::SameLine();
        ImGui::PushID(s);
        if (ImGui::Button("Simulate round loss")) loseClothing(slots_[s]);
        ImGui::SameLine();
        if (ImGui::Button("Redress")) slots_[s].clothing.reset(p.clothing.size());
        ImGui::PopID();
    }
}

void Mod::tabLipSync() {
    Json& ls = config_.at("lipsync");
    static const char* modes[] = {"auto", "vad", "off"};
    std::string mode = ls["mode"].str("auto");
    int mi = mode == "vad" ? 1 : mode == "off" ? 2 : 0;
    if (ImGui::Combo("Mode", &mi, "Auto (game speech flag if known, else voice detection)\0Voice detection on game audio\0Off\0")) {
        ls.set("mode", modes[mi]);
        if (mi != 2) audio_.start();
        saveConfig();
    }
    bool d = false;
    d |= ImGui::SliderFloat("Gain", &visemes_.settings.gain, 0.2f, 4.0f);
    d |= ImGui::SliderFloat("Quiet level (dB)", &visemes_.settings.minDb, -80.0f, -20.0f);
    d |= ImGui::SliderFloat("Loud level (dB)", &visemes_.settings.maxDb, -40.0f, 0.0f);
    if (d) {
        ls.set("gain", visemes_.settings.gain);
        ls.set("minDb", visemes_.settings.minDb);
        ls.set("maxDb", visemes_.settings.maxDb);
    }
    if (ImGui::Button("Save lip sync settings")) saveConfig();
    ImGui::Separator();
    const VisemeFrame& f = visemes_.current();
    ImGui::Text("Audio capture: %s (%d Hz)", audio_.running() ? "running" : "stopped", audio_.sampleRate());
    ImGui::Text("Voice detected: %s   F1 %.0f Hz  F2 %.0f Hz", f.voiced ? "yes" : "no", f.f1, f.f2);
    ImGui::ProgressBar(f.loudness, ImVec2(-1, 0), "mouth opening");
    for (int v = 0; v < VisCount; ++v) {
        std::string label = visemeExpression(v);
        ImGui::ProgressBar(f.weights[size_t(v)], ImVec2(-1, 0), label.c_str());
    }
    ImGui::TextWrapped("Lip sync listens to what your PC is playing. When the game can tell us who is speaking (see Game tab), only that "
                       "character's mouth moves; otherwise any detected voice animates the replaced character(s).");
}

void Mod::tabBones() {
    int slot = -1;
    for (int s = 0; s < 2; ++s) if (adapter_.player(s).valid && slotReplaced(s)) { slot = s; break; }
    if (slot < 0) {
        ImGui::TextWrapped("No game character skeleton is available yet (the game memory layout may not be configured - see the Game tab). "
                           "The preview uses a built-in reference skeleton.");
        return;
    }
    const PlayerState& ps = adapter_.player(slot);
    const GameSkeleton& sk = ps.skeleton;
    ImGui::Text("Character: %s (%zu bones)", ps.character.c_str(), sk.names.size());
    if (ImGui::Button("Write bone list to log")) adapter_.dumpBones();
    HumanMap map = autoMapBones(sk.names, sk.parents);
    applyBoneOverrides(map, sk.names, config_["boneOverrides"]["*"]);
    applyBoneOverrides(map, sk.names, config_["boneOverrides"][ps.character]);
    ImGui::TextDisabled("Overrides apply to this character only.");
    bool changed = false;
    if (ImGui::BeginTable("bones", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg, ImVec2(0, 0))) {
        for (int h = 0; h < kHumanBoneCount; ++h) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(humanBoneName(HB(h)));
            ImGui::TableNextColumn();
            int cur = map[size_t(h)];
            std::string shown = cur >= 0 ? sk.names[size_t(cur)] : "(none)";
            ImGui::PushID(h);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##b", shown.c_str())) {
                if (ImGui::Selectable("(none)", cur < 0)) {
                    config_.at("boneOverrides").at(ps.character).set(humanBoneName(HB(h)), "");
                    changed = true;
                }
                for (size_t b = 0; b < sk.names.size(); ++b)
                    if (ImGui::Selectable(sk.names[b].c_str(), int(b) == cur)) {
                        config_.at("boneOverrides").at(ps.character).set(humanBoneName(HB(h)), sk.names[b]);
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (changed) {
        saveConfig();
        slots_[slot].fittedFor = 0;
    }
}

void Mod::tabGame() {
    bool hide = config_["hideOriginal"].b(true);
    if (ImGui::Checkbox("Hide original character mesh", &hide)) { config_.set("hideOriginal", hide); saveConfig(); }
    std::string depth = config_["render"]["depth"].str("auto");
    bool useDepth = depth != "off";
    if (ImGui::Checkbox("Use game depth buffer (avatar hidden behind scenery)", &useDepth)) {
        config_.at("render").set("depth", useDepth ? "auto" : "off");
        saveConfig();
    }
    float amb = config_["render"]["ambient"].f(0.4f);
    if (ImGui::SliderFloat("Ambient light", &amb, 0.0f, 1.5f)) config_.at("render").set("ambient", amb);
    if (ImGui::Button("Reload config.json")) { configStamp_ = 0; }
    ImGui::SameLine();
    if (ImGui::Button("Open mod folder")) ShellExecuteW(nullptr, L"open", widen(modDir()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::Separator();
    ImGui::Text("Game hook status:");
    for (auto& line : adapter_.diagnostics()) ImGui::BulletText("%s", line.c_str());
    for (int s = 0; s < 2; ++s)
        if (slotReplaced(s) && !slots_[s].error.empty()) ImGui::BulletText("P%d avatar: %s", s + 1, slots_[s].error.c_str());
    ImGui::Text("Depth buffer: %s%s", frameDepth_ ? "captured" : "not captured", frameDepth_ ? (reversedZ_ ? " (reversed Z)" : "") : "");
    ImGui::Separator();
    ImGui::Text("Log:");
    ImGui::BeginChild("log", ImVec2(0, 0), true);
    for (auto& l : recentLog()) ImGui::TextUnformatted(l.c_str());
    ImGui::EndChild();
}

}  // namespace i2v
