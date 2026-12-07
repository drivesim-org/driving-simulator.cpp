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
 * (New in 2.3: there is no file of the original.)
 */
#pragma once

#include <string>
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

}  // namespace fs::ed
