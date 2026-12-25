# Acheron Engine — Phase 8 (Material Model and Surfaces)

Phase 8 extends the Acheron material system beyond single-lobe metal/roughness PBR to support
multi-lobe, energy-conserving surface models needed for characters, foliage, lacquer, fabrics,
and brushed metals. Every shading model is written from scratch in HLSL (`Shading.hlsli`), runs
identically in both the visibility-buffer resolve (unbinned and material-binned) and the
vertex-shader forward path, and is toggleable at runtime (`--no-extended-brdf` / **Extended BRDF
Lobes** checkbox).

![Material Lab 6x7 parameter sweep under the physical sky and sun (bottom to top: Standard gold roughness, ClearCoat weight/roughness, Cloth Charlie sheen roughness, Anisotropic GGX -0.9..+0.9, Subsurface wrap radius, TwoSidedFoliage backlit transmission)](img/phase8_material_lab.png)
![Material Lab close-up: RT reflections on Standard gold, ClearCoat lacquer highlights, Cloth velvet grazing sheen, Anisotropic brushed-lathe ribbons, and Subsurface terminator scatter](img/phase8_material_lab_closeup.png)
![Feature switch A/B: --material-lab --no-extended-brdf collapses all rows to Standard PBR with identical previous image and cost](img/phase8_material_lab_off.png)

Continuation notes are at the bottom.

---

## T8.1 — Extended BRDF Lobes

### Shading Models & References

| Enum (`ShadingModel`) | Binning Permutation | Direct BRDF | Indirect IBL | References |
|---|---|---|---|---|
| `Standard` (0) | 0 (untextured) / 1 (textured) | Isotropic GGX + Smith height-correlated + Schlick Fresnel + Lambert diffuse | Sky SH / DDGI diffuse + octahedral sky / RT reflections specular, Jimenez multi-bounce AO, Lagarde spec occlusion | Walter 2007, Heitz 2014, Karis 2013 |
| `ClearCoat` (1) | 2 | Base lobe attenuated by $1 - \max(F_c(V\cdot H), F_c(N\cdot V))$ + second isotropic GGX lobe ($F_0 = 0.04$, IOR 1.5) | Base indirect attenuated by $(1 - F_{c,\text{env}})$ + coat reflection at `clearCoatRoughness` (also drives RT reflection roughness floor) | Burley 2012 (Disney BSDF), Lagarde & de Rousiers 2014 (Frostbite), glTF `KHR_materials_clearcoat` |
| `Cloth` (2) | 3 | Lambert diffuse scaled by $1 - \max(c_{\text{sheen}}) \cdot E_{\text{sheen}}(N\cdot V, \alpha_s)$ + Charlie NDF $\times$ Ashikhmin visibility | Diffuse scaled by $(1 - \max(c_{\text{sheen}}) E_{\text{sheen}})$ + sheen tint $\times E_{\text{sheen}}$ | Estevez & Kulla 2017 (SIGGRAPH Shading Course), Ashikhmin & Premoze 2007 |
| `Anisotropic` (3) | 4 | Anisotropic GGX NDF + height-correlated anisotropic Smith visibility using rotated vertex tangent frame $(T, B)$ | Bent reflection normal (clamped $\le 0.35$ blend to avoid horizon folding) + Standard energy-conserving Fresnel | Burley 2012, Heitz 2014 (JCGT Eq. 80/99), Kulla & Conty 2017 |
| `Subsurface` (4) | 5 | Standard GGX specular + energy-conserving wrapped diffuse $\max(0, N\cdot L + w)/(\pi(1+w)^2)$ with terminator tinting | Blend of front irradiance and `SkyIrradiance(-n)` tinted by `subsurfaceColor` | Jimenez 2015, Barré-Brisebois & Bouchard 2011 |
| `TwoSidedFoliage` (5) | 6 | Standard GGX specular + front wrapped diffuse $(1 - t_w)$ + backlit transmission $t_w$ (Lambert + normalized $\cos^4(V\cdot(-L))$ forward lobe) | `lerp(irradiance, SkyIrradiance(-n) * subsurfaceColor, transWeight)` | Barré-Brisebois & Bouchard (GDC 2011) |
| `Hair` (6) | Reserved (shades as Standard) | Reserved for Phase 13 (T13.3 Marschner) | — | — |
| `Eye` (7) | Reserved (shades as Standard) | Reserved for Phase 13 (T13.2) | — | — |

### Energy Conservation & White-Furnace Notes

- **ClearCoat grazing guard:** Attenuating a diffuse base by $1 - F_c(V\cdot H)$ alone exceeds 100% energy at grazing angles when the coat is smooth (the coat reflects at $V\cdot H = N\cdot V$ with high $F_c$, while diffuse directions sample larger $V\cdot H$ with small $F_c$). Attenuating the base by $1 - \max(F_c(V\cdot H), F_c(N\cdot V))$ keeps the hemisphere integral strictly $\le 1.0$ across all roughness and view angles.
- **Cloth Charlie + Ashikhmin:** Because $V_{\text{Ashikhmin}} = \frac{1}{4(N\cdot L + N\cdot V - (N\cdot L)(N\cdot V))}$ does not scale down with $\alpha$ as $\alpha \to 0$, `sheenRoughness` maps into $\alpha_s = \text{lerp}(0.20, 1.0, r_s^2)$ where $\int_\Omega D_{\text{Charlie}} V_{\text{Ashikhmin}} (N\cdot L)\,d\omega \le 0.90$. An analytic upper-bound directional albedo fit `SheenAlbedo(nv, alphaS)` attenuates the diffuse base so direct + indirect cloth stays $\le 1.0$.
- **Wrapped diffuse & transmission:** Wrapping by $w$ is normalized by $\frac{1}{\pi(1+w)^2}$, which integrates to exactly $1.0$ over the full sphere and $\frac{1+2w}{(1+w)^2} \le 1.0$ over the upper hemisphere. TwoSidedFoliage splits non-specular energy $(1 - t_w)$ front / $t_w$ back ($t_w = 0.5 \cdot \text{subsurfaceRadius}$), with the forward-scatter lobe normalized by $\frac{2.5}{\pi}\cos^4(V\cdot(-L))$.
- **Zero-overhead Standard fast path:** `GpuMaterial` grew from 80 B to 144 B (nine 16-byte vectors), but the 4-bit `shadingModel` is also packed into `Material.flags` bits 8..11 (cache line 0, already loaded for every material). When `SHADE_MODEL == 0` (binned Standard) or dynamic `shadingModel == 0`, extended fields (bytes 80..143) are never fetched.

---

## Passes & Measured Costs (RTX 4070 Laptop, 798x491 viewport)

| Pass | Path | Cost (Material Lab, 42 spheres + floor) | Notes |
|---|---|---|---|
| `Material Classify` | Binned vis-buffer (`--binning`) | 0.032 ms | Counts pixels per material bin; shades sky directly |
| (`Material Bin Prefix`) | Binned vis-buffer (`--binning`) | in Classify since T8.6 | Prefix sum + 7 built-in + up to 64 custom-graph `DispatchIndirect` args, run by the last classify group |
| `Material Scatter` | Binned vis-buffer (`--binning`) | 0.025 ms | Scatters pixel coordinates into coherent per-material bins |
| `Material Resolve` (binned) | Binned vis-buffer (`--binning --debug`) | 0.230 ms | Up to 7 specialized `SHADE_MODEL` permutations (`m_matShade[0..6]`) |
| `Material Resolve` (unbinned, off) | Vis-buffer (`--no-extended-brdf`) | 0.111 ms | Single `ResolveCS` dispatch, Standard PBR fast path |
| `Forward Opaque` | Forward (`--forward --debug`) | 0.133 ms | Pixel shader sharing `Shading.hlsli` |

### A/B Performance (`perf.ps1`, 300 frames, 3 rounds, no debug layer)

| Comparison | Round 1 (A vs B) | Round 2 (A vs B) | Round 3 (A vs B) | Verdict |
|---|---|---|---|---|
| **Standard-only** (`--phase3-demo` vs `--no-extended-brdf`) | 1.598 vs 1.459 ms (cold boost) | 1.457 vs 1.455 ms | 1.456 vs 1.462 ms | **0 ms delta** in steady state (within ±0.4% noise) |
| **Material Lab** (`--material-lab` vs `--no-extended-brdf`) | 0.695 vs 0.676 ms | 0.676 vs 0.674 ms | 0.687 vs 0.679 ms | **+0.002 to +0.019 ms** across all 6 shading models |
| **Material Lab Binned vs Unbinned** (`--material-lab --binning` vs `--material-lab`) | 0.810 vs 0.792 ms | 0.832 vs 0.684 ms | 0.821 vs 0.686 ms | +0.135 ms at 798x491 due to fixed classify/prefix/scatter overhead on 43 untextured materials; binning scales better at 1440p+ and with heavy textured/mixed scenes |

---

## Authoring Fields & CLI

### `MaterialAsset` Fields (Inspector & JSON Serialization)

