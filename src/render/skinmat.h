// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t): the detailed materials of imported assets – the normal map, the roughness / metalness and the
 * occlusion of a picture (Poly Haven's "nor_gl" and "arm" maps; a glTF model's normal, metallic-roughness and
 * occlusion textures) drawn by the engine's standard material.
 *
 * The engine draws MeshStandardMaterial as Phong (engine.h `phong`): so does this.  A material made here is the plain
 * one (Lambert with its colour picture) until the detailed materials are on; then it is Phong with a patch of its
 * shader (as the original's onBeforeCompile):
 *
 *  - the normal map bends the surface's normal, in the frame of the picture's u and v worked out from the screen's
 *    derivatives (three.js `getTangentFrame` – models and the game's meshes carry no tangents);
 *  - the roughness (the ARM map's green × the material's factor) sets how wide and how bright the highlight is – a
 *    Blinn-Phong lobe of the same width as the standard material's – and the metalness (blue) what colour it has and
 *    how much of the diffuse colour is left; a metal reflects the sky's light in place of the surroundings the game
 *    has no picture of (no environment map: without it a metal was black – issue #10);
 *  - the occlusion (red) darkens the light of the sky.
 *
 * On or off is the player's setting (kept on the device; until they say: on on a desktop, off on a phone – the maps
 * are three more pictures per asset in the picture's memory).  Switching re-makes every material made here in
 * place: what is drawn with them follows at once; while off, the maps are not even decoded.
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <functional>

#include "engine/engine.h"

namespace fs::skinmat {

struct Maps {
  /** the normal map (plain numbers; null: none) */
  TexturePtr normal;
  /** occlusion (red), roughness (green), metalness (blue) in one picture (null: none – the factors alone) */
  TexturePtr arm;
  /** is the picture's red channel its occlusion? (a glTF model says so by naming the picture as its occlusion texture) */
  bool occlusion = false;
  /** a glTF model's pictures (their first row is v = 0): the normal map's green points the other way */
  bool gltf = false;
  double roughness = 1;
  double metallic = 0;
  /** allow PBR shading even when the material has no colour texture (e.g. painted/chrome vehicle parts) */
  bool allowNoMap = false;
};

inline constexpr const char* DETAIL_KEY = "fahrsim2.editor.detail";

/** Are the detailed materials drawn? */
bool detailed();
/** Has the player said so themselves on this device (false: the device's default is in force)? */
bool detailedChosen();
/** The device's default: on, but on a phone (told once by the game; until then: on). */
void setPhone(bool phone);
/** The player's choice from now on (kept on the device); every material made here follows. */
void setDetailed(bool on);
/** The device's default again. */
void forgetDetailed();

/**
 * A material for an imported asset: `plain` as lambert() would make it; `maps` is asked for its maps when (and only
 * when) the detailed materials are on – null, or one that has neither a normal map nor an ARM map nor factors that
 * would show: the plain material stays.  A material without a colour picture stays plain too (the maps lie on its uv).
 */
MaterialPtr make(const MaterialParams& plain, std::function<Maps()> maps);
/** Is a material drawn in detail just now (tests)? */
bool isDetailed(const Material& m);
/** How many materials made here are alive (tests). */
size_t alive();

}  // namespace fs::skinmat
