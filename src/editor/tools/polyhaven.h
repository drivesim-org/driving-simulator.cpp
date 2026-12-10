// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Poly Haven in the editor (docs/EDITOR.md 5.4 "Poly Haven", 8.1 question 4; slice B4; lane G).
 *
 * Poly Haven (polyhaven.com) publishes models, textures and HDRIs under CC0.  Their public API (api.polyhaven.com) is,
 * by its terms of service (github.com/Poly-Haven/Public-API, ToS.md, read 2026-12-07), "free to access and use by
 * anyone … for any purpose, including commercial use", with two requirements: every call names the software (a unique
 * Referer header or User-Agent – the browser sends the game's address as Referer by itself, the native game sends
 * its own User-Agent), and content shown from the live API says where it comes from (here: the tab is called
 * "Poly Haven", and the panel says "Powered by Poly Haven" with a link) – without saying or implying that the game
 * is theirs or endorsed by them.  Scraping their web site is forbidden; this uses only the API.  The assets
 * themselves are CC0 once downloaded: the game never ships any of them, a player imports what they choose.
 *
 * So the panel searches (`/search?q=&t=`), shows the thumbnails of their CDN, and imports one asset at a
 * phone-friendly resolution (`/files/<slug>`): a model's glTF at 1k with its buffer and pictures made one `.glb`
 * (on a phone only its colour pictures: normal and roughness maps are not drawn yet); a texture's colour map ("Diffuse")
 * as JPEG at 1k (phone) or 2k.  Its licence is filled in: CC0-1.0, the authors /info names, its page as source.
 * And always, without the API: a link to polyhaven.com, and the import of a file downloaded there
 * (editor/tools/asset.h licenceOfName recognises it).
 *
 * 2.6 (lane t – "the main idea of the editor is to model with polyhaven.com"): a **link** pasted from their site
 * (`https://polyhaven.com/a/<slug>`, with a language before it or a query behind it) names an asset – `parseLink`,
 * `polyInfo` (what it is: a model, a texture, an HDRI) –, any other address of a `.glb` / `.gltf` / picture is fetched
 * as a file (`linkImport`); the library is browsed by category and sorted (`polyBrowse`, `/assets?t=&c=`); an import
 * chooses its resolution (1k / 2k / 4k) and, where the detailed materials are drawn, brings a texture's normal and
 * ARM maps with it (`polyImportSet`); an HDRI becomes the sky of the editing session (`polySky`, its 1k `.hdr`).
 *
 * (New in 2.3: there is no file of the original.)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "editor/tools/asset.h"