| Field | Type | Range / Default | Purpose |
|---|---|---|---|
| `shadingModel` | `ShadingModel` enum | `Standard` (0) .. `Eye` (7) | Selects the BRDF lobe set and material-binning permutation |
| `clearCoat` | `f32` | `[0, 1]`, default `0.0` | Clear coat layer weight (IOR 1.5, $F_0 = 0.04$) |
| `clearCoatRoughness` | `f32` | `[0.03, 1]`, default `0.08` | Clear coat GGX roughness |
| `sheenColor` | `Vec3` (color) | default `(1, 1, 1)` | Cloth grazing sheen tint |
| `sheenRoughness` | `f32` | `[0.05, 1]`, default `0.5` | Cloth Charlie sheen roughness |
| `anisotropy` | `f32` | `[-1, 1]`, default `0.0` | Anisotropic GGX stretch (`+1` tangent, `-1` bitangent) |
| `anisotropyRotation` | `f32` | `[0, 1]`, default `0.0` | Tangent frame rotation in turns (`0..1` = `0..360°`) |
| `subsurfaceColor` | `Vec3` (color) | default `(0.8, 0.25, 0.15)` | Subsurface terminator scatter / foliage transmission tint |
| `subsurfaceRadius` | `f32` | `[0, 1]`, default `0.5` | Wrapped diffuse / transmission weight |
| `porosity` | `f32` | `[0, 1]`, default `0.0` | Surface porosity (authoring hook reserved for T7.7 wetness darkening) |

### Feature Switch & CLI Flags

- **Render Settings:** `RenderSettings::extendedBrdf` (default `true`); Inspector checkbox **Render Settings → Geometry → Extended BRDF Lobes** with tooltip; Frame stats shows `Extended BRDF on/off` and extended bin count.
- **Editor (`AcheronStudio.exe`):**
  - `--no-extended-brdf` — forces every material to Standard PBR (both direct/indirect shading and binned permutations); off = previous image and cost.
  - `--material-lab` — loads the 6×7 sphere sweep lab (Standard, ClearCoat, Cloth, Anisotropic, Subsurface, TwoSidedFoliage) under physical sky, sun, and foliage backlights.
  - `--white-furnace` — loads 7 albedo-1.0 spheres (one per shading model + conductor/dielectric Standard) inside a uniform unit-radiance white sky (`ambient = 1.0`, sun/fog/AO/DDGI/bloom/auto-exposure off).
- **Standalone Game (`AcheronPlayer.exe`):** `--no-extended-brdf`.

---

## Code Map

| File | Role |
|---|---|
| `Engine/Include/Acheron/Content/AssetDatabase.h` | `ShadingModel` enum, `kShadePermCount = 7`, extended `MaterialAsset` fields, `GpuTables::permEnd[7]` |
| `Engine/Source/Content/AssetDatabase.cpp` | 144-byte `GpuMaterial`, reflection registration (`materialType()`), 7-permutation bin assignment in `buildFrameTables()` |
| `Shaders/World/WorldShared.hlsli` | `kShading*` constants, `kMeshletFlagExtendedBrdf`, 144-byte `struct Material` |
| `Shaders/World/Shading.hlsli` | `D_Charlie`, `V_Ashikhmin`, `SheenAlbedo`, `D_GGX_Aniso`, `V_SmithCorrelated_Aniso`, `BuildAnisoFrame`, per-model `Brdf*`, `EvaluateDirectBrdf`, compile-time `SHADE_MODEL` specialization + indirect IBL |
| `Shaders/World/Meshlet.hlsl` | `MaterialBinPrefix` (last `MaterialClassifyCS` group) emitting 7 built-in + 64 custom-graph `DispatchIndirect` arguments |
| `Shaders/World/RtReflections.hlsl` | Uses `min(roughness, clearCoatRoughness)` for glossy ClearCoat RT reflections when `extendedBrdf` is enabled |
| `Engine/Include/Acheron/Render/WorldRenderer.h` | `RenderSettings::extendedBrdf`, `WorldRenderStats::extendedBrdf` / `shadingModelBins`, `m_matShade[7]` |
| `Engine/Source/Render/WorldRenderer.cpp` | Compiles `m_matShade[0..6]`, sets `kMeshletFlagExtendedBrdf`, dispatches 7 shading-model bin ranges |
| `Editor/EditorApp.h`, `Editor/EditorApp.cpp`, `Editor/main.cpp`, `Editor/EditorPanels.cpp` | `--material-lab`, `--white-furnace`, `--no-extended-brdf`, UI checkbox & stats, Phase 8 white-furnace + serialization self-test |
| `Runtime/GameMain.cpp` | `--no-extended-brdf` CLI flag for packaged builds |

---

## Verification

- **Build:** `run_build.ps1 -ShowWarnings` → `BUILD_OK`, 0 new warnings.
- **White-furnace numerical self-test (`--selftest`):** 40×40 hemisphere/full-sphere quadrature of all 6 BRDF models at `albedo = 1.0` across `nv ∈ {0.05, 0.25, 0.55, 0.90}` and sweeping parameters — max directional albedos: `Std=0.940`, `Coat=0.983`, `Cloth=0.996`, `Aniso=0.980`, `SSS=0.998`, `Foliage=0.994` (all strictly $\le 1.000$).
- **White-furnace GPU render test (`--white-furnace --binning --debug`):** Background RGB `(232, 232, 232)`, every sphere pixel across all 7 spheres measures min `232`, max `(232, 232, 232)` (exact 100.0% match, zero pixels exceeding background luminance), 0 D3D12 validation errors.
- **Visual checks (`shot.ps1`):** Verified `--material-lab --binning --debug`, `--material-lab --forward --debug`, `--material-lab --no-extended-brdf`, and close-up view; 0 D3D12 validation errors across all runs.
- **Full validation (`run_validate.ps1`):** `VALIDATE_OK` (self-tests PASSED, 0 debug-layer and 0 GBV errors, golden compares clean, packaged game + `GpuDrivenDemo` clean).

---

## Known Limitations & Continuation Notes

- **Single-scattering GGX energy loss:** As with standard GGX, very rough conductors lose some energy in the direct lobe (strictly $\le 100\%$ in the white-furnace test); multi-scattering compensation (Kulla-Conty / Turquin) can be layered in later without changing the material schema.
- **ClearCoat normal:** ClearCoat currently shares the perturbed normal `n` with the base layer so both lobes share the same hemisphere for strict energy conservation. Separating `geoN` (or a dedicated clearcoat normal map) can be added when material texture slots expand (T8.2+).
- **Subsurface & foliage shadowing:** `Subsurface` uses wrapped diffuse when screen-space SSS is off (T8.2 below replaces it when on). `TwoSidedFoliage` transmission responds to unshadowed local lights and unoccluded sun; thick-sphere self-shadowing from VSM still shadows the back face of solid spheres (expected for solid geometry; thin leaves avoid self-shadowing via normal offset).
- **Porosity (`porosity`):** Stored in `MaterialAsset` and `GpuMaterial` (ready for T7.7 rain/wetness darkening to darken diffuse albedo and lower roughness proportional to `porosity * wetness`).
- **Hair & Eye:** Reserved enum values `6` and `7` currently map to Standard shading and will receive dedicated lobes in Phase 13 (T13.2 Eyes, T13.3 Hair).

---

## T8.2 — Screen-space subsurface scattering (separable Burley) + thin-object transmission

![SSS on: soft red bleeding across the bar-shadow edge and the terminator](img/phase8_sss_close_on.png)
![SSS off (`--no-sss`): previous wrapped-diffuse image with a hard shadow edge](img/phase8_sss_close_off.png)
![`--sss-lab`: test sphere + bar occluder, test head with thin ears, backlit ear plane with occluder pillar, thickness-map gradient plane, backlit foliage leaf](img/phase8_sss_lab.png)

### Technique and sources
- **Mask ("stencil") in the resolve pass.** `ShadeSurfaceEx` (`Shading.hlsli`) splits the lighting of `Subsurface` pixels: specular, emissive and everything non-diffuse go to `SceneColor`; the diffuse *irradiance* (sun + clustered local lights + IBL/DDGI ambient, AO and fog applied) goes to `SssDiffuse` (RGBA16F: rgb irradiance, a = linear view depth = unjittered clip w), and `SssMask` (RGBA8: rgb = `subsurfaceColor`, a = `subsurfaceRadius`, 0 = not SSS) plus `SssAlbedo` (RGBA8, `albedo·(1-F)`) are written next to it. The visibility-buffer resolve writes them as UAVs (sky/non-SSS pixels write mask 0); the forward path uses a 6-RT permutation (`FORWARD_SSS`). A UAV mask instead of a hardware stencil: the resolve is a compute pass, and the filter early-outs on `mask.a == 0` per thread.
- **Separable Burley normalised diffusion** (Christensen & Burley 2015; Golubev, SIGGRAPH 2018 "Efficient Screen-Space SSS Using Burley's Normalized Diffusion"; Jimenez et al. 2015 "Separable SSS"). Per channel `d = subsurfaceColor · subsurfaceRadius · 0.035 m`; the 1D profile `p(x) = (e^{-x/d} + e^{-x/3d}) / 8d` is integrated *analytically* over 9 taps per pass (centre bin + 4 symmetric pairs at quadratic offsets `(k/4)^2 · 3.5·d_max`; 13 taps cost 0.81 ms and looked the same after TAA), so tiny `d` (blue) collapses to the centre tap without aliasing. Kernel radius is projected to pixels from linear depth (`jitter.z/w` = projection scale), clamped to 48 px, skipped below 0.75 px. Tap offsets are jittered with interleaved gradient noise (TAA resolves it).
- **Depth-aware:** taps outside the SSS mask are rejected; taps are weighted by `e^{-|Δz|/3d}` and a silhouette guard `1 - smoothstep(1.2·r, 2.6·r, |Δz|)`, so light does not bleed across depth discontinuities.
- **Recombine:** the vertical pass writes `SceneColor += filteredIrradiance · SssAlbedo` (post-scatter albedo modulation, Jimenez).
- **Thin-object transmission** (ears, leaves): `SunShadowThickness` reads the sun shadow map (VSM pages or the CSM atlas) along the light ray (2x2 taps, `max(zOccluder - zReceiver, 0)·depthRange`; no caster = 0 thickness), or `MaterialAsset::thicknessTexture` (R · 0.20 m; the larger of map and shadow thickness wins, so an external occluder still blocks). Transmittance uses the Burley two-exponential `T(s) = 0.25 e^{-s/d} + 0.75 e^{-s/3d}`, `d = subsurfaceColor · subsurfaceRadius · 0.06 m`, times a back-lit wrap lobe `0.45·saturate(-N·L+0.2)/1.2 + 1.15·saturate(V·-L)^3` (forward scatter toward the viewer). Applies to `Subsurface` (added to the filtered irradiance) and `TwoSidedFoliage` (direct, no screen-space blur).

