// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 17): the "Poly Haven look" – one switch that draws the game's stock materials with textures
 * of Poly Haven (polyhaven.com, all CC0) "where possible, so that the game already looks like a modern one".
 *
 * **The table is a data file**: `web/data/polyhaven-look.json` (fetched when the game starts; the same text is
 * built in for a game that cannot fetch it – tests compare the two).  It names, for each stock material, a texture
 * there: the materials of the ground's mesh (`ground`: asphalt, asphaltOld, concrete, kerb, paving, bay, sett,
 * sidewalk, cycle, gravel, dirt, path, verge, grass), the terrain (`terrain`: grass, soil), the buildings' walls and
 * roofs by the kind the map says (`buildings`: brick, plaster, concrete, roofTiles, roofFlat, roofMetal), and per
 * texture (`textures`) its title, authors, metres a picture covers and bytes (said before the download).  Whoever
 * runs a site changes single entries there; a picture a patch puts on a surface, and what "Quick look" puts on a
 * house, lie over the look.
 *
 * **How it is drawn** (render/tiles.h `TileLook`, render/tiles_patch.cpp): the stock shaders stay – with the season,
 * the wet road, the snow, the tyre marks they draw – and only the surface's colour is the texture's: the ground's
 * materials take the texture's colour (a few its normal map too, where the detailed materials are on) – those the
 * table lists under `detail` (verges, cycle paths …), the terrain's cover colours and the buildings' wall and roof
 * colours take the texture's *detail* only (its brightness over its mean), so fields stay fields, a verge stays
 * green and a yellow house stays yellow.  (2.6 fix) No picture repeats visibly: two shifted copies of it, chosen
 * by a noise over the world and blended where they meet, and farther off a copy three times as large blended in
 * (render/tiles_patch.cpp `fsPhTex`).  **What stays stock:** trees and street furniture
 * (Poly Haven's tree models have 50 000 to 500 000 triangles each – a street of them cannot be drawn), vehicles,
 * people, paint, the far view, buildings drawn "plain" (the graphics setting without facades).
 *
 * The textures are **never part of the game or of a map**: fetched from Poly Haven's API when the player switches
 * the look on (the size is said before), at 1k on a phone and 2k else (or as chosen; a file a limit for imported
 * files would refuse at 2k is fetched at 1k straight away – polyFitRes – and said so in the size before), kept in the device's asset library – so the look works without the network
 * afterwards.  Until a texture is there, and where its download failed, its material is drawn as the game draws it.
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/task.h"
#include "patch/assets.h"

namespace fs::ed {

/** A texture the table names. */
struct LookTexture {
  std::string slug;
  std::string name;
  std::string authors;
  double metres = 2;
  /** the bytes of its colour map and of its normal map by resolution ('1k', '2k'; none said: an estimate) */
  std::map<std::string, double> bytes, normal;
  /** why it was chosen (the table's own words) */
  std::string why;
  /** a regular pattern (bricks, pavers, roof tiles): its repeats are not hidden (shifted copies would cut its joints) */
  bool pattern = false;
};

// --- 2.6.x lane look (look-2): street furniture drawn with Poly Haven's models ---
/**
 * A model of the table for a kind of the game's own small things (`use`: 'lamp', 'bench' – render/props.h propKinds):
 * the nearest of them are drawn with it (render/props.cpp PropRenderer::setLookModels), the others and all of them
 * until it is here as the game draws them.  `metres`: how high it is drawn (0: its own size); `why` as for textures.
 */
struct LookModel {
  std::string use;
  std::string slug;
  std::string name;
  std::string authors;
  double metres = 0;
  /** the bytes of its .gltf with its files, by resolution */
  std::map<std::string, double> bytes;
  std::string why;
};
// --- lane look: end ---

/** The table: what is drawn with what. */
struct LookData {
  std::vector<LookTexture> textures;
  /** ground material ('asphalt' …) → slug; the materials whose normal map is drawn too */
  std::map<std::string, std::string> ground;
  std::vector<std::string> groundNormals;
  /** (2.6.x look-1) the walls' and roofs' kinds ('plaster', 'brick', 'roofTiles' …) whose texture's normal map is drawn too */
  std::vector<std::string> buildingNormals;
  /** (2.6.x look-2) the street furniture's models */
  std::vector<LookModel> models;
  /**
   * (2.6 fix) the ground's materials drawn with the texture's *detail* over the map's own colour (a verge stays green,
   * a cycle path red) – the others take the texture's colour (asphalt, paving)
   */
  std::vector<std::string> detail;
  /** 'grass', 'soil' → slug;  'brick', 'plaster', 'concrete', 'roofTiles', 'roofFlat', 'roofMetal' → slug */
  std::map<std::string, std::string> terrain, buildings;
  const LookTexture* texture(const std::string& slug) const;
  /** does a texture's normal map get drawn (it is one of `groundNormals`' or `buildingNormals`' textures)? */
  bool wantsNormal(const std::string& slug) const;
  /** what a texture is for, as the table's names of it ("asphalt", "kerb", "roofFlat" …) */
  std::vector<std::string> uses(const std::string& slug) const;
};
/** The names of the ground's materials in the table and their GroundMat (world/tilefmt.h). */
const std::vector<std::pair<std::string, int>>& lookGroundNames();
/** The table built into the game (the text of web/data/polyhaven-look.json). */
const char* lookBuiltin();
/** A table read from its text; false: not one (`why`). */
bool lookParse(const std::string& json, LookData& out, std::string* why = nullptr);
/** The table in force: the site's file once `lookLoad` has it, else the built-in one. */
const LookData& lookTable();
/** The site's file fetched (once; a file that is missing or wrong leaves the built-in table). */
Task<void> lookLoad();
/** (tests) another table from now on; '' the built-in one again. */
bool lookUse(const std::string& json);

inline constexpr const char* LOOK_KEY = "fahrsim2.look";
inline constexpr const char* LOOK_RES_KEY = "fahrsim2.look.res";
/** Is the look switched on (kept on the device)?  `lookVersion` goes up with every change of the switch, the table or the resolution. */
bool lookOn();
void setLookOn(bool on);
uint64_t lookVersion();
/** The resolution its textures are fetched at: the player's choice ('1k' | '2k' | '4k'), else 1k on a phone and 2k on a desktop. */
std::string lookRes(bool phone);
/** '' the device's own again */
void setLookRes(const std::string& res);
/** The asset kept on the device for a texture of the table ('' not here yet). */
std::string lookAsset(const std::string& slug);
/** How many of the table's textures are here, and the bytes the missing ones are to download at a resolution (`maps`: with the normal maps the look draws) –
 *  each file at the resolution it is really fetched at (polyFitRes: the limits for imported files can make it smaller). */
size_t lookHave();
double lookMissingBytes(const std::string& res, bool maps, bool phone = false);
/** (2.6.x look-1) a picture of the table here whose normal map the look draws but that has none yet (fetched by `lookFetch` with `maps`) */
bool lookNeedsNormal(const LookData& d, const std::string& slug);
/**
 * The textures that are not here yet fetched and kept, one after the other; `progress(done, total, name)` after
 * each.  Returns how many could not be had (no network, a limit) – their materials stay stock.
 */
Task<size_t> lookFetch(bool phone, bool maps, std::function<void(size_t done, size_t total, const std::string& name)> progress = nullptr);

/** What the renderer is to draw: per use the asset that is here ('' none: stock) and its metres. */
struct LookSpec {
  struct Use {
    std::string asset;
    /** its normal map's asset ('' none, or not drawn) */
    std::string normal;
    double metres = 2;
    bool pattern = false;
    /** ground only: the materials (a bit per GroundMat), and whether they take the texture's detail only (`LookData::detail`) */
    uint32_t mats = 0;
    bool detail = false;
  };
  std::vector<Use> ground;
  std::map<std::string, Use> terrain, buildings;
  /** the same for the same look */
  std::string key;
  bool empty() const { return ground.empty() && terrain.empty() && buildings.empty(); }
};
/** The look as it can be drawn now (`normals`: with the normal maps); empty: it is off, or nothing is here. */
LookSpec lookSpec(bool normals);
/** The credits: "<name> – <authors> (Poly Haven, CC0)" per texture of the table. */
std::vector<std::string> lookCredits();

// --- 2.6.x lane look (look-2) ---
/** The asset kept on the device for a model of the table ('' not here yet). */
std::string lookModelAsset(const std::string& slug);
/** How many of the table's models are here, and the bytes of those that are not (at a resolution, as fetched). */
size_t lookModelsHave();
double lookModelsMissingBytes(const std::string& res, bool phone = false);
/** The table's models that are not here fetched and kept (with their maps – the detailed materials; returns how many failed). */
Task<size_t> lookFetchModels(bool phone);
/** The furniture as it can be drawn now: per use the model's asset and its height (empty: the look is off, or none is here). */
struct LookFurniture {
  std::string use;
  std::string asset;
  double metres = 0;
};
std::vector<LookFurniture> lookFurniture();
/** The models' credits, as lookCredits. */
std::vector<std::string> lookModelCredits();
// --- lane look: end ---

}  // namespace fs::ed
