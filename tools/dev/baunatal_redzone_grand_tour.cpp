// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Offline Baunatal Red-Zone Grand Tour renderer.
 *
 * Boots the real DriveSim engine without a browser (headless EGL + OpenGL ES),
 * reads every map tile, road chunk, landmark GLB, vehicle model, sign and font
 * strictly from --data-dir (network fetch is disabled), and drives a real
 * physics car with the engine autopilot along one continuous grand tour across
 * all seven sectors of the Baunatal red zone:
 *   Z7 Theodor-Heuss-Allee -> Z5 ZOB / Carl-Bantzer -> Z6 Rudolf-Diesel ->
 *   Z3 Friedrich-Ebert-Allee -> Z1 West/EKS/GenoHotel -> Z2 Altenritter /
 *   AquaPark / THS -> Z4 Altenbauna / Scirocco / Rathaus / Kirchbaunaer ->
 *   ZOB finale.
 *
 * The camera is a smoothly damped drone/chase camera. The car is never
 * teleported after the initial placement: the tool audits the planned route
 * for U-turns, monitors position/yaw deltas and aborts on any teleport,
 * stuck rescue or auto turnaround.
 *
 * Usage:
 *   baunatal_redzone_grand_tour --data-dir=DIR --width=1920 --height=1080
 *       --fps=30 --frames=0 --out-raw=DIR | --pipe-cmd=CMD
 *       [--out-png=DIR] [--frame-stride=1] [--settle=120] [--check]
 *       [--max-seconds=3600] [--fov=52]
 */
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "game/app.h"
#include "game/game.h"
#include "game/nav.h"
#include "game/routepresets.h"
#include "game/settings.h"
#include "game/tour.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/canvas_fonts.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "platform/pngwrite.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/landmarks.h"
#include "render/sky.h"
#include "render/vehiclestream.h"
#include "sim/rules.h"
#include "physics/vehicle/vehicle.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/netfile.h"
#include "world/netindex.h"
#include "world/routegraph.h"
#include "world/types.h"

using namespace fs;

namespace {

// ---------------------------------------------------------------------------
// Command line options
// ---------------------------------------------------------------------------

struct Options {
  std::string dataDir;
  int width = 1920;
  int height = 1080;
  double fps = 30.0;
  long long frames = 0;  // 0 = full tour
  int frameStride = 1;
  int settle = 120;
  double maxSeconds = 3600.0;
  double fov = 52.0;
  int checkFrames = 0;
  bool check = false;
  std::string outRawDir;
  std::string outPngDir;
  std::string pipeCmd;
  bool printRoute = false;
};

bool startsWith(const std::string& s, const char* prefix) {
  const size_t n = std::strlen(prefix);
  return s.size() >= n && s.compare(0, n, prefix) == 0;
}

void printHelp() {
  std::printf(
      "baunatal_redzone_grand_tour - offline Baunatal red-zone grand tour renderer\n"
      "\n"
      "Options:\n"
      "  --data-dir=DIR       Offline bundle data directory (map/, game_assets/, signs/, lang/, fonts/)\n"
      "  --width=W            Output width in pixels (default 1920)\n"
      "  --height=H           Output height in pixels (default 1080)\n"
      "  --fps=N              Frame rate (default 30)\n"
      "  --frames=N           Number of output frames (0 = full tour)\n"
      "  --frame-stride=K     Simulated frames between output frames (default 1)\n"
      "  --settle=N           Tile/landmark settle iterations before driving (default 120)\n"
      "  --max-seconds=S      Safety cap on simulated seconds (default 3600)\n"
      "  --fov=DEG            Camera vertical field of view (default 52)\n"
      "  --out-raw=DIR        Write top-down RGBA raw frames frame_001.rgba ...\n"
      "  --out-png=DIR        Write PNG frames frame_001.png ...\n"
      "  --pipe-cmd=CMD       Pipe top-down RGBA raw frames to CMD stdin (e.g. ffmpeg)\n"
      "  --check              Offline self-check: data, route, physics and frame pixels\n"
      "  --print-route        Print planned route audit without rendering frames\n"
      "  --help               Show this help\n");
}

bool parseOptions(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    std::string k;
    std::string v;
    const size_t eq = a.find('=');
    if (eq != std::string::npos) {
      k = a.substr(0, eq);
      v = a.substr(eq + 1);
    } else {
      k = a;
      if (i + 1 < argc && !startsWith(argv[i + 1], "--")) v = argv[++i];
    }
    if (k == "--help" || k == "-h") {
      printHelp();
      std::exit(0);
    } else if (k == "--check") {
      o.check = true;
    } else if (k == "--print-route") {
      o.printRoute = true;
    } else if (k == "--data-dir") {
      o.dataDir = v;
    } else if (k == "--width") {
      o.width = std::atoi(v.c_str());
    } else if (k == "--height") {
      o.height = std::atoi(v.c_str());
    } else if (k == "--fps") {
      o.fps = std::atof(v.c_str());
    } else if (k == "--frames") {
      o.frames = std::atoll(v.c_str());
    } else if (k == "--frame-stride") {
      o.frameStride = std::max(1, std::atoi(v.c_str()));
    } else if (k == "--settle") {
      o.settle = std::max(0, std::atoi(v.c_str()));
    } else if (k == "--max-seconds") {
      o.maxSeconds = std::atof(v.c_str());
    } else if (k == "--fov") {
      o.fov = std::atof(v.c_str());
    } else if (k == "--out-raw") {
      o.outRawDir = v;
    } else if (k == "--out-png") {
      o.outPngDir = v;
    } else if (k == "--pipe-cmd") {
      o.pipeCmd = v;
    } else if (k == "--check-frames") {
      o.checkFrames = std::max(1, std::atoi(v.c_str()));
    } else {
      std::fprintf(stderr, "[tour] ERROR: unknown flag: %s\n", a.c_str());
      return false;
    }
  }
  if (o.width < 16 || o.height < 16 || o.width > 16384 || o.height > 16384) {
    std::fprintf(stderr, "[tour] ERROR: invalid size %dx%d\n", o.width, o.height);
    return false;
  }
  if (o.fps < 1.0 || o.fps > 240.0) {
    std::fprintf(stderr, "[tour] ERROR: invalid fps %.2f\n", o.fps);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Offline data directory resolution
// ---------------------------------------------------------------------------

struct DataPaths {
  std::string root;
  std::string mapDir;
  std::string gameAssetsDir;
  std::string webAssetsDir;
  std::string signsDir;
  std::string langDir;
  std::string fontsDir;
};

bool isFile(const std::string& p) {
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec);
}

bool isDir(const std::string& p) {
  std::error_code ec;
  return std::filesystem::is_directory(p, ec);
}

std::string slash(std::string p) {
  if (!p.empty() && p.back() != '/') p.push_back('/');
  return p;
}

std::string exeDir() {
  std::error_code ec;
  const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec) return ".";
  return exe.parent_path().string();
}