### Passes and cost
| Pass | Queue | Notes |
|---|---|---|
| Material Resolve / Forward Opaque | Graphics | +3 transient targets written only when an SSS material is visible this frame |
| `SSS Horizontal` | Graphics (compute 32x4) | 9 taps, 2 loads/tap (mask flag + irradiance/depth); writes `SssTemp` RGBA16F (rgb, a = depth, 0 = non-SSS) |
| `SSS Vertical` | Graphics (compute 4x32) | 9 taps, 1 load/tap from `SssTemp` + recombine into `SceneColor` |

**Measured** (RTX 4070 Laptop, `--sss-lab --viewport-size 2560,1440 --camera -1.2,1.5,-1.6,0,0`, SSS sphere + head cover roughly half the screen): `SSS Horizontal` 0.204 ms + `SSS Vertical` 0.188 ms = **0.39 ms — within the 0.4 ms budget** (repeatable over 2 runs, ±0.001 ms). `perf.ps1` A/B frame span on vs `--no-sss`: 6.701/6.073, 6.706/6.084, 6.739/5.666 ms (+0.62 to +1.07 ms incl. the extra resolve outputs; round 3 of B looks noisy-low, so ~+0.63 ms is the honest figure).

Budget history (same camera): first version 13 taps, 3 loads/tap in both passes = 0.397 + 0.415 = 0.81 ms. (1) The H pass writes `SssTemp` as RGBA16F with a = linear depth (0 for non-SSS), so V taps do 1 load instead of 3: 0.314 + 0.264 = 0.58 ms. (2) 9 taps instead of 13: 0.239 + 0.190 = 0.43 ms. (3) 32x4 / 4x32 thread groups along the filter axis: 0.230 + 0.188 = 0.42 ms. (4) The resolve writes linear depth into `SssDiffuse.a`, so H taps skip the depth-buffer load (2 loads/tap): 0.204 + 0.188 = 0.39 ms. The mask stays the H-pass flag because `SssDiffuse` is only written on SSS pixels (in the binning path the classify pass handles sky pixels and writes only the mask). Further headroom if needed: a variable tap count by projected radius (Golubev), or a tile list of SSS pixels instead of a full-screen dispatch.

The passes are only recorded when an instance with `ShadingModel::Subsurface` and `subsurfaceRadius > 0` is visible in a perspective view with Lit debug view (stats say `SSSS: active | standby | off`); otherwise the cost is exactly the previous frame's.

### Authoring, switches, CLI
- Material fields: `shadingModel = Subsurface`, `subsurfaceColor` (per-channel scatter distance tint — red-dominant for skin), `subsurfaceRadius` (0..1, world radius scale), new `thicknessTexture` ("Thickness Map", R: 0 thin → 1 thick, optional).
- `RenderSettings::subsurfaceScattering` (default on) · Render panel checkbox "Screen-Space SSS" with tooltip · `--no-sss` (editor + packaged game). Off = previous wrapped-diffuse image and cost. SSS also requires `extendedBrdf`.
- `--sss-lab` loads the test scene; `--viewport-size W,H` forces the primary viewport size (used for the 1440p budget measurement).

### Code map
| File | What |
|---|---|
| `Shaders/World/SubsurfaceScattering.hlsl` | `SssHorizontalCS`, `SssVerticalCS`, `FilterBurley1D`, `BurleyCdf1D` |
| `Shaders/World/Shading.hlsli` | `ShadeSurfaceEx` (irradiance split + mask), `SunShadowThickness`, `BurleyTransmission`, `EvaluateThinTransmission` |
| `Shaders/World/Meshlet.hlsl`, `Forward.hlsl`, `Post.hlsl` | mask/irradiance/albedo writes (UAV in resolve; `FORWARD_SSS` RT permutation for forward + sky) |
| `Shaders/World/WorldShared.hlsli`, `Engine/Source/Render/WorldViewConstants.h` | `sssDiffuseUav/sssMaskUav/sssAlbedoUav/sssFlags` (CB 1392 B), `kMeshletFlagSss`, `Material.thicknessTex/thicknessSlot` (former pad) |
| `Engine/Source/Render/WorldRenderer.cpp` | `usesSssMaterial` scan, transient targets, `SSS Horizontal/Vertical` render-graph passes, `m_forwardSss/m_skySss` PSOs |
| `Engine/Source/Content/AssetDatabase.cpp` | `thicknessTexture` reflection + GPU table |
| `Editor/EditorApp.cpp` | `createSssLabScene`, self-test 12 (thickness JSON round-trip, Burley CDF normalisation, R>G>B shadow-edge bleed, monotonic transmission) |

### Verification
- `run_build -ShowWarnings` → `BUILD_OK` (no new warnings); full `run_validate` → `VALIDATE_OK` after the budget work (self-tests, debug layer, GBV, packaged game, GpuDrivenDemo).
- Shots above (`shot.ps1 --sss-lab --camera -1.2,1.5,-2.3,0,0` with/without `--no-sss`): soft red bleed across the bar shadow and terminator with SSS on, hard edge off; backlit ear plane and leaf glow, the occluder pillar darkens its third of the ear plane; 0 D3D12 validation errors.

### Known limitations and continuation
- Transmission uses the single sun shadow map thickness; local lights use the thickness map or a fixed 5 cm. Per-light shadow thickness can come with T13.x character work.
- Material binning path (`--binning`): sky pixels resolved in `MaterialClassifyCS` also clear the SSS mask. Shot with `--binning --debug` and `--forward --debug`: same bleed as the visibility-buffer path, 0 D3D12 errors. Under CSM (`--csm`, and the forward path) the softer, wider shadow penumbra plus the SSS blur gives a lower-contrast bar shadow than VSM; that is expected, not a bug: with transmission forced off it looks the same.
- Kernel is screen-space: SSS from geometry off-screen or occluded is missing (inherent to SSSS). Very large radii are clamped to 48 px.
- Filter uses a fixed 9 taps per pass. A variable tap count by projected radius (Golubev) would cut the cost further on distant SSS. Big kernels (close to the 48 px clamp) rely on TAA to resolve the jittered sparse taps.
- Decision: mask lives in an RGBA8 UAV rather than a hardware stencil because both resolve and filter are compute.


## T8.3 — Translucency and refraction pass

![Translucency lab (visibility-buffer path): clear glass sphere refracting and magnifying the red pillar, tinted green window, frosted pane blurring the background, height fog and sky behind](img/t83_translucency_lab.png)
![Looking up through the tinted window: volumetric clouds, cirrus and sky seen through the glass, tinted and refracted; glass sphere on the left](img/t83_translucency_sky.png)
![--no-translucency: the same materials drawn opaque by the opaque pass (previous image and cost)](img/t83_translucency_off.png)

### Technique
- **Material**: `MaterialAsset::translucent` (Inspector checkbox "Translucent") moves an instance out of
  the opaque pass. `opacity` (already `baseColor.a` on the GPU) is the diffuse coverage;
  `refractionThickness` (metres, 0..1) is packed into the `subsurfaceRadius` GPU slot for
  translucent materials (no `GpuMaterial` growth; a translucent material therefore cannot also
  use the Subsurface radius).
- **Exclusion from the opaque pass**: `WorldRenderer` sets instance flag bit 8 when the setting
  is on and the material is translucent; `Cull.hlsl CullCS` drops such instances from every
  camera view (`viewFlags & 1 == 0`). One place covers the visibility buffer (meshlet
  amplification list), material binning and the `--forward` indirect list. Shadow views keep
  them (see limitations).
- **Composite order** (`WorldRenderer.cpp` §4d3): opaque → SSS → atmosphere/fog/cloud apply →
  **Refraction Mips** → **Translucent Forward** → GPU particles → TAA/bloom.
- **Refraction Mips** (compute, `Translucent.hlsl RefractionCopyCS/RefractionDownCS`): copies the
  fogged opaque scene colour into a transient 6-mip RGBA16F chain (2x2 box per mip, UAV barrier
  between mips, Hi-Z pyramid pattern).
