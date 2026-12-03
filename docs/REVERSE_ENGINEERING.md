# Connecting the mod to Injustice 2's memory

Injustice 2 runs on NetherRealm's modified Unreal Engine 3. The mod needs a few values from the game's memory each frame. Every one of them is configured in the `game` section of `config.json`, so no recompile is needed. Ship verified values by updating `config/config.default.json`.

**None of the values are filled in yet.** Everything below describes what the code expects. Find the actual numbers with a memory scanner / debugger (e.g. Cheat Engine, x64dbg, ReClass.NET) against the Steam build. Respect the game's EULA and only use this offline.

The **Game** tab in the F8 editor shows live status for each lookup. **Bone map → Write bone list to log** dumps the skeleton once it resolves.

## Concepts

**Globals** are found by byte pattern (an instruction that references a global pointer), so they survive small game patches:

```json
"globals": {
  "fightGame": { "pattern": "48 8B 05 ?? ?? ?? ?? 48 85 C0", "ripOffset": 3, "instrSize": 7, "adjust": 0 }
}
```

- `ripOffset`: where the rel32 sits inside the match.
- `instrSize`: the instruction length.
- result = `match + instrSize + rel32 + adjust`.
- Alternatively use `"moduleOffset": "0x1234560"` (fragile across patches).

A **value** follows pointers and then reads a field:

```json
{ "base": "global:fightGame", "path": ["0x0", "0x2A8"], "field": "0x10", "type": "ptr" }
```

- `p = base; for off in path: p = *(p + off); address = p + field`.
- `type: "ptr"` reads a pointer there (used for objects).
- Other types: `u8`, `i32`, `u32`, `f32`, `fname`, `ascii`, `utf16`, `ptr_ascii`, `ptr_utf16`.
- Optional `"bit": n`, and `"subtractFrom": N` (e.g. bars left → bars lost).
- `base` can be `global:<name>`, `player` (that slot's character object), `mesh` (its skeletal mesh component) or `module`.

All reads use `ReadProcessMemory` on the game's own process, so a wrong offset cannot crash the game. It just shows as "not found".

## Required entries

| Entry | What it is |
|---|---|
| `players[0..1]` | Pointer to P1 / P2 character object (pawn / fighter) |
| `meshComponent` | From the character object to its `USkeletalMeshComponent` (`type: "ptr"`) |
| `mesh.spaceBases` | Offset of the component-space bone array `TArray` (data ptr at +0, count at +8) |
| `mesh.boneFormat` | `atom32` = `FQuat(16) + FVector(12) + scale(4)` (later UE3 `FBoneAtom`), or `matrix64` = `FMatrix` |
| `mesh.componentToWorld` | Offset of the component's local-to-world. `componentToWorldFormat`: `matrix` (FMatrix, row-vector) or `transform` (FQuat + FVector + scale) |
| `mesh.skeletalMesh` | Path/field from the component to its `USkeletalMesh` |
| `refSkeleton.*` | In `USkeletalMesh`: `field` = offset of the `RefSkeleton` TArray; per `FMeshBone`: `stride`, `name` (FName), `rotation` (FQuat, local), `position` (FVector, local), `parent` (int32). Set `conjugateNonRoot` if limbs come out mirrored |
| `names` | `array`: the global FName table (`TArray<FNameEntry*>`); `entryStringOffset`: where the characters start in an entry; `encoding`: `auto` (bit 0 of the index = wide), `ascii` or `utf16` |
| `camera` | `object`: camera / POV holder. `location` FVector, `rotation` (`rotator_int`: UE3 FRotator with 65536 = 360°, or `rotator_float` degrees) and `fov` (horizontal degrees) |

## Optional entries

| Entry | Used for |
|---|---|
| `characterName` | Per-character avatars (`fname` or string) |
| `roundsLost[0..1]` | Clothing loss: number of rounds / health bars this player has lost. E.g. bars-remaining with `"subtractFrom": 2` |
| `inMatch` | Distinguishes fights from menus (new match detection) |
| `speaking[0..1]` | Lip sync only for the character that is actually talking (intro/clash/outro dialogue) |
| `mesh.hideWrites` | Hide the original model, e.g. `[{"field": "0x1F4", "type": "u32", "or": "0x8"}]` to set a hidden flag. Values are restored when the avatar is disabled. Pick a flag that stops rendering but **keeps the animation updating** (in UE3 check `bUpdateSkelWhenNotRendered`) |

## Suggested workflow

1. In a training-mode fight, find P1's health value. Walk back up the pointer chain to the fighter object and a stable global.
2. From the fighter, find the `USkeletalMeshComponent`: look for a pointer to an object whose `TArray` (count ≈ bone count, 100–300) is followed by 32- or 64-byte elements that change every frame.
3. Confirm with the **Bone map** tab: bone names should resolve and the auto-mapping should fill hips, spine, arms and legs. Fix any misses there.
4. Find the camera: a float3 near the fighters' positions that moves with the camera, next to an int rotator and an FOV around 40–90.
5. If the avatar appears rotated or mirrored, try `boneFormat` / `conjugateNonRoot`. The `basis` / `up` settings convert VRM (Y-up, metres) to Unreal (Z-up, cm) and normally don't need changing.
