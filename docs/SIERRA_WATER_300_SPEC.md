# Sierra Water Port Specification for DriveSim 3.0.0 (Issue #11)

## 1. Executive Summary & Feasibility Verdict

Porting the **Sierra Water** engine (`https://git.patch.gg/rehan/sierra-water.git`, cached at
`/dev/shm/antigravity-ramdisk-1000/cache/sierra-water/src/`) into **DriveSim 3.0.0 C++** is
**fully feasible and lands cleanly with zero breaking changes** to existing `.fsb` tiles,
`landmarks.json`, `kassel_qa_snapshot`, terrain/season/weather shaders, or C++ unit tests.

### Key Architectural Facts
1. **Shader Compatibility (WebGL2 + OpenGL ES 3.2)**:
   - DriveSim targets GLSL ES 3.00 (`#version 300 es`) identically for native Linux GLES 3.2,
     Windows/macOS ANGLE, Android, and Emscripten WebGL2.
   - Sierra Water's shading equations (`dFdx`/`dFdy`, `textureLod`, `texelFetch`,
     `sampler2D`, `layout(location=...)`, half-float/float render targets) compile natively on
     both WebGL2 and GLES 3.2.
2. **Existing Water Pipeline in DriveSim 3.0.0**:
   - `WaterLook` (`src/render/water.h`, `src/render/water.cpp`) patches `"terrain"` and
     `"far"` materials via pre-baked shaders in `src/render/glsl_gen.cpp`:
     - `fs-terrain|fs-season-terrain|fs-water-terrain` (`glsl_gen.cpp` lines 1896-2259)
     - `fs-far|fs-season-far|fs-water-far` (`glsl_gen.cpp` lines 2260-2516)
   - Current water shader is minimal: `fsWtrMask` cover color test, depth from coarse mip 3
     (`textureLod(map, vMapUv, 3.0)`), 2-octave value noise, Schlick Fresnel, analytical sky
     gradient, and two-power sun glint. Water surface drop is `WATER_DROP = 0.15 m` in the
     vertex shader.
   - `OffroadRender` (`src/render/offroad.cpp`) implements separate ad-hoc river/bog water
     (`makeRiverWaterMaterial`, lines 1546-1640) and 2D wading wake shaders
     (`makeWaterWakeMaterial`, lines 862-950).
   - `Wading` (`src/game/wading.h`, `src/game/wading.cpp`) computes river depth from
     `COVER_WATER` (`CoverSource`), washes dirt, wets brakes, stalls engines, and emits
     splash/wake particles through `WaterSpray` (600-slot GPU `Points` pool in
     `src/render/water.cpp`).
3. **Engine Capabilities Assessment**:
   - `Texture` (`src/engine/engine.h`) supports `dataTexture()`, `PixelFormat` (`RGBA`, `RGB`,
     `Red`, `Depth`), `PixelType` (`UnsignedByte`, `HalfFloat`, `Float`), wrapping, mipmaps,
     anisotropy, and CPU byte storage. For float/half-float DataTexture uploads and RG/RGBA/
     HalfFloat targets, `uploadTexture()` and `setupTarget()` in `src/engine/renderer.cpp`
     need backwards-compatible format/type dispatch.
   - `RenderTarget` (`src/engine/engine.h`) currently always allocates `GL_RGBA8` with an
     optional depth renderbuffer (`setupTarget` in `src/engine/renderer.cpp` lines 901-958).
     Adding optional `PixelType type`, `PixelFormat format`, `bool useDepthTexture`, and
     post-render mipmap generation (with defaults preserving exact existing behavior) unlocks
     planar reflection (with depth texture and oblique near-plane projection via Lengyel's
     construction) and optional half-float foam/wake history pass.
   - `WaterLook::attachSky()` shares live `UniformPtr` handles (`uSunDir`, `uZenith`,
     `uHorizon`, `uSunColor`) directly with `Sky::dome`, so time-of-day/weather updates flow
     to water automatically with zero extra copying.

---

## 2. Sierra Water Physical & Optical Reference (Ported Constants & Equations)

All constants and equations below are extracted directly from
`/dev/shm/antigravity-ramdisk-1000/cache/sierra-water/src/`.

### 2.1 Spectral Water Optics (`lake-optics.js`, `optics.js`, `sun.js`)
- Linear-RGB absorption coefficients over 1-6 m paths:
  - `absorption = [0.298, 0.058, 0.044]` m^-1
  - `beamLoss = 0.22` (collimated beam attenuation)
  - `diffuseLoss = 0.03` (diffuse path constant)
  - `returnFit = [0.47459, 5.8254, 2.6168, 29.6214]`
- Refracted solar ray (`refractedSun`):
  - `n = 1.333`, `t = sqrt(1 - (1 - L.y^2) / n^2)`
  - `refractedSun = (L.x / n, t, L.z / n, L.y / t)` where `w = cos_air / cos_water` preserves
    horizontal flux area.