- **Translucent Forward** (VS/PS, `World.Translucent`): CPU-sorted back to front by bounding-sphere
  centre distance, one `DrawIndexed` per instance (push dword 0 = instance id, what the
  indirect signature normally writes for `DrawId()`), selected LOD's index range. Pixel shader:
  - manual reversed-Z depth test against the opaque depth SRV (no DSV: the same SRV serves the
    refraction check, so no DEPTH_READ+SRV state is needed);
  - `ShadeSurface` = the full forward lighting: clustered lights, VSM/CSM shadows, DDGI/sky,
    RT-reflection-free specular IBL;
  - refraction: background lookup at `uv - viewNormal.xy * thickness / viewZ` (perspective
    scaled), `mip = roughness * (mips-1)` (frosted glass), falls back to the straight lookup
    when the offset lands on geometry in front of the glass;
  - coverage = `lerp(opacity, 1, Schlick F(N·V))`; out = `background * tint * (1-coverage) +
    (surface * T_fog + inscatter_fog) * coverage`, where `T_fog/inscatter_fog` = aerial
    perspective + froxel volumetric fog (+ analytic fog past the froxel range) sampled at the
    glass surface's own depth (same maths as `AtmosphereApplyCS`). The background already holds
    fog and clouds up to the opaque surface, so fog/clouds behind the glass are correct and fog
    in front of the glass is applied to the glass radiance.
- Sources: McGuire & Bavoil, "Weighted Blended Order-Independent Transparency", JCGT 2013
  (particle option below); Sousa, "Generic Refraction Simulation", GPU Gems 2 ch. 19 (scene-copy
  refraction with a normal offset and a foreground-leak check; the roughness-selected mip is our
  extension); Wronski, "Volumetric Fog", SIGGRAPH 2014 Advances and Hillaire, "Physically Based
  and Unified Volumetric Rendering in Frostbite", SIGGRAPH 2015 (froxel fog sampled per pixel on
  transparents). All implemented from scratch.
- Decision: the translucent composite is written opaquely (no hardware blend) because the shader
  already has the refracted background; overlap limitation below.

### Passes and cost (RTX 4070 Laptop)
`--translucency-lab --camera 0,1.8,-7,0,-0.05` (`--frames` default viewport, 800x492 output, 3
translucent instances, ~25 % of the screen covered by glass), GPU pass list of the `--frames`
summary:

| Pass | Queue | GPU ms |
|---|---|---|
| Refraction Mips (copy + 5 downsample dispatches) | graphics compute | 0.025 |
| Translucent Forward (3 sorted draws) | graphics | 0.055 |
| GPU Particles OIT Accum (`--particle-oit`, 1 alpha emitter) | graphics | 0.010 |
| GPU Particles OIT Resolve (`--particle-oit`) | graphics compute | 0.007 |

`perf.ps1` A/B, 3 rounds (graphics frame span):
- translucency on vs `--no-translucency`: 1.234 / 1.080, 1.168 / 1.097, 1.180 / 1.115 ms →
  +0.06..0.15 ms (mean +0.097 ms). Off is cheaper partly because the three objects then go
  through the visibility buffer (no per-pixel shading over the background twice).
- particle OIT off vs `--particle-oit`: 1.181 / 1.191, 1.192 / 1.210, 1.190 / 1.186 ms → within
  noise (+0.008 ms mean).
These are tiny scenes at a small viewport; the copy is resolution-bound (~0.1 ms expected at
1440p render scale) and the translucent cost scales with covered pixels and light count.

### Authoring fields and CLI
- Material: **Translucent** (bool), **Opacity** (0..1), **Roughness** (refraction blur),
  **Base Color** (transmission tint), **Refraction Thickness** (0..1 m).
- `RenderSettings::translucency` (default on), editor checkbox **Translucency** (Render
  settings, next to Screen-Space SSS), `--no-translucency` (editor + packaged game),
  `--translucency` (editor, force on), `--translucency-lab` test scene. Off: translucent
  materials render in the opaque pass exactly as before (no refraction passes run).
- Stats line: `Translucency: on|off (N translucent instances) | particle OIT: on|off`.

### Code map
- `Engine/Include/Acheron/Content/AssetDatabase.h` / `AssetDatabase.cpp`: `translucent`,
  `refractionThickness` fields + packing.
- `Engine/Source/Render/WorldRenderer.cpp`: instance flag bit 8 + `m_translucentDraws` (member,
  no per-frame allocation after warm-up; each view owns a range), §4d3 passes, PSOs
  `World.Translucent`, `World.RefractionCopy`, `World.RefractionDown`.
- `Shaders/World/Cull.hlsl`: camera-view exclusion. `Shaders/World/Translucent.hlsl`: PS + mip CS
  (reuses `ForwardVS` from `Forward.hlsl` and the fog helpers from `Atmosphere.hlsl`).
- `Editor/EditorApp.cpp createTranslucencyLabScene`, `Editor/main.cpp`, `Runtime/GameMain.cpp`,
  `Editor/EditorPanels.cpp`.

### Verification
- `shot.ps1 -Name t83_lab -Args "--translucency-lab --debug --camera 0,1.8,-7,0,-0.05"` (VB path),
  same with `--forward` (identical image), with `--no-translucency` (opaque), and
  `--camera 0.5,0.6,-3.5,0.25,0.35` (clouds/sky through glass). 0 D3D12 debug-layer errors on all.

### Known limitations
- Translucent instances still cast full opaque shadows (sphere shadow is solid). Opacity-weighted
  or coloured shadow maps are a follow-up.
- One scene-colour copy per frame: a translucent surface seen through another translucent surface
  is not visible in the nearer one's refraction (the far one is drawn, then replaced by the near
  one's composite where they overlap). Fine for a few glass objects; overlapping glass would need
  a re-copy per sorted layer.
- Clouds in front of a translucent surface (glass farther than the cloud layer) are not applied
  to the glass radiance; only aerial perspective and froxel/analytic fog are.
- Screen-space refraction cannot show what is off screen (clamped at the borders).
- Ray-traced passes (DDGI, RT reflections) still see translucent instances as opaque in the TLAS.
- Translucents are not in the TAA velocity/ID buffers (no motion vectors: TAA reprojects the
  background; no viewport click-picking or selection outline for them, select them in the Outliner).
- Particles are drawn after the translucents, so particles behind glass appear in front of it.

### Weighted blended OIT for particles (option)
- `RenderSettings::particleOit` (default **off**), editor checkbox **Particle OIT**,
  `--particle-oit` (editor + packaged game). Off = the previous unsorted premultiplied blend,
  no extra passes.
- Premultiplied-alpha emitters (`ParticleEmitterComponent::additive = false`) render with
  `ParticleOitPS` into a transient RGBA16F accum target (blend ONE/ONE) and an R16F revealage
  target (blend ZERO/INV_SRC_COLOR) with the depth weight
  `alpha * clamp(0.03 / (1e-5 + (z/200)^4), 1e-2, 3e3)` (McGuire & Bavoil 2013, eq. 9);
  `ParticleOitResolveCS` composites `accum.rgb / accum.a * (1 - reveal) + dst * reveal` into the
  scene colour before TAA. Additive emitters stay in the normal pass (order-independent already).
- Code: `Shaders/World/Particles.hlsl` (`ParticleOitPS`, `ParticleOitResolveCS`),
  `Engine/Source/Render/ParticleSystem.cpp` (PSOs `World.ParticlesOit`,
  `World.ParticleOitResolve`, passes "GPU Particles OIT Accum/Resolve").
- Verified with the smoke emitter in `--translucency-lab` (`--particle-oit --debug`, 0 errors):

![--particle-oit: premultiplied smoke resolved by weighted blended OIT, behind the tinted window](img/t83_particle_oit.png)

### Continuation notes
- Glass shadows: drop or opacity-weight shadow casting for translucents (needs a VSM page
  invalidation when the setting toggles).
- Particles/translucent interleaving: particles behind glass are composited after it. Rendering
  particles that are farther than a translucent into the refraction copy (or WBOIT for
  everything) would fix it.
- Water (Phase 12) can reuse `Refraction Mips` + `TranslucentPS` with a depth-based absorption
  term instead of the constant tint.

## T8.4 — Deferred decals

![Decal lab, visibility-buffer path: 512 floor splats (alpha-blend + multiply, emissive rows), a large normal-mapped decal straddling the wall base (wall face faded by the angle fade) and one over the dynamic ball (masked)](img/t84_decal_lab.png)
![Same scene with --forward (other camera): identical decal result on the forward path](img/t84_decal_forward.png)
![Grazing view at 0.25 m eye height: splats foreshorten correctly, no stretching or streaks](img/t84_decal_grazing.png)

### Technique
- **Component**: `world::DecalComponent` on any entity. The box is the entity transform applied to
  a unit cube; the decal projects along the box's local **-y** (top-down for an unrotated box).
- **Upload** (`WorldRenderer.cpp`, "decals (T8.4)"): enabled decals are sorted by `sortOrder`, then
  entity index, packed as `GpuDecal` (112 B: world→local rows, bounding sphere, colour+opacity,
  emissive+roughness, params) into a per-frame structured buffer (`WorldViewCB.decalSrv/decalCount`).
- **Clustering** (pass **Decal Clusters**, `Cluster.hlsl DecalClusterCS`): same froxel grid as the
  lights. The cluster grid / index list buffers are 2x size; decal cells live at
  `[clusterCount, 2*clusterCount)`, so every shader that reads light clusters can read decals with
  the same `ClusterIndex()`. Each 64-thread group tests all decal bounding spheres against its
  cluster AABB and sets bits in a 1024-bit groupshared mask; thread 0 emits the bits in order, so a
  cluster's list keeps the CPU sort order (= blend order) without a GPU sort.
