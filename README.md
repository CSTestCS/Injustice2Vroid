# Injustice2Vroid

Replace the character you play in **Injustice 2 (Steam)** with a **VRoid / VRM avatar** of your choice.

- The avatar inherits the character's animations: the in-game animation is retargeted onto the VRM humanoid skeleton.
- The avatar is sized to the character's height, and **it keeps its own proportions**. A single uniform scale factor is applied. Bone lengths always come from your VRoid model. Animation transfers rotations only. Foot IK bends knees but never stretches limbs. The test suite checks every bone length in every pose against the original.
- You can adjust **every material** (colours, shading, rim light, emission, outline, visibility).
- You can define **clothing items** (groups of materials). Each time you **lose a round** (health bar), one random item still worn disappears. Clothing returns at the next match.
- **Lip sync:** while the character is speaking, the avatar's mouth (VRM `aa`/`ih`/`ou`/`ee`/`oh` visemes) follows the speech. The mod analyses the game audio, measures loudness and estimates vowel formants. The avatar also blinks.
- VRM 0.x and VRM 1.0 are supported, including MToon materials, spring-bone hair/skirt physics and VRoid Studio's twist/aim node constraints.

> ## ⚠️ Current status: read this first
>
> Everything that does **not** depend on Injustice 2's internals is implemented and tested:
>
> - VRM loading
> - retargeting, height fitting, proportions and foot IK
> - spring bones and constraints
> - lip-sync analysis
> - clothing / round logic
> - the D3D11 renderer
> - the in-game editor
> - the installer
>
> To show the avatar **in a fight**, the mod has to read the game's memory: the player characters, their bone transforms, the camera and the round state.
>
> The mod now ships a memory layout for the Steam build. It comes from the public [I2Hook](https://github.com/ermaccer/I2Hook) source by ermaccer:
>
> - the players and the character name
> - the skeletal mesh and its 44-byte bone atoms
> - the FName table
> - the camera
>
> Runtime probes find the rest: the reference skeleton, bone space, rotation convention and world transform. **This has not been tested in the game yet.** Not known yet:
>
> - **Rounds lost:** losing a round doesn't remove clothing yet. The editor's **Lose clothing** button works.
> - **Who is speaking:** lip sync reacts to any voice.
>
> Hiding the original character uses the game's own scale function and is **experimental**.
>
> The F8 **Game** tab shows what resolved. The installer, editor and preview window work regardless.
>
> See [docs/REVERSE_ENGINEERING.md](docs/REVERSE_ENGINEERING.md) for details and how to correct values without recompiling. None of the Windows code has been run on a real Windows PC or with the game yet: it is cross-compiled and type-checked only.

## Install (one click)

1. Download [`dist/Injustice2Vroid-Setup.exe`](dist/Injustice2Vroid-Setup.exe) (also produced by the GitHub Actions build).
2. Run it. It finds Injustice 2 through Steam automatically (or asks for the folder), installs the mod and lets you pick your `.vrm` file.
3. Start the game and press **F8** to open the editor.

Run the setup again to update or uninstall. Uninstalling restores any previous `dinput8.dll` and keeps your avatars and settings.

### Getting a VRM from VRoid Studio
In VRoid Studio use **Export → Export as VRM** (VRM 0.0 or 1.0). For clothing that can be lost to show skin underneath, **don't** enable the "remove hidden/transparent meshes" reduction options. Otherwise the body under the clothes is deleted on export.

## Using the editor (F8)

| Tab | What it does |
|---|---|
| Avatar | Default avatar, per-character avatars, which player to replace, extra uniform scale, foot IK, hair physics, blink, mouth strength |
| Materials | Per-material visibility, base/shade colour, toon shading, emission, rim light, outline, cutoff, double-sided |
| Clothing | Define items as groups of materials ("Suggest" pre-fills from VRoid names like `Tops`, `Bottoms`, `Shoes`); simulate a round loss |
| Lip sync | Mode, gain and levels, live meters for loudness, formants and visemes |
| Bone map | Fix how VRM humanoid bones map onto the game skeleton (saved per character) |
| Game | Hook diagnostics, depth/occlusion, lighting, log |

The left panel is a live preview with an idle animation. **Talk test** feeds synthetic speech to the lip sync, and **Lose clothing** / **Redress** test the clothing system.

Files live in `<Injustice 2>\Binaries\Retail\Injustice2Vroid\`:
- `config.json` (reloaded automatically when it changes)
- `avatars\*.vrm` plus a `*.profile.json` per avatar (materials and clothing)
- `Injustice2Vroid.log`

## How it works

```
dinput8.dll (proxy) ──► hooks IDXGISwapChain::Present / ResizeBuffers, ID3D11DeviceContext::ClearDepthStencilView (vtable patch)
   every frame:
   GameAdapter   reads P1/P2 skeleton + pose + transform, camera, rounds  (config-driven, see docs)
   LayoutProbe   finds the reference skeleton, bind pose, bone space, world matrix at runtime
   Retargeter    uniform height fit, facing, A/T-pose alignment, rotation-only transfer, hips motion, 2-bone foot IK
   Constraints   VRMC_node_constraint (aim / roll / rotation)
   SpringBones   VRM hair / skirt physics in world space
   Visemes       WASAPI loopback → LPC formants → aa/ih/ou/ee/oh weights
   Clothing      RoundTracker: health bar lost → hide one random item
   Renderer      GPU skinning, morph targets, MToon-style toon shader + outlines, uses game depth for occlusion
   Overlay       Dear ImGui editor + preview
```

The core (`src/core`) is portable C++17 with no dependencies and is unit-tested on Linux. The Windows layer (`src/win`) and the installer are cross-compiled with MinGW.

## Building

```bash
# Linux: core library + tests
cmake -B build && cmake --build build -j && ctest --test-dir build
```

```bash
# Windows binaries from Linux (needs g++-mingw-w64-x86-64)
cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake -DI2V_BUILD_TESTS=OFF
cmake --build build-win -j   # -> build-win/bin/Injustice2Vroid-Setup.exe
```

Optional: `I2V_SAMPLE_VRMS="a.vrm;b.vrm" ./build/bin/i2v_tests` also fits real avatars. `./build/bin/pose_render avatar.vrm out.ppm` renders an avatar in three poses for a visual check.

## Troubleshooting

- **Where's the log?** `Binaries\Retail\Injustice2Vroid\Injustice2Vroid.log`. If the game isn't allowed to write there, it goes to `%LOCALAPPDATA%\Injustice2Vroid\Injustice2Vroid.log` instead. Paste that path into Explorer's address bar to open it.
- **Start-up trace.** `%TEMP%\Injustice2Vroid-boot.log` gets a line the moment Windows loads the mod and at each start-up step, even before the main log exists.
- **Turning the mod off without uninstalling.** Create an empty file `Injustice2Vroid.disable` in `Binaries\Retail`. The DLL then only passes DirectInput through to Windows.
- **The game doesn't start.** Run the setup again and choose uninstall: the game starts again without the mod. Then please send both logs and any error message Windows showed.
- **What the mod does at startup.** Nothing until the game's main window appears. Then it scans the game code (on its own thread) and hooks Direct3D. Each step is logged with a timestamp, so the last line shows where a hang happened.
- **Safe mode.** If the game didn't exit cleanly while the mod was active, the next start doesn't read game memory (the editor still works). After a second unclean exit in a row, the mod stays completely inactive for one start. Delete `crashguard.txt` (next to the log) to reset this.

## Known limitations
- The game memory layout is untested; round loss and speaker detection are not mapped yet (see above).
- The avatar is drawn at the end of the frame, so it can cover HUD elements near the characters.
- Lighting is a configurable key light, not the stage's lights. There are no cast shadows.
- Lip sync listens to everything the PC plays. If the game doesn't expose who is speaking, any voice moves the replaced character's mouth.
- Mouse/keyboard input reaches the editor, but the game may still react to some keys while it's open.

Third-party: [Dear ImGui](third_party/imgui) (MIT). Game memory patterns/offsets: from [I2Hook](https://github.com/ermaccer/I2Hook) by ermaccer.
