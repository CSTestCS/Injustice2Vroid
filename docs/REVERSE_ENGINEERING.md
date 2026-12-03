# Connecting the mod to Injustice 2's memory

Injustice 2 runs on NetherRealm's modified Unreal Engine 3. The mod needs a few values from the game's memory each frame. Every one of them is configured in the `game` section of `config.json`, so no recompile is needed. Ship verified values by updating `config/config.default.json` and raising `layoutVersion` (older installs then pick up the new section automatically).

## Status of the built-in values

`config/config.default.json` ships a layout for the Steam build (`layoutVersion` 2). It is based on the public source of **[I2Hook](https://github.com/ermaccer/I2Hook) by ermaccer** (see also the [I2Hook write-up](https://ermaccer.github.io/posts/i2hook)). The byte patterns and offsets below are taken from it; the code that uses them is this mod's own.

**None of it has been tested with this mod yet.** The mod has not been run against the game. Open the **Game** tab (F8) in a training fight to see which lookups resolve.

| What | Source | How it's used |
|---|---|---|
| `FGGameInfo*` | I2Hook `FGGameInfo_FindGameInfo` pattern (`48 8B 15 rel32`) | global `gameInfo` |
| PlayerInfo for P1/P2 | I2Hook `FGGameInfo_GetInfo`: `mov rax,[rcx+rax*8+disp32]` | constant `playerInfoArray` read from that instruction, then `+8` for P2 |
| Character object | I2Hook `GetObj`: object at PlayerInfo `+0x20`, guarded by a handle (`+0x28` index, `+0x2C` serial, checked against a table) | `players`, with `handle` validation |
| Character name | I2Hook `GetCharacterName`: `*(char**)(PlayerInfo+0xC0)`, 16 chars | `characterName` |
| Skeletal mesh component | I2Hook `MKCharacter::GetSkeleton`: `+0x328` | `meshComponent` |
| Bone transforms | I2Hook `USkeletalMeshComponent`: `FSkeletonPose` at `+0x720`, 16 bytes, then `TArray<FBoneAtom>`; FBoneAtom = FQuat + FVector + JointRadius + FVector scale (44 bytes) | `mesh.bones = 0x730`, `boneFormat = atom44` |
| Bone-name objects | I2Hook `USkeletalMeshComponent_GetBoneName` pattern: two `mov rcx,[rcx+disp32]` | constants `meshBoneNameObject`, `meshBoneNameObject2`: where the reference skeleton is searched |
| FName table | I2Hook `GetNames` pattern; entries hold ANSI text at `+0x10` | `names` |
| Camera | I2Hook `MKCamera::SetPosition/SetRotation`: position `+0xF8`, rotation `+0x104` (int rotator); FOV `+0x59C` | the camera object is captured by hooking `SetRotation` (global `camera` with `hook`) |
| Hiding the original | I2Hook `MKCharacter::SetScale(FVector*)` | `mesh.hideCall`: called on the game thread with scale 0.01. **Experimental.** |

These are **not** in I2Hook. The mod detects them at runtime (`LayoutProbe`, unit-tested on synthetic memory):

- **Reference skeleton** (`refSkeleton.auto`). It scans the bone-name objects, the skeletal mesh and the component for a `TArray` with as many records as there are bone atoms. Each record needs resolvable FNames, a valid parent index, a unit quaternion and a position. The stride and offsets are logged.
- **Rotation convention** (`conjugateNonRoot: "auto"`). Decided by comparing with the engine's inverse bind matrices (UE3 `RefBasesInvMatrix`) when they can be found. Otherwise "head above feet", otherwise as stored.
- **Bone space** (`boneSpace: "auto"`). Whether the atoms are local (then forward kinematics is applied) or component space. Decided by comparing them with the reference skeleton.
- **Component-to-world** (`componentToWorld: "auto"`). Finds the first orthogonal `FMatrix` in the component. If none is found, the avatar is placed with an identity transform and the Game tab says so.

Still unknown, so these features are inactive in fights:

- **Rounds lost:** no clothing loss on round loss yet. Use **Lose clothing** in the editor.
- **Who is speaking:** lip sync reacts to any voice.
- **Match state.**

Add them to the config when found (see "Optional entries").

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

**Constants** are numbers read out of game code, e.g. a field offset encoded in an instruction. They survive patches that move fields:

```json
"constants": {
  "playerInfoArray": { "pattern": "83 FA 03 77 0C 48 63 C2 48 8B 84 C1 ? ? ? ? C3", "offset": 12, "size": 4 }
}
```

Use them in any offset as `"const:playerInfoArray"` or `"const:playerInfoArray+8"`.

A **hook** global patches the start of a game function with a jump to a small stub. The stub records the function's `this` pointer (`rcx`) in a slot (the global's address) and runs the mod's game-thread work, then executes the copied instructions and jumps back. `stolenBytes` must cover whole, position-independent instructions (at least 5 bytes):

