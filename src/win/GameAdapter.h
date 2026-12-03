// Reads what the mod needs from the running game: each player's character
// name, skeleton, animated bone transforms, world transform, round state and
// the camera, and hides the original character mesh.
//
// IMPORTANT: Injustice 2 is a closed-source, heavily modified Unreal Engine 3
// game. The memory layout below is NOT hard-coded: every address, offset and
// structure layout comes from the "game" section of config.json so it can be
// filled in / corrected for the current game build without recompiling.
// See docs/REVERSE_ENGINEERING.md for what each entry means and how to find it.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../core/Json.h"
#include "../core/LayoutProbe.h"
#include "../core/Retarget.h"

namespace i2v {

struct PlayerState {
    bool valid = false;            // character object + mesh + bones readable
    std::string character;         // character name (for per-character avatars)
    uintptr_t meshKey = 0;         // changes when the character / skeletal mesh changes
    GameSkeleton skeleton;         // reference skeleton (refreshed when meshKey changes)
    std::vector<Xform> pose;       // animated component-space bone transforms
    std::string layoutInfo;        // what the layout probes found (diagnostics)
    Mat4 componentToWorld;         // column-vector convention, game units
    bool roundsKnown = false;
    int roundsLost = 0;
    int speaking = -1;             // -1 unknown, 0 no, 1 yes
};

struct CameraState {
    bool valid = false;
    Vec3 location;
    float pitch = 0, yaw = 0, roll = 0;  // degrees, Unreal convention
    float fovDeg = 90;                    // horizontal
};

class GameAdapter {
public:
    ~GameAdapter();
    void configure(const Json& gameConfig);
    // Finds every code pattern in the config ahead of time (slow; call from a worker thread).
    static void prescan(const Json& gameConfig);
    void update();  // call once per frame from the render thread

    bool configured() const { return configured_; }
    const PlayerState& player(int slot) const { return players_[slot & 1]; }
    const CameraState& camera() const { return camera_; }
    bool inMatch() const { return inMatch_; }
    bool inMatchKnown() const { return inMatchKnown_; }

    // Hide / show the game's own character mesh for a player (restores on show).
    void setOriginalHidden(int slot, bool hidden);
    void restoreAll();

    // Called on the game thread from an installed code hook (see "hook" globals).
    void gameThreadTick();

    // Human-readable status of every configured lookup, for the overlay.
    std::vector<std::string> diagnostics() const { return diag_; }
    // Writes the current skeletons' bone names to the log (for bonemap.json).
    void dumpBones() const;

private:
    struct Global { uintptr_t addr = 0; std::string error; };
    struct HandleCheck {  // NetherRealm object handle: table[index] must equal serial
        bool present = false;
        int64_t index = 0, serial = 0, limit = 0;
        std::string table;  // global name
    };
    struct Value {  // a pointer path + field
        std::string base;                 // "global:<name>", "playerinfo", "player", "mesh", "module"
        std::vector<int64_t> path;        // successive dereferences: p = *(p + off)
        int64_t field = 0;                // final field offset
        std::string type = "i32";         // u8, i32, u32, f32, ptr, fname, ascii, utf16, ptr_ascii, ptr_utf16
        int maxLen = 64;
        int bit = -1;                     // for flag tests
        double subtractFrom = 0;          // value -> subtractFrom - value (e.g. health bars left -> lost)
        bool hasSubtract = false;
        bool present = false;
        HandleCheck handle;               // validated on the object holding `field`
    };
    struct HideWrite { int64_t field = 0; std::string type = "u32"; uint32_t orMask = 0, andMask = 0xFFFFFFFFu; };

    uintptr_t resolveBase(const Value& v, int slot) const;
    bool readValueNumber(const Value& v, int slot, double& out) const;
    bool readValueString(const Value& v, int slot, std::string& out) const;
    uintptr_t resolveAddress(const Value& v, int slot) const;
    std::string fname(int32_t index, int32_t number) const;
    Value parseValue(const Json& j) const;
    int64_t off(const Json& j, int64_t def = 0) const;  // number, "0x..", or "const:NAME[+/-N]"
    bool checkHandle(const HandleCheck& h, uintptr_t object) const;
    uintptr_t skeletalMeshOf(uintptr_t mesh) const;
    bool loadSkeleton(int slot, uintptr_t mesh, size_t atomCount, std::string& err);
    bool readAtoms(uintptr_t mesh, std::vector<Xform>& out) const;
    bool readComponentToWorld(int slot, uintptr_t mesh, Mat4& out);

    bool configured_ = false;
    Json cfg_;
    uintptr_t moduleBase_ = 0;
    size_t moduleSize_ = 0;
    std::map<std::string, Global> globals_;
    std::map<std::string, int64_t> constants_;
    Value playerInfo_[2], player_[2], mesh_, charName_, roundsLost_[2], speaking_[2], inMatchV_, camera_v_;
    Value skeletalMesh_;
    // Layout parameters
    int64_t spaceBasesField_ = 0, c2wField_ = 0, refSkelField_ = 0;
    std::string boneFormat_ = "atom32", c2wFormat_ = "matrix", boneSpace_ = "component", conjugateMode_ = "false";
    int atomStride_ = 32;
    bool c2wAuto_ = false;
    int c2wScan_ = 0x800;
    RefSkeletonLayout manualLayout_;
    bool refAuto_ = false;
    int refScan_ = 0x800;
    std::vector<Value> refSearch_;  // objects (relative to "mesh") searched for the RefSkeleton
    // Per-slot results of the layout probes (reset when the character changes).
    struct Probe {
        RefSkeletonLayout layout;
        int searchIndex = -1;
        std::vector<Xform> restLocal;  // raw from memory
        bool refConj = false;
        int space = -1;                // -1 undecided, 0 component, 1 local
        bool atomConj = false;
        int64_t c2wField = -1;
        uintptr_t c2wMesh = 0;
    } probe_[2];
    int64_t camLocField_ = 0, camRotField_ = 0, camFovField_ = 0;
    std::string camRotType_ = "rotator_int";
    std::vector<HideWrite> hideWrites_;
    // Hide by calling a game function (obj, const FVector* scale) on the game thread.
    uintptr_t hideFn_ = 0;
    float hideScale_ = 0.01f;
    std::atomic<uintptr_t> hideObj_[2] = {{0}, {0}};
    std::atomic<int> hideState_[2] = {{0}, {0}};  // 0 idle, 1 keep hidden, 2 restore once
    bool hideCallConfigured_ = false;
    mutable std::mutex mutex_;
    Value namesV_;
    int nameEntryStringOff_ = 0x10;
    std::string nameEncoding_ = "auto";

    PlayerState players_[2];
    uintptr_t meshPtr_[2] = {0, 0};
    CameraState camera_;
    bool inMatch_ = false, inMatchKnown_ = false;
    struct Saved { uintptr_t addr; uint32_t value; int size; };
    std::map<int, std::vector<Saved>> hiddenSaved_;
    mutable std::map<int32_t, std::string> nameCache_;
    std::vector<std::string> diag_;
};

// Pattern scanning helpers (exposed for tests / tools).
bool parsePattern(const std::string& text, std::vector<int>& bytes);  // -1 = wildcard
uintptr_t findPattern(uintptr_t start, size_t size, const std::vector<int>& bytes);
uintptr_t cachedPattern(const std::string& pattern);  // findPattern over the game exe, cached

}  // namespace i2v
