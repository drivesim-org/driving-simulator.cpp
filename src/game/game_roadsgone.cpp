// SPDX-License-Identifier: AGPL-3.0-only
#include "game/roadsgone.h"

#include <memory>

#include "game/game.h"
#include "game/nav.h"
#include "sim/autodriver.h"
#include "ui/hud.h"
#include "world/goneroads.h"

namespace fs {

void followRoadsGone(Game& g) {
  Game* game = &g;
  // (the navigation's way led over what went: it is looked for anew once the roads that take its place are in)
  auto lost = std::make_shared<bool>(false);
  g.app.map->listen(MapListener{
      [game, lost](const WorldChange&) {
        if (!*lost) return;
        *lost = false;
        if (game->nav) game->nav->worldChanged(*game->app.world);
      },
      [game, lost](const WorldChange& c) {
        const GoneRoads gone(c);
        if (gone.empty()) return;
        Game& g = *game;
        if (g.demo && g.demo->driver) g.demo->driver->roadsGone(gone);
        if (g.nav) {
          Navigator& nav = *g.nav;
          bool mine = gone.road(nav.goal);
          // (the lane it planned from is the start of the first path of its way; with no path of the way known, it may be
          //  anything – looked for anew, which costs nothing then)
          if (nav.route && !nav.route->empty())
            for (const Connector* k : *nav.route) mine = mine || gone.path(k);
          else mine = mine || nav.busy();
          if (nav.routeLanes)
            for (const Lane* l : *nav.routeLanes) mine = mine || gone.lane(l);
          *lost = *lost || mine;
        }
        if (g.hud) {
          bool drawn = false;
          for (const Lane* l : g.hud->routeLanes) drawn = drawn || gone.lane(l);
          if (drawn) {
            g.hud->routeLanes.clear();
            // (… and it is taken from the navigation again as soon as that has a way)
            g.hudRouteLanes = nullptr;
          }
        }
        for (const Edge* e : gone.edges) {
          g.allowedEdges.erase(e);
          g.visited.erase(const_cast<Edge*>(e));
        }
        if (gone.road(g.placeGoal)) g.placeGoal = nullptr;
        if (gone.junction(g.toldDark)) g.toldDark = nullptr;
      }});
}

}  // namespace fs