- **Apply** (`Shading.hlsli ApplyDecals`), called in `ShadeSurfaceEx` after material / material-graph
  evaluation and before lighting, so it works on the visibility-buffer **Material Resolve** and on
  `--forward` with one code path. Per decal in the pixel's cluster: world→local, reject outside the
  unit box, then
  - shape: procedural round splat in local xz with `edgeFade` soft rim, also faded towards the box's
    top/bottom faces (no hard cut where the box ends);
  - **angle fade** on the *geometric* normal: `saturate((N·axis - cos(maxAngle)) / (1 - cos(maxAngle)) * 4)`,
    so faces near-parallel to the projection axis (where a box projection stretches) get nothing;
  - base colour: `AlphaBlend` lerp or `Multiply` (`albedo *= lerp(1, color, a)`); roughness lerp;
    emissive added, masked by the shape (the emissive mask);
  - normal: procedural raised-splat tangent normal blended into the surface normal with
    **Reoriented Normal Mapping** in the decal frame (axisX, axisZ, axisY).
- **Dynamic mask**: instance flag bit 9 (512) is set for skinned instances and non-static rigid
  bodies; decals skip those surfaces unless `affectDynamic`. Translucent instances (bit 8) skip decals.
- Sources: Persson, "Volume Decals", GPU Pro 2 (2011) (box projection, world→local reject);
  Olsson, Billeter & Assarsson, "Clustered Deferred and Forward Shading", HPG 2012 and Drobot,
  "Improved Culling for Tiled and Clustered Rendering", SIGGRAPH 2017 Advances (decals in the light
  clusters); Barré-Brisebois & Hill, "Blending in Detail", 2012 (RNM). All implemented from scratch.
- Decisions: decals are applied in the resolve (no DBuffer / G-buffer pass exists in a visibility-buffer
  renderer); the decal shape is procedural for now (no decal texture fields yet, see limitations).

### Passes and cost (RTX 4070 Laptop, `--frames` default viewport ~800x491, `--decal-lab`, 514 decals, roughly half the screen inside decal boxes)
GPU pass list, 570 frames, decals on vs `--no-decals`:

| Pass | On | Off |
|---|---|---|
| Decal Clusters | 0.023 ms | — |
| Light Clusters (runs because decals exist; the lab has no local lights) | 0.008 ms | — |
| Material Resolve | 0.324 ms | 0.253 ms |
| **Decal total** | **~0.10 ms** | |

`perf.ps1 -A "--decal-lab" -B "--decal-lab --no-decals"`, 3 rounds, graphics frame span:
1.320 / 1.079, 1.174 / 1.080, 1.157 / 1.085 ms → +0.07..0.24 ms (mean +0.14 ms; round 1 is a warm-up
outlier). Graphics busy grows more (+0.19 ms) than the pass sum because the extra pass changes the
async-compute overlap.

**At the target resolution** (`--viewport-size 2560,1440 --render-scale 0.67`, 370 frames, on / off).
First version: Decal Clusters 0.063 + Light Clusters 0.023 + Material Resolve 0.840 / 0.504 (+0.336)
= 0.42 ms. After the optimisation pass (attempt 3), two runs: Decal Clusters 0.063 / 0.072 + Light
Clusters 0.013 / 0.022 + Material Resolve 0.706-0.708 / 0.507 (+0.20) = **0.28-0.29 ms: done-when
(512 decals at or under 0.3 ms) met by pass cost.** `perf.ps1` 3 rounds, graphics frame span on / off:
3.370 / 3.012, 3.307 / 2.964, 3.336 / 3.049 ms → +0.29..0.36 ms (mean +0.33); the span delta is larger
than the pass sum because the extra passes shift async-compute overlap (async 0.86 vs 0.75-0.84 ms).
Worst-case lab: every floor pixel inside a decal box, splats 0.7-0.8 m apart, far clusters hold up to
128 decals.

What changed and what each bought (resolve, on): reject order in `ApplyDecals` — 16 B bounding sphere,
then the 48 B world→local rows, splat radius before anything else; full struct, flags, axis
normalises and angle fade only for hits (0.840 → 0.74 → 0.707 ms). OBB-vs-cluster-AABB separating-axis
test on the decal's 3 axes in `DecalClusterCS` (after the sphere test) and a parallel per-word list
emission: no measurable change in Decal Clusters (kept: tighter lists, no serial thread-0 walk).
Tried and reverted: a `WaveActiveAllEqual(cluster)` scalarised copy of the loop (resolve 0.78-0.82 ms,
worse — likely register pressure from two inlined loops).

### Authoring fields and CLI
- **Decal** component (Inspector): Base Color, Opacity, Roughness, Normal Strength, Emissive Color,
  Emissive Intensity, Blend Mode (AlphaBlend / Multiply), Sort Order (higher on top), Max Angle Degrees
  (angle fade, default 70), Edge Fade, Affect Dynamic, Enabled.
- `RenderSettings::decals` (default **on**), editor checkbox **Decals** (Render settings) with tooltip,
  `--no-decals` (editor + packaged game), `--decals` (editor, force on), `--decal-lab` test scene.
  Off: no upload, no Decal Clusters pass, `decalCount = 0` → previous image and cost (the cluster
  buffers stay 2x size: +memory only).
- Stats line: `Decals: on|off (N decals)`.

### Code map
- `Engine/Include/Acheron/World/Components.h` (`DecalComponent`, `DecalBlendMode`), `Engine/Source/World/Scene.cpp` (reflection "Decal").
- `Engine/Source/Render/WorldRenderer.cpp`: `GpuDecal`, `kMaxDecals`, upload + sort, instance flag bit 9,
  2x cluster buffers, pass "Decal Clusters" (PSO `World.DecalCluster`). `WorldViewConstants.h` /
  `WorldShared.hlsli`: `Decal` struct, `decalSrv`, `decalCount`.
- `Shaders/World/Cluster.hlsl DecalClusterCS`; `Shaders/World/Shading.hlsli ApplyDecals`;
  `SurfaceInput.instFlags` set in `Meshlet.hlsl`, `Forward.hlsl`, `Translucent.hlsl`.
- `Editor/EditorApp.cpp createDecalLabScene`, `Editor/main.cpp`, `Editor/EditorPanels.cpp`, `Runtime/GameMain.cpp`.

### Verification
- `shot.ps1 -Name t84_lab -Args "--decal-lab --debug"` (VB), `--decal-lab --forward --debug`, and
  `--decal-lab --debug --camera -2,0.25,-7.5,0,-0.02` (grazing): 0 D3D12 debug-layer errors on all.
  Wall face under the big decal stays clean (angle fade); the dynamic ball stays unpainted while the
  floor under it is painted (dynamic mask); emissive rows glow and bloom.
- `run_validate` (full, decals default on): VALIDATE_OK. Image-compare warnings cmp_phase3_default 43.41 dB, cmp_phase3_horizon 36.82 dB, cmp_objects10k_csm 53.03 dB, cmp_forward 43.32 dB: those scenes have no decals (decalCount 0, no new pass), cmp_forward was 43.32 dB before this step.

### Known limitations
- Procedural round splat only: no decal albedo / normal / mask textures yet (fields to add:
  bindless texture ids sampled with local xz as UV; mip selection from the ray footprint).
- Max 1024 decals per view (CPU clamp) and 128 per cluster (shares `maxLightsPerCluster`); extra ones
  are dropped silently.
- The decal normal changes the shading normal only (lighting, specular); GTAO / RT reflections /
  SSS use the geometry normal. Velocity / TAA unaffected (decals are static on the surface).
- The decal and light lists are rebuilt in local `std::vector`s each frame (same as lights): a
  per-frame CPU allocation to move into reused members.
- Cluster test = sphere + separating axes of the decal box only (not the cluster's own axes / edge
  cross products), so some false positives remain near box corners.

### Continuation notes
- Decal textures (atlas or bindless) with a roughness/metal/normal channel layout; a
  "projected on terrain only" layer mask once terrain lands (Phase 9).
- Tighter cluster test (OBB vs cluster AABB, SAT) if many large thin decals appear.
- **Perf**: 0.28-0.29 ms pass cost at 1440p x 0.67 for the 514-decal lab (target 0.3 ms, little
  margin). Next levers if decal textures push it over: a compact SoA buffer of spheres for the first
  reject (one 16 B line per decal, no 112 B stride), finer depth slices for decal cells only, or a
  merged wave list walk (`WaveActiveMin` over the next decal index, Drobot 2017) instead of the
  scalarised loop copy that measured worse. Re-measure with
  `--decal-lab --viewport-size 2560,1440 --render-scale 0.67` on / `--no-decals`.

## T8.5 — Parallax occlusion and height blending

![POM on](img/t85_pom_on.png) ![POM off](img/t85_pom_off.png)

`--pom-lab --camera 0,1.6,-8,0,-25`: procedural cobblestones, POM on (left: rounded, mutually
occluding stones) vs `--no-pom` (right: the same normal map on flat UVs).

### Technique + sources
- **Parallax occlusion mapping** (Tatarchuk, "Practical Parallax Occlusion Mapping", GDC 2006 /
  ShaderX5): linear march of the view ray through the height field in tangent space, 8..32 layers
  (more at grazing angles, halved as the distance fade shrinks the relief), then one secant step
  between the last two layers. Every tap is `SampleGrad` with the pixel's analytic UV derivatives
  (the vis-buffer resolve reconstructs them per pixel; the forward path passes `ddx/ddy`), so the
  `[loop]` has no divergent-derivative artefacts and keeps the base mip. The resulting UV feeds
  every later material tap (base colour, metal/rough, normal, emissive, thickness).