- Direct solar flux across air-water interface (`airWaterSun`):
  - `v = clamp(sunY, 0, 1)`, `n = 1.333`, `t = sqrt(1 - (1 - v^2) / n^2)`
  - `s = (v - n*t) / (v + n*t)`, `p = (t - n*v) / (t + n*v)`
  - `F = 0.5 * (s^2 + p^2)`
  - `morning = (1 - smooth(0.27, 0.45, v)) * (1 - 0.82*warm) * (1 - storm) * clamp(haze, 0, 1)`
  - Returns `(1/t, F, morning, 1 - storm)`.
  - Uniform diffuse sky integral: transmission `T = 0.93359`, mean path factor `1.193`.
- Lake optical depth (`lakeOpticalDepth`):
  - `tau = absorption * (path + incoming) + beamLoss * path + diffuseLoss * drop`
- Diffuse bed return through water-air interface (`bedReturnGLSL`):
  - `tau = (-height * turbidity) * (absorption + diffuseLoss)`
  - `poly = 1 + tau * (a + tau * (b + c * tau))`
  - `color *= poly / (poly - r * lakeWeight * min(color, vec3(0.81)))`
- Exact film Fresnel (`filmFresnel`):
  - `v = saturate(dot(V, N))`, `t = sqrt(0.43722 + 0.56278 * v^2)` (note `1 - 1/1.333^2 = 0.437216`)
  - `rs = (v - 1.333*t) / (v + 1.333*t)`, `rp = (t - 1.333*v) / (t + 1.333*v)`
  - `f = 0.5 * (rs^2 + rp^2) * (0.43 + 0.57 * smoothstep(0.0, 0.13, path))`
- Scattering body colour (`scatter` in `optics.js`):
  - River extinction: `vec3(0.91, 0.65, 0.747) + vec3(0.68, 1.28, 1.62)*sediment`
  - Deep lake extinction: `vec3(0.723, 0.377, 0.344) + vec3(0.68, 1.28, 1.62)*sediment`
  - Clear lake transmission replaces channel extinction with `lakeOpticalDepth()` when
    `settled > 0`.
- Direct sun GGX + low-sun solar arc (`directSun` in `optics.js`):
  - Solar angular radius `s = 0.00465` rad; `fresnel = 0.0204 + 0.9796*(1-HV)^5`
  - Area-preserving anisotropic GGX with `ratio = 1 + 0.208*lake*min(1,windForce)*(1-rough)`,
    `a = 0.009 + 0.014*rough + 0.028*smoothstep(8, 50, depth)`
  - `D = aa / (pi * dn * dn)`, `reflection = min(25, D * fresnel * mix(0.238, 0.183, lake) / max(0.19, nv))`
  - Low-sun horizon arc & haze via 4-component log2 angular falloff (`spread = 1 - smooth(0.226, 0.415, sunDir.y)`).
  - Warm golden-hour tint: `warmth = mix(vec3(1.0, 0.956, 0.908), vec3(1.0, 0.489, 0.173), warm)`.

### 2.2 Underwater Caustics (`caustics.js`)
- Ray focus projection: `focusProjection(n, r) = n + r * dot(n, r)`
- `invCos = 0.7502 / sqrt(0.43720 + 0.56280 * L.y^2)`, `r = L.xz * invCos`
- Slack-water entry `still = p + r * h`; steepened by depth `h`, slope field, and wind force
  (`strength = 0.412 * force`, `travel = strength * min(h, 1.63) * (1 - L.y * invCos)`).
- Regularized focal determinant:
  - `scatter = 0.176 + 0.052 * lod`, `variance = scatter^2`
  - `fold = variance / (variance * (stretch + variance + 0.42) + J^2) - variance / (variance * 2.42 + variance + 1)`
  - `diffuse = trace / sqrt(1 + trace^2)`
  - `local = 1 + 0.515 * diffuse + 2.22 * fold`
  - `flux = 1 + clamp(dot(N, L.xz) / max(0.25, L.y), -0.4, 0.47)`
  - Visibility gated by depth `smoothstep(0.023, 0.309, h) * (1 - smoothstep(1.92, 4.78, h))` and slope/facing.

### 2.3 Wave Spectrum, Swell & Swash (`spectrum.js`, `lake-swell.js`, `swash.js`)
- Two finite-fetch wave bands:
  - Band 0: `length = 26.4 m`, `peak = 4.6 m`, `heading = 0.48 rad`, `spread = 3.9`, `rms = 0.081`
  - Band 1: `length = 5.82 m`, `peak = 0.96 m`, `heading = 0.26 rad`, `spread = 2.25`, `rms = 0.051`
- Dispersion relation: `omega(k) = sqrt(9.81*k + 0.000074*k^3)`, spectral cutoff `0.45`.
- Directional wind spread `windSpread(ca, k, band)`: Grainger et al. (2023) wrapped twin-lobe
  (`angle = min(pi/4, 2*exp(-2.12*peakRate/omega(k)))`, `width = 0.43 - (0.145/3)*(4*inv^2 - inv^8)` +
  branch mass normalization).
- Lake swell: 4 incommensurate gravity modes
  - `[kx, kz, amp, phaseF, phaseR]`:
    - `[0.96, -0.36, 0.01904, 0.35, 3.4]`
    - `[1.15, -0.09, 0.01680, 2.48, 1.3]`
    - `[0.81, 0.31, 0.02240, 3.11, 4.7]`
    - `[1.27, 0.55, 0.01344, 5.80, 0.9]`
  - Blend forward/backward phase weights `w = ((1-back), back) / hypot(1-back, back)`.