```json
"camera": { "hook": { "pattern": "40 53 48 83 EC 20 F2 0F 10 02 ...", "stolenBytes": 6 } }
```

A **value** follows pointers and then reads a field:

```json
{ "base": "global:fightGame", "path": ["0x0", "0x2A8"], "field": "0x10", "type": "ptr" }
```

- `p = base; for off in path: p = *(p + off); address = p + field`.
- `type: "ptr"` reads a pointer there (used for objects).
- Other types: `u8`, `i32`, `u32`, `f32`, `fname`, `ascii`, `utf16`, `ptr_ascii`, `ptr_utf16`.
- Optional `"bit": n`, and `"subtractFrom": N` (e.g. bars left → bars lost).
- `base` can be:
  - `global:<name>`
  - `playerinfo` (that slot's `playerInfo` entry)
  - `player` (that slot's character object)
  - `mesh` (its skeletal mesh component)
  - `module`
- Optional `"handle": {"index", "serial", "table", "limit"}` rejects the object unless `table[index] == serial` (NetherRealm object handles).

All reads use `ReadProcessMemory` on the game's own process, so a wrong offset cannot crash the game. It just shows as "not found".

## Required entries

| Entry | What it is |
|---|---|
| `players[0..1]` | Pointer to P1 / P2 character object (pawn / fighter) |
| `meshComponent` | From the character object to its `USkeletalMeshComponent` (`type: "ptr"`) |
| `mesh.bones` (or `spaceBases`) | Offset of the bone array `TArray` (data ptr at +0, count at +8) |
| `mesh.boneFormat` | `atom44` = `FQuat + FVector + radius + FVector scale` (Injustice 2), `atom32` = `FQuat + FVector + scale`, or `matrix64` = `FMatrix`. `boneStride` overrides the size |
| `mesh.boneSpace` | `local`, `component` or `auto` |
| `mesh.componentToWorld` | Offset of the component's local-to-world, or `auto`. `componentToWorldFormat`: `matrix` (FMatrix, row-vector) or `transform` (FQuat + FVector + scale) |
| `mesh.skeletalMesh` | Path/field from the component to its `USkeletalMesh` |
| `refSkeleton.*` | Either `auto: true` with `searchObjects` (values relative to `mesh`) and `scanBytes`, or manual: `field` = offset of the `RefSkeleton` TArray in `USkeletalMesh`; per `FMeshBone`: `stride`, `name` (FName), `rotation` (FQuat, local), `position` (FVector, local), `parent` (int32). `conjugateNonRoot`: `true`, `false` or `auto` |
| `names` | `array`: the global FName table (`TArray<FNameEntry*>`); `entryStringOffset`: where the characters start in an entry; `encoding`: `auto` (bit 0 of the index = wide), `ascii` or `utf16` |
| `camera` | `object`: camera / POV holder. `location` FVector, `rotation` (`rotator_int`: UE3 FRotator with 65536 = 360°, or `rotator_float` degrees) and `fov` (horizontal degrees) |

## Optional entries

| Entry | Used for |
|---|---|
| `characterName` | Per-character avatars (`fname` or string) |
| `roundsLost[0..1]` | Clothing loss: number of rounds / health bars this player has lost. E.g. bars-remaining with `"subtractFrom": 2` |
| `inMatch` | Distinguishes fights from menus (new match detection) |
| `speaking[0..1]` | Lip sync only for the character that is actually talking (intro/clash/outro dialogue) |
| `mesh.hideCall` | Hide the original by calling a game function `(object, const FVector* scale)` on the game thread (needs a hook global). `scale` is applied while replaced; 1.0 is restored afterwards. The mod divides the shrink back out of the pose it reads |
| `mesh.hideWrites` | Hide the original model, e.g. `[{"field": "0x1F4", "type": "u32", "or": "0x8"}]` to set a hidden flag. Values are restored when the avatar is disabled. Pick a flag that stops rendering but **keeps the animation updating** (in UE3 check `bUpdateSkelWhenNotRendered`) |

## Suggested workflow

1. In a training-mode fight, find P1's health value. Walk back up the pointer chain to the fighter object and a stable global.
2. From the fighter, find the `USkeletalMeshComponent`: look for a pointer to an object whose `TArray` (count ≈ bone count, 100–300) is followed by 32- or 64-byte elements that change every frame.
3. Confirm with the **Bone map** tab: bone names should resolve and the auto-mapping should fill hips, spine, arms and legs. Fix any misses there.
4. Find the camera: a float3 near the fighters' positions that moves with the camera, next to an int rotator and an FOV around 40–90.
5. If the avatar appears rotated or mirrored, try `boneFormat` / `conjugateNonRoot`. The `basis` / `up` settings convert VRM (Y-up, metres) to Unreal (Z-up, cm) and normally don't need changing.