- **Distance cutoff:** full relief to 10 m (`kPomFullDistance`), scaled to 0 by 14 m
  (`kPomCutoff`); past the cutoff the branch is skipped, so no height taps at all.
- **Height blend** (`HeightBlend()` in `Shading.hlsli`, the classic "height lerp", e.g. Mittring): each layer's weight + height competes; layers within `depth` (0.15) of
  the tallest survive, re-normalised, absent layers (w = 0) never appear. Applied to the terrain
  4-layer splat (`flags` bit0) with procedural per-layer heights (rock strata peaks, pebbly dirt,
  flat grass, snow 0.45).

### Authoring + CLI
- Material: **Height Map** (`heightTexture`, R channel, 1 = top, linear) and **Height Scale**
  (`heightScale`, 0..0.2, relief depth as a fraction of one texture tile in the *scaled* UV, i.e.
  after `uvScale`; default 0.03). POM runs only when a height map is set and scale > 0, and never
  on terrain-splat materials. Serialized via reflection (scene/pak JSON) like the other fields.
- Render setting `RenderSettings::parallaxOcclusion` (default on), editor checkbox **Parallax
  Occlusion** (with tooltip), `--no-pom` in the editor and the packaged game. Off = flat UVs and the
  previous linear splat blend (previous image and cost). The shader sees it as `meshletFlags` bit 4
  (`kMeshletFlagPom`).
- `--pom-lab`: 20 m cobblestone floor (256² procedural tiling Voronoi height, matching normal and
  albedo; 2 m tiles of 6x6 stones, heightScale 0.04) plus a 1 m reference cube.

### Passes + cost
No new pass; it lives in the material resolve (vis-buffer) / forward shading.
`perf.ps1` A/B, `--pom-lab --camera 0,1.6,-8,0,-25`, 3 rounds (on / `--no-pom`):

| round | on: span (busy) | off: span (busy) |
|---|---|---|
| 1 | 1.082 (0.874) | 0.979 (0.754) |
| 2 | 1.025 (0.810) | 0.990 (0.754) |
| 3 | 1.011 (0.796) | 0.976 (0.750) |

≈ +0.05 ms span / +0.07 ms busy with the cobble floor covering ~half the screen, 1–14 m away.
Past 14 m the cost is the distance test only. The terrain height blend is ALU only (no taps).
Not measured separately: the phase-3 terrain scene A/B for the height blend (expected noise-level).

### Code map
- `Shaders/World/Shading.hlsli`: `ParallaxOcclusionUv`, `HeightBlend`, the POM block at the top
  of `ShadeSurfaceEx`, the height-blend block in the terrain splat branch.
- `Shaders/World/WorldShared.hlsli` `Material` / `AssetDatabase.cpp` `GpuMaterial`: 144 → 160 B
  (`heightTex`, `heightSlot`, `heightScale`, pad). `kMeshletFlagPom`.
- `AssetDatabase.h` `MaterialAsset::heightTexture/heightScale` + reflection fields; a height map
  marks the material "textured" for binning.
- `WorldRenderer.h/.cpp` (`parallaxOcclusion` → `meshletFlags` bit 4), `EditorPanels.cpp`,
  `Editor/main.cpp`, `EditorApp.cpp/.h` (`createPomLabScene`, `--no-pom`, telemetry line),
  `Runtime/GameMain.cpp`.

### Verification
- `run_build -ShowWarnings` BUILD_OK; `run_validate` VALIDATE_OK (0 debug-layer / GBV errors).
- Golden compares warn (rc=3) on `phase3_default` (PSNR 42.7 dB, 0.14 % px), `phase3_horizon`
  (36.4 dB, 0.92 %), `forward` (42.6 dB, 0.14 %): expected, the terrain splat now height-blends.
  `objects10k_csm` (53.0 dB, 0.02 %) is a near-noise difference. The golden images need to be made again.
- Screenshots above looked at: stones read as raised, rounded and occluding each other at 2–10 m.

### Known limitations
- No POM self-shadowing (sun ray march in the height field) and no silhouette clipping.
- The vis-buffer depth is not offset (no pixel-depth offset), so contact with other meshes and
  shadows still sees the flat plane.
- Vertex-painted blends: the world `Vertex` (48 B) has no colour stream yet, so only the terrain
  splat uses `HeightBlend`. The helper is ready for a vertex-colour or splat-texture layer mask.
- Height Scale is in tile units, not metres: changing `uvScale` changes the metric depth.

### Continuation notes
- Self-shadow: march toward the sun from the hit point (4–8 taps) inside the same fade.
- Pixel-depth offset into the vis-buffer requires a depth write in the resolve; probably only for
  hero surfaces.
- Add a vertex colour stream (or a per-material splat texture) and route it to `HeightBlend` for
  painted mesh blends; terrain (Phase 9) should feed real layer height maps instead of procedural.

---


## T8.6 — Material graph permutations per bin

Status after attempt 5 (2026-12-14): all three "Do" items done. Tile-granular binning,
prefix folded into classify, wave-aggregated classify. At 2560x1440 the binned gallery costs
0.826 ms (classify 0.124 + scatter 0.007 + shade 0.695) against 0.869 ms direct, so "Done when"
holds at the target resolution; at the 798x491 editor viewport it is still ~0.02 ms slower.
Forward binning (Do 3) landed in attempt 5, **on by default** (see below).

### Forward binning (attempt 5, Do 3)
- **Technique:** `CullCS` (`Shaders/World/Cull.hlsl`) splits the camera list of the indexed
  (forward) path by shading permutation: `perm = #{p : bin >= permEnd[p]}` from the existing
  material -> bin table (`tables.materialBinSrv`), the same 7 permutations as `m_matShade`
  (0 untextured Standard, 1 textured Standard, 2..6 = ClearCoat, Cloth, Anisotropic, Subsurface,
  Foliage) plus perm 7 = MaterialGraph bins (kept on the dynamic `Forward` PSO). Each perm gets
  its own command region (`kMaxViews + perm`, so `DrawCommands` grows from 5 to 13 x instances)
  and count slot (`8 + perm`, `DrawCounts` 32 -> 64 B, `ClearCountsCS` runs 2 groups).
  `Forward Opaque` then issues 8 `ExecuteIndirect`s, each with a `SHADE_MODEL`/`SHADE_TEXTURES`
  `Forward.hlsl` PSO (`m_fwdBin[sss][perm]`, plain and SSS-target variants = 14 PSOs, through the
  T6.4 pipeline cache). Shadow views and the meshlet path are untouched.
- **Push constants:** cull now takes 12 (dword 0 + 12 = 13 of 16): [8] bin SRV (kInvalidIndex =
  off), [9..12] `permEnd[0..6]` packed 2 x 16 bit. The phase-2 occlusion cull passes [8] = off.
- **Switch:** `RenderSettings::forwardBinning` (default **on**), editor checkbox "Forward
  Binning" with tooltip, `--no-forward-binning` in the editor and `AcheronGame`. Telemetry: the
  `Material binning: ... | forward binning: on/off` line.
- **Decision, default on:** same image (deterministic `--compare --tolerance 0.5` of
  `--forward --forward-binning` against `--forward`: exit 0 on `--material-lab` (SSS active),
  `--streaming-gallery`, `--phase3-demo`; 0 D3D12 errors with `--debug`) and cheaper at every size
  measured, so unlike the visibility-buffer binning there is no small-view penalty (no extra pass;
  the cull change costs within noise).
- **Cost (2560x1440, 300 frames, per-pass timers):**

| Scene (`--forward`, 2560x1440) | Forward Opaque binned | Forward Opaque single PSO | World Culling binned / single |
|---|---|---|---|
| `--material-lab` (43 materials, all shading models, SSS) | **1.222 ms** | 1.676 ms | 0.013 / 0.014 ms |
| `--streaming-gallery` (40 bins / 25 textured) | **0.775 ms** | 0.829 ms | 0.014 / 0.010 ms |

  `perf.ps1 -A "--material-lab --forward --forward-binning --viewport-size 2560x1440" -B "... --forward"`,
  3 rounds, frame span: 3.656 / 3.659 / 3.592 ms binned vs 3.687 / 3.724 / 3.642 ms single PSO.
  The span gain (0.03-0.06 ms) is smaller than the pass gain because the forward pass overlaps with
  other work; single-run "graphics busy" numbers swing by ±0.1 ms. Gallery, default-on build,
  `-A "--streaming-gallery --forward --viewport-size 2560x1440" -B "... --no-forward-binning"`:
  span 3.821 / 3.953 / 3.962 vs 3.795 / 4.015 / 3.990 ms, busy 3.206 / 3.347 / 3.371 vs
  3.222 / 3.424 / 3.404 ms (busy -0.02 to -0.08 ms; the span is bimodal like the VB numbers).
  `run_validate`: VALIDATE_OK, the same 4 pre-existing image WARNs (`cmp_forward` still 42.61 dB,
  so the default-on forward image is unchanged).
- **Why it wins:** the single PSO compiles every shading model behind `m.flags >> 8`, so its
  register allocation (occupancy) is the worst case of all models; untextured Standard materials
  also skip every texture path (`SHADE_TEXTURES=0`).
- Shot: ![forward binning](img/phase8_t86_forward_binning.png) (`--streaming-gallery --forward`
  with binning, `--debug`, 0 D3D12 errors), identical to the single-PSO image.