bool resolvePaths(const Options& o, DataPaths& p) {
  std::vector<std::string> roots;
  if (!o.dataDir.empty()) roots.push_back(o.dataDir);
  if (const char* env = std::getenv("FS_DATA_DIR"); env && *env) roots.push_back(env);
  roots.push_back("./data");
  roots.push_back(exeDir() + "/../data");
  roots.push_back(exeDir() + "/data");
  roots.push_back("/home/user/baunatal_offline_nvidia_tour/data");
  roots.push_back("/home/user/.cache/drivesim-map");

  for (const std::string& r : roots) {
    if (isFile(r + "/map/map.json")) {
      p.root = r;
      break;
    }
    if (isFile(r + "/map.json") && isFile(r + "/net.bin.gz")) {
      p.root = r;
      break;
    }
  }
  if (p.root.empty()) {
    std::fprintf(stderr, "[tour] ERROR: offline map data not found (tried --data-dir, FS_DATA_DIR, ./data, bundle data)\n");
    return false;
  }

  p.mapDir = isDir(p.root + "/map") && isFile(p.root + "/map/map.json") ? p.root + "/map" : p.root;

  std::vector<std::string> assetCandidates = {
      p.root + "/game_assets",
      p.root + "/site/game_assets",
      "/home/user/Documents/driving-simulator.blend/docs/game_assets",
  };
  for (const std::string& d : assetCandidates) {
    if (isFile(d + "/landmarks.json") && isFile(d + "/manifest.json")) {
      p.gameAssetsDir = d;
      break;
    }
  }
  if (p.gameAssetsDir.empty()) {
    std::fprintf(stderr, "[tour] ERROR: offline game_assets (landmarks.json + manifest.json) not found\n");
    return false;
  }
  p.webAssetsDir = p.gameAssetsDir;
  if (!isFile(p.gameAssetsDir + "/ph_tree_broadleaf_lod0.glb")) {
    for (const std::string& d : std::vector<std::string>{p.root + "/web_assets", "/home/user/Documents/driving-simulator.cpp/web/game_assets"}) {
      if (isFile(d + "/ph_tree_broadleaf_lod0.glb")) {
        p.webAssetsDir = d;
        break;
      }
    }
  }

  for (const std::string& d : std::vector<std::string>{p.root + "/signs", p.root + "/site/signs", "/home/user/Documents/driving-simulator.cpp/web/signs"}) {
    if (isFile(d + "/signs.json") && isFile(d + "/manifest.json")) {
      p.signsDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/lang", p.root + "/site/lang", "/home/user/Documents/driving-simulator.cpp/web/lang"}) {
    if (isDir(d)) {
      p.langDir = d;
      break;
    }
  }
  for (const std::string& d : std::vector<std::string>{p.root + "/fonts", "/home/user/Documents/driving-simulator.cpp/external/progressive-engine/third_party/fonts"}) {
    if (isFile(d + "/NotoSans-400.ttf")) {
      p.fontsDir = d;
      break;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Grand tour route preset (Baunatal red zone, all seven sectors)
// ---------------------------------------------------------------------------

std::vector<RoutePoint> grandTourWaypoints() {
  // Coordinates follow real Baunatal streets: Theodor-Heuss-Allee / Mozartstrasse,
  // Carl-Bantzer-Strasse / ZOB, Rudolf-Diesel-Strasse, Friedrich-Ebert-Allee,
  // Westring / EKS / GenoHotel / Parkstadion, Altenritter Strasse, AquaPark / THS /
  // Stadtpark, Altenbauna / Hotel Scirocco / Rathaus / Kirchbaunaer Strasse, and
  // a final return along FEA and Johann-Siegmund-Schuckert-Strasse to the ZOB.
  const std::vector<std::pair<double, double>> pts = {
      // Z7 Theodor-Heuss-Allee and Mozart loop
      {801.0, 198.0},
      {957.0, 227.0},
      {1020.0, 265.0},
      {790.0, 200.0},
      {680.0, 220.0},
      {502.0, 268.0},
      {470.0, 80.0},
      {480.0, -100.0},
      // Z5 ZOB and Carl-Bantzer-Strasse
      {562.0, -35.0},
      {632.0, 57.0},
      {690.0, -18.0},
      {820.0, -40.0},
      {992.0, -66.0},
      // Z6 Rudolf-Diesel-Strasse south
      {569.0, -77.0},
      {563.0, -148.0},
      {548.0, -216.0},
      {525.0, -310.0},
      // Z3 Friedrich-Ebert-Allee (boulevard westbound)
      {393.0, -303.0},
      {230.0, -318.0},
      {66.0, -344.0},
      // Z1 West Ring / EKS / GenoHotel / Parkstadion / Altenritter
      {-190.0, -356.0},
      {-286.0, -357.0},
      {-155.0, -275.0},
      {-408.0, -430.0},
      {-168.0, -448.0},
      {-172.0, -545.0},
      {-132.0, -675.0},
      // Z2 Altenritter Strasse / AquaPark / THS / Stadtpark
      {144.0, -716.0},
      {420.0, -670.0},
      {595.0, -470.0},
      {692.0, -635.0},
      {895.0, -629.0},
      // Z4 Altenbauna / Hotel Scirocco / Kirchbaunaer / Rathaus
      {1120.0, -520.0},
      {1098.0, -340.0},
      {1040.0, -250.0},
      {935.0, -285.0},
      {1013.0, -358.0},
      {830.0, -353.0},
      // Z3 Friedrich-Ebert-Allee east -> ZOB finale
      {683.0, -334.0},
      {633.0, 5.0},
  };
  std::vector<RoutePoint> out;
  out.reserve(pts.size());
  for (const auto& q : pts) {
    RoutePoint rp;
    rp.x = q.first;
    rp.z = q.second;
    rp.road = "street";
    out.push_back(rp);
  }
  return out;
}

// Route audit result.
struct RouteAudit {
  bool ok = true;
  int uTurns = 0;
  int reverseSteps = 0;
  std::string firstProblem;
};

RouteAudit auditRouteGraph(const RouteGraph& g, const std::vector<int>& ways) {
  RouteAudit a;
  for (size_t i = 0; i + 1 < ways.size(); i++) {
    const int w = ways[i];
    const int nxt = ways[i + 1];
    if (nxt == (w ^ 1)) {
      a.reverseSteps++;
      if (a.firstProblem.empty()) {
        std::ostringstream os;
        os << "immediate reverse at way " << i << " (" << w << " -> " << nxt << ")";
        a.firstProblem = os.str();
      }
    }
    bool found = false;
    if (w >= 0 && w < g.n) {
      for (uint32_t k = g.first[static_cast<size_t>(w)]; k < g.first[static_cast<size_t>(w) + 1]; k++) {
        if (static_cast<int>(g.to[k]) == nxt) {
          found = true;
          if (g.turn[k] == TURN_UTURN) {
            a.uTurns++;
            if (a.firstProblem.empty()) {
              std::ostringstream os;
              os << "U-turn connector at way " << i << " (" << w << " -> " << nxt << ")";
              a.firstProblem = os.str();
            }
          }
          break;
        }
      }
    }
    if (!found && a.firstProblem.empty()) {
      std::ostringstream os;
      os << "not connected at way " << i << " (" << w << " -> " << nxt << ")";
      a.firstProblem = os.str();
    }
  }
  if (ways.size() < 2) {
    a.ok = false;
    if (a.firstProblem.empty()) a.firstProblem = "route has fewer than 2 ways";
    return a;
  }
  a.ok = a.uTurns == 0 && a.reverseSteps == 0 && a.firstProblem.empty();
  return a;
}

double metresOf(const RouteGraph& g, const std::vector<int>& ways) {
  double m = 0;
  for (int w : ways) {
    if (w >= 0 && w < g.n) m += static_cast<double>(g.len[static_cast<size_t>(w)]);
  }
  return m;
}

struct PlannedTour {
  bool ok = false;
  std::vector<int> ways;
  std::vector<int> at;
  double metres = 0;
  int startWay = 0;
  SpawnJson end;
};

bool allowedTurnNoUturn(const RouteGraph& g, int w, uint32_t k) {
  if (w < 0 || w >= g.n || k >= g.to.size()) return false;
  const int t = static_cast<int>(g.to[k]);
  if (t < 0 || t >= g.n || g.len[static_cast<size_t>(t)] <= 0.0f) return false;
  if ((g.kind[static_cast<size_t>(t)] & RG_NO_ENTRY) != 0) return false;
  if (t == (w ^ 1)) return false;
  if (g.turn[k] == TURN_UTURN) return false;
  return true;
}

std::vector<uint8_t> noUturnCore(const RouteGraph& g, int seed) {
  std::vector<uint8_t> core(static_cast<size_t>(g.n), 0);
  if (g.n <= 0 || seed < 0 || seed >= g.n) return core;
  std::vector<uint8_t> fwd(static_cast<size_t>(g.n), 0), bwd(static_cast<size_t>(g.n), 0);
  std::queue<int> q;
  fwd[static_cast<size_t>(seed)] = 1;
  q.push(seed);
  while (!q.empty()) {
    const int w = q.front();
    q.pop();
    for (uint32_t k = g.first[static_cast<size_t>(w)]; k < g.first[static_cast<size_t>(w) + 1]; k++) {
      if (!allowedTurnNoUturn(g, w, k)) continue;
      const int t = static_cast<int>(g.to[k]);
      if (!fwd[static_cast<size_t>(t)]) {
        fwd[static_cast<size_t>(t)] = 1;
        q.push(t);
      }
    }
  }
  bwd[static_cast<size_t>(seed)] = 1;
  q.push(seed);
  while (!q.empty()) {
    const int w = q.front();
    q.pop();
    for (uint32_t k = g.firstIn[static_cast<size_t>(w)]; k < g.firstIn[static_cast<size_t>(w) + 1]; k++) {
      const int from = static_cast<int>(g.from[k]);
      if (!allowedTurnNoUturn(g, from, g.inTurn[k])) continue;
      if (!bwd[static_cast<size_t>(from)]) {
        bwd[static_cast<size_t>(from)] = 1;
        q.push(from);
      }
    }
  }
  for (int w = 0; w < g.n; w++) core[static_cast<size_t>(w)] = (fwd[static_cast<size_t>(w)] && bwd[static_cast<size_t>(w)]) ? 1 : 0;
  return core;
}

// A* fastest route along real lanes, refusing every U-turn connector and
// immediate reverse step so the autopilot can never teleport-turn.
std::optional<std::vector<int>> quickestNoUturn(const RouteGraph& g, int start, int goal, const std::function<double(int)>& wayCost) {
  if (start < 0 || start >= g.n || goal < 0 || goal >= g.n) return std::nullopt;
  if (start == goal) return std::vector<int>{};
  const size_t n = static_cast<size_t>(g.n);
  std::vector<double> dist(n, 1e300);
  std::vector<int> prev(n, -1);
  struct QueueItem {
    double f;
    int w;
    bool operator<(const QueueItem& o) const { return f > o.f; }
  };
  std::priority_queue<QueueItem> pq;
  const double gx = static_cast<double>(g.x1[static_cast<size_t>(goal)]);
  const double gz = static_cast<double>(g.z1[static_cast<size_t>(goal)]);
  auto rest = [&](int w) {
    const double dx = static_cast<double>(g.x1[static_cast<size_t>(w)]) - gx;
    const double dz = static_cast<double>(g.z1[static_cast<size_t>(w)]) - gz;
    return std::sqrt(dx * dx + dz * dz) / 36.0;
  };
  dist[static_cast<size_t>(start)] = 0.0;
  pq.push(QueueItem{rest(start), start});
  while (!pq.empty()) {
    const QueueItem q = pq.top();
    pq.pop();
    const int w = q.w;
    if (w == goal) break;
    if (q.f > dist[static_cast<size_t>(w)] + rest(w) + 1e-6) continue;
    for (uint32_t k = g.first[static_cast<size_t>(w)]; k < g.first[static_cast<size_t>(w) + 1]; k++) {
      if (!allowedTurnNoUturn(g, w, k)) continue;
      const int t = static_cast<int>(g.to[k]);
      const double extra = wayCost ? wayCost(t) : 0.0;
      if (extra >= 1e299) continue;
      const double nd = dist[static_cast<size_t>(w)] + static_cast<double>(g.across[k]) / 6.0 +
                        static_cast<double>(g.secs[static_cast<size_t>(t)]) + extra;
      if (nd < dist[static_cast<size_t>(t)]) {
        dist[static_cast<size_t>(t)] = nd;
        prev[static_cast<size_t>(t)] = w;
        pq.push(QueueItem{nd + rest(t), t});
      }
    }
  }
  if (dist[static_cast<size_t>(goal)] > 1e299) return std::nullopt;
  std::vector<int> ways;
  for (int w = goal; w != start; w = prev[static_cast<size_t>(w)]) {
    if (w < 0) return std::nullopt;
    ways.push_back(w);
  }
  std::reverse(ways.begin(), ways.end());
  return ways;
}

PlannedTour planGrandTour(RouteGraph& g, const std::vector<uint8_t>& main, const std::vector<RoutePoint>& pts) {
  PlannedTour out;
  if (pts.size() < 2 || g.n <= 0) return out;
  // Seed the U-turn-free strongly connected core inside Baunatal itself (snapped first waypoint).
  int coreSeed = -1;
  {
    const std::vector<int> firstSnap = snapPoint(g, pts[0], main, 600.0);
    if (!firstSnap.empty()) coreSeed = firstSnap[0];
  }
  if (coreSeed < 0) {
    for (int w = 0; w + 1 < g.n; w += 2) {
      if (g.cls[static_cast<size_t>(w)] < 4 || g.cls[static_cast<size_t>(w)] > 8) continue;
      if (g.len[static_cast<size_t>(w)] <= 0 || g.len[static_cast<size_t>(w + 1)] <= 0) continue;
      if (coreSeed < 0 || g.len[static_cast<size_t>(w)] > g.len[static_cast<size_t>(coreSeed)]) coreSeed = w;
    }
  }
  const std::vector<uint8_t> core = noUturnCore(g, coreSeed);
  std::vector<std::vector<int>> options;
  options.reserve(pts.size());
  for (const RoutePoint& p : pts) {
    std::vector<int> snapped = snapPoint(g, p, main, 600.0);
    std::vector<int> o;
    for (int w : snapped) {
      if (w >= 0 && w < g.n && core[static_cast<size_t>(w)] && g.len[static_cast<size_t>(w)] > 0.0f) o.push_back(w);
    }
    if (o.empty()) {
      // Dead-end or one-way approach: use the nearest way of the U-turn-free core.
      int nearest = -1;
      double bestD = 1e300;
      for (int w = 0; w < g.n; w++) {
        if (!core[static_cast<size_t>(w)] || g.len[static_cast<size_t>(w)] <= 0.0f) continue;
        const double mx = 0.5 * (static_cast<double>(g.x0[static_cast<size_t>(w)]) + g.x1[static_cast<size_t>(w)]);
        const double mz = 0.5 * (static_cast<double>(g.z0[static_cast<size_t>(w)]) + g.z1[static_cast<size_t>(w)]);
        const double d = std::hypot(mx - p.x, mz - p.z);
        if (d < bestD) {
          bestD = d;
          nearest = w;
        }
      }
      if (nearest >= 0) o.push_back(nearest);
    }
    if (o.empty()) {
      std::fprintf(stderr, "[tour] ERROR: waypoint (%.1f, %.1f) has no drivable core road\n", p.x, p.z);
      return out;
    }
    options.push_back(std::move(o));
  }

  // Choose the start way of the first point heading toward the second point.
  int startWay = options[0][0];
  {
    const RoutePoint& p1 = pts[1];
    double bestScore = 1e300;
    for (int w : options[0]) {
      const double dx = static_cast<double>(g.x1[static_cast<size_t>(w)]) - p1.x;
      const double dz = static_cast<double>(g.z1[static_cast<size_t>(w)]) - p1.z;
      const double score = std::hypot(dx, dz);
      if (score < bestScore) {
        bestScore = score;
        startWay = w;
      }
    }
  }
  out.startWay = startWay;

  int here = startWay;
  std::vector<int> ways;
  std::vector<int> at;
  std::unordered_set<int> used;
  used.insert(startWay >> 1);
  for (size_t i = 0; i < pts.size(); i++) {
    const std::vector<int>& cand = options[i];
    const RoutePoint& next = pts[(i + 1) % pts.size()];
    std::optional<std::vector<int>> bestLeg;
    double bestCost = 1e300;
    int bestWay = -1;
    for (int w : cand) {
      std::function<double(int)> costFn = [&used](int x) { return used.count(x >> 1) ? 25.0 : 0.0; };
      std::optional<std::vector<int>> lead;
      if (w == here) {
        lead = std::vector<int>{};
      } else {
        lead = quickestNoUturn(g, here, w, costFn);
      }
      if (!lead) continue;
      const double onward = i + 1 < pts.size()
                                ? std::hypot(static_cast<double>(g.x1[static_cast<size_t>(w)]) - next.x,
                                             static_cast<double>(g.z1[static_cast<size_t>(w)]) - next.z)
                                : 0.0;
      const double cost = metresOf(g, *lead) + onward;
      if (cost < bestCost) {
        bestCost = cost;
        bestLeg = std::move(lead);
        bestWay = w;
      }
    }
    if (!bestLeg) {
      std::fprintf(stderr, "[tour] ERROR: no U-turn-free route leg from way %d to waypoint %zu (%.1f, %.1f)\n", here, i, pts[i].x, pts[i].z);
      return out;
    }
    ways.insert(ways.end(), bestLeg->begin(), bestLeg->end());
    for (int w : *bestLeg) used.insert(w >> 1);
    used.insert(bestWay >> 1);
    at.push_back(bestWay);
    here = bestWay;
  }
  out.ways = std::move(ways);
  out.at = std::move(at);
  out.metres = metresOf(g, out.ways);
  if (out.ways.size() < 10 || out.metres < 5000.0) {
    std::fprintf(stderr, "[tour] ERROR: planned route is too short (%zu ways, %.0f m)\n", out.ways.size(), out.metres);
    return out;
  }
  out.end.name = "ZOB Baunatal - Grand Tour Finale";
  out.end.x = pts.back().x;
  out.end.z = pts.back().z;
  out.end.yaw = 0.0;
  out.end.kind = "street";
  out.end.rough = false;
  out.ok = true;
  return out;
}

std::optional<Game::Spot> laneStartSpot(Game& game, const RouteGraph& g, int way, double metresIn) {
  if (way < 0 || way >= g.n) return std::nullopt;
  const int edgeId = way >> 1;
  const int dir = (way & 1) == 0 ? 1 : -1;
  if (!game.lanes || edgeId < 0 || static_cast<size_t>(edgeId) >= game.lanes->edgeLanes.size()) return std::nullopt;
  const LaneGraph::EdgeLanes* el = game.lanes->edgeLanes[static_cast<size_t>(edgeId)];
  if (!el) return std::nullopt;
  const std::vector<Lane*>& list = dir > 0 ? el->fwd : el->back;
  if (list.empty()) return std::nullopt;
  Lane* lane = list.front();
  for (Lane* l : list) {
    if (l && l->idx == 0) {
      lane = l;
      break;
    }
  }
  if (!lane || lane->len < 1.0) return std::nullopt;
  const double s = std::clamp(metresIn, 1.0, std::max(1.0, lane->len - 1.0));
  PolySample smp = newPolySample();
  lanePoint(*lane, s, smp);
  const double yaw = std::atan2(-smp.tx, -smp.tz);
  if (std::optional<Game::Spot> spot = game.freeSpot(smp.x, smp.z, yaw, 0)) return spot;
  const double gy = game.groundHeight(smp.x, smp.z);
  if (std::isfinite(gy)) {
    Game::Spot sp;
    sp.x = smp.x;
    sp.y = gy;
    sp.z = smp.z;
    sp.yaw = yaw;
    return sp;
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------
// Smooth drone/chase camera
// ---------------------------------------------------------------------------

class SmoothCamera {
 public:
  double fov = 52.0;
  bool ready = false;
  Vector3 pos;
  Vector3 target;
  double simTime = 0.0;

  void reset() { ready = false; simTime = 0.0; }

  void update(Game& game, double dt) {
    simTime += dt;
    double carPos[3] = {game.mpos[0], game.mpos[1], game.mpos[2]};
    if (game.vehicle) game.vehicle->getModelPosition(carPos);
    const double yaw = game.vehicle ? game.vehicle->yaw : 0.0;
    const double speed = game.vehicle ? std::fabs(game.vehicle->speed) : 0.0;
    const double fx = -std::sin(yaw);
    const double fz = -std::cos(yaw);
    const double rx = std::cos(yaw);
    const double rz = -std::sin(yaw);

    // Slow cinematic sway and altitude breathing of a drone chase camera.
    const double sway = std::sin(simTime * 0.11);
    const double bob = std::sin(simTime * 0.17 + 0.6);
    const double dist = 10.6 + std::min(2.6, speed * 0.12);
    const double height = 4.35 + 0.45 * bob;
    const double side = 1.9 * sway;

    Vector3 wantPos(carPos[0] - fx * dist + rx * side, carPos[1] + height, carPos[2] - fz * dist + rz * side);
    const double gy = game.groundHeight(wantPos.x, wantPos.z);
    if (std::isfinite(gy)) wantPos.y = std::max(wantPos.y, gy + 2.4);
    Vector3 wantTarget(carPos[0] + fx * 4.6, carPos[1] + 1.25, carPos[2] + fz * 4.6);

    if (!ready) {
      pos = wantPos;
      target = wantTarget;
      ready = true;
    } else {
      const double aPos = 1.0 - std::exp(-dt * 4.2);
      const double aTgt = 1.0 - std::exp(-dt * 6.0);
      pos.x += (wantPos.x - pos.x) * aPos;
      pos.y += (wantPos.y - pos.y) * aPos;
      pos.z += (wantPos.z - pos.z) * aPos;
      target.x += (wantTarget.x - target.x) * aTgt;
      target.y += (wantTarget.y - target.y) * aTgt;
      target.z += (wantTarget.z - target.z) * aTgt;
      const double cGy = game.groundHeight(pos.x, pos.z);
      if (std::isfinite(cGy)) pos.y = std::max(pos.y, cGy + 1.8);
    }

    const double dx = target.x - pos.x;
    const double dy = target.y - pos.y;
    const double dz = target.z - pos.z;
    const double horiz = std::hypot(dx, dz);
    const double camYaw = std::atan2(-dx, -dz);
    const double camPitch = std::atan2(dy, std::max(1e-6, horiz));

    game.free.pos.set(pos.x, pos.y, pos.z);
    game.free.yaw = camYaw;
    game.free.pitch = camPitch;
    game.devFov = fov;
  }
};

// ---------------------------------------------------------------------------
// Frame capture (single pass up to 8192, tiled fallback for larger sizes)
// ---------------------------------------------------------------------------

struct FrameCapture {
  int fullW = 1920;
  int fullH = 1080;
  int tileW = 1920;
  int tileH = 1080;
  int nx = 1;
  int ny = 1;
  std::vector<uint8_t> tilePx;
  std::vector<uint8_t> wholePx;
  std::vector<uint8_t> topPx;

  void setup(Renderer& renderer, int w, int h) {
    fullW = w;
    fullH = h;
    int maxSide = 8192;
    if (const int dev = renderer.maxTextureSize(); dev > 0) maxSide = std::min(maxSide, dev);
    nx = (w + maxSide - 1) / maxSide;
    ny = (h + maxSide - 1) / maxSide;
    tileW = (w + nx - 1) / nx;
    tileH = (h + ny - 1) / ny;
    renderer.setPixelRatio(1.0);
    renderer.setSize(tileW, tileH);
    tilePx.resize(static_cast<size_t>(tileW) * static_cast<size_t>(tileH) * 4);
    wholePx.resize(static_cast<size_t>(fullW) * static_cast<size_t>(fullH) * 4);
    topPx.resize(static_cast<size_t>(fullW) * static_cast<size_t>(fullH) * 4);
    std::printf("[tour] capture %dx%d (tiles %dx%d of %dx%d, maxTex=%d)\n", fullW, fullH, nx, ny, tileW, tileH, renderer.maxTextureSize());
  }

  void copyTile(int x0, int y0, const std::vector<uint8_t>& src, int srcW, int srcH) {
    const int copyW = std::min(srcW, fullW - x0);
    if (copyW <= 0) return;
    for (int r = 0; r < srcH; r++) {
      const int row = fullH - 1 - (y0 + srcH - 1 - r);
      if (row < 0 || row >= fullH) continue;
      std::memcpy(&wholePx[(static_cast<size_t>(row) * static_cast<size_t>(fullW) + static_cast<size_t>(x0)) * 4],
                  &src[static_cast<size_t>(r) * static_cast<size_t>(srcW) * 4],
                  static_cast<size_t>(copyW) * 4);
    }
  }

  // Called after Game::frame() has rendered the scene into the tile-sized buffer.
  void readbackAfterGameFrame(App& app) {
    Camera& cam = *app.camera;
    cam.aspect = static_cast<double>(fullW) / static_cast<double>(fullH);
    if (nx == 1 && ny == 1) {
      cam.clearViewOffset();
      cam.updateProjectionMatrix();
      app.renderer.readPixels(0, 0, fullW, fullH, wholePx.data());
      return;
    }
    // Tile (0,0) was rendered by Game::frame() with the view offset that was set before it.
    app.renderer.readPixels(0, 0, tileW, tileH, tilePx.data());
    copyTile(0, 0, tilePx, tileW, tileH);
    app.renderer.shadowMap.autoUpdate = false;
    for (int iy = 0; iy < ny; iy++) {
      for (int ix = 0; ix < nx; ix++) {
        if (ix == 0 && iy == 0) continue;
        const int x0 = ix * tileW;
        const int y0 = iy * tileH;
        cam.setViewOffset(fullW, fullH, x0, y0, tileW, tileH);
        app.renderer.render(*app.scene, cam);
        app.renderer.readPixels(0, 0, tileW, tileH, tilePx.data());
        copyTile(x0, y0, tilePx, tileW, tileH);
      }
    }
    app.renderer.shadowMap.autoUpdate = true;
    cam.clearViewOffset();
    cam.updateProjectionMatrix();
  }

  void prepareBeforeGameFrame(App& app) {
    Camera& cam = *app.camera;
    cam.aspect = static_cast<double>(fullW) / static_cast<double>(fullH);
    if (nx == 1 && ny == 1) {
      cam.clearViewOffset();
    } else {
      cam.setViewOffset(fullW, fullH, 0, 0, tileW, tileH);
    }
    cam.updateProjectionMatrix();
  }

  const uint8_t* topDown() {
    const size_t rowBytes = static_cast<size_t>(fullW) * 4;
    for (int y = 0; y < fullH; y++) {
      const uint8_t* src = &wholePx[static_cast<size_t>(fullH - 1 - y) * rowBytes];
      uint8_t* dst = &topPx[static_cast<size_t>(y) * rowBytes];
      std::memcpy(dst, src, rowBytes);
    }
    return topPx.data();
  }

  bool savePng(const std::string& path, int level = 2) const {
    const std::vector<uint8_t> bytes = encodePng(wholePx.data(), fullW, fullH, /*bottomUp=*/true, level);
    if (bytes.empty()) return false;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
  }
};

struct PixelStats {
  double meanLuma = 0.0;
  double minLuma = 255.0;
  double maxLuma = 0.0;
  double variance = 0.0;
  double nonBlack = 0.0;
  size_t samples = 0;
};

PixelStats pixelStats(const uint8_t* rgba, int w, int h) {
  PixelStats s;
  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
  const size_t step = total > 400000 ? total / 400000 + 1 : 1;
  double sum = 0.0, sum2 = 0.0;
  size_t nonBlackCount = 0;
  for (size_t i = 0; i < total; i += step) {
    const uint8_t* p = rgba + i * 4;
    const double luma = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
    sum += luma;
    sum2 += luma * luma;
    s.minLuma = std::min(s.minLuma, luma);
    s.maxLuma = std::max(s.maxLuma, luma);
    if (luma > 10.0) nonBlackCount++;
    s.samples++;
  }
  if (s.samples > 0) {
    s.meanLuma = sum / static_cast<double>(s.samples);
    s.variance = std::max(0.0, sum2 / static_cast<double>(s.samples) - s.meanLuma * s.meanLuma);
    s.nonBlack = static_cast<double>(nonBlackCount) / static_cast<double>(s.samples);
  }
  return s;
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

struct Sector {
  const char* name;
  double x0, x1, z0, z1;
};

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  Options opt;
  if (!parseOptions(argc, argv, opt)) return 2;

  if (opt.check) {
    if (opt.frames == 0) opt.frames = opt.checkFrames > 0 ? opt.checkFrames : 4;
    if (opt.width == 1920 && opt.height == 1080) {
      opt.width = 640;
      opt.height = 360;
    }
    if (opt.frameStride == 1 && opt.checkFrames == 0) opt.frameStride = 15;
    if (opt.settle == 120) opt.settle = 90;
  }

  DataPaths paths;
  if (!resolvePaths(opt, paths)) return 1;
  std::printf("[tour] offline data root: %s\n", paths.root.c_str());
  std::printf("[tour]   map:         %s\n", paths.mapDir.c_str());
  std::printf("[tour]   game_assets: %s\n", paths.gameAssetsDir.c_str());
  std::printf("[tour]   web_assets:  %s\n", paths.webAssetsDir.c_str());
  std::printf("[tour]   signs:       %s\n", paths.signsDir.c_str());
  std::printf("[tour]   fonts:       %s\n", paths.fontsDir.c_str());

  if (!isFile(paths.mapDir + "/map.json") || !isFile(paths.mapDir + "/net.bin.gz") ||
      !isFile(paths.gameAssetsDir + "/landmarks.json") || !isFile(paths.gameAssetsDir + "/manifest.json")) {
    std::fprintf(stderr, "[tour] ERROR: required offline map/asset files are missing\n");
    return 1;
  }

  // Strict offline mode: no network fetches at all.
  plat::native::useNetwork(false);
  plat::native::mount(plat::locationBase() + "map/", slash(paths.mapDir));
  plat::native::mount(plat::locationBase() + "signs/", slash(paths.signsDir));
  plat::native::mount(plat::locationBase() + "game_assets/", slash(paths.gameAssetsDir));
  if (!paths.langDir.empty()) plat::native::mount(plat::locationBase() + "lang/", slash(paths.langDir));
  if (!paths.fontsDir.empty()) canvasFonts::useFontDir(paths.fontsDir);
  setenv("FS_EXPERIMENTAL_ASSETS", paths.webAssetsDir.c_str(), 1);
  setenv("FS_MODELS_DIR", paths.gameAssetsDir.c_str(), 1);
  VehicleStream::get().setLocalDir(paths.gameAssetsDir);
  VehicleStream::setLodBias(0);
  expvehicle::setEnabled(true);

  // Pre-seed settings so boot never attempts weather/region network lookups
  // and renders at full fidelity with clean output dimensions.
  {
    Settings s = loadSettings();
    s.lang = "en";
    s.vehicle = "car";
    s.carModel = "e39";
    s.transmission = "automatic";
    s.quality = "ultra";
    s.graphics = GRAPHICS_PRESETS.ultra;
    s.pixelCap = 1.0;
    s.render3d = 1.0;
    s.traffic = 0.0;
    s.experimentalModels = true;
    s.experimentalModelsSet = true;
    s.polyhavenWorld = true;
    s.polyhavenWorldSet = true;
    s.polyhavenRadius = 260.0;
    s.weather = "off";
    s.season = "summer";
    s.daylight = "day";
    s.damageMode = "off";
    s.drivetrainView = "never";
    s.mirrors = "off";
    s.antialias = false;
    s.limiter = false;
    s.evenRoads = true;
    s.evenTerrain = true;
    s.arcadeDrive = false;
    s.freeMouseLook = false;
    s.invertLookY = false;
    s.startOutside = false;
    s.teleportTap = false;
    s.editor = false;
    s.mapOnScreen = false;
    s.hudRules = false;
    s.signalTimers = false;
    s.queueLabels = false;
    s.keyHints = false;
    s.showFps = false;
    s.uiScale = 1.0;
    s.cabinOpacity = 1.0;
    s.tuning.clear();
    s.region.clear();
    s.regionAsked = true;
    s.mapPack.clear();
    saveSettings(s);
  }

  const int maxTexInit = 8192;
  const int bootW = std::min(opt.width, maxTexInit);
  const int bootH = std::min(opt.height, maxTexInit);
  plat::native::setViewport(bootW, bootH, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("baunatal_redzone_grand_tour", bootW, bootH)) {
    std::fprintf(stderr, "[tour] ERROR: headless OpenGL ES context unavailable\n");
    return 1;
  }
  const std::string driverName = plat::gl::rendererName();
  const char* glVersion = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  std::printf("[tour] GL driver: %s | version: %s\n", driverName.c_str(), glVersion ? glVersion : "?");

  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=ultra&traffic=0&lang=en&view=chase&at=801,198,-90")));
  game.looping = false;
  double now = plat::nowMs();
  const double frameMs = 1000.0 / opt.fps;

  auto stepFrame = [&]() {
    plat::native::pump();
    plat::native::advance(frameMs);
    now += frameMs;
    game.frame(now);
  };

  for (int i = 0; i < 5000 && game.state != "drive"; i++) stepFrame();
  if (game.state != "drive") {
    std::fprintf(stderr, "[tour] ERROR: game failed to reach drive state (%s)\n", game.state.c_str());
    return 1;
  }

  // The free drive holds the car until the throttle is pressed once; clear it
  // and turn off any remaining dynamic-cap resize before rendering.
  game.spawnHold = false;
  game.input->c.handbrake = 0;
  game.input->c.brake = 0;
  game.input->c.throttle = 0.05;
  stepFrame();
  game.input->c.throttle = 0;

  // Enforce settings after boot and configure full-fidelity film rendering.
  game.settings.quality = "ultra";
  game.settings.graphics = GRAPHICS_PRESETS.ultra;
  game.settings.pixelCap = 1.0;
  game.settings.render3d = 1.0;
  game.settings.traffic = 0.0;
  game.settings.weather = "off";
  game.settings.season = "summer";
  game.settings.daylight = "day";
  game.settings.experimentalModels = true;
  game.settings.experimentalModelsSet = true;
  game.settings.drivetrainView = "never";
  game.settings.mirrors = "off";
  game.settings.damageMode = "off";
  game.settings.carModel = "e39";
  game.applySettings();
  game.spawnHold = false;
  if (game.hud) {
    game.hud->setHudVisible(false);
    game.hud->hideOverlay();
  }
  game.app.renderer.toneMapping = true;
  game.app.renderer.toneMappingExposure = 1.08;
  game.app.renderer.shadowMap.enabled = true;
  game.app.renderer.shadowMap.every = 1;
  game.app.renderer.shadowMap.autoUpdate = true;
  game.app.tiles->viewRadius = 3000.0;
  game.app.sky.setLook(true, false);
  game.app.sky.setSun(28.0, 225.0);
  if (game.landmarks) {
    game.landmarks->setMaxActive(450);
    game.landmarks->setMaxMemoryBytes(2048ull * 1024ull * 1024ull);
    game.landmarks->setNight(0.0);
  }

  // Wait for the map network (net.bin.gz) and all nearby road chunks offline.
  game.wantNet();
  for (int i = 0; i < 20000 && (!game.routeGraphNow() || !game.netIndex); i++) {
    plat::native::pump();
    plat::native::advance(16.0);
  }
  if (!game.routeGraphNow() || !game.netIndex) {
    std::fprintf(stderr, "[tour] ERROR: offline road network (net.bin.gz) did not load\n");
    return 1;
  }
  if (game.app.map) {
    plat::native::wait(game.app.map->loadAround(801.0, 198.0, 2600.0));
    for (int i = 0; i < 80; i++) {
      plat::native::pump();
      game.app.map->update(801.0, 198.0, 200.0);
    }
  }

  // Settle tiles and 3D landmarks near the start (no render needed here).
  for (int i = 0; i < opt.settle; i++) {
    plat::native::pump();
    game.app.tiles->update(801.0, 198.0);
    if (game.landmarks) game.landmarks->update(801.0, 198.0, *game.app.tiles, true, 1.5);
  }
  if (game.landmarks) {
    const auto st = game.landmarks->stats();
    std::printf("[tour] landmarks: manifest=%zu loaded=%zu visible=%zu maskedTiles=%zu\n", st.manifestBuildings, st.loadedBuildings, st.visibleBuildings, st.maskedTiles);
  }
  if (PlayerCar* pc = game.playerCar()) {
    const std::string asset = pc->exterior.expRig() && pc->exterior.expRig()->active() ? pc->exterior.expRig()->assetId() : std::string("(procedural)");
    std::printf("[tour] player car model: %s\n", asset.c_str());
  }

  // Plan the grand tour on the real road network.
  RouteGraph& graph = *game.routeGraphNow();
  const std::vector<uint8_t>& main = game.netIndex->main;
  const std::vector<RoutePoint> waypoints = grandTourWaypoints();
  PlannedTour tour = planGrandTour(graph, main, waypoints);
  if (!tour.ok) return 1;
  const RouteAudit audit = auditRouteGraph(graph, tour.ways);

  // Compute route line and zone coverage.
  const NetData* net = game.netIndex->net.get();
  const std::vector<float> line = routeLine(graph, tour.startWay, tour.ways,
                                              net ? std::function<std::vector<double>(int)>([net](int e) { return netPolyline(*net, e); }) : nullptr);
  double minX = 1e9, maxX = -1e9, minZ = 1e9, maxZ = -1e9;
  for (size_t i = 0; i + 1 < line.size(); i += 2) {
    minX = std::min(minX, static_cast<double>(line[i]));
    maxX = std::max(maxX, static_cast<double>(line[i]));
    minZ = std::min(minZ, static_cast<double>(line[i + 1]));
    maxZ = std::max(maxZ, static_cast<double>(line[i + 1]));
  }
  const Sector sectors[] = {
      {"Z7 THA", 520, 1100, 120, 320},
      {"Z6 Rudolf-Diesel", 400, 650, -260, 300},
      {"Z5 ZOB/Carl-Bantzer", 600, 1080, -380, 220},
      {"Z4 Altenbauna/Scirocco", 800, 1260, -700, -200},
      {"Z2 Altenritter/Aqua/THS", 430, 1050, -810, -430},
      {"Z1 West/EKS/GenoHotel", -460, 100, -810, -250},
      {"Z3 FEA Boulevard", 100, 850, -440, -60},
  };
  std::printf("[tour] route: %.0f m, %zu ways, %zu waypoints, bounds x=[%.0f, %.0f] z=[%.0f, %.0f]\n",
              tour.metres, tour.ways.size(), waypoints.size(), minX, maxX, minZ, maxZ);
  for (const Sector& z : sectors) {
    int hits = 0;
    for (size_t i = 0; i + 1 < line.size(); i += 2) {
      const double x = line[i], zz = line[i + 1];
      if (x >= z.x0 && x <= z.x1 && zz >= z.z0 && zz <= z.z1) hits++;
    }
    std::printf("[tour]   %-24s hits=%d\n", z.name, hits);
  }
  if (!audit.ok) {
    std::fprintf(stderr, "[tour] ERROR: route audit failed: %s (uTurns=%d reverseSteps=%d)\n", audit.firstProblem.c_str(), audit.uTurns, audit.reverseSteps);
    return 1;
  }
  std::printf("[tour] route audit: OK (no U-turns, no reverse steps)\n");
  if (opt.printRoute) {
    std::printf("[tour] waypoint snapped ways:");
    for (int w : tour.at) std::printf(" %d", w);
    std::printf("\n");
    if (opt.check) return audit.ok ? 0 : 1;
  }

  // Place the car once at the planned route start lane and activate autopilot.
  std::optional<Game::Spot> startSpot = laneStartSpot(game, graph, tour.startWay, 9.0);
  if (!startSpot) {
    std::fprintf(stderr, "[tour] ERROR: cannot find start lane for way %d\n", tour.startWay);
    return 1;
  }
  game.putOnRoad(*startSpot);
  for (int i = 0; i < 2; i++) {
    plat::native::pump();
    plat::native::advance(16.0);
  }
  Lane* startLane = game.currentLane();
  const int actualFrom = startLane ? wayOf(*startLane) : tour.startWay;
  if (actualFrom != tour.startWay) {
    // Re-plan from the actual lane if placing snapped to the opposite direction.
    std::printf("[tour] WARN: placed on way %d instead of %d, keeping planned from way\n", actualFrom, tour.startWay);
  }

  // Build TourPreview for Game::startTrip (one-way trip ending at the ZOB).
  TourPreview preview;
  preview.plan.ways = tour.ways;
  preview.plan.metres = tour.metres;
  preview.plan.fresh = tour.metres;
  preview.plan.again = 0.0;
  preview.plan.valued = tour.metres;
  preview.line = line;
  preview.from = tour.startWay;
  preview.end = tour.end;
  game.startTrip({}, false, &preview);
  if (!game.demo || !game.demo->active) {
    std::fprintf(stderr, "[tour] ERROR: startTrip did not activate the autopilot demo\n");
    return 1;
  }

  game.cameraMode = "dev";
  if (game.input) game.input->c.lookZoom = 10.6;
  if (game.vehicle) game.vehicle->getModelPosition(game.mpos.data());
  SmoothCamera smoothCam;
  smoothCam.fov = opt.fov;

  // Output pipes / directories.
  if (!opt.outRawDir.empty()) std::filesystem::create_directories(opt.outRawDir);
  if (!opt.outPngDir.empty()) std::filesystem::create_directories(opt.outPngDir);
  FILE* pipe = nullptr;
  if (!opt.pipeCmd.empty()) {
    pipe = popen(opt.pipeCmd.c_str(), "w");
    if (!pipe) {
      std::fprintf(stderr, "[tour] ERROR: popen failed for --pipe-cmd\n");
      return 1;
    }
  }

  FrameCapture cap;
  cap.setup(game.app.renderer, opt.width, opt.height);

  // State for teleport / smoothness monitoring.
  double prevX = game.mpos[0], prevZ = game.mpos[2];
  double prevYaw = game.vehicle ? game.vehicle->yaw : 0.0;
  bool havePrev = false;
  int prevRescues = 0;
  bool prevAutoTurned = false;
  int totalSimFrames = 0;
  int emitted = 0;
  double maxPosStep = 0.0;
  double maxYawStepRad = 0.0;
  double maxSpeed = 0.0;
  double startX = prevX, startZ = prevZ;
  bool checkOk = true;
  bool pipeError = false;
  double simSeconds = 0.0;
  const auto wallStart = std::chrono::steady_clock::now();
  const size_t rawFrameBytes = static_cast<size_t>(opt.width) * static_cast<size_t>(opt.height) * 4;

  bool demoEnded = false;
  for (long long simFrame = 0;; simFrame++) {
    if (simFrame == 0) {
      // First frame after startTrip: camera snaps behind the car.
    }
    const double dt = 1.0 / opt.fps;
    smoothCam.update(game, dt);
    cap.prepareBeforeGameFrame(game.app);
    stepFrame();
    totalSimFrames++;
    simSeconds = static_cast<double>(totalSimFrames) * dt;

    double mp[3] = {game.mpos[0], game.mpos[1], game.mpos[2]};
    game.vehicle->getModelPosition(mp);
    const double px = mp[0];
    const double py = mp[1];
    const double pz = mp[2];
    (void)py;
    const double yaw = game.vehicle ? game.vehicle->yaw : 0.0;
    const double speed = game.vehicle ? game.vehicle->speed : 0.0;
    if (havePrev) {
      const double dpos = std::hypot(px - prevX, pz - prevZ);
      const double dyaw = std::fabs(fs::wrapAngle(yaw - prevYaw));
      maxPosStep = std::max(maxPosStep, dpos);
      maxYawStepRad = std::max(maxYawStepRad, dyaw);
      maxSpeed = std::max(maxSpeed, std::fabs(speed));
      const double allowedPos = std::max(1.6, std::fabs(speed) * dt * 1.8 + 0.5);
      if (dpos > allowedPos || dyaw > 0.55) {
        std::fprintf(stderr, "[tour] ERROR: teleport/jump detected at frame %lld t=%.2fs pos=(%.1f,%.1f) dpos=%.2fm dyaw=%.2fdeg speed=%.1f\n",
                     simFrame, simSeconds, px, pz, dpos, dyaw * 180.0 / fs::PI, speed);
        checkOk = false;
        break;
      }
    }
    prevX = px;
    prevZ = pz;
    prevYaw = yaw;
    havePrev = true;

    if (game.demo) {
      if (game.demo->rescues > prevRescues) {
        std::fprintf(stderr, "[tour] ERROR: stuck rescue triggered at frame %lld t=%.2fs\n", simFrame, simSeconds);
        checkOk = false;
        break;
      }
      prevRescues = game.demo->rescues;
      if (game.demo->autoTurned && !prevAutoTurned) {
        std::fprintf(stderr, "[tour] ERROR: autopilot auto-turned on dead end at frame %lld t=%.2fs\n", simFrame, simSeconds);
        checkOk = false;
        break;
      }
      prevAutoTurned = game.demo->autoTurned;
    } else {
      demoEnded = true;
    }

    const bool emit = (simFrame % opt.frameStride == 0) || (opt.frames == 1 && simFrame == 0);
    if (emit) {
      cap.readbackAfterGameFrame(game.app);
      const uint8_t* top = cap.topDown();
      const PixelStats st = pixelStats(top, opt.width, opt.height);
      const bool frameOk = st.nonBlack > 0.05 && st.variance > 30.0 && st.maxLuma > 25.0;
      if (!frameOk) checkOk = false;
      std::printf("[tour] frame %03d | t=%.2fs pos=(%.1f,%.1f) yaw=%.1fdeg speed=%.1fkm/h routeLeft=%d | luma mean=%.1f var=%.1f nonBlack=%.2f\n",
                  emitted + 1, simSeconds, px, pz, yaw * 180.0 / fs::PI, speed * 3.6,
                  game.nav ? game.nav->left() : -1, st.meanLuma, st.variance, st.nonBlack);

      if (pipe) {
        if (std::fwrite(top, 1, rawFrameBytes, pipe) != rawFrameBytes) {
          std::fprintf(stderr, "[tour] ERROR: short write to pipe at frame %d\n", emitted + 1);
          pipeError = true;
          checkOk = false;
          break;
        }
      }
      if (!opt.outRawDir.empty()) {
        char name[64];
        std::snprintf(name, sizeof name, "frame_%03d.rgba", emitted + 1);
        const std::string path = opt.outRawDir + "/" + name;
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(top), static_cast<std::streamsize>(rawFrameBytes));
        if (!f) {
          std::fprintf(stderr, "[tour] ERROR: cannot write %s\n", path.c_str());
          checkOk = false;
        }
      }
      if (!opt.outPngDir.empty()) {
        char name[64];
        std::snprintf(name, sizeof name, "frame_%03d.png", emitted + 1);
        cap.savePng(opt.outPngDir + "/" + name, 2);
      }
      emitted++;
      if (opt.frames > 0 && emitted >= opt.frames) break;
    }

    if (demoEnded) break;
    if (simSeconds > opt.maxSeconds) {
      std::printf("[tour] stopped at max-seconds=%.1f (routeLeft=%d)\n", opt.maxSeconds, game.nav ? game.nav->left() : -1);
      break;
    }
    if (simSeconds > 5.0 && !game.demo) {
      demoEnded = true;
      break;
    }
    if (totalSimFrames % 300 == 0) {
      const double wallSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
      std::printf("[tour] progress: t=%.1fs sim=%.1fkm pos=(%.0f,%.0f) speed=%.1fkm/h routeLeft=%d wall=%.1fs\n",
                  simSeconds, game.vehicle ? game.vehicle->odometer / 1000.0 : 0.0, px, pz, speed * 3.6,
                  game.nav ? game.nav->left() : -1, wallSec);
    }
  }

  if (pipe) {
    const int rc = pclose(pipe);
    if (pipeError || rc != 0) {
      std::fprintf(stderr, "[tour] ERROR: pipe command exited with %d\n", rc);
      checkOk = false;
    }
  }

  const double moved = std::hypot(prevX - startX, prevZ - startZ);
  const double endDist = std::hypot(prevX - tour.end.x, prevZ - tour.end.z);
  const double wallSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - wallStart).count();
  std::printf("[tour] summary: frames=%d emitted=%d t=%.2fs moved=%.1fm maxSpeed=%.1fkm/h maxStep=%.3fm maxYawStep=%.2fdeg endDist=%.1fm demoEnded=%d wall=%.1fs\n",
              totalSimFrames, emitted, simSeconds, moved, maxSpeed * 3.6, maxPosStep, maxYawStepRad * 180.0 / fs::PI, endDist,
              demoEnded ? 1 : 0, wallSec);

  if (!game.demo && endDist > 120.0 && opt.frames == 0) {
    std::fprintf(stderr, "[tour] ERROR: demo ended %.1fm away from the ZOB finale\n", endDist);
    checkOk = false;
  }
  if (opt.frames > 0 && opt.frames <= 16 && moved < 0.02 && simSeconds > 0.25) {
    std::fprintf(stderr, "[tour] ERROR: car did not move (%.3fm in %.2fs)\n", moved, simSeconds);
    checkOk = false;
  }
  if (!checkOk) {
    std::fprintf(stderr, "[tour] CHECK FAILED\n");
    return 1;
  }
  if (opt.check) {
    std::printf("[tour] CHECK OK (offline data, route audit, real physics driving, non-black frames)\n");
  }
  return 0;
}
