// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.3 (issue #2 item 10; not in 1.7.7): what a road sign means – the game's part.
 *
 * A sign of the HUD tapped (ui/hud.h onSignInfo) or a sign standing in the picture tapped (the
 * tap's ray passes one of the posts of the loaded tiles – signAlong): the sign's name is looked
 * up in the catalogue of the sign trainer in the player's language (i18n/exam loadExamTexts) and
 * its card shown by the HUD (ui/signinfo.h).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "game/game.h"
#include "game/settings.h"
#include "i18n/exam/index.h"
#include "i18n/index.h"
#include "render/signs.h"
#include "render/tiles.h"
#include "ui/hud.h"
#include "ui/bigmap.h"
#include "ui/signinfo.h"
#include "world/tilefmt.h"

namespace fs {

Task<void> Game::showSignInfo(std::string code, std::optional<std::array<double, 2>> at) {
  const std::string lang = settings.lang;
  // (v223/b: a sign of the HUD – the post with it nearest to the player: the one passed, or the one ahead)
  if (!at) at = signPostNear(code, mpos[0], mpos[2]);
  const ExamTexts texts = co_await loadExamTexts(lang);
  const std::string* meaning = texts.signs.find(signCodeOf(code));
  const SignInfoText info = signInfoText(code, meaning ? *meaning : "", [lang](const std::string& key, const TrParams& vars) { return tr(key, lang, vars); });
  std::function<void()> onMap = nullptr;
  if (at) onMap = [this, x = (*at)[0], z = (*at)[1], title = info.title, code] { signOnMap(x, z, title, code); };
  hud->showSignInfo(info, std::move(onMap));
}

// --- v223/b (issue #6 item 8) ---
std::optional<std::array<double, 2>> Game::signPostNear(const std::string& code, double x, double z, double r) const {
  const std::string want = signCodeOf(code);
  std::optional<std::array<double, 2>> best;
  double nearest = r;
  for (const auto& [key, tile] : app.tiles->tiles) {
    if (!tile) continue;
    for (const SignPost& p : tile->header.signs) {
      const double d = std::hypot(p.x - x, p.z - z);
      if (d > nearest) continue;
      for (const std::string& s : p.s)
        if (s == code || signCodeOf(s) == want) {
          nearest = d;
          best = std::array<double, 2>{p.x, p.z};
          break;
        }
    }
  }
  return best;
}

std::vector<std::array<double, 2>> Game::signPostsOf(const std::string& code, double x, double z, double r) const {
  std::vector<std::array<double, 2>> out;
  if (code.empty() || !app.tiles) return out;
  const std::string want = signCodeOf(code);
  struct Found {
    double dist;
    double x;
    double z;
  };
  std::vector<Found> hits;
  for (const auto& [key, tile] : app.tiles->tiles) {
    if (!tile) continue;
    for (const SignPost& p : tile->header.signs) {
      const double d = std::hypot(p.x - x, p.z - z);
      if (d < 1.5 || d > r) continue;
      bool matched = false;
      for (const std::string& s : p.s) {
        if (s == code || signCodeOf(s) == want) {
          matched = true;
          break;
        }
      }
      if (matched) hits.push_back(Found{d, p.x, p.z});
    }
  }
  std::sort(hits.begin(), hits.end(), [](const Found& a, const Found& b) { return a.dist < b.dist; });
  constexpr size_t kMaxOther = 64;
  out.reserve(std::min(hits.size(), kMaxOther));
  for (size_t i = 0; i < hits.size() && i < kMaxOther; ++i) {
    out.push_back(std::array<double, 2>{hits[i].x, hits[i].z});
  }
  return out;
}

void Game::signOnMap(double x, double z, const std::string& title, const std::string& code) {
  if (state != "drive" && state != "pause") return;
  openMap(false);
  if (state == "map") {
    std::vector<std::array<double, 2>> others = code.empty() ? std::vector<std::array<double, 2>>{} : signPostsOf(code, x, z);
    bigMap->showSign(x, z, title, std::move(others));
  }
}

std::optional<std::string> Game::signAlong(double ox, double oy, double oz, double dx, double dy, double dz, double reach) const {
  const std::optional<SignHit> hit = signPostAlong(ox, oy, oz, dx, dy, dz, reach);
  if (!hit) return std::nullopt;
  return hit->code;
}
// --- end v223/b ---

std::optional<Game::SignHit> Game::signPostAlong(double ox, double oy, double oz, double dx, double dy, double dz, double reach) const {
  const double len = std::hypot(dx, dy, dz);
  if (len <= 0) return std::nullopt;
  dx /= len;
  dy /= len;
  dz /= len;
  // (a post seen almost from straight above or below: no answer from this arithmetic)
  const double denom = 1 - dy * dy;
  if (denom < 1e-6) return std::nullopt;
  std::optional<SignHit> best;
  double nearest = std::numeric_limits<double>::infinity();
  for (const auto& [key, tile] : app.tiles->tiles) {
    if (!tile) continue;
    for (const SignPost& p : tile->header.signs) {
      if (p.s.empty()) continue;
      // (only posts within reach of the eye)
      if (std::hypot(p.x - ox, p.z - oz) > reach) continue;
      // the plates as the sign renderer stacks them (render/signs.cpp build): from the lowest up, 3 cm apart
      struct Plate {
        const std::string* code;
        double y0, y1, halfW;
      };
      std::vector<Plate> plates;
      double y = p.y + p.h;
      double halfW = 0;
      for (size_t k = p.s.size(); k-- > 0;) {
        const auto [w, h] = signSize(p.s[k], 1, p.big == 1);
        plates.push_back(Plate{&p.s[k], y, y + h, w / 2});
        halfW = std::max(halfW, w / 2);
        y += h + 0.03;
      }
      const double y0 = p.y + p.h;
      const double height = y - y0;
      // the closest approach of the ray and the post's upright line (x, y0 … y0 + height, z)
      const double wx = ox - p.x, wy = oy - y0, wz = oz - p.z;
      const double b = dy;
      const double d = dx * wx + dy * wy + dz * wz;
      const double e = wy;
      double u = (e - b * d) / denom;
      u = std::max(0.0, std::min(height, u));
      // (the point of the ray nearest to that height of the post)
      const double t = std::max(0.0, dx * (p.x - ox) + dy * (y0 + u - oy) + dz * (p.z - oz));
      if (t > reach) continue;
      const double gap = std::hypot(ox + dx * t - p.x, oy + dy * t - (y0 + u), oz + dz * t - p.z);
      if (gap > halfW + 0.15 || t >= nearest) continue;
      // which plate: the one at that height (the nearest one, between them)
      const Plate* hit = nullptr;
      double off = std::numeric_limits<double>::infinity();
      for (const Plate& pl : plates) {
        const double yy = y0 + u;
        const double o = yy < pl.y0 ? pl.y0 - yy : yy > pl.y1 ? yy - pl.y1 : 0;
        if (o < off) {
          off = o;
          hit = &pl;
        }
      }
      if (!hit) continue;
      nearest = t;
      best = SignHit{.code = *hit->code, .x = p.x, .z = p.z};
    }
  }
  return best;
}

}  // namespace fs