- Shore attenuation & swash (`swash.js`):
  - River reach: `river = 1 - smooth(0.87, 1.02, |dx| / half)`
  - Lake swash: `swash = (0.63 + 0.37*smooth(0, 1.38, d)) * smooth(-0.97, -0.1, d)` where `d = half - |dx|`.

### 2.4 Procedural Foam, Swash & Surface Atlas (`water.js`, `foam.js`, `swash.js`, `breaking.js`)
- 256x256 RGBA8 periodic `surfaceAtlas()`:
  - Deterministic LCG PRNG seeded `0x719cada`: `seed = (1664525 * seed + 1013904223) mod 2^32`
  - 5 value-noise octaves (4, 8, 16, 32, 64 cells) with domain warp
    `x = u + 0.066*tile(8) + 0.012*tile(16)`, `y = v + 0.065*tile(8) + 0.012*tile(16)`
  - Height = `0.43*b + 0.33*c + 0.17*d + 0.07*e` (cells 8, 16, 32, 64)
  - Channel R,G = centered slopes `0.5 - dx*3.6`, `0.5 - dz*3.6`
  - Channel B = intensity `a*0.41 + b*0.29 + c*0.19 + d*0.18 + e*0.13 - 0.1`
  - Channel A = Worley cellular edge distance `edge(x,y)*1.64` (16x16 jittered cells, F2-F1)
- Persistent foam history (`foam.js`): 2-layer half-float ping-pong advection/evolution
  (filth/foam R, entrained air G, relief height B, rate A) at 60 Hz with bilinear variance
  restoration `filmRestore = 0.44`, `airRestore = 0.53 * filmRestore`, Curie/filament packing,
  and two residence times.
- Crest spilling (`breaking.js`): `spilling(downslope, rate, gust) = smoothstep(-0.074, 0.207, downslope - 0.19*rate + 0.23*(gust - 0.5))`
- Shore contact shading (`contactShade`): `0.39*(1 - smooth(0.01, 0.14, basePath)) + 0.28*(1 - smooth(0, 0.24, rimDepth))`
  with tint `1 - contactShade * vec3(0.98, 0.88, 0.75)`.

### 2.5 Dynamic Wakes, Bathymetry & Spray Bow (`wake.js`, `wake-bed.js`, `wake-detail.js`, `spray-bow.js`)
- Wake grid: 384x384 (192 low) RGBA16F + RG16F drift map; step `1/60 s`, extent 22.5 m
  (15 m low) / 38.4 m (26.4 m low motor), cell `extent / n`.
- Dispersion & Courant: `cInf`, `k = 9.81 / cInf^2`, `dispersion = (k, 1/tanh(k*2.5))`,
  `courant = cInf * step / cell < 1/sqrt(2)`.
- 64x64 bathymetry tile encoding: `clamp(round(64*h) + 32, 0, 255)` (signed depth `-0.50..3.48 m`,
  decode `(255*d - 32)/64`), with conservative 1-cell wet clearance (`>= 34`).
- Wake drive boil: `demand = 0.11 + 11.03 * drive^0.96`, `excess = smoothstep(demand - axial, 0.12, 3.12)`.
- Primary Airy spray bow (`spray-bow.js`): convolution over `mu in (0.73, 0.814)`, RGB peak
  centers `[0.743632, 0.747502, 0.752923]`, widths `[296.87, 290.49, 408.85]`, inverse-sqrt tail
  from `[0.743158, 0.744430, 0.754415]`.

### 2.6 Flow Map, Hydro & Plunge Vortex (`flow-map.js`, `hydro.js`, `vortex-flow.js`, `vortex-shader.js`)
- Flow map: 4-layer `sampler2DArray` (`nx=44, nz=460`):
  - Layer 0: previous & current velocity RGBA
  - Layer 1: surface wave height (base + impact) & turbulence
  - Layer 2: hydraulic load (foam, depth, turbidity, rise)
  - Layer 3: centered wave slope differences
  - Half-float conversion (`halfWriter`) handles GPUs without `OES_texture_float_linear`.
- Hydro conveyance: Manning cell conductance `0.0004 + film^(5/3) * crossBias / (1 + 0.42*gravel + 0.68*wake + 0.95*cover)`,
  Gauss-Seidel streamfunction projection with `psi` monotonic clamping.
- Plunge vortex (`vortex-flow.js`): `EYE_X = 23.25, EYE_Z = 218.25`, `CORE = 4.35`, `SPIN = 27.4`, `DRAW = 8.3`
  - `vortexDraw(r) = (0.67/(1 + r^2/12.25) + 0.33/(1 + (r^2/2.43)^3)) * (1 - ease((r - 11)/9))`
  - `potential(r) = 0.5*r^2 + CORE*log(r)`, `parcelRadius(q)` via 4 Newton steps
  - `velocityAt(x,z,s)`: radial drawdown `DRAW` + tangential spin `SPIN` weighted by `s.strength * (1 - ease((r-11)/9)) / (r^2 + CORE)`.