- **Limitations:** one atomic per visible camera instance in the cull (fine at these counts; wave-
  aggregate per perm if `World Culling` grows with 100k instances). MaterialGraph materials in the
  forward path still shade through the dynamic PSO (graph code only exists as compute resolve
  shaders); a per-graph forward PSO is the follow-up if graph materials must look the same in
  `--forward`.

### What already exists (verified in code)
- **Per-graph permutation inside the binning dispatch (Do 1):** `AssetDatabase::buildFrameTables()`
  puts every MaterialGraph material in its own bin after the 7 built-in `SHADE_MODEL` ranges
  (`tables.customGraphBins`). `WorldRenderer::ensureCustomMaterialPso()` generates the HLSL
  (`generateMaterialGraphHlsl`, which `#include`s `World/Meshlet.hlsl`, so the tile-bin shade
  below applies to graph shaders too), dedupes by HLSL hash (`m_customMatPsoByHash`) and creates
  one compute PSO per graph. `MaterialBinPrefix` (last classify group) writes one `DispatchIndirect` argument per custom
  bin (up to 64), and the binned `Material Resolve` dispatches each with its own PSO. Views that
  draw a graph material force binning.
- **T6.4 cache (Do 2):** the graph PSO goes through `PipelineCache::createCompute`. `serializeDesc`
  writes `ShaderDesc::source` (the generated HLSL), so the PSO lands in `pso_cache.bin` and is
  rebuilt by the warm-up thread at the next start. Checked in attempt 4: a warm run with graph
  materials reports `0 pipelines compiled on the render thread`.
- **Forward binning (Do 3):** done in attempt 5, see "Forward binning" above.

### Technique (attempt 2): tile-granular bins with pixel masks
Before, the list held one dword per pixel. Classify and scatter each re-read the visibility
buffer and hashed every pixel, and each shade thread binary-searched its bin and loaded its
pixel from the list. Now:

| Pass | Work |
|---|---|
| `Material Classify` (8x8 groups) | Sky pixels are resolved directly (as before). A groupshared hash table gives each (tile, bin) pair one slot and a 64-bit pixel mask (`InterlockedOr`). The slot leader takes a rank in the bin (`counts[bin]++`) and appends a 16-byte entry `(tile xy, mask lo, mask hi, bin << 20 \| rank)` through a global counter in `counts[bins]`. |
| (prefix, inside `Material Classify`) | Attempt 3: the last classify group to finish (counter `counts[bins + 1]`, `globallycoherent`, `DeviceMemoryBarrierWithGroupSync` before signalling) runs `MaterialBinPrefix`: groups per bin = tiles in the bin, a 64-thread exclusive prefix sum, one indirect argument per permutation or graph, plus the scatter's indirect argument at slot `7 + 64`. The separate `Material Bin Prefix` pass and its barrier are gone. |
| `Material Scatter` | Indirect, one thread per entry: `list[prefix[bin] + rank] = (tile, mask)`. It no longer reads the visibility buffer. |
| `Material Resolve` (binned) | One 8x8 group per (tile, bin) entry. A thread whose bit is clear in the mask returns, so there is no binary search and no per-pixel material lookup. The rest is `ResolvePixel` as before. |

Decisions:
- **Masks instead of re-classifying in the shade.** Attempt 2's first try reloaded `vis` and
  compared `binOf[material]` per thread. That dependent chain (vis, instance, binOf) made the
  shade slower than direct (0.168–0.173 ms vs 0.150–0.161). The scatter-built mask removes it.
- **Append and reorder instead of a second vis pass.** Classify now emits the entries itself.
  The scatter only moves 16-byte entries (about 6k at this size), so it went from 0.016–0.019 ms
  to 0.005–0.006 ms.
- The rank is packed in 20 bits (up to 1M tiles per bin, i.e. 67M pixels) and the bin in 12 bits
  (`kMaxMaterialBins` = 4095). The list holds at most `tiles x min(bins, 64)` entries (12 B each,
  plus a 16 B unsorted buffer; both transient and aliased).
- Pixel granularity is gone; there is no switch between the two. The feature switch stays
  `--binning` / `RenderSettings::materialBinning` (off by default = direct resolve, unchanged
  image and cost). Graph materials still force it on.

### Measurements (`--streaming-gallery`, 40 bins / 25 textured, 798x491, RTX 4070 Laptop, 300 frames)
| Version | Classify | Prefix | Scatter | Resolve | Binned total | Direct resolve |
|---|---|---|---|---|---|---|
| Attempt 1 (pixel lists) | 0.025–0.026 | 0.009–0.010 | 0.017–0.018 | 0.153–0.158 | 0.204–0.212 | 0.154–0.160 |
| Tile bins, vis recheck in shade | 0.023 | 0.006–0.012 | 0.016–0.019 | 0.168–0.173 | 0.213–0.227 | 0.150–0.161 |
| Tile bins + masks | 0.024–0.026 | 0.008–0.011 | 0.017–0.018 | 0.147–0.158 | 0.201–0.208 | 0.146–0.166 |
| Tile bins + masks + append/reorder (attempt 2) | 0.026–0.029 | 0.006–0.009 | 0.005–0.006 | 0.150–0.156 | 0.191–0.198 | 0.148–0.162 |
| + prefix folded into last classify group (attempt 3) | 0.032 (incl. prefix) | — | 0.010 | 0.154 | 0.196 | 0.170 (single cold run) |

