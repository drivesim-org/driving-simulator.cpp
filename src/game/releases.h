// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/releases.ts @ v1.7.7
/**
 * The versions of the game and what each of them brought – shown in the
 * game as "What's new", in every language (the texts are in src/i18n,
 * under news.<version>.*).  1.0.0 is the first release: its notes say what
 * there is in the game; those of later versions what changed.
 *
 * A new release: put an entry at the top of this list with the keys of its
 * notes, and add the notes to every language (tests/game_releases_test.cpp
 * checks that it all fits).  Its `at` stays '' until the release is
 * published; then the moment of it goes in (gh release view vX.Y.Z --json
 * publishedAt).  Every version in the list can be played again from
 * "What's new" (game/versions.ts).
 *
 * Each entry also says how big the game was then (`size`, counted by the
 * original's tools/release-stats.ts) – until it is counted the newest entry
 * has no `size`.
 *
 * Below 1.0.0 come the development versions (`dev`): the commits the game
 * grew through before its first release, numbered 0.1.0 – 0.9.0 afterwards.
 * They have no tag; `commit` names each (tools/old-versions.ts builds those
 * that can read today's map from it).
 */
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "game/faultlog.h"

namespace fs {

/** How big the game was at a version: lines of text files, bytes of all files (the map not counted: tools/release-stats.ts). */
struct ReleaseSize {
  /** all lines of all text files */
  double lines = 0;
  /** of them: the code (src/, tools/, server/) */
  double code = 0;
  /** the tests (tests/, server/tests/) */
  double tests = 0;
  /** the translations (src/i18n) */
  double i18n = 0;
  /** the bytes of the game's own files in the repository (the map and the map parts not counted) */
  double bytes = 0;
  /**
   * the bytes of the additional maps in the repository (map-assets – the map itself is a file of a
   * release).  Absent in the releases from before there were any: they count the whole repository.
   */
  std::optional<double> maps = std::nullopt;
};

struct Release {
  std::string version;
  /** the day it was released (ISO) */
  std::string date;
  /**
   * the moment it was published (ISO, as GitHub has it:
   * gh release view vX.Y.Z --json publishedAt) – '' until it is
   */
  std::string at;
  /** a line before the list (i18n key), if there is one */
  std::optional<std::string> intro = std::nullopt;
  /** what it brought: i18n keys, one line each */
  std::vector<std::string> items;
  /** how big the game was then – null until it is counted (the newest, before its release) */
  std::optional<ReleaseSize> size = std::nullopt;
  /** a development version (before 1.0.0, without a tag of its own) */
  bool dev = false;
  /** the commit of a development version */
  std::optional<std::string> commit = std::nullopt;
};

inline const std::vector<Release> RELEASES = {
    {
        .version = "3.3.6",
        .date = "2026-12-28",
        .at = "2026-12-28T02:18:48Z",
        .intro = "news.3_3_6.intro",
        .items = {"news.3_3_6.windows", "news.3_3_6.pause", "news.3_3_6.mix", "news.3_3_6.gpx"},
        .size = ReleaseSize{.lines = 845078, .code = 391441, .tests = 143797, .i18n = 233566, .bytes = 131049702},
    },
    {
        .version = "3.3.5",
        .date = "2026-12-28",
        .at = "2026-12-28T00:15:45Z",
        .intro = "news.3_3_5.intro",
        .items = {"news.3_3_5.mainOrder", "news.3_3_5.sidewalk", "news.3_3_5.farmSurface"},
        .size = ReleaseSize{.lines = 843796, .code = 391047, .tests = 143683, .i18n = 232816, .bytes = 130942092},
    },
    {
        .version = "3.3.4",
        .date = "2026-12-27",
        .at = "2026-12-27T15:51:34Z",
        .intro = "news.3_3_4.intro",
        .items = {"news.3_3_4.stats", "news.3_3_4.repeatPolicy", "news.3_3_4.deepen", "news.3_3_4.mapActions"},
        .size = ReleaseSize{.lines = 842882, .code = 390684, .tests = 143582, .i18n = 232366, .bytes = 130870016},
    },
    {
        .version = "3.3.3",
        .date = "2026-12-27",
        .at = "2026-12-27T05:34:00Z",
        .intro = "news.3_3_3.intro",
        .items = {"news.3_3_3.coverage", "news.3_3_3.dragWindows", "news.3_3_3.routePerf"},
        .size = ReleaseSize{.lines = 841660, .code = 390289, .tests = 143488, .i18n = 231646, .bytes = 130770461},
    },
    {
        .version = "3.3.2",
        .date = "2026-12-27",
        .at = "2026-12-27T01:40:41Z",
        .intro = "news.3_3_2.intro",
        .items = {"news.3_3_2.timecodes", "news.3_3_2.bicycle", "news.3_3_2.autopilot", "news.3_3_2.crashLogo"},
        .size = ReleaseSize{.lines = 839666, .code = 388887, .tests = 143053, .i18n = 231526, .bytes = 130636099},
    },
    {
        .version = "3.3.1",
        .date = "2026-12-26",
        .at = "2026-12-26T21:57:53Z",
        .intro = "news.3_3_1.intro",
        .items = {"news.3_3_1.zobEamThs", "news.3_3_1.cantPass", "news.3_3_1.signAndHide", "news.3_3_1.aboutEngine"},
        .size = ReleaseSize{.lines = 838185, .code = 387857, .tests = 142842, .i18n = 231286, .bytes = 130534161},
    },
    {
        .version = "3.3.0",
        .date = "2026-12-26",
        .at = "2026-12-26T18:54:11Z",
        .intro = "news.3_3_0.intro",
        .items = {"news.3_3_0.engine", "news.3_3_0.planner", "news.3_3_0.platform", "news.3_3_0.i18n"},
        .size = ReleaseSize{.lines = 836263, .code = 387067, .tests = 142502, .i18n = 230596, .bytes = 130383593},
    },
    {
        .version = "3.2.0",
        .date = "2026-12-26",
        .at = "2026-12-26T12:29:46Z",
        .intro = "news.3_2_0.intro",
        .items = {"news.3_2_0.destructibles", "news.3_2_0.glass", "news.3_2_0.city50", "news.3_2_0.coverage"},
        .size = ReleaseSize{.lines = 869389, .code = 428351, .tests = 142604, .i18n = 222384, .bytes = 131304247},
    },
    {
        .version = "3.1.9",
        .date = "2026-12-26",
        .at = "2026-12-26T00:01:37Z",
        .intro = "news.3_1_9.intro",
        .items = {"news.3_1_9.deadEnds", "news.3_1_9.buildingAddress", "news.3_1_9.menuCamera", "news.3_1_9.tramTrailerGlb"},
        .size = ReleaseSize{.lines = 864108, .code = 424501, .tests = 141767, .i18n = 221908, .bytes = 131030024},
    },
    {
        .version = "3.1.8",
        .date = "2026-12-25",
        .at = "2026-12-25T18:31:35Z",
        .intro = "news.3_1_8.intro",
        .items = {"news.3_1_8.deadEnds", "news.3_1_8.trackPicker", "news.3_1_8.bikeFootpaths"},
        .size = ReleaseSize{.lines = 862050, .code = 423124, .tests = 141464, .i18n = 221600, .bytes = 130917507},
    },
    {
        .version = "3.1.7",
        .date = "2026-12-25",
        .at = "2026-12-25T15:20:33Z",
        .intro = "news.3_1_7.intro",
        .items = {"news.3_1_7.tramTrailer", "news.3_1_7.homeRoutes", "news.3_1_7.perfLog"},
        .size = ReleaseSize{.lines = 859274, .code = 421120, .tests = 141117, .i18n = 221320, .bytes = 130768239},
    },
    {
        .version = "3.1.6",
        .date = "2026-12-25",
        .at = "2026-12-25T10:26:56Z",
        .intro = "news.3_1_6.intro",
        .items = {"news.3_1_6.tramTouch", "news.3_1_6.mapGpu", "news.3_1_6.city50"},
        .size = ReleaseSize{.lines = 857639, .code = 420374, .tests = 140900, .i18n = 220648, .bytes = 130621969},
    },
    {
        .version = "3.1.5",
        .date = "2026-12-24",
        .at = "2026-12-24T22:25:36Z",
        .intro = "news.3_1_5.intro",
        .items = {"news.3_1_5.articulation", "news.3_1_5.reverse", "news.3_1_5.doors", "news.3_1_5.interlock", "news.3_1_5.driver"},
        .size = ReleaseSize{.lines = 855767, .code = 419043, .tests = 140795, .i18n = 220368, .bytes = 130490022},
    },
    {
        .version = "3.1.4",
        .date = "2026-12-24",
        .at = "2026-12-24T19:34:18Z",
        .intro = "news.3_1_4.intro",
        .items = {"news.3_1_4.trees", "news.3_1_4.transit", "news.3_1_4.city50"},
        .size = ReleaseSize{.lines = 852568, .code = 417582, .tests = 140457, .i18n = 218968, .bytes = 130255965},
    },
    {
        .version = "3.1.3",
        .date = "2026-12-24",
        .at = "2026-12-24T15:59:12Z",
        .intro = "news.3_1_3.intro",
        .items = {"news.3_1_3.map", "news.3_1_3.gps", "news.3_1_3.tracks", "news.3_1_3.ui", "news.3_1_3.trees"},
        .size = ReleaseSize{.lines = 851845, .code = 417287, .tests = 140253, .i18n = 218744, .bytes = 130176702},
    },
    {
        .version = "3.1.2",
        .date = "2026-12-24",
        .at = "2026-12-24T10:18:49Z",
        .intro = "news.3_1_2.intro",
        .items = {"news.3_1_2.transport", "news.3_1_2.layers", "news.3_1_2.offline"},
        .size = ReleaseSize{.lines = 847961, .code = 415864, .tests = 139941, .i18n = 216784, .bytes = 129911017},
    },
    {
        .version = "3.1.1",
        .date = "2026-12-24",
        .at = "2026-12-24T04:14:49Z",
        .intro = "news.3_1_1.intro",
        .items = {"news.3_1_1.perf", "news.3_1_1.tilt", "news.3_1_1.gps"},
        .size = ReleaseSize{.lines = 843042, .code = 414113, .tests = 139497, .i18n = 214152, .bytes = 129610011},
    },
    {
        .version = "3.1.0",
        .date = "2026-12-24",
        .at = "2026-12-24T00:05:33Z",
        .intro = "news.3_1_0.intro",
        .items = {"news.3_1_0.lighting", "news.3_1_0.engine", "news.3_1_0.settings"},
        .size = ReleaseSize{.lines = 841954, .code = 413423, .tests = 139314, .i18n = 213928, .bytes = 129413497},
    },
    {
        .version = "3.0.9",
        .date = "2026-12-23",
        .at = "2026-12-23T23:04:32Z",
        .intro = "news.3_0_9.intro",
        .items = {"news.3_0_9.tram", "news.3_0_9.imu", "news.3_0_9.perf", "news.3_0_9.map"},
        .size = ReleaseSize{.lines = 841476, .code = 413332, .tests = 139263, .i18n = 213592, .bytes = 129331961},
    },
    {
        .version = "3.0.8",
        .date = "2026-12-23",
        .at = "2026-12-23T18:54:23Z",
        .intro = "news.3_0_8.intro",
        .items = {"news.3_0_8.portrait", "news.3_0_8.map", "news.3_0_8.nav", "news.3_0_8.gps"},
        .size = ReleaseSize{.lines = 832031, .code = 414655, .tests = 139151, .i18n = 202902, .bytes = 128960425},
    },
    {
        .version = "3.0.7",
        .date = "2026-12-23",
        .at = "2026-12-23T17:19:54Z",
        .intro = "news.3_0_7.intro",
        .items = {"news.3_0_7.portrait", "news.3_0_7.buildings", "news.3_0_7.exactpin"},
        .size = ReleaseSize{.lines = 830655, .code = 414030, .tests = 138992, .i18n = 202370, .bytes = 128863853},
    },
    {
        .version = "3.0.6",
        .date = "2026-12-23",
        .at = "2026-12-23T14:15:22Z",
        .intro = "news.3_0_6.intro",
        .items = {"news.3_0_6.pace", "news.3_0_6.navview", "news.3_0_6.livereplan", "news.3_0_6.avoidroads", "news.3_0_6.perf"},
        .size = ReleaseSize{.lines = 829530, .code = 413452, .tests = 138778, .i18n = 202146, .bytes = 128791583},
    },
    {
        .version = "3.0.5",
        .date = "2026-12-23",
        .at = "2026-12-23T02:31:17Z",
        .intro = "news.3_0_5.intro",
        .items = {"news.3_0_5.chill", "news.3_0_5.coverage", "news.3_0_5.timebudget", "news.3_0_5.elevation", "news.3_0_5.tracks"},
        .size = ReleaseSize{.lines = 823945, .code = 410106, .tests = 138430, .i18n = 200522, .bytes = 128478825},
    },
    {
        .version = "3.0.4",
        .date = "2026-12-23",
        .at = "2026-12-23T00:31:55Z",
        .intro = "news.3_0_4.intro",
        .items = {"news.3_0_4.cityboundary", "news.3_0_4.verticalscale", "news.3_0_4.gpsperm", "news.3_0_4.gohome"},
        .size = ReleaseSize{.lines = 820497, .code = 408415, .tests = 138224, .i18n = 198982, .bytes = 128264161},
    },
    {
        .version = "3.0.3",
        .date = "2026-12-22",
        .at = "2026-12-22T22:23:22Z",
        .intro = "news.3_0_3.intro",
        .items = {"news.3_0_3.fullscreen", "news.3_0_3.multiday", "news.3_0_3.bikesafe", "news.3_0_3.gps", "news.3_0_3.gpx"},
        .size = ReleaseSize{.lines = 815766, .code = 406282, .tests = 137835, .i18n = 196882, .bytes = 127705460},
    },
    {
        .version = "3.0.2",
        .date = "2026-12-22",
        .at = "2026-12-22T19:49:13Z",
        .intro = "news.3_0_2.intro",
        .items = {"news.3_0_2.nvv", "news.3_0_2.plan", "news.3_0_2.buttons", "news.3_0_2.geo"},
        .size = ReleaseSize{.lines = 804824, .code = 400312, .tests = 137306, .i18n = 192570, .bytes = 127214011},
    },
    {
        .version = "3.0.1",
        .date = "2026-12-22",
        .at = "2026-12-22T16:04:26Z",
        .intro = "news.3_0_1.intro",
        .items = {"news.3_0_1.transit", "news.3_0_1.apk", "news.3_0_1.tour"},
        .size = ReleaseSize{.lines = 802503, .code = 398537, .tests = 137021, .i18n = 192346, .bytes = 127091010},
    },
    {
        .version = "3.0.0",
        .date = "2026-12-22",
        .at = "2026-12-22T02:25:50Z",
        .intro = "news.3_0_0.intro",
        .items = {"news.3_0_0.engine", "news.3_0_0.world", "news.3_0_0.social", "news.3_0_0.presets", "news.3_0_0.transit",
                  "news.3_0_0.vans", "news.3_0_0.school", "news.3_0_0.editor", "news.3_0_0.damage", "news.3_0_0.tuning",
                  "news.3_0_0.offroad", "news.3_0_0.racing", "news.3_0_0.perf"},
        .size = ReleaseSize{.lines = 800907, .code = 397804, .tests = 136782, .i18n = 191730, .bytes = 126944338},
    },
    {
        .version = "2.8.0",
        .date = "2026-12-11",
        .at = "2026-12-11T21:25:28Z",
        .intro = "news.2_8_0.intro",
        .items = {"news.2_8_0.autofix", "news.2_8_0.patches", "news.2_8_0.peds", "news.2_8_0.phworld", "news.2_8_0.memory"},
        .size = ReleaseSize{.lines = 715451, .code = 336486, .tests = 113819, .i18n = 173184, .bytes = 79092094},
    },
    {
        .version = "2.7.3",
        .date = "2026-12-11",
        .at = "2026-12-11T08:49:45Z",
        .intro = "news.2_7_3.intro",
        .items = {"news.2_7_3.mirrors", "news.2_7_3.lamps", "news.2_7_3.cockpits", "news.2_7_3.semiauto", "news.2_7_3.crane"},
        .size = ReleaseSize{.lines = 709758, .code = 333982, .tests = 113203, .i18n = 170926, .bytes = 78660917},
    },
    {
        .version = "2.7.2",
        .date = "2026-12-11",
        .at = "2026-12-11T05:15:27Z",
        .intro = "news.2_7_2.intro",
        .items = {"news.2_7_2.mirrors", "news.2_7_2.world", "news.2_7_2.semiauto", "news.2_7_2.cranes", "news.2_7_2.aircraft"},
        .size = ReleaseSize{.lines = 706444, .code = 332714, .tests = 112809, .i18n = 169274, .bytes = 78371324},
    },
    {
        .version = "2.7.1",
        .date = "2026-12-11",
        .at = "2026-12-11T01:44:48Z",
        .intro = "news.2_7_1.intro",
        .items = {"news.2_7_1.lamps", "news.2_7_1.suspension", "news.2_7_1.screen", "news.2_7_1.night", "news.2_7_1.semiauto"},
        .size = ReleaseSize{.lines = 704495, .code = 331480, .tests = 112442, .i18n = 168926, .bytes = 78183675},
    },
    {
        .version = "2.7.0",
        .date = "2026-12-10",
        .at = "2026-12-10T23:42:35Z",
        .intro = "news.2_7_0.intro",
        .items = {"news.2_7_0.models", "news.2_7_0.drivetrain", "news.2_7_0.people", "news.2_7_0.headlights", "news.2_7_0.semiauto", "news.2_7_0.trees", "news.2_7_0.materials"},
        .size = ReleaseSize{.lines = 702478, .code = 330171, .tests = 112082, .i18n = 168578, .bytes = 78006024},
    },
    {
        .version = "2.6.13",
        .date = "2026-12-10",
        .at = "2026-12-10T17:53:02Z",
        .intro = "news.2_6_13.intro",
        .items = {"news.2_6_13.replace", "news.2_6_13.all", "news.2_6_13.fast"},
        .size = ReleaseSize{.lines = 694377, .code = 324577, .tests = 111025, .i18n = 167128, .bytes = 77559401},
    },
    {
        .version = "2.6.12",
        .date = "2026-12-10",
        .at = "2026-12-10T12:02:15Z",
        .intro = "news.2_6_12.intro",
        .items = {"news.2_6_12.traffic", "news.2_6_12.choose", "news.2_6_12.mix"},
        .size = ReleaseSize{.lines = 688096, .code = 322273, .tests = 110111, .i18n = 165580, .bytes = 77103260},
    },
    {
        .version = "2.6.11",
        .date = "2026-12-10",
        .at = "2026-12-10T10:43:46Z",
        .intro = "news.2_6_11.intro",
        .items = {"news.2_6_11.traffic", "news.2_6_11.choose", "news.2_6_11.show", "news.2_6_11.take"},
        .size = ReleaseSize{.lines = 687356, .code = 322100, .tests = 110102, .i18n = 165058, .bytes = 76958718},
    },
    {
        .version = "2.6.10",
        .date = "2026-12-10",
        .at = "2026-12-10T09:32:24Z",
        .intro = "news.2_6_10.intro",
        .items = {"news.2_6_10.lines", "news.2_6_10.tiles", "news.2_6_10.deck"},
        .size = ReleaseSize{.lines = 685480, .code = 321235, .tests = 109620, .i18n = 164652, .bytes = 76809557},
    },
    {
        .version = "2.6.9",
        .date = "2026-12-10",
        .at = "2026-12-10T08:22:17Z",
        .intro = "news.2_6_9.intro",
        .items = {"news.2_6_9.fix", "news.2_6_9.cars"},
        .size = ReleaseSize{.lines = 682906, .code = 319841, .tests = 108872, .i18n = 164336, .bytes = 76636830},
    },
    {
        .version = "2.6.8",
        .date = "2026-12-10",
        .at = "2026-12-10T07:29:39Z",
        .intro = "news.2_6_8.intro",
        .items = {"news.2_6_8.lamps", "news.2_6_8.benches", "news.2_6_8.near", "news.2_6_8.credits"},
        .size = ReleaseSize{.lines = 682268, .code = 319667, .tests = 108602, .i18n = 164162, .bytes = 76565621},
    },
    {
        .version = "2.6.7",
        .date = "2026-12-10",
        .at = "2026-12-10T06:44:25Z",
        .intro = "news.2_6_7.intro",
        .items = {"news.2_6_7.shadows", "news.2_6_7.mirrors", "news.2_6_7.headlights", "news.2_6_7.edges"},
        .size = ReleaseSize{.lines = 681239, .code = 319342, .tests = 108558, .i18n = 163524, .bytes = 76409017},
    },
    {
        .version = "2.6.6",
        .date = "2026-12-10",
        .at = "2026-12-10T05:17:56Z",
        .intro = "news.2_6_6.intro",
        .items = {"news.2_6_6.shine", "news.2_6_6.shade", "news.2_6_6.relief", "news.2_6_6.sky", "news.2_6_6.phone"},
        .size = ReleaseSize{.lines = 680605, .code = 319235, .tests = 108530, .i18n = 163060, .bytes = 76326766},
    },
    {
        .version = "2.6.5",
        .date = "2026-12-10",
        .at = "2026-12-10T04:20:56Z",
        .intro = "news.2_6_5.intro",
        .items = {"news.2_6_5.tiles", "news.2_6_5.cars", "news.2_6_5.trams"},
        .size = ReleaseSize{.lines = 679629, .code = 318713, .tests = 108454, .i18n = 162712, .bytes = 76202267},
    },
    {
        .version = "2.6.4",
        .date = "2026-12-10",
        .at = "2026-12-10T02:53:48Z",
        .intro = "news.2_6_4.intro",
        .items = {"news.2_6_4.windows"},
        .size = ReleaseSize{.lines = 678941, .code = 318391, .tests = 108383, .i18n = 162480, .bytes = 76132058},
    },
    {
        .version = "2.6.3",
        .date = "2026-12-10",
        .at = "2026-12-10T02:07:14Z",
        .intro = "news.2_6_3.intro",
        .items = {"news.2_6_3.aerial", "news.2_6_3.routes", "news.2_6_3.rules", "news.2_6_3.garages", "news.2_6_3.houses"},
        .size = ReleaseSize{.lines = 678016, .code = 318371, .tests = 107953, .i18n = 162364, .bytes = 76020816},
    },
    {
        .version = "2.6.2",
        .date = "2026-12-09",
        .at = "2026-12-10T01:18:11Z",
        .intro = "news.2_6_2.intro",
        .items = {"news.2_6_2.roundabout", "news.2_6_2.buses", "news.2_6_2.rules", "news.2_6_2.interchange"},
        .size = ReleaseSize{.lines = 674285, .code = 317032, .tests = 107038, .i18n = 160970, .bytes = 75735233},
    },
    {
        .version = "2.6.1",
        .date = "2026-12-09",
        .at = "2026-12-09T23:34:42Z",
        .intro = "news.2_6_1.intro",
        .items = {"news.2_6_1.counters", "news.2_6_1.cars", "news.2_6_1.order", "news.2_6_1.grass"},
        .size = ReleaseSize{.lines = 671707, .code = 316191, .tests = 106092, .i18n = 160288, .bytes = 75515867},
    },
    {
        .version = "2.6.0",
        .date = "2026-12-09",
        .at = "2026-12-09T20:56:32Z",
        .intro = "news.2_6_0.intro",
        .items = {"news.2_6_0.polyhaven", "news.2_6_0.placing", "news.2_6_0.houses", "news.2_6_0.garages", "news.2_6_0.movies",
                  "news.2_6_0.parking", "news.2_6_0.roads", "news.2_6_0.checks", "news.2_6_0.fixes"},
        .size = ReleaseSize{.lines = 670475, .code = 315837, .tests = 105773, .i18n = 159998, .bytes = 75403742},
    },
    {
        .version = "2.5.0",
        .date = "2026-12-09",
        .at = "2026-12-09T10:54:24Z",
        .intro = "news.2_5_0.intro",
        .items = {"news.2_5_0.lessons", "news.2_5_0.newmap", "news.2_5_0.mapcut", "news.2_5_0.review", "news.2_5_0.apps",
                  "news.2_5_0.scripts", "news.2_5_0.roads", "news.2_5_0.lines", "news.2_5_0.fixes"},
        .size = ReleaseSize{.lines = 601324, .code = 287988, .tests = 87047, .i18n = 141250, .bytes = 71297829},
    },
    {
        .version = "2.4.0",
        .date = "2026-12-09",
        .at = "2026-12-09T00:45:43Z",
        .intro = "news.2_4_0.intro",
        .items = {"news.2_4_0.together", "news.2_4_0.photos", "news.2_4_0.apps", "news.2_4_0.packs", "news.2_4_0.houses",
                  "news.2_4_0.roads", "news.2_4_0.signals", "news.2_4_0.rails", "news.2_4_0.bake", "news.2_4_0.fixes"},
        .size = ReleaseSize{.lines = 562156, .code = 277728, .tests = 81906, .i18n = 132190, .bytes = 68400686},
    },
    {
        .version = "2.3.0",
        .date = "2026-12-08",
        .at = "2026-12-08T06:31:50Z",
        .intro = "news.2_3_0.intro",
        .items = {"news.2_3_0.roads", "news.2_3_0.pavements", "news.2_3_0.terrain", "news.2_3_0.check", "news.2_3_0.solid",
                  "news.2_3_0.assets", "news.2_3_0.rules", "news.2_3_0.parts", "news.2_3_0.trams"},
        .size = ReleaseSize{.lines = 515942, .code = 246867, .tests = 72068, .i18n = 125938, .bytes = 65141141},
    },
    {
        .version = "2.2.3",
        .date = "2026-12-06",
        .at = "2026-12-06T23:30:45Z",
        .intro = "news.2_2_3.intro",
        .items = {"news.2_2_3.lights", "news.2_2_3.verylow", "news.2_2_3.skid", "news.2_2_3.boards", "news.2_2_3.lines", "news.2_2_3.works",
                  "news.2_2_3.score", "news.2_2_3.watch", "news.2_2_3.sign"},
        .size = ReleaseSize{.lines = 479235, .code = 229243, .tests = 62840, .i18n = 113650, .bytes = 63077698},
    },
    {
        .version = "2.2.2",
        .date = "2026-12-05",
        .at = "2026-12-05T19:13:55Z",
        .intro = "news.2_2_2.intro",
        .items = {"news.2_2_2.pedals", "news.2_2_2.transit", "news.2_2_2.ped", "news.2_2_2.crane", "news.2_2_2.hud", "news.2_2_2.fixes"},
        .size = ReleaseSize{.lines = 474813, .code = 227479, .tests = 61567, .i18n = 112313, .bytes = 62782909},
    },
    {
        .version = "2.2.1",
        .date = "2026-12-05",
        .at = "2026-12-05T07:50:09Z",
        .intro = "news.2_2_1.intro",
        .items = {"news.2_2_1.joystick", "news.2_2_1.back", "news.2_2_1.hud", "news.2_2_1.maps", "news.2_2_1.steer",
                  "news.2_2_1.fixes"},
        .size = ReleaseSize{.lines = 472927, .code = 226742, .tests = 61315, .i18n = 111736, .bytes = 52719196},
    },
    {
        .version = "2.2.0",
        .date = "2026-12-04",
        .at = "2026-12-03T23:22:35Z",
        .intro = "news.2_2_0.intro",
        .items = {"news.2_2_0.editor", "news.2_2_0.roads", "news.2_2_0.junctions", "news.2_2_0.signs", "news.2_2_0.things",
                  "news.2_2_0.areas", "news.2_2_0.stops", "news.2_2_0.trams", "news.2_2_0.server", "news.2_2_0.apps",
                  "news.2_2_0.fixes"},
        .size = ReleaseSize{.lines = 499291, .code = 225800, .tests = 61176, .i18n = 110692, .bytes = 54268013},
    },
    {
        .version = "2.1.3",
        .date = "2026-12-03",
        .at = "2026-12-03T07:08:54Z",
        .intro = "news.2_1_3.intro",
        .items = {"news.2_1_3.menu3d", "news.2_1_3.loading", "news.2_1_3.lettering", "news.2_1_3.cont", "news.2_1_3.arcade",
                  "news.2_1_3.plane", "news.2_1_3.fuel", "news.2_1_3.sort", "news.2_1_3.signs"},
        .size = ReleaseSize{.lines = 423458, .code = 190845, .tests = 44966, .i18n = 92038, .bytes = 50123190},
    },
    {
        .version = "2.1.2",
        .date = "2026-12-02",
        .at = "2026-12-02T14:17:07Z",
        .intro = "news.2_1_2.intro",
        .items = {"news.2_1_2.tram", "news.2_1_2.tramturn", "news.2_1_2.solid", "news.2_1_2.plate", "news.2_1_2.crane", "news.2_1_2.report",
                  "news.2_1_2.regions", "news.2_1_2.vehicle", "news.2_1_2.name"},
        .size = ReleaseSize{.lines = 417154, .code = 189353, .tests = 43267, .i18n = 89022, .bytes = 49561659},
    },
    {
        .version = "2.1.1",
        .date = "2026-11-27",
        .at = "2026-11-27T17:51:41Z",
        .intro = "news.2_1_1.intro",
        .items = {"news.2_1_1.mirrors", "news.2_1_1.inside", "news.2_1_1.timers", "news.2_1_1.queues"},
        .size = ReleaseSize{.lines = 409156, .code = 186752, .tests = 41105, .i18n = 86122, .bytes = 46217023},
    },
    {
        .version = "2.1.0",
        .date = "2026-11-25",
        .at = "2026-11-25T22:15:24Z",
        .intro = "news.2_1_0.intro",
        .items = {"news.2_1_0.walk", "news.2_1_0.weather", "news.2_1_0.transit", "news.2_1_0.roads", "news.2_1_0.traffic",
                  "news.2_1_0.fuel", "news.2_1_0.learn", "news.2_1_0.watch", "news.2_1_0.regions", "news.2_1_0.sdl"},
        .size = ReleaseSize{.lines = 408200, .code = 186695, .tests = 40575, .i18n = 85832, .bytes = 46111036},
    },
    {
        .version = "2.0.0",
        .date = "2026-11-24",
        .at = "",
        .intro = "news.2_0_0.intro",
        .items = {"news.2_0_0.regions", "news.2_0_0.map", "news.2_0_0.aerial", "news.2_0_0.later"},
        .size = ReleaseSize{.lines = 298269, .code = 132370, .tests = 29165, .i18n = 85194, .bytes = 30847343},
    },
    {
        .version = "1.7.7",
        .date = "2026-11-23",
        .at = "",
        .items = {"news.1_7_7.regions", "news.1_7_7.archive", "news.1_7_7.controls"},
        .size = ReleaseSize{.lines = 300492, .code = 169557, .tests = 28963, .i18n = 70478, .bytes = 22064866, .maps = 17437101391.0},
    },
    {
        .version = "1.7.6",
        .date = "2026-11-22",
        .at = "",
        .items = {"news.1_7_6.tabs", "news.1_7_6.grass", "news.1_7_6.fixes"},
        .size = ReleaseSize{.lines = 300166, .code = 169416, .tests = 28891, .i18n = 70366, .bytes = 22014920, .maps = 5105667711.0},
    },
    {
        .version = "1.7.5",
        .date = "2026-11-22",
        .at = "",
        .items = {"news.1_7_5.steer", "news.1_7_5.mobile", "news.1_7_5.autopilot", "news.1_7_5.map", "news.1_7_5.windscreen", "news.1_7_5.more"},
        .size = ReleaseSize{.lines = 299418, .code = 169048, .tests = 28801, .i18n = 70114, .bytes = 21957983, .maps = 2835708591.0},
    },
    {
        .version = "1.7.4",
        .date = "2026-11-21",
        .at = "2026-11-21T19:27:22Z",
        .items = {"news.1_7_4.regions", "news.1_7_4.geo"},
        .size = ReleaseSize{.lines = 291468, .code = 164259, .tests = 28692, .i18n = 69806, .bytes = 21866704, .maps = 2835708591.0},
    },
    {
        .version = "1.7.3",
        .date = "2026-11-20",
        .at = "2026-11-20T22:43:21Z",
        .items = {"news.1_7_3.hesse", "news.1_7_3.devmap", "news.1_7_3.baunatal", "news.1_7_3.parts"},
        .size = ReleaseSize{.lines = 286597, .code = 161144, .tests = 28244, .i18n = 69554, .bytes = 21425876, .maps = 2835708591.0},
    },
    {
        .version = "1.7.2",
        .date = "2026-11-19",
        .at = "2026-11-19T12:23:10Z",
        .items = {"news.1_7_2.limiter", "news.1_7_2.drive", "news.1_7_2.turn", "news.1_7_2.bridge", "news.1_7_2.signs"},
        .size = ReleaseSize{.lines = 276212, .code = 155912, .tests = 27790, .i18n = 68826, .bytes = 20784083},
    },
    {
        .version = "1.7.1",
        .date = "2026-11-18",
        .at = "2026-11-18T19:13:54Z",
        .items = {"news.1_7_1.buttons", "news.1_7_1.solid", "news.1_7_1.grip", "news.1_7_1.nomercy"},
        .size = ReleaseSize{.lines = 274615, .code = 155256, .tests = 27407, .i18n = 68602, .bytes = 20688217},
    },
    {
        .version = "1.7.0",
        .date = "2026-11-18",
        .at = "2026-11-18T14:09:01Z",
        .items = {"news.1_7_0.streets", "news.1_7_0.learn", "news.1_7_0.crossings", "news.1_7_0.together", "news.1_7_0.history", "news.1_7_0.green", "news.1_7_0.watch", "news.1_7_0.arcade", "news.1_7_0.foot", "news.1_7_0.camera", "news.1_7_0.voices", "news.1_7_0.lessons", "news.1_7_0.moped", "news.1_7_0.view", "news.1_7_0.more"},
        .size = ReleaseSize{.lines = 274107, .code = 155088, .tests = 27322, .i18n = 68406, .bytes = 20610381},
    },
    {
        .version = "1.6.0",
        .date = "2026-11-17",
        .at = "2026-11-17T19:31:07Z",
        .items = {"news.1_6_0.town", "news.1_6_0.transit", "news.1_6_0.versions", "news.1_6_0.routes", "news.1_6_0.spawn", "news.1_6_0.forklift", "news.1_6_0.camera", "news.1_6_0.pause", "news.1_6_0.faster", "news.1_6_0.more"},
        .size = ReleaseSize{.lines = 203374, .code = 117529, .tests = 19831, .i18n = 47472, .bytes = 14433371},
    },
    {
        .version = "1.5.0",
        .date = "2026-11-17",
        .at = "2026-11-17T12:19:15Z",
        .items = {"news.1_5_0.vehicles", "news.1_5_0.doors", "news.1_5_0.night", "news.1_5_0.weather", "news.1_5_0.traffic", "news.1_5_0.change", "news.1_5_0.watch", "news.1_5_0.layers", "news.1_5_0.search", "news.1_5_0.favourites", "news.1_5_0.autopilot", "news.1_5_0.plane", "news.1_5_0.foot", "news.1_5_0.touch", "news.1_5_0.loading", "news.1_5_0.lights", "news.1_5_0.more"},
        .size = ReleaseSize{.lines = 189544, .code = 110831, .tests = 17412, .i18n = 43969, .bytes = 13582443},
    },
    {
        .version = "1.4.0",
        .date = "2026-11-17",
        .at = "2026-11-17T01:52:42Z",
        .items = {"news.1_4_0.menu", "news.1_4_0.cranes", "news.1_4_0.theory", "news.1_4_0.traffic", "news.1_4_0.weather", "news.1_4_0.arcade", "news.1_4_0.services", "news.1_4_0.signs", "news.1_4_0.plane", "news.1_4_0.maps", "news.1_4_0.transit", "news.1_4_0.cockpit", "news.1_4_0.sounds", "news.1_4_0.autopilot", "news.1_4_0.more"},
        .size = ReleaseSize{.lines = 169889, .code = 100504, .tests = 15781, .i18n = 36303, .bytes = 12176900},
    },
    {
        .version = "1.3.0",
        .date = "2026-11-16",
        .at = "2026-11-16T20:14:29Z",
        .items = {"news.1_3_0.menu", "news.1_3_0.replay", "news.1_3_0.timetables", "news.1_3_0.busLines", "news.1_3_0.pantograph", "news.1_3_0.coupled", "news.1_3_0.figure", "news.1_3_0.models"},
        .size = ReleaseSize{.lines = 104005, .code = 58190, .tests = 7255, .i18n = 21414, .bytes = 8605566},
    },
    {
        .version = "1.2.0",
        .date = "2026-11-16",
        .at = "2026-11-16T17:58:01Z",
        .items = {"news.1_2_0.plane", "news.1_2_0.onFoot", "news.1_2_0.stops", "news.1_2_0.tramLines", "news.1_2_0.busLine", "news.1_2_0.powers", "news.1_2_0.motorcycle", "news.1_2_0.farView", "news.1_2_0.tours", "news.1_2_0.loading", "news.1_2_0.carModel", "news.1_2_0.fixes"},
        .size = ReleaseSize{.lines = 95708, .code = 52650, .tests = 6129, .i18n = 19927, .bytes = 8141406},
    },
    {
        .version = "1.1.0",
        .date = "2026-11-16",
        .at = "2026-11-16T12:26:20Z",
        .items = {"news.1_1_0.tram", "news.1_1_0.classes", "news.1_1_0.graphics", "news.1_1_0.screen", "news.1_1_0.wheels", "news.1_1_0.onFoot"},
        .size = ReleaseSize{.lines = 77236, .code = 38011, .tests = 4879, .i18n = 17422, .bytes = 7180308},
    },
    {
        .version = "1.0.0",
        .date = "2026-11-16",
        .at = "2026-11-16T10:37:55Z",
        .intro = "news.1_0_0.intro",
        .items = {"news.1_0_0.map", "news.1_0_0.rules", "news.1_0_0.instructor", "news.1_0_0.lessons", "news.1_0_0.vehicles", "news.1_0_0.physics", "news.1_0_0.traffic", "news.1_0_0.lights", "news.1_0_0.plan", "news.1_0_0.voice", "news.1_0_0.tours", "news.1_0_0.onFoot", "news.1_0_0.views", "news.1_0_0.start", "news.1_0_0.controls", "news.1_0_0.settings", "news.1_0_0.languages", "news.1_0_0.free"},
        .size = ReleaseSize{.lines = 74044, .code = 36909, .tests = 4727, .i18n = 15508, .bytes = 6945188},
    },
    // the development versions (see above)
    {
        .version = "0.9.0",
        .date = "2026-11-16",
        .at = "2026-11-16T06:07:07+01:00",
        .items = {"news.0_9_0.driver", "news.0_9_0.plan"},
        .size = ReleaseSize{.lines = 67672, .code = 33471, .tests = 3833, .i18n = 13568, .bytes = 6484988},
        .dev = true,
        .commit = "9d378704154fba47b589a103f42b877b5cabdc19",
    },
    {
        .version = "0.8.0",
        .date = "2026-11-16",
        .at = "2026-11-16T04:12:24+01:00",
        .items = {"news.0_8_0.camera", "news.0_8_0.tours", "news.0_8_0.plan", "news.0_8_0.map", "news.0_8_0.lanes", "news.0_8_0.driver", "news.0_8_0.phone"},
        .size = ReleaseSize{.lines = 67631, .code = 33433, .tests = 3830, .i18n = 13568, .bytes = 6482369},
        .dev = true,
        .commit = "3420ad042e1da1fe9bb33d16da323a9c6c60dfa7",
    },
    {
        .version = "0.7.0",
        .date = "2026-11-15",
        .at = "2026-11-15T21:22:11+01:00",
        .items = {"news.0_7_0.kassel", "news.0_7_0.trams", "news.0_7_0.truck", "news.0_7_0.demo", "news.0_7_0.bigmap", "news.0_7_0.camera", "news.0_7_0.driving", "news.0_7_0.cockpit", "news.0_7_0.log", "news.0_7_0.more"},
        .size = ReleaseSize{.lines = 59966, .code = 27572, .tests = 2776, .i18n = 12868, .bytes = 6096113},
        .dev = true,
        .commit = "ff37c5deaf41f155446a6061fbe4287c6e992d31",
    },
    {
        .version = "0.6.0",
        .date = "2026-11-15",
        .at = "2026-11-15T10:43:33+01:00",
        .items = {"news.0_6_0.languages", "news.0_6_0.script", "news.0_6_0.fallback"},
        .size = ReleaseSize{.lines = 48123, .code = 20268, .tests = 1846, .i18n = 9465, .bytes = 4316027},
        .dev = true,
        .commit = "408014bcac92832396f372301a043d8fd6068720",
    },
    {
        .version = "0.5.0",
        .date = "2026-11-15",
        .at = "2026-11-15T09:09:29+01:00",
        .items = {"news.0_5_0.touch", "news.0_5_0.taps", "news.0_5_0.address", "news.0_5_0.notices", "news.0_5_0.keys"},
        .size = ReleaseSize{.lines = 38426, .code = 19954, .tests = 1653, .i18n = 415, .bytes = 3461749},
        .dev = true,
        .commit = "1c08919d4314825386acd4b07fabf406b3d20aeb",
    },
    {
        .version = "0.4.0",
        .date = "2026-11-15",
        .at = "2026-11-15T07:23:09+01:00",
        .items = {"news.0_4_0.reality", "news.0_4_0.own", "news.0_4_0.links"},
        .size = ReleaseSize{.lines = 37037, .code = 18878, .tests = 1422, .i18n = 371, .bytes = 3233331},
        .dev = true,
        .commit = "578e3973591203f0132fbef42d9fadd8b578d5e3",
    },
    {
        .version = "0.3.0",
        .date = "2026-11-15",
        .at = "2026-11-15T02:58:04+01:00",
        .items = {"news.0_3_0.brakes", "news.0_3_0.rules", "news.0_3_0.lanes", "news.0_3_0.mirrors", "news.0_3_0.signs"},
        .size = ReleaseSize{.lines = 33868, .code = 16853, .tests = 1006, .i18n = 336, .bytes = 3008656},
        .dev = true,
        .commit = "633e0cafe1735b1da5cd7270f21739f620fc5431",
    },
    {
        .version = "0.2.0",
        .date = "2026-11-15",
        .at = "2026-11-15T01:26:33+01:00",
        .items = {"news.0_2_0.signs", "news.0_2_0.icon"},
        .size = ReleaseSize{.lines = 33048, .code = 16646, .tests = 854, .i18n = 325, .bytes = 2880347},
        .dev = true,
        .commit = "0e593a7e00463f0648b4b5bbee571bd76a503b5b",
    },
    {
        .version = "0.1.0",
        .date = "2026-11-15",
        .at = "2026-11-15T01:22:00+01:00",
        .intro = "news.0_1_0.intro",
        .items = {"news.0_1_0.map", "news.0_1_0.rules", "news.0_1_0.car", "news.0_1_0.cockpit", "news.0_1_0.instructor", "news.0_1_0.lessons", "news.0_1_0.traffic", "news.0_1_0.controls", "news.0_1_0.free"},
        .size = ReleaseSize{.lines = 32417, .code = 16646, .tests = 854, .i18n = 325, .bytes = 2466845},
        .dev = true,
        .commit = "5b6ddc7d47e47f1db2aeb63fc30b756bad21a5ac",
    },
};

/**
 * The words of news.size for a version, in the number format of `locale`:
 * all lines in full ("203,374"), the parts short ("118K"), the bytes in MB
 * ("14.4 MB") – and the additional maps of the repository, counted apart
 * ("2.4 GB of map parts"), because they are data, not the game.
 * (lines, code, tests, texts, bytes, maps – each with its word: what tr() fills the text with.)
 */
std::vector<std::pair<std::string, std::string>> sizeWords(const ReleaseSize& s, const std::string& locale = "en");

/** the version running now */
inline const std::string VERSION = RELEASES[0].version;

/**
 * Should "What's new" be shown by itself now?  Once after an update, to
 * whoever had played an earlier version (someone who comes for the first
 * time has no use for a list of changes).  `played`: there are settings of
 * an earlier visit.  (`store`: null – without storage: never.)
 */
bool newsDue(bool played, KeyValueStore* store = &plat::localStorage());

}  // namespace fs