### 2.7 Snell Window & Meniscus (`snell.js`, `waterline.js`)
- 128-bin azimuth skyline profile (64 vec4) capturing tapered forest crowns and rock ledge roof
  silhouette above the underwater horizon.
- Spherical camera port radius `portRadius = 0.204`, speed cap `portSpeed = 2.14 m/s`,
  `throughPort()` and `glideThroughPort()`.
- Meniscus tent filter (`meniscus()`): 10.28-weight radial/tangent tap kernel (`0.38, 0.23, 0.08`,
  8-circle CoC samples) creating bright rim + dark contact outline at the waterline.

---

## 3. Sierra Water Numerical Invariants (Port Test Matrix)

Every invariant verified in Sierra Water's test suite (`/dev/shm/antigravity-ramdisk-1000/cache/sierra-water/tests/`) maps to a C++ unit test in `tests/sierra_water_test.cpp`:

| Sierra Water Test | Numerical Invariants to Assert in C++ |
|---|---|
| `lake-optics.test.js` | `refractedSun`: unit length, `x*1.333 == sun.x`, `y*flux.x == 1`, `y*w == v`; 2 m absorption transmission `exp(-2*abs) ≈ [0.56, 0.89, 0.92] ± 0.012`; Secchi scale `2*abs[2]+beamLoss+diffuseLoss ≈ 8.7/24.3 ± 0.025`; `bedReturn(tau)` agrees with 16384-sample hemispherical Fresnel integral within `0.0024` and `1/(1-0.81*returned) < 1.63`. |
| `solar-path.test.js` | `airWaterSun`: Snell + unpolarized Fresnel `i=0..500` exact; `cos=0.249 -> F=0.22462 ± 1e-5`; `cos=0.812 -> F=0.02275 ± 1e-5`; uniform diffuse sky integral `T=0.93359 ± 0.0005`, mean path `1.193 ± 0.0005`; morning veil gating. |
| `snell.test.js` | `createSkyline`: 128 bins (1024 B float32), tallest crown `0.8`, seam wrap symmetry, rock roof decay with submersion, small-move reuse. |
| `vortex-flow.test.js` | `vortexClock` derivative == `vortexStrength(t)` across cycle and holds after dry; `parcelRadius(potential(r)) == r`; closed-form parcel velocity matches `velocityAt` within `1e-7`; `vortexDraw(0)=1`, monotonic to 0; `sinkHeight(center) = -depth`, `velocityAt(center)=0`, zero for `r > 20`. |
| `shore.test.js` | `waterColumn` strict monotonicity & mirror symmetry; `shoreGain ∈ [0,1]`, outer edge `0`, `>0.6` at `x=half` for `z>200`; shelf solver `k*tanh(k*h) == k0 ± 1e-10` & energy flux derivative; shoal Jacobian `1 + windX*sx + windZ*sz > 0.39`. |
| `wake-depth.test.js` / `wake-boil.test.js` | Wake dispersion `c2 = (9.81/k)/(60*dx)^2 < 0.5`, `norm*tanh(k*2.5)==1 ± 1e-9`; `speedHead = (speed-current)^2/9.81`; bathymetry depth `(byte-32)/64` accurate to `1/128`; boil `demand = 0.11+11.03*drive^0.96` frame-rate independent across 15..120 Hz; antisymmetric transom sweep `boil.y`. |
| `flow-map.test.js` | 4-layer flow map packing, `wave = baseWave + impact` exactness, `halfWriter` bit-exact IEEE-754 truncation match. |
| `hydro.test.js` | Cross-section discharge conservation `|sum - 60*flow| <= 5e-6`; field bounds and grain fraction sum `== 1`; 15 Hz vs 60 Hz determinism. |

---

## 4. DriveSim 3.0.0 Integration Architecture

### 4.1 Module Layout
Create clean, modular C++20 files under `src/render/`:

- **`src/render/sierra_water.h` / `src/render/sierra_water.cpp`**
  - Pure C++ math, constants, and CPU generators with zero OpenGL dependencies (unit-testable
    anywhere, shared by render and game layers):
    1. `SpectralOptics` namespace/structs: `absorption[3]`, `beamLoss`, `diffuseLoss`,
       `returnFit[4]`, `refractedSun()`, `airWaterSun()`, `bedReturn()`, `lakeOpticalDepth()`,
       `filmFresnel()`, `directSunGGX()`, `causticBedFocus()`.
    2. `WaveSpectrum` / `LakeSwell`: `waveBands[2]`, `dispersion(k)`, `windSpread()`,
       `waveSeeds()`, `WaveProbe` (top-896 buoyancy probe), `lakeSwellHeightAt()`, `shoreGain()`,
       `swashHeight()`.
    3. `HydroVortex`: `vortexStrength`, `vortexClock`, `vortexState`, `vortexDraw`,
       `sinkHeight`, `potential`, `parcelRadius`, `velocityAt`, Manning conductance helper,
       `halfWriter()` FP32->FP16.
    4. `WakeMath`: `WakeConfig` (extent, cell, dispersion, Courant validation),
       `wakeBoilExcess()`, `wakeBathymetryEncode/Decode()`, `wakeKelvinWidth()`, `primaryBow()`.
    5. `SurfaceAtlas`: deterministic 256x256 RGBA8 procedural foam/ripple/cellular-edge atlas
       generator (`generateSurfaceAtlas()` -> `std::vector<uint8_t>` of `256*256*4`), plus
       optional high-res cellular foam tile (`generateFrothTile()`).