namespace fs::ed {

inline constexpr const char* POLYHAVEN_API = "https://api.polyhaven.com";
inline constexpr const char* POLYHAVEN_SITE = "https://polyhaven.com";

/** One asset Poly Haven found. */
struct PolyHit {
  std::string slug;
  /** its name, made from the slug until /info says it ("wooden_crate_01" → "Wooden crate 01") */
  std::string name;
  /** a small picture of it on Poly Haven's CDN */
  std::string thumb;
  /** (2.6.13 lane trees) a model's triangles as their list says (0: not said) */
  double polycount = 0;
};

/** The page of an asset on polyhaven.com; the library's page of a kind ('models' | 'textures'). */
std::string polyPage(const std::string& slug);
std::string polyLibrary(const std::string& type);
/** "wooden_crate_01" → "Wooden crate 01" */
std::string polyName(const std::string& slug);

/**
 * Assets of a kind ('models' | 'textures') for words, the best first, at most `max`.  Empty and `why` (a text key):
 * nothing found ("ed.ph.none"), or no answer ("ed.ph.offline").
 */
Task<std::vector<PolyHit>> polySearch(std::string words, std::string type, size_t max, std::string* why = nullptr);

/**
 * One asset imported from Poly Haven (`type` 'models' | 'textures'): downloaded at the resolution for the device
 * (`phone`), made what the library keeps, its licence filled in; `progress` told the bytes so far of the whole.  Not
 * kept yet – the caller keeps it (patch::Assets::keep) as an import of a file is kept.
 */
Task<Imported> polyImport(std::string slug, std::string type, bool phone, std::function<void(double got, double total)> progress = nullptr);

// --- 2.6 lane t ---

/** What a pasted text names. */
struct PolyLink {
  /** 'polyhaven' (an asset's page: `slug`) | 'file' (an address of a model or picture: `url`) | '' (neither) */
  std::string kind;
  std::string slug;
  std::string url;
  bool ok() const { return !kind.empty(); }
};
/**
 * A text read as a link: `polyhaven.com/a/<slug>` – with or without https://, www., a language before `/a/`
 * (`/de/a/…`), a query or fragment behind it –; else an http(s) address whose path ends in .glb, .gltf, .png, .jpg,
 * .jpeg or .webp.  Anything else (words to search for, a page of the site that is no asset) is no link.
 */
PolyLink parseLink(const std::string& text);

/** What /info says of an asset. */
struct PolyInfo {
  std::string slug;
  std::string name;
  /** 'models' | 'textures' | 'hdris' */
  std::string type;
  std::string authors;
  std::vector<std::string> categories;
  /** a model's triangles as their page says (0: not said) */
  double polycount = 0;
  /** '' it is there; else a text key ("ed.ph.offline", "ed.t26.link.unknown") */
  std::string why;
  bool ok() const { return why.empty(); }
};
Task<PolyInfo> polyInfo(std::string slug);

/** What is asked of their library. */
struct PolyQuery {
  /** 'models' | 'textures' | 'hdris' */
  std::string type = "models";
  /** '' all */
  std::string category;
  /** words in the name, the tags or the categories ('' none) */
  std::string words;
  /** 'popular' (most downloaded first) | 'new' | 'name' */
  std::string sort = "popular";
  size_t page = 0;
  size_t per = 24;
};
struct PolyPage {
  std::vector<PolyHit> hits;
  /** how many the whole answer has (all its pages) */
  size_t total = 0;
  /** '' fine; "ed.ph.none", "ed.ph.offline" */
  std::string why;
};
/** A page of the library (`/assets?t=&c=`, kept while the game runs: another page or order asks nothing again). */
Task<PolyPage> polyBrowse(PolyQuery q);
/** The pages of an answer already there (the sorting and paging of polyBrowse, on a parsed `/assets` answer; tests). */
PolyPage polyPageOf(const Json& assets, const PolyQuery& q);
/** The categories of a kind with how many assets each has, the largest first, without "all" and the collections (`/categories/<type>`). */
Task<std::vector<std::pair<std::string, int>>> polyCategories(std::string type);

/** How an asset is imported. */
struct PolyOptions {
  bool phone = false;
  /** '1k' | '2k' | '4k'; '': the device's (1k on a phone, 2k else) */
  std::string res;
  /** the normal and ARM maps too (a texture: as assets of their own; a model: inside its .glb) */
  bool maps = false;
  /** a texture with `maps`: its ARM map too (false: the normal map only – what the Poly Haven look draws) */
  bool arm = true;
  /** (2.6.x look-1) a texture's colour map too (false: only its maps – a normal map the look draws now, of a picture already here) */
  bool colour = true;
};
/**
 * The resolution a picture is fetched at (2.6 fix): at most `want`, not larger than the longest side the limits for
 * imported files allow, and not one whose file (`bytesAt(res)`, 0: not known) a limit on a picture's bytes refuses –
 * the next smaller one then ('1k' at the least).  So nothing is fetched that the import would refuse or make smaller.
 */
std::string polyFitRes(const std::function<double(const std::string&)>& bytesAt, const std::string& want, bool phone);
/** An asset and the maps that belong to it (a texture's normal and ARM maps: `maps[i].meta.role` 'nor' | 'arm'). */
struct PolySet {
  Imported main;
  std::vector<Imported> maps;
};
Task<PolySet> polyImportSet(std::string slug, std::string type, PolyOptions how, std::function<void(double got, double total)> progress = nullptr);

/**
 * A file at an address (a link that is no Poly Haven page): fetched and read as a picked file is; a `.gltf` with its
 * files beside it at the same address.  Its licence is not known: the sheet asks, the address is its source.
 */
Task<Imported> linkImport(std::string url, bool phone);

/** A sky from an HDRI: an equirectangular picture, tone-mapped to 8 bits. */
struct PolySky {
  int w = 0;
  int h = 0;
  /** RGBA, the top row first */
  std::shared_ptr<std::vector<uint8_t>> rgba;
  std::string name;
  /** the brightest direction (the sun): its turn round the up axis in radians from +x towards +z, and its height above the horizon */
  double sunTurn = 0;
  double sunUp = 0.6;
  std::string why;
  bool ok() const { return why.empty() && rgba && w > 0; }
};
/** An HDRI's 1k `.hdr` fetched and made a sky. */
Task<PolySky> polySky(std::string slug);
/** A Radiance `.hdr` (RGBE, run-length coded or flat) read and tone-mapped (tests; `polySky`). */
PolySky skyOfHdr(const Bytes& hdr);

// --- 2.6.x lane editor: a category as a fill set ---
/**
 * The models of a Poly Haven category (the most popular `most` of them) in the library: each one there already (its
 * `from` "polyhaven:<slug>") is taken as it is, the others are fetched and kept (CC0, as "Import all" keeps them; what
 * a limit refuses is left out).  The ids, in the category's order.  `progress(i, n, name)` before each.
 */
Task<std::vector<std::string>> polyCategoryModels(std::string category, bool phone, std::function<void(size_t i, size_t n, const std::string& name)> progress = nullptr, size_t most = 12);
// --- 2.6.x lane editor: end ---

// --- 2.6.13 lane trees ---
/**
 * How many bytes importing a model would fetch (`/files/<slug>`: its glTF at `res` and the files it names – without the
 * normal and roughness pictures unless `maps`); 0: not known (no answer).  Asked once per model while the game runs.
 */
Task<double> polyModelBytes(std::string slug, std::string res, bool maps);
/** … what is known of it already (no call; -1: not asked yet) */
double polyModelBytesKnown(const std::string& slug, const std::string& res, bool maps);
// --- lane trees: end ---

/** The player's favourites of Poly Haven on this device ("<type>/<slug>"), the newest first. */
inline constexpr const char* POLY_FAVS_KEY = "fahrsim2.editor.ph.favs";
std::vector<std::string> polyFavourites();
bool polyFavourite(const std::string& type, const std::string& slug);
void setPolyFavourite(const std::string& type, const std::string& slug, bool on);
// --- lane t: end ---

}  // namespace fs::ed