**Attempt 4: wave-aggregated classify + 1440p measurement.** `GroupBinInsert` now checks
`WaveActiveAllEqual(bin)`: when every active lane of a wave has the same bin (most of the screen),
the first lane does the single hash probe, one `InterlockedAdd(count = WaveActiveCountBits)` and
the two mask ORs (masks built with `WaveActiveBitOr`, so it is wave32/wave64 safe). Mixed waves
keep the per-pixel path. Only `rank == 0` (the slot's appending leader) is used since the scatter
stopped re-classifying, so wave intrinsics no longer need to agree with another pass.
At the target output (`--viewport-size 2560x1440`, gallery, 300 frames, per-pass GPU timers):

| 2560x1440 | Classify | Scatter | Resolve | Binned total | Direct resolve |
|---|---|---|---|---|---|
| Attempt 3 classify | 0.175 | 0.007 | 0.692 | 0.874 | 0.859 |
| **Wave-aggregated classify (attempt 4, shipped)** | **0.124** | 0.007 | 0.695 | **0.826** | 0.869 |

So at 1440p binning is **0.04 ms cheaper than direct** (the coherent shade saves ~0.17 ms, classify
+ scatter cost 0.13 ms): "Done when" is met at the target resolution. `perf.ps1` 1440p, 3 rounds:
span 3.928 / 3.928 / 3.810 ms binned vs 3.820 / 3.946 / 3.942 ms direct. The frame span is
bimodal (~3.81 vs ~3.93 ms, async-compute overlap varies run to run), so it does not resolve a
0.04 ms difference; the per-pass timers above are the reliable number. At the small editor
viewport (798x491) binning stays ~0.02 ms slower (span 1.020 / 1.029 / 1.025 vs 0.996 / 1.005 /
1.009 ms): the fixed cost does not shrink with the pixel count. Decision: keep binning **off by
default** (graph materials still force it on); enabling it by default for large views is a
follow-up once more scenes are measured.

Warm run with graph materials (Do 2 check): `--phase3-demo` (4 MaterialGraph shaders) run twice:
`PSO warm-up hits 88, pipelines 88`, `0 pipelines compiled on the render thread`.

Attempt 3 `perf.ps1 -A "--streaming-gallery --binning" -B "--streaming-gallery"`, 3 rounds: frame
span 1.148 (warm-up outlier) / 1.044 / 1.037 ms binned vs 0.994 / 1.015 / 1.008 ms direct; graphics
busy 0.839–0.845 vs 0.785–0.799 ms. Folding the prefix removed one pass and one barrier but the
measured total moved within noise (+0.03–0.04 ms vs direct either way): the gap is not the
dispatch count, it is the classify work itself (a second visibility-buffer read + hash per pixel
that the direct resolve does not pay) plus the scatter.

Graphics busy (3 rounds): binned 0.836–0.981 ms (first run is a warm-up outlier) vs direct
0.792–0.802 ms. `perf.ps1 -A "--streaming-gallery --binning" -B "--streaming-gallery"`, 3 rounds:
frame span 1.030 / 1.033 / 1.047 ms (binned) vs 1.006 / 1.009 / 1.007 ms (direct); graphics busy
0.833–0.840 vs 0.796–0.797 ms, so binning costs +0.04 ms. `run_validate`: VALIDATE_OK. Its 4 image-compare
WARNs (`cmp_phase3_default` 42.7 dB, `cmp_forward` 42.6 dB, `cmp_phase3_horizon`, `cmp_objects10k_csm`)
include the forward path, which this step does not touch, so they predate it (gold images).

Reading: binned shading now matches direct. What remains is about 0.04 ms of fixed overhead
(classify ~0.027, of which part is sky resolve that the direct pass does too, prefix ~0.008,
scatter ~0.006, plus the barriers between them). At 798x491 with 40 simple materials, the direct
resolve's divergence costs little, so binning can't win yet. Note that `--render-scale 2` is
clamped and does not raise the resolution.

### Verification
- `--compare` of binned against direct, deterministic, tolerance 0.5 % (re-run in attempt 3): `--streaming-gallery` and
  `--phase3-demo` both pass (exit 0). 0 debug-layer errors in every measured run.
- Shot: ![tile bins](img/phase8_t86_tile_bins.png) (`--streaming-gallery --binning`, matches
  the direct image).

### Code map
- `Shaders/World/Meshlet.hlsl`: `GroupBinInsert` (now also sets the mask), `MaterialClassifyCS`,
  `MaterialBinPrefix` (run by the last classify group), `MaterialScatterCS`, `MaterialShadeCS`. Classify push constants: 15 dwords, `permEnd` packed 2 x 16 bit.
- `Engine/Source/Render/WorldRenderer.cpp`, section "4c. material binning": `maxEntries`,
  the `MaterialBins.Entries` / `MaterialBins.Tiles` buffers, and the indirect scatter at args
  offset `(7 + 64) * 12`. `MaterialBins.Cursors` is gone.
- Forward binning: `Shaders/World/Cull.hlsl` (`kFwdBinSlot`, `binned` branch);
  `WorldRenderer.cpp` `m_fwdBin` creation next to `m_forwardSss`, `forwardBinning` before
  "1. multi-view culling", the per-perm loop in `Forward Opaque`; `RenderSettings::forwardBinning`
  / `WorldRenderStats::forwardBinning`; `Editor/main.cpp`, `EditorApp`, `EditorPanels.cpp`,
  `Runtime/GameMain.cpp` (`--no-forward-binning`).

### Known limitations
- At 2560x1440 binned is 0.04 ms cheaper than direct; at the 798x491 editor viewport it is
  still ~0.02 ms slower (fixed classify/scatter cost), so VB binning stays off by default.
- `--forward` shades MaterialGraph materials with the dynamic PSO (no per-graph forward PSO).
- `Tools/perf_baseline.json` still lists the removed `Material Bin Prefix` pass (not refreshed).
- A tile with N bins runs N 64-thread groups. Mixed tiles waste lanes (the shade cost stays
  equal to direct here, but heavy edge-dense scenes could be worse).

### Continuation (in order)
0. Done in attempt 4: wave-aggregated classify (1440p binned < direct), 1440p measurement
   (`--viewport-size 2560x1440`), warm-run PSO check. Forward binning (item 3) is what is left of
   the step's "Do" list.
1. Cut the remaining small-view overhead. Ideas left: skip the
   scatter by having classify reserve per-bin ranges from a previous-frame histogram (fallback to
   reorder on overflow), or let single-bin tiles (most of the screen) be shaded by classify
   itself with the permutation chosen by a uniform branch, binning only mixed tiles.
2. Measure at 1440p: the gallery window is 798x491, and larger views make the coherence gain
   bigger relative to the fixed cost. Needs a window-size CLI or a `--view`/scene with more
   divergent materials.
3. Done in attempt 5: forward binning (default on, `--no-forward-binning`).
4. Done in attempt 4: warm run with graph materials, 0 render-thread PSO compiles.
5. Refresh `Tools/perf_baseline.json` (drop `Material Bin Prefix`, add forward-binning numbers).
6. Optional: per-graph forward PSOs (generated `Forward.hlsl` variant) so `--forward` matches
   the binned graph shading.

## T8.7 — Layered materials and detail texturing

![moss + snow](img/t87_snow_moss.png) ![moss only](img/t87_moss.png) ![detail on cobbles](img/t87_detail.png)

### Technique + sources
- `ApplySurfaceLayers()` (`Shaders/World/Shading.hlsli`) runs in `ShadeSurfaceEx` after the base
  textures and normal map, before custom material graphs and decals, so it is shared by the
  visibility-buffer resolve (direct and binned) and the forward path. Up to 4 layers per
  material: the base, then **dust**, **moss** and **snow**, each lerping albedo / roughness /
  metallic (and snow also flattens the normal map toward the geometric normal: it fills relief).
- Masks: the world-space up component (half geometric, half normal-mapped normal) plus a
  2-octave world-space value-noise breakup (1.7 and 7.3 cycles/m), sharpened like the T8.5
  height lerp (Mittring/height-blend idea): moss threshold `1.35 - 0.8 * moss`, snow threshold
  `1.2 - 1.1 * snow` so heavier snow reaches steeper faces, dust covers anything not overhanging.
- **Detail layer:** a 2-octave 3D value noise in world space (6 and 23 cycles/m, quintic fade,
  hash lattice — Quilez-style) modulates albedo (×0.82..1.06) and roughness and perturbs the
  normal by the tangential noise gradient (forward differences). It is world-space, so it never
  repeats with the base texture's UV tiling: at 1 m the cobble/rock repetition is broken by
  non-periodic variation. Distance fade: full to 8 m, zero (and no noise taps) past 24 m.
- **Global hooks for T7.7:** `RenderSettings::snowAmount / dustAmount / mossAmount` (0..1) and
  `detailStrength` go to `WorldViewCB::surfaceLayers` (appended, 16 B). T7.7's weather state
  writes these three floats; nothing else is needed.
- Decision: no layer texture assets (no downloads, no new textures); the layer colours are
  constants in the shader. Terrain (flag bit0) gets the weather layers too, on top of its painted
  splat snow.

### Authoring + CLI
| Where | Field | Meaning |
|---|---|---|
| `MaterialAsset::layerWeight` ("Weather Layers", 0..1, default 1) | GPU `Material.layerWeight` (old `materialPad0`, bytes 156..159) | scales all four layers for that material; 0 = never (and no ALU) |
| `RenderSettings::surfaceLayers` ("Surface Layers" checkbox) | `--no-layers` (editor + game) | off = `surfaceLayers = 0` = previous image and cost |
| Snow / Dust / Moss Amount, Detail Strength sliders | `--snow x`, `--dust x`, `--moss x` (editor) | the weather hooks; default 0 / 0 / 0, detail 1 |

### Passes + cost
No new pass; the work is ALU inside `Material Resolve` (vis-buffer) / forward shading. Numbers
below (RTX 4070 Laptop, `perf.ps1`, 3 rounds).

| A vs B (`--phase3-demo`) | View | A span (3 rounds) | B span `--no-layers` | Delta |
|---|---|---|---|---|
| `--snow 0.8 --moss 0.5` | 798x491 | 2.082 / 2.088 / 2.007 | 1.985 / 2.002 / 1.995 | +0.06 ms |
| default (detail only) | 798x491 | 2.054 / 2.063 / 2.058 | 1.989 / 1.953 / 1.942 | +0.10 ms |
| default (detail only) | 2560x1440 @ 0.67 | 5.309 / 5.222 / 5.163 | 5.459 / 5.311 / 5.035 | -0.04 ms (noise ±0.15) |

Single `--frames 300` pass list: `Material Resolve` 0.50 ms (layers + snow/moss) vs 0.53 ms
(`--no-layers`) at 798x491 — inside run-to-run noise. Honest reading: ~0.06-0.10 ms at the small
viewport, not separable from noise at the target resolution. Detail costs 8 value-noise
evaluations (4 taps x 2 octaves) only within 24 m; the weather masks add 2 more when any amount > 0.

### Code map
| File | What |
|---|---|
| `Shaders/World/Shading.hlsli` | `LayerHash`, `LayerNoise`, `ApplySurfaceLayers`, call in `ShadeSurfaceEx` |
| `Shaders/World/WorldShared.hlsli`, `Engine/Source/Render/WorldViewConstants.h` | `surfaceLayers` float4 (CB now 2192 B), `Material.layerWeight` |
| `Engine/Source/Content/AssetDatabase.cpp/.h` | `layerWeight` field, reflection, GPU packing |
| `Engine/Include/Acheron/Render/WorldRenderer.h`, `WorldRenderer.cpp` | settings + CB fill |
| `Editor/EditorPanels.cpp`, `EditorApp.*`, `main.cpp`, `Runtime/GameMain.cpp` | checkbox, sliders, CLI |

### Verification
- `--phase3-demo --moss 0.8`: moss on the top faces of the stacked crates, nothing on the sides.
- `--phase3-demo --snow 0.8 --moss 0.5`: snow on terrain, trees, grass and the tops of objects;
  rock pillar sides stay bare.
- `--pom-lab` vs `--pom-lab --no-layers`: the cobble field gets non-repeating mottling and the
  cube gets fine grain; the base-texture repetition is less visible.
- `run_validate`: VALIDATE_OK, 0 debug-layer / GBV errors. Image compares WARN on phase3_default (40.4 dB), phase3_horizon (34.3 dB), objects10k_csm (42.6 dB), forward (41.2 dB): pre-existing: with `--no-layers` the same compares still flag (phase3_default 41.3 dB, phase3_horizon 34.9 dB), so the goldens are stale; the default-on detail layer moves them a further ~0.6-0.9 dB.

### Known limitations
- AO and vertex colour are not mask inputs yet: the resolve has no per-pixel AO at material
  time (GTAO runs later) and the mesh format has no vertex colour stream. Both are one-line mask
  multiplies once the data exists.
- Layer colours are constants (no per-layer textures); the snow has no sparkle / SSS.
- No accumulation over time (the amounts are instant): T7.7 should ramp them.
- Grass/foliage cards take snow over their whole blade (their normals point up).

### Continuation notes
1. T7.7: drive `snowAmount` from temperature × precipitation, `dustAmount` from dryness, and
   `porosity` for wetness; ramp over minutes.
2. Optional per-layer texture sets (albedo/normal arrays) in the material once such assets exist.
3. Feed a coarse AO term (bent-normal cone from T9.3, or baked) into the moss mask.