- **`src/render/sierra_water_shaders.h` / `src/render/sierra_water_shaders.cpp`**
  - Modular GLSL ES 3.00 (`#version 300 es` compatible) shader code fragments:
    - `kSierraOpticsGLSL` (absorption, `filmFresnel`, `scatter`, GGX `directSun`, solar arc)
    - `kSierraCausticsGLSL` (`focusProjection`, `bedFocus` dual-layer caustics on bed)
    - `kSierraWavesGLSL` (dual-band spectrum + lake swell + surface atlas normals)
    - `kSierraFoamSwashGLSL` (cellular froth, `spilling`, shore swash band, contact shade)
    - `kSierraWakeGLSL` (Kelvin V-wake, bow pressure, stern boil + foam blend)
    - Fallback shader builder `buildSierraTerrainWaterPatch(...)` /
      `buildSierraFarWaterPatch(...)` usable with `ShaderPatch` or `glsl_gen.cpp`.

- **`src/render/sierra_water_targets.h` / `src/render/sierra_water_targets.cpp`**
  - Wraps procedural GPU `DataTexture` creation and optional GPU pass helpers:
    - Cached singleton/per-`WaterLook` `TexturePtr` for `surfaceAtlas` (256x256 RGBA8,
      `Repeat`, `LinearMipmapLinear`, `Linear`, `anisotropy = 2`).
    - Optional cellular froth texture (256x256 RGBA8).
    - Optional half-float flow/wake/foam ping-pong target factory (guarded by
      `EXT_color_buffer_float` / `EXT_color_buffer_half_float`, graceful fallback to
      procedural analytic wake/foam on low/medium or unsupported GPUs).

### 4.2 Integration Into Existing DriveSim Modules

1. **`WaterLook` (`src/render/water.h`, `src/render/water.cpp`)**:
   - Extend `WaterLook::Uniforms` (keeping all existing 5 uniforms intact):
     - `uFsWtrSurfMap` (`TexturePtr` -> 256x256 surface atlas)
     - `uFsWtrFoamMap` (`TexturePtr` -> cellular froth atlas)
     - `uFsWtrReflMap` (`TexturePtr` -> optional planar reflection texture)
     - `uFsWtrReflMatrix` (`Matrix4` -> planar mirror projection matrix)
     - `uFsWtrReflParams` (`Vector4` -> hasReflection, reflectionWidth, reflectionHeight, waterElev)
     - `uFsWtrWakePose` (`Vector4` -> vehicle x, z, sin(yaw), cos(yaw))
     - `uFsWtrWakeDrive` (`Vector4` -> speed, depth, throttle/intensity, foamPhase)
     - `uFsWtrWind` (`Vector2` -> wind force & direction/angle)
     - `uFsWtrCameraPos` (`Vector3` -> world camera position, updated each frame)
   - Upgrade `WaterLook::apply()` to support the Sierra Water terrain/far shader patches
     (preferring updated `glsl_gen.cpp` entries, with runtime `ShaderPatch` support so both
     paths share exact constants). Preserve `enabled(false)` restoration behavior.
   - Add `WaterLook::setWakeState(...)` and `WaterLook::setReflection(...)` helpers called from
     `Game` / `Outdoors` / `Wading`.
   - Add `WaterLook::tier` / `sierraEnabled` flag driven by graphics preset:
     - `low` / `medium`: legacy or lightweight shader (zero extra passes)
     - `high`: full Sierra Water shader (atlas, spectral optics, GGX glint, caustics, cellular
       swash foam, analytic wake)
     - `ultra` / `nomercy`: full Sierra Water + planar reflection pass (`0.5x` target with
       oblique projection clip) + half-float persistent wake/foam pass if supported.

