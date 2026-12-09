// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 17): the "Poly Haven look" – one switch that draws the ground's stock materials with textures
 * of Poly Haven (polyhaven.com, all CC0) where a fitting one is in the table below, with their normal and ARM maps
 * where the detailed materials are on (render/skinmat.h).
 *
 * **What it covers:** the materials of the tiles' ground mesh – asphalt (new and old), concrete and kerbs, paving and
 * bays, setts, pavements and cycle tracks, gravel, dirt and paths, verges – everywhere in the world, by the mechanism
 * of pictures on surfaces (render/tiles.h `setSurfaces`: the triangles of a material are taken out of the ground's
 * mesh and drawn with the picture; a picture a patch puts on a surface lies over the look's).  **What stays stock:**
 * the terrain (grass, fields, forest floor – one picture per tile of the map's cover), buildings' walls and roofs
 * (drawn by the facades' own shader with their windows), trees and street furniture, vehicles, paint.
 *
 * The textures are **never part of the game or of a map**: they are fetched from Poly Haven's API when the player
 * switches the look on (the size is said before), kept in the device's asset library like any import – so the look
 * works without the network afterwards – and held to the limits for imported files (world/assets.h).  Until a
 * texture is there, and where its download failed, its material is drawn as the game draws it (the stock material).
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/task.h"
#include "patch/assets.h"

namespace fs::ed {

/** One row of the table: a texture of Poly Haven and the materials of the ground it is drawn for. */
struct LookEntry {
  /** its name there (polyhaven.com/a/<slug>), its title and authors (for the credits) */
  const char* slug;
  const char* name;
  const char* authors;
  /** metres one picture covers (its real size) */
  double metres;
  /** the bytes of its colour map, and of its normal and ARM maps together, at 1k (as recorded 2026-12-09: what is said before the download) */
  double colourBytes;
  double mapsBytes;
  /** the ground's materials it is drawn for: a bit per GroundMat (world/tilefmt.h) */
  uint32_t mats;
  /** what it is for, as a text key of the editor ("ed.t26.look.for.asphalt" …) */
  const char* what;
};
const std::vector<LookEntry>& lookTable();

inline constexpr const char* LOOK_KEY = "fahrsim2.look";
/** Is the look switched on (kept on the device)? */
bool lookOn();
void setLookOn(bool on);
/** The asset kept on the device for a row ('' not here yet). */
std::string lookAsset(const LookEntry& e);
/** How many rows have their texture here, and the bytes the missing ones are to download (`maps`: with their normal and ARM maps). */
size_t lookHave();
double lookMissingBytes(bool maps);
/**
 * The textures that are not here yet fetched and kept (1k; with their maps if `maps`), one after the other;
 * `progress(done, total, name)` after each.  Returns how many could not be had (no network, a limit) – their
 * materials stay stock.
 */
Task<size_t> lookFetch(bool phone, bool maps, std::function<void(size_t done, size_t total, const std::string& name)> progress = nullptr);
/** The look's pictures for the tiles: one per row whose texture is here ("everywhere" pictures, the first of the list a renderer is given). Empty: the look is off. */
std::vector<patch::SurfacePicture> lookPictures();
/** The credits: "<name> – <authors> (Poly Haven, CC0)" per row. */
std::vector<std::string> lookCredits();

}  // namespace fs::ed