2. **`src/render/glsl_gen.cpp` (lines 1896-2516) & `WaterLook`**:
   - Upgrade `fs-terrain|fs-season-terrain|fs-water-terrain` and
     `fs-far|fs-season-far|fs-water-far` to include:
     - **Depth mapping from cover map + multi-scale mip**: improve `fsWtrDeep` using
       `textureLod(map, vMapUv, 1.5)` and `textureLod(map, vMapUv, 4.0)` to estimate distance
       to shore (shallow vs deep channel), feeding Beer-Lambert optical absorption
       (`absorption = [0.298, 0.058, 0.044]`, `beamLoss = 0.22`, `diffuseLoss = 0.03`) so
       shallow Fulda banks show translucent warm gravel/amber bed transitioning smoothly to
       deep blue-green channel water.
     - **Dual-band wind wave spectrum + 256x256 surface atlas**: replace tiny 2-octave value
       noise with 5-octave domain-warped atlas sampling (world-space tiled by `26.4 m` and
       `5.82 m` bands, plus 4-mode lake swell) to produce natural anisotropic wave normals
       and distance-filtered slope falloff.
     - **Physical optics**: exact `filmFresnel()` (not Schlick), GGX anisotropic sun glint
       + low-sun solar arc & horizon haze + warm dusk tint (`directSunGGX`), analytical sky
       gradient + optional planar reflection sampling (`uFsWtrReflMap` with mirrored UV
       projected via `uFsWtrReflMatrix`, fallback to sky gradient when `hasReflection < 0.5`).
     - **Underwater caustics**: receiver-space `bedFocus` dual-layer caustic modulation on
       submerged/shallow `COVER_WATER` bed (`smoothstep(0.023, 0.309, depth)` gate, bright
       moving filaments), visible through clear shallow water.
     - **Shoreline swash & lacy cellular foam**: near `COVER_WATER` edges, add animated
       rhythmic shore swash band (`shoreGain`), Worley cellular froth lace (`surfaceAtlas.a`),
       and waterline contact darkening (`contactShade`).
     - **Live vehicle wading wake**: when vehicle wades (`uFsWtrWakeDrive.y > 0`, depth > 0),
       project Kelvin V-wake bow arms + stern foam trail + caustic-like concentric wheel
       ripples + aerated whitewater foam around/behind the vehicle onto the water surface.
   - Update `fs-far` with filtered far-distance wave normals, distance fog blending, and
     consistent GGX sun glint / dusk warmth so horizon water blends seamlessly with tile water
     (no seam at view-radius boundary).

3. **Planar Reflection Pass (`src/engine/engine.h`, `src/engine/renderer.cpp`, `src/game/game_frame.cpp` / `app.cpp`)**:
   - Add optional fields to `RenderTarget` (default-initialized for 100% backward compatibility):
     - `PixelType colorType = PixelType::UnsignedByte;`
     - `PixelFormat colorFormat = PixelFormat::RGBA;`
     - `bool useDepthTexture = false;` (allocates `GL_DEPTH_COMPONENT24` texture attachment
       sampleable from shader)
     - `bool generateMipmapsAfterRender = false;`
   - Extend `Renderer::Impl::setupTarget()` (`renderer.cpp` lines 901-958):
     - Support `GL_RGBA8` (default), `GL_RGBA16F`, `GL_RG8`, `GL_RG16F` internal formats based
       on `colorType`/`colorFormat`, with `glGetError()` fallback to `GL_RGBA8` if extension
       unsupported.
     - Support attaching depth texture when `useDepthTexture` is true.
     - After main draw when active target has `generateMipmapsAfterRender`, call
       `glBindTexture` + `glGenerateMipmap(GL_TEXTURE_2D)` (only if no depth texture attachment
       conflict or via safe copy/blit; simplest: generate mipmaps in `setRenderTarget` transition
       away from the target).
   - Add planar reflection helper in `WaterLook` / `Game`:
     - Before main scene render in `App::render` / `Game::frame`, if Sierra Water planar
       reflection is active (`tier >= High`, `outdoors->water.enabled()`), and only when
       rendering to screen (`!app.renderer.getRenderTarget()`):
       - Determine local water plane elevation `waterY` from tiles/cover (default to terrain
         `COVER_WATER` average elevation minus `WATER_DROP`, or camera-nearest water surface
         height from `Tiles::heightAt` on a `COVER_WATER` sample).
       - Build mirrored camera at `y = 2*waterY - cam.y`, negated pitch/up, and apply oblique
         near-plane projection (Lengyel construction, margin `0.12 m`) as in `stage.js`'s
         `reflectedCamera()`.
       - Hide `wading->group` (and HUD/mirrors) during reflection pass, render scene into
         reflection `RenderTarget` (e.g. `640x400` or half back-buffer), store matrix in
         `WaterLook::uniforms.uFsWtrReflMatrix`, bind `uFsWtrReflMap`.
     - Guard with frame skip/caching when camera hasn't moved (re-render only when camera
       translation/rotation changes beyond threshold or time-of-day changes).

4. **`OffroadRender` (`src/render/offroad.cpp`, `src/render/offroad.h`)**:
   - Upgrade `makeRiverWaterMaterial()` (line 1546) with Sierra Water shaders:
     - Beer-Lambert spectral absorption + Fresnel + dual-band atlas wave normals + GGX sun
       glint + dual-layer `bedFocus` caustics modulated by vertex `aDepth` + cellular shoreline
       swash foam (`edgeBand`) + underwater bed refraction tint.
   - Upgrade `makeWaterWakeMaterial()` (line 862) and `OffroadRenderer::updateWakes()` (line ~3630)
     with Sierra Water Kelvin V-wake envelope, spilling crest foam, cellular froth lacing, and
     concentric tire ripple rings using the shared `SurfaceAtlas` texture.

5. **`Wading` & `WaterSpray` Live Coupling (`src/game/wading.h/cpp`, `src/render/water.cpp`)**:
   - In `Wading::step()`, record vehicle world pose (`x, z, yaw`), `speed`, and `deepest`
     depth onto `WaterLook` (via a callback/hook set in `Game::boot`), enabling shader-space
     Kelvin V-wake/ripples/foam in `WaterLook::uniforms`.
   - Upgrade `WaterSpray` (`src/render/water.cpp`):
     - Increase physical fidelity of wheel splash & wake foam particles:
       - Bow-wave rooster-tail emission at higher speeds (`sprayRate`, upward/outward arc).
       - Cellular-foam ring particles with longer buoyant drift (`foam == true`).
       - Soft lighting/time-of-day color tint consistent with `Sky` (`uFsWtrSunColor` /
         `uFsWtrZenith`) and weather darkness.
     - Keep `capacity = 600` (or scale up to `1200` on high/ultra) and existing `water_test`
       behavior intact.

6. **Graphics Presets & Settings (`src/game/settings.h`, `src/ui/hud_settings.cpp`)**:
   - Current presets: `ultra.water = true`, `nomercy.water = true`, `high/medium/low.water = false`.
   - To make Sierra Water visible in `high` quality QA (`--quality high`) while keeping
     `medium`/`low` lightweight:
     - Enable `high.water = true` (Sierra Water analytic/atlas shader, no planar reflection
       pass) and keep `ultra.water = true` (Sierra Water + planar reflection).
     - Verify `tests/game_nomercy_test.cpp` and `tests/game_settings_test.cpp`: tests check
       `low/medium/high/ultra` `weatherFx == false`, `nomercy.weatherFx == true`, and `water`
       flag round-trips. Enabling `high.water = true` is compatible with those assertions
       (verify before committing).
     - Existing settings UI "Real water" toggle (`graphics.water`) remains unchanged and
       controls Sierra Water.

### 4.3 Quality Preset Behavior

| Preset | Water Shader | Planar Reflection | Foam/Caustics | Extra GPU Cost |
|---|---|---|---|---|
| `primitive` / `verylow` / `low` | Off (flat cover blue) | No | No | 0% |
| `medium` | Off (flat cover blue) | No | No | 0% |
| `high` | Sierra Water (atlas, spectral optics, GGX glint, caustics, swash foam, wading wake) | No (sky gradient + subtle forest/horizon rim) | Analytic dual-layer caustics + atlas cellular foam | +~0.4 ms per tile fragment pass |
| `ultra` / `nomercy` | Sierra Water Full | Yes (`0.5x` planar reflection + oblique clip, cached on stationary camera) | Dual-layer caustics + atlas foam + optional half-float wake | +1 reflection pass (downsampled) |

### 4.4 Compatibility Checklist
- **`.fsb` tiles & `landmarks.json`**: Unchanged. All water behavior derives from existing
  `COVER_WATER` texels in the `.fsb` `map` cover texture and world `vFsWtrW.xz`.
- **`kassel_qa_snapshot`**: Unchanged CLI/JSON interface. Automatically exercises Sierra Water
  under `--quality high` / `ultra`.
- **WebGL2 + OpenGL ES 3.2**: All shaders written in GLSL ES 3.00-compatible syntax; float
  color attachments guarded by extension query with automatic `GL_RGBA8` fallback.
- **Unit tests**: All existing tests (`water_test`, `game_settings_test`, `game_nomercy_test`,
  `tiles_test`, `render_*`, `sky_test`, `offroad_voxel_v2_test`, etc.) remain green.

---

## 5. Implementation Work Packages (WP1–WP4)

### WP1: Pure C++ Sierra Optics, Waves, Wake, Hydro & Vortex Math + Unit Tests
- **Files**:
  - New: `src/render/sierra_water.h`, `src/render/sierra_water.cpp`
  - New: `tests/sierra_water_test.cpp` (`// LINK: render engine core world`)
- **Deliverables**:
  1. Port `lake-optics.js`, `sun.js`, `optics.js`, `caustics.js`, `spectrum.js`, `lake-swell.js`,
     `swash.js`, `vortex-flow.js`, `breaking.js`, `spray-bow.js`, `wake.js` math,
     `wake-bed.js` encoding, `flow-map.js` half-float writer, `surfaceAtlas()` deterministic
     256x256 RGBA8 generator into `sierra_water.{h,cpp}`.
  2. Port numerical invariants from `lake-optics.test.js`, `solar-path.test.js`,
     `snell.test.js`, `vortex-flow.test.js`, `shore.test.js`, `wake-depth.test.js`,
     `wake-boil.test.js`, `flow-map.test.js`, `hydro.test.js` into `tests/sierra_water_test.cpp`.
  3. Build and run `sierra_water_test` (and `water_test`) via `cmake --build build -j16`.

### WP2: GPU Sierra Water Shader Engine + Procedural Foam/Caustics/Atlas Textures + `WaterLook` / `glsl_gen` + `OffroadRender`
- **Files**:
  - New: `src/render/sierra_water_shaders.h`, `src/render/sierra_water_shaders.cpp`
  - New: `src/render/sierra_water_targets.h`, `src/render/sierra_water_targets.cpp`
  - Modified: `src/render/glsl_gen.cpp` (`fs-water-terrain` lines 1896-2259, `fs-water-far`
    lines 2260-2516)
  - Modified: `src/render/water.h`, `src/render/water.cpp` (`WaterLook` uniforms + atlas/
    foam textures + quality tier)
  - Modified: `src/render/offroad.cpp` (`makeRiverWaterMaterial` line 1546,
    `makeWaterWakeMaterial` line 862)
- **Deliverables**:
  1. Implement GLSL ES 3.00 Sierra Water shader library (Beer-Lambert spectral optics,
     `filmFresnel`, anisotropic GGX sun glint + low-sun solar arc + dusk warmth, dual-band
     atlas wave normals, receiver-space dual-layer caustics, lacy cellular shore swash foam,
     contact darkening, live wading Kelvin V-wake + wheel ripples + stern foam).
  2. Generate and upload the 256x256 `DataTexture` surface atlas (`surfaceAtlas`) and cellular
     froth tile; bind via `WaterLook::uniforms`.
  3. Upgrade `WaterLook::patch()` shader selection and `glsl_gen.cpp` `fs-water-terrain` /
     `fs-water-far` so toggling "Real water" switches seamlessly with zero warnings.
  4. Upgrade `OffroadRender` river water & wading wake materials to use the shared Sierra Water
     math and atlas texture.

### WP3: Planar Reflection Pass + Live Vehicle Wading/Wake Coupling + `WaterSpray` Bow/Stern Foam Upgrade
- **Files**:
  - Modified: `src/engine/engine.h`, `src/engine/renderer.cpp` (`RenderTarget` optional
    depth texture + half-float color attachment + post-render mipmap; backwards-compatible)
  - Modified: `src/render/sierra_water_targets.h/.cpp` (planar reflection helper:
    `reflectWaterCamera()`, `renderPlanarReflection()`)
  - Modified: `src/game/outdoors.h/.cpp`, `src/game/game.h`, `src/game/game_frame.cpp` /
    `src/game/app.cpp` (wire planar reflection pass when `ultra`/`nomercy` + water enabled;
    hook `Wading` state into `WaterLook`)
  - Modified: `src/game/wading.h/.cpp`, `src/render/water.cpp` (`WaterSpray` bow/splash/wake
    upgrade)
  - Modified: `src/game/settings.h` (`GRAPHICS_PRESETS.high.water = true`)
- **Deliverables**:
  1. Implement lengyel oblique planar reflection pass (downsampled target, mirrored camera,
     reflection projection matrix, cached when stationary) for `high`/`ultra` tiers.
  2. Couple live `Wading` vehicle x/z/yaw/speed/depth into `WaterLook` uniforms so driving
     through ponds/rivers leaves Kelvin V-wake, bow spray, concentric wheel ripples, and
     trailing cellular foam.
  3. Upgrade `WaterSpray` particle emission physics and dusk/weather tinting.
  4. Verify `medium`/`low`/`high`/`ultra` preset logic and unit tests.

### WP4: Build, Full `ctest`, and BEFORE-vs-AFTER Fulda River Visual QA
- **Files / Outputs**:
  - Build: `cmake --build /home/user/Projects/drivesim/driving-simulator.cpp/build -j16`
  - Tests: `ctest --test-dir /home/user/Projects/drivesim/driving-simulator.cpp/build --output-on-failure`
  - QA renders: `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/after_*.jpg`
- **Deliverables**:
  1. Full native build of libraries, `kassel_qa_snapshot`, and all tests.
  2. Full `ctest` green (including new `sierra_water_test` and all existing `water_test`,
     `render_*`, `tiles_test`, `game_settings_test`, `game_nomercy_test`,
     `offroad_voxel_v2_test`, `sky_test`).
  3. Render AFTER shots on the exact same Kassel Fulda River cameras (`before_cameras.json`):
     - `after_01_shore_noon.jpg` `(7054, -6585)`, heading 82 deg, hour 11.5
     - `after_02_bridge_noon.jpg` `(7176, -6655)`, heading 280 deg, hour 11.5
     - `after_03_dusk_glint.jpg` `(7166, -6648)`, heading 302 deg, hour 18.5
  4. Visual BEFORE/AFTER verification via `read_file` confirming:
     - Shallow-to-deep Beer-Lambert spectral absorption gradient
     - Crisp Fresnel reflection + sky/planar scene reflection + physical sun glint/dusk arc
     - Dual-layer animated underwater caustics on shallow bed
     - Lacy cellular swash shore foam & contact darkening
     - Zero regressions on non-water terrain/sky/landmarks.

---

## 6. Baseline BEFORE Screenshots (Kassel Fulda River)

Verified `COVER_WATER` tiles:
- `414_386.fsb` (`x=[7000,7500], z=[-7000,-6500]`): Fulda main channel width ~70-86 m at
  `x ≈ 7077..7183`, side channel/canal knee near `z ≈ -6750`.
- `414_387.fsb` (`x=[7000,7500], z=[-6500,-6000]`): Fulda main channel width ~62-72 m at
  `x ≈ 7001..7147`.

Rendered BEFORE baseline via `render_engine_qa.py --quality ultra --view-radius 1000`:
- `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/before_01_shore_noon.jpg`
- `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/before_02_bridge_noon.jpg`
- `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/before_03_dusk_glint.jpg`
- `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/before_summary.json`
- `/dev/shm/antigravity-ramdisk-1000/cache/sierra_water_qa/before_cameras.json`
