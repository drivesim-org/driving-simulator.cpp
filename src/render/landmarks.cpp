// SPDX-License-Identifier: AGPL-3.0-only
#include "render/landmarks.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>
#include <unordered_set>

#include "core/threadpool.h"
#include "engine/gltf.h"
#include "platform/json.h"
#include "render/props.h"
#include "render/signs.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "render/transit.h"
#include "render/vehiclestream.h"
#include "world/tilefmt.h"

namespace fs {

struct LandmarkRenderer::MaskHook {
  std::function<bool(const std::string&, double, double, double)> prev;
  std::weak_ptr<MaskState> state;

  bool operator()(const std::string& layer, double x, double y, double z) const {
    if (prev && prev(layer, x, y, z)) return true;
    if (const std::shared_ptr<MaskState> s = state.lock()) {
      if (layer == "bldg") return s->contains(x, z);
      if (layer == "ground" || layer == "mark") return s->containsGround(x, z);
      if (layer == "struct") return s->containsStruct(x, y, z);
    }
    return false;
  }
};

struct LandmarkRenderer::DetailMaskHook {
  std::function<bool(double, double, double, double, double, double)> prev;
  std::weak_ptr<MaskState> state;

  bool operator()(double x, double y, double z, double nx, double ny, double nz) const {
    if (prev && prev(x, y, z, nx, ny, nz)) return true;
    if (const std::shared_ptr<MaskState> s = state.lock()) return s->contains(x, z);
    return false;
  }
};

namespace {

constexpr double DEG_TO_RAD = 3.14159265358979323846 / 180.0;

/** Base sign code before any colon-qualified text payload ("310:Baunatal" -> "310"). */
std::string baseSignCode(const std::string& code) {
  const size_t colon = code.find(':');
  return colon == std::string::npos ? code : code.substr(0, colon);
}
/** the hand-made landmarks (landmarks.json + landmarks/, landmarks_eurasia/ of driving-simulator.blend) */
constexpr const char* LANDMARKS_HF_BASE = "https://huggingface.co/datasets/drivesim/landmarks/resolve/main/";
constexpr double ZIGZAG_STROKE_W = 0.15;
constexpr double ZIGZAG_LIFT_Y = 0.016;
constexpr double TACTILE_LIFT_Y = 0.012;

bool isAbsoluteUrl(const std::string& s) {
  return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

std::string ensureTrailingSlash(std::string s) {
  if (!s.empty() && s.back() != '/') s.push_back('/');
  return s;
}

std::string joinUrl(const std::string& base, const std::string& rel) {
  if (rel.empty() || isAbsoluteUrl(rel)) return rel;
  if (base.empty()) return rel;
  std::string out = base;
  if (out.back() == '/' && rel.front() == '/') out.pop_back();
  else if (out.back() != '/' && rel.front() != '/') out.push_back('/');
  out += rel;
  return out;
}

#ifndef __EMSCRIPTEN__
bool readLocalFileBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 12 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

using SharedTexMap = std::unordered_map<uint64_t, std::weak_ptr<Texture>>;

uint64_t hashImageBytes(const Bytes& b, bool srgb) {
  uint64_t h = 14695981039346656037ull;
  for (uint8_t byte : b) {
    h ^= static_cast<uint64_t>(byte);
    h *= 1099511628211ull;
  }
  h ^= static_cast<uint64_t>(b.size()) * 0x9e3779b97f4a7c15ull;
  if (srgb) h ^= 0xa5a5a5a55a5a5a5aull;
  return h;
}

TexturePtr getOrMakeSharedTex(const std::shared_ptr<SharedTexMap>& cache, const gltf::Image& img, bool srgb,
                              const TexturePtr& fallback = nullptr) {
  if (!cache || img.bytes.empty()) return fallback;
  const uint64_t key = hashImageBytes(img.bytes, srgb);
  if (auto it = cache->find(key); it != cache->end()) {
    if (TexturePtr existing = it->second.lock()) return existing;
  }
  TexturePtr t = fallback ? fallback : gltf::mapTexture(img);
  if (t) {
    t->srgb = srgb;
    t->anisotropy = 4;
    t->releaseSourceAfterUpload = true;
    t->allowDeferredUpload = true;
    (*cache)[key] = t;
  }
  return t;
}

/** Smoothstep helper matching GLSL smoothstep(edge0, edge1, x) including descending edges. */
double smoothstepRange(double e0, double e1, double x) {
  if (std::abs(e1 - e0) < 1e-9) return x >= e1 ? 1.0 : 0.0;
  const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

std::string lowerMatAscii(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool containsAny(const std::string& hay, std::initializer_list<const char*> needles) {
  for (const char* n : needles) {
    if (hay.find(n) != std::string::npos) return true;
  }
  return false;
}

/** True for botanical foliage/shrub/hedge materials (alpha-tested cards that must stay cheap Lambert). */
bool isFoliageMaterialName(const std::string& raw) {
  const std::string lo = lowerMatAscii(raw);
  if (containsAny(lo, {"stvo", "sign", "atlas", "soil", "planter"})) return false;
  return containsAny(lo, {"leaf", "foliage", "hedge", "shrub", "reed", "perennial",
                          "botanical", "ivy", "needle", "blossom", "flower", "moss",
                          "fern", "plant", "privet", "yew", "mugo", "bark", "trunk",
                          "autumn", "lush", "darkmask", "groundcover", "canopy"});
}

/** True for flat ground/road/paving/curb/marking/wire/flush-window/micro-decal submeshes that should not cast shadows. */
bool isNonShadowCasterMaterialName(const std::string& raw) {
  const std::string lo = lowerMatAscii(raw);
  return containsAny(lo, {"asphalt", "asph_", "road_", "paving", "paver", "pave_", "cobble",
                          "bogenpflaster", "pflaster", "sidewalk", "radweg", "footpath",
                          "walkway", "forecourt", "driveway", "apron", "curb", "kerb",
                          "bordstein", "sonderbord", "gutter", "rinne", "tactile", "marking",
                          "stripe", "zebra", "crosswalk", "decal", "lawn", "grass", "verge",
                          "meadow", "soil", "mulch", "dirt", "gravel", "ballast", "sleeper",
                          "railhead", "railweb", "kabelkanal", "catenary", "wire", "dropper",
                          "gully", "grate", "manhole", "drain", "hatch", "lens", "signback",
                          "stvosign", "streetsign", "wegweiser", "housenum", "plaque",
                          "concjoint", "jointdark", "plaza_ground", "platslab", "platpaving",
                          "tgfloor", "medianblock", "median_block", "window", "spandrel",
                          "garagedoor", "entrancedoor", "reveal", "sill", "skylight", "glass",
                          "shopsign", "lampled", "flower", "hedge", "foliage", "leaf"});
}

/** True for city-wide streetscape/marking/interior micro-detail GLB slots that add draw calls without visible reflection value. */
bool isReflectionMicroDetailSlot(const std::string& id) {
  const std::string lo = lowerMatAscii(id);
  return containsAny(lo, {"road_markings", "junction_microdetails", "street_furniture",
                          "traffic_signals", "wayfinding", "garages_bins", "waste_bins",
                          "tram_catenary", "nvv_bus_stops", "shopfronts_plazas",
                          "stadtpark_paths", "glass_interiors", "_interior",
                          "arterial_edges", "streetscape"});
}

/** True for manifest tree placements that share a small set of GLB templates. */
bool isTreeGlbPath(const std::string& glb) {
  const std::string lo = lowerMatAscii(glb);
  const size_t slash = lo.find_last_of("/\\");
  const std::string base = slash == std::string::npos ? lo : lo.substr(slash + 1);
  return base.rfind("tree_", 0) == 0 || base.rfind("shrub_", 0) == 0;
}

/** Shallow-clone an Object3D tree sharing BufferGeometry and Material pointers (cheap template instancing). */
ObjectPtr cloneObjectShared(const Object3D& src) {
  if (src.type == ObjectType::Mesh) {
    const auto& sm = static_cast<const Mesh&>(src);
    auto nm = make<Mesh>(sm.geometry, sm.material);
    nm->materials = sm.materials;
    nm->name = sm.name;
    nm->position.copy(sm.position);
    nm->quaternion.copy(sm.quaternion);
    nm->scale.copy(sm.scale);
    nm->visible = sm.visible;
    nm->castShadow = sm.castShadow;
    nm->receiveShadow = sm.receiveShadow;
    nm->frustumCulled = sm.frustumCulled;
    nm->renderOrder = sm.renderOrder;
    nm->userData = sm.userData;
    return nm;
  }
  auto g = make<Group>();
  g->name = src.name;
  g->position.copy(src.position);
  g->quaternion.copy(src.quaternion);
  g->scale.copy(src.scale);
  g->visible = src.visible;
  g->castShadow = src.castShadow;
  g->receiveShadow = src.receiveShadow;
  g->frustumCulled = src.frustumCulled;
  g->renderOrder = src.renderOrder;
  g->userData = src.userData;
  for (const ObjectPtr& ch : src.children) {
    if (ch) g->add(cloneObjectShared(*ch));
  }
  return g;
}

struct AtlasPaneRect {
  double u0, v0, u1, v1;
  int kind;  // 1=residential, 2=bath, 3=stairwell, 4=entranceDoor
};

// Pixel-verified glTF top-left UV glass pane bounds inside baunatal_window_atlas.png (1344x756).
// Excludes outer frames, mullions, sills, Rollladen slats, stairwell lower Bruestung spandrel,
// entrance door frames/handles/intercoms, and 100% of door_garage.
constexpr AtlasPaneRect WINDOW_ATLAS_PANES[] = {
    {0.060, 0.132, 0.113, 0.359, 1},  // win_2pane left
    {0.136, 0.132, 0.189, 0.359, 1},  // win_2pane right
    {0.291, 0.145, 0.332, 0.344, 1},  // win_3pane left
    {0.354, 0.145, 0.396, 0.344, 1},  // win_3pane mid
    {0.418, 0.145, 0.459, 0.344, 1},  // win_3pane right
    {0.560, 0.283, 0.613, 0.366, 1},  // win_rollladen lower-left glass only
    {0.636, 0.283, 0.689, 0.366, 1},  // win_rollladen lower-right glass only
    {0.841, 0.149, 0.908, 0.378, 2},  // win_bath frosted glass only
    {0.077, 0.591, 0.172, 0.767, 3},  // win_stairwell upper glass ONLY (lower spandrel excluded)
    {0.314, 0.586, 0.362, 0.905, 1},  // win_balcony left door pane
    {0.386, 0.586, 0.435, 0.905, 1},  // win_balcony right door pane
    {0.570, 0.600, 0.636, 0.901, 4},  // door_entrance frosted main leaf inset
    {0.662, 0.600, 0.686, 0.901, 4},  // door_entrance frosted narrow sidelight
};

bool landmarkNightNeedsWinInfo(LandmarkNightKind k) {
  return k == LandmarkNightKind::WindowAtlasDE || k == LandmarkNightKind::WindowAtlas4x2DE ||
         k == LandmarkNightKind::EntranceDoorDE || k == LandmarkNightKind::ShopfrontsAtlasDE ||
         k == LandmarkNightKind::EntranceDetailsDE || k == LandmarkNightKind::ArchWindowGlass ||
         k == LandmarkNightKind::SubtleDarkGlass;
}

const char* landmarkNightKey(LandmarkNightKind k) {
  switch (k) {
    case LandmarkNightKind::WindowAtlasDE: return "winatlas";
    case LandmarkNightKind::WindowAtlas4x2DE: return "winatlas4x2";
    case LandmarkNightKind::EntranceDoorDE: return "entdoor";
    case LandmarkNightKind::ShopfrontsAtlasDE: return "shopatlas";
    case LandmarkNightKind::EntranceDetailsDE: return "entdet";
    case LandmarkNightKind::ArchWindowGlass: return "archglass";
    case LandmarkNightKind::SubtleDarkGlass: return "darkglass";
    case LandmarkNightKind::StaticEmissive: return "statem";
    case LandmarkNightKind::None: default: return "";
  }
}

/** Vertex attributes & varyings shared by all architectural landmark night-window shaders. */
const char* const LM_NIGHT_VERT_PARS = R"GLSL(
attribute vec4 aLmWinInfo;
varying vec3 vLmLocalPos;
varying vec3 vLmWorldN;
varying vec4 vLmWinInfo;
)GLSL";

const char* const LM_NIGHT_VERT_BODY = R"GLSL(
vLmLocalPos = position;
vLmWorldN = normalize( mat3( modelMatrix ) * objectNormal );
vLmWinInfo = aLmWinInfo;
)GLSL";

/** Common fragment helpers: deterministic room hash, Kelvin light diversity, interior depth, curtains & blinds. */
const char* const LM_NIGHT_FRAG_COMMON = R"GLSL(
uniform float fsLmNight;
uniform float fsLmSeed;
uniform vec3 fsLmSkyZenith;
uniform vec3 fsLmSkyHorizon;
varying vec3 vLmLocalPos;
varying vec3 vLmWorldN;
varying vec4 vLmWinInfo;

float fsLmHash13( vec3 p ) {
	p = fract( p * vec3( 0.1031, 0.1030, 0.0973 ) );
	p += dot( p, p.yxz + 33.33 );
	return fract( ( p.x + p.y ) * p.z );
}

vec4 fsLmRoomHash( vec3 localPos, vec4 winInfo, float seed, out vec2 bayUv ) {
	vec3 key;
	if ( winInfo.w > 0.5 ) {
		key = floor( winInfo.xyz * 8.0 + 0.5 ) * 0.125;
		bayUv = fract( vec2( ( localPos.x + localPos.z ) * 0.38, localPos.y * 0.36 ) );
	} else {
		float along = abs( vLmWorldN.x ) > abs( vLmWorldN.z ) ? localPos.z : localPos.x;
		vec2 bay = vec2( along / 2.65, ( localPos.y - 0.15 ) / 2.85 );
		key = vec3( floor( bay.x ), floor( bay.y ), floor( ( abs( vLmWorldN.x ) > abs( vLmWorldN.z ) ? localPos.x : localPos.z ) * 0.35 ) );
		bayUv = fract( bay );
	}
	vec3 s = vec3( seed * 17.31, seed * 31.17, seed * 11.53 );
	float h1 = fsLmHash13( key + s );
	float h2 = fsLmHash13( key * 1.37 + s + vec3( 19.7, 7.3, 13.1 ) );
	float h3 = fsLmHash13( key * 2.13 + s + vec3( 5.1, 29.3, 41.9 ) );
	float h4 = fsLmHash13( key * 0.79 + s + vec3( 47.3, 11.9, 3.7 ) );
	return vec4( h1, h2, h3, h4 );
}

float fsLmPaneRect( vec2 uv, vec4 r, out vec2 puv ) {
	vec2 eps = vec2( 0.0018, 0.0022 );
	float mx = smoothstep( r.x, r.x + eps.x, uv.x ) * ( 1.0 - smoothstep( r.z - eps.x, r.z, uv.x ) );
	float my = smoothstep( r.y, r.y + eps.y, uv.y ) * ( 1.0 - smoothstep( r.w - eps.y, r.w, uv.y ) );
	puv = clamp( ( uv - r.xy ) / max( r.zw - r.xy, vec2( 1e-4 ) ), 0.0, 1.0 );
	return mx * my;
}

vec3 fsLmEvalRoomGlow( vec2 puv, float cellKind, vec4 rh, float texLum ) {
	float h1 = rh.x, h2 = rh.y, h3 = rh.z, h4 = rh.w;
	// Subtle brick-reveal / mullion shadow around every glass pane edge
	float sideReveal = smoothstep( 0.0, 0.11, puv.x ) * smoothstep( 0.0, 0.11, 1.0 - puv.x );
	float topReveal = smoothstep( 0.0, 0.14, puv.y );
	float botReveal = smoothstep( 0.0, 0.07, 1.0 - puv.y );
	float frameShade = ( 0.62 + 0.38 * sideReveal ) * ( 0.68 + 0.32 * topReveal ) * ( 0.78 + 0.22 * botReveal );

	// Preserve photographed interior silhouettes (potted plants, sheer curtains, frosted grain)
	float texDetail = mix( 0.64, 1.06, smoothstep( 0.02, 0.24, texLum ) );

	if ( cellKind > 3.5 ) {
		// Frosted entrance door glass inset / sidelight: gentle overhead warm vestibule lamp, never a solid neon slab
		vec2 d = ( puv - vec2( 0.5, 0.26 ) ) * vec2( 1.05, 1.35 );
		float bulb = mix( 0.26, 1.0, exp( - dot( d, d ) * 1.45 ) );
		float frostVar = 0.88 + 0.12 * smoothstep( 0.03, 0.20, texLum );
		vec3 hallCol = mix( vec3( 1.0, 0.60, 0.20 ), vec3( 1.0, 0.72, 0.34 ), h2 );
		return hallCol * ( 0.30 * bulb * frameShade * frostVar );
	}
	if ( cellKind > 2.5 ) {
		// Stairwell upper glazed pane ONLY (Bruestung spandrel is strictly 0.0 outside this path)
		if ( h1 < 0.34 ) return vec3( 0.0 );
		float stairGrad = mix( 1.06, 0.44, smoothstep( 0.14, 0.96, puv.y ) );
		vec3 stairCol = mix( vec3( 1.0, 0.66, 0.26 ), vec3( 1.0, 0.78, 0.44 ), h2 );
		float stairBri = mix( 0.30, 0.48, h4 );
		return stairCol * ( stairBri * stairGrad * frameShade * texDetail );
	}
	if ( cellKind > 1.5 ) {
		// Frosted bathroom window: lower occupancy, crisp neutral-warm diffused glow
		if ( h1 < 0.66 ) return vec3( 0.0 );
		vec2 d = ( puv - vec2( 0.5, 0.40 ) ) * vec2( 1.15, 1.15 );
		float frost = mix( 0.50, 1.0, exp( - dot( d, d ) * 1.15 ) );
		vec3 bathCol = mix( vec3( 1.0, 0.76, 0.42 ), vec3( 0.86, 0.90, 0.96 ), h2 );
		return bathCol * ( mix( 0.34, 0.52, h4 ) * frost * frameShade );
	}
	// Standard residential room (~46% occupied at dusk/night, ~54% dark reflective night glass)
	if ( h1 < 0.54 ) return vec3( 0.0 );

	// True linear-space Kelvin palette (2500K-6000K) so ACES + sRGB output reads warmly golden, never washed-out grey!
	vec3 lampCol;
	float briScale = 1.0;
	if ( h2 < 0.46 ) {
		// Cozy warm incandescent / warm-LED living room (2600K-2900K linear RGB)
		lampCol = mix( vec3( 1.0, 0.48, 0.12 ), vec3( 1.0, 0.60, 0.21 ), h2 / 0.46 );
	} else if ( h2 < 0.76 ) {
		// Warm-white kitchen / dining / study (3100K-3500K linear RGB)
		lampCol = mix( vec3( 1.0, 0.65, 0.26 ), vec3( 1.0, 0.76, 0.42 ), ( h2 - 0.46 ) / 0.30 );
	} else if ( h2 < 0.91 ) {
		// Crisp neutral-white interior LED (4000K linear RGB)
		lampCol = vec3( 0.96, 0.86, 0.64 );
		briScale = 0.88;
	} else {
		// Occasional dim cool-blue TV / screen lit room (6200K linear RGB)
		lampCol = vec3( 0.32, 0.56, 1.0 );
		briScale = 0.48;
	}

	// Vertical interior lighting depth: overhead ceiling pendant vs occasional dim lower bedside/table lamp
	float bedside = step( 0.84, h4 );
	float ceilGrad = mix( 1.10, 0.50, smoothstep( 0.16, 0.95, puv.y ) );
	float tableGrad = mix( 0.40, 0.98, smoothstep( 0.15, 0.85, puv.y ) ) * 0.66;
	float vertDepth = mix( ceilGrad, tableGrad, bedside );

	// Realistic side drapery silhouettes on ~42% of lit rooms
	float hasDrape = step( 0.58, h3 );
	float edgeDist = min( puv.x, 1.0 - puv.x );
	float drapeFold = 0.86 + 0.14 * sin( puv.x * 32.0 + h2 * 9.0 );
	float drapeMask = hasDrape * ( 1.0 - smoothstep( 0.06, 0.24, edgeDist ) ) * drapeFold;
	float drapeAtten = 1.0 - 0.56 * drapeMask;

	// Subtle interior half-lowered venetian blind on ~20% of lit rooms
	float hasBlind = step( h3, 0.20 );
	float blindDrop = mix( 0.26, 0.56, fract( h4 * 5.7 ) );
	float inBlind = hasBlind * ( 1.0 - smoothstep( blindDrop - 0.02, blindDrop + 0.02, puv.y ) );
	float slats = 0.24 + 0.18 * smoothstep( 0.2, 0.8, fract( puv.y * 14.0 ) );
	float blindAtten = mix( 1.0, slats, inBlind );

	// Gentle horizontal depth modulation (interior wall / bookshelf shadow)
	float roomVar = 0.86 + 0.14 * sin( puv.x * 5.2 + h3 * 6.283 );
	float roomBri = mix( 0.40, 0.78, fract( h4 * 3.17 ) ) * briScale;
	return lampCol * ( roomBri * vertDepth * frameShade * drapeAtten * blindAtten * roomVar * texDetail );
}
)GLSL";

/** WindowAtlasDE pixel-exact glass-only mask (ZERO spandrel, ZERO Rollladen slats, ZERO frames, ZERO garage doors). */
const char* const LM_NIGHT_FRAG_WINATLAS = R"GLSL(
#ifdef USE_MAP
if ( fsLmNight > 0.001 ) {
	vec2 uv = fract( vMapUv );
	float paneMask = 0.0;
	vec2 paneUv = vec2( 0.5 );
	float cellKind = 0.0;
	vec2 tmpUv;
	float m;
	// Top row: win_2pane (2 panes), win_3pane (3 panes), win_rollladen (2 lower glass panes only), win_bath (1 frosted pane)
	if ( uv.y < 0.48 ) {
		if ( uv.x < 0.24 ) {
			m = fsLmPaneRect( uv, vec4( 0.060, 0.132, 0.113, 0.359 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.136, 0.132, 0.189, 0.359 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.50 ) {
			m = fsLmPaneRect( uv, vec4( 0.291, 0.145, 0.332, 0.344 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.354, 0.145, 0.396, 0.344 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.418, 0.145, 0.459, 0.344 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.76 ) {
			// win_rollladen: ONLY the 2 small lower panes beneath the opaque grey shutter!
			m = fsLmPaneRect( uv, vec4( 0.560, 0.283, 0.613, 0.366 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.636, 0.283, 0.689, 0.366 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else {
			m = fsLmPaneRect( uv, vec4( 0.841, 0.149, 0.908, 0.378 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 2.0; }
		}
	} else {
		// Bottom row: win_stairwell (UPPER glass only; lower Bruestung spandrel = 0.0!),
		// win_balcony (2 panes), door_entrance (frosted glass only), door_garage (STRICTLY 0.0!)
		if ( uv.x < 0.24 ) {
			m = fsLmPaneRect( uv, vec4( 0.077, 0.591, 0.172, 0.767 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 3.0; }
		} else if ( uv.x < 0.50 ) {
			m = fsLmPaneRect( uv, vec4( 0.314, 0.586, 0.362, 0.905 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.386, 0.586, 0.435, 0.905 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.74 ) {
			m = fsLmPaneRect( uv, vec4( 0.570, 0.600, 0.636, 0.901 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 4.0; }
			m = fsLmPaneRect( uv, vec4( 0.662, 0.600, 0.686, 0.901 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 4.0; }
		}
		// uv.x >= 0.74 is door_garage -> paneMask remains strictly 0.0!
	}
	float texLum = dot( diffuseColor.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );
	// Guard against white PVC frame mipmap bleed at far distances
	paneMask *= smoothstep( 0.88, 0.62, texLum );
	if ( paneMask > 0.001 ) {
		// Suppress daytime sky reflection baked into atlas glass so unlit night windows read as deep dark glass
		diffuseColor.rgb *= mix( 1.0, 0.20, paneMask * fsLmNight );
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		vec3 glow = fsLmEvalRoomGlow( paneUv, cellKind, rh, texLum );
		totalEmissiveRadiance += glow * ( paneMask * fsLmNight );
	}
}
#endif
)GLSL";

/** Zero-margin 4x2 THA7WindowAtlasDE pixel-exact glass-only mask (ZERO PVC frames, sills, mullions, or Rollladen slats). */
const char* const LM_NIGHT_FRAG_WINATLAS4X2 = R"GLSL(
#ifdef USE_MAP
if ( fsLmNight > 0.001 ) {
	vec2 uv = fract( vMapUv );
	float paneMask = 0.0;
	vec2 paneUv = vec2( 0.5 );
	float cellKind = 0.0;
	float blindMod = 1.0;
	vec2 tmpUv;
	float m;
	if ( uv.y < 0.50 ) {
		if ( uv.x < 0.25 ) {
			m = fsLmPaneRect( uv, vec4( 0.0246, 0.0507, 0.1056, 0.4447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.1444, 0.0507, 0.2254, 0.4447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.50 ) {
			m = fsLmPaneRect( uv, vec4( 0.2673, 0.0457, 0.3183, 0.4462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.3490, 0.0457, 0.4010, 0.4462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.4317, 0.0457, 0.4827, 0.4462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.75 ) {
			// Half-Rollladen: strictly lower 2 glass panes beneath the grey shutter
			m = fsLmPaneRect( uv, vec4( 0.5273, 0.3190, 0.6057, 0.4504 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.6432, 0.3190, 0.7216, 0.4504 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else {
			m = fsLmPaneRect( uv, vec4( 0.8003, 0.1133, 0.9497, 0.4492 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 2.0; }
		}
	} else {
		if ( uv.x < 0.25 ) {
			m = fsLmPaneRect( uv, vec4( 0.0246, 0.5507, 0.1056, 0.9447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.1444, 0.5507, 0.2254, 0.9447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.50 ) {
			m = fsLmPaneRect( uv, vec4( 0.2740, 0.5382, 0.3535, 0.9727 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.3965, 0.5382, 0.4760, 0.9727 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else if ( uv.x < 0.75 ) {
			m = fsLmPaneRect( uv, vec4( 0.5173, 0.5457, 0.5683, 0.9462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.5990, 0.5457, 0.6510, 0.9462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.6817, 0.5457, 0.7327, 0.9462 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
		} else {
			m = fsLmPaneRect( uv, vec4( 0.7746, 0.5507, 0.8556, 0.9447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			m = fsLmPaneRect( uv, vec4( 0.8944, 0.5507, 0.9754, 0.9447 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; cellKind = 1.0; }
			if ( paneMask > 0.001 && uv.y < 0.863 ) {
				float slat = 0.16 + 0.30 * ( 1.0 - smoothstep( 0.0, 0.25, fract( ( uv.y - 0.50 ) * 78.0 ) ) );
				blindMod = slat;
			}
		}
	}
	float texLum = dot( diffuseColor.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );
	paneMask *= smoothstep( 0.90, 0.66, texLum ) * blindMod;
	if ( paneMask > 0.001 ) {
		diffuseColor.rgb *= mix( 1.0, 0.20, paneMask * fsLmNight );
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		vec3 glow = fsLmEvalRoomGlow( paneUv, cellKind, rh, texLum );
		totalEmissiveRadiance += glow * ( paneMask * fsLmNight );
	}
}
#endif
)GLSL";

/** Separated EntranceDoorAtlasDE: strictly frosted leaf inset & narrow sidelight glow dimly; wood frame/handle/intercom = 0. */
const char* const LM_NIGHT_FRAG_ENTDOOR = R"GLSL(
#ifdef USE_MAP
if ( fsLmNight > 0.001 ) {
	vec2 uv = fract( vMapUv );
	float paneMask = 0.0;
	vec2 paneUv = vec2( 0.5 );
	vec2 tmpUv;
	float m = fsLmPaneRect( uv, vec4( 0.570, 0.600, 0.636, 0.901 ), tmpUv );
	if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; }
	m = fsLmPaneRect( uv, vec4( 0.662, 0.600, 0.686, 0.901 ), tmpUv );
	if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; }
	if ( paneMask > 0.001 ) {
		float texLum = dot( diffuseColor.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );
		diffuseColor.rgb *= mix( 1.0, 0.26, paneMask * fsLmNight );
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		totalEmissiveRadiance += fsLmEvalRoomGlow( paneUv, 4.0, rh, texLum ) * ( paneMask * fsLmNight );
	}
}
#endif
)GLSL";

/** ShopfrontsAtlasDE: glazed display bays glow warmly while preserving photographed bakery/pharmacy interiors; stone/fascia = 0. */
const char* const LM_NIGHT_FRAG_SHOPATLAS = R"GLSL(
#ifdef USE_MAP
if ( fsLmNight > 0.001 ) {
	vec2 uv = fract( vMapUv );
	float paneMask = 0.0;
	vec2 paneUv = vec2( 0.5 );
	float shopWeight = 1.0;
	vec2 tmpUv;
	float m;
	if ( uv.y < 0.50 ) {
		if ( uv.x < 0.50 ) {
			// Baeckerei display bays
			m = fsLmPaneRect( uv, vec4( 0.074, 0.207, 0.250, 0.398 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.88; }
			m = fsLmPaneRect( uv, vec4( 0.266, 0.207, 0.332, 0.418 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.76; }
			m = fsLmPaneRect( uv, vec4( 0.369, 0.207, 0.441, 0.398 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.82; }
		} else {
			// Apotheke display bays
			m = fsLmPaneRect( uv, vec4( 0.548, 0.196, 0.661, 0.420 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.95; }
			m = fsLmPaneRect( uv, vec4( 0.678, 0.196, 0.806, 0.420 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.88; }
			m = fsLmPaneRect( uv, vec4( 0.824, 0.196, 0.936, 0.420 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.95; }
		}
	} else {
		if ( uv.x < 0.50 ) {
			// Retail shopfront display & door
			m = fsLmPaneRect( uv, vec4( 0.100, 0.667, 0.324, 0.864 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.74; }
			m = fsLmPaneRect( uv, vec4( 0.349, 0.678, 0.405, 0.886 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.68; }
		} else {
			// Praxis (dim closed medical reception night security light)
			m = fsLmPaneRect( uv, vec4( 0.587, 0.664, 0.738, 0.906 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.24; }
			m = fsLmPaneRect( uv, vec4( 0.802, 0.664, 0.939, 0.906 ), tmpUv );
			if ( m > paneMask ) { paneMask = m; paneUv = tmpUv; shopWeight = 0.22; }
		}
	}
	if ( paneMask > 0.001 ) {
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		float openShop = step( 0.22, rh.x );
		float vertGrad = mix( 1.05, 0.58, smoothstep( 0.10, 0.94, paneUv.y ) );
		vec3 tint = ( uv.y < 0.50 && uv.x >= 0.50 ) ? vec3( 0.96, 0.92, 0.80 ) : vec3( 1.0, 0.68, 0.28 );
		vec3 interiorTex = clamp( diffuseColor.rgb * 1.95 + vec3( 0.08, 0.07, 0.05 ), vec3( 0.05 ), vec3( 1.1 ) );
		totalEmissiveRadiance += interiorTex * tint * ( 0.56 * shopWeight * openShop * vertGrad * paneMask * fsLmNight );
	}
}
#endif
)GLSL";

/** TH7 EntranceDetailsAtlas: strictly door_no5 frosted upper/lower glass panes glow softly; plaques 7/5, steps & mailboxes = 0. */
const char* const LM_NIGHT_FRAG_ENTDETAILS = R"GLSL(
#ifdef USE_MAP
if ( fsLmNight > 0.001 ) {
	vec2 uv = fract( vMapUv );
	vec2 tmpUv;
	float mTop = fsLmPaneRect( uv, vec4( 0.530, 0.060, 0.720, 0.614 ), tmpUv );
	float mBot = fsLmPaneRect( uv, vec4( 0.530, 0.738, 0.720, 0.944 ), tmpUv );
	float paneMask = max( mTop, mBot );
	if ( paneMask > 0.001 ) {
		float texLum = dot( diffuseColor.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );
		diffuseColor.rgb *= mix( 1.0, 0.30, paneMask * fsLmNight );
		float vert = mTop > mBot ? mix( 1.0, 0.48, tmpUv.y ) : mix( 0.40, 0.18, tmpUv.y );
		float grain = 0.85 + 0.15 * smoothstep( 0.02, 0.18, texLum );
		totalEmissiveRadiance += vec3( 1.0, 0.62, 0.22 ) * ( 0.30 * vert * grain * paneMask * fsLmNight );
	}
}
#endif
)GLSL";

/** Solid architectural facade window glass (ReflectiveGlass11, BN_Glass_Win, W*_Glass, KW_Glass, etc.): vertical panes only. */
const char* const LM_NIGHT_FRAG_ARCHGLASS = R"GLSL(
if ( fsLmNight > 0.001 ) {
	float vertMask = 1.0 - smoothstep( 0.35, 0.55, abs( normalize( vLmWorldN ).y ) );
	if ( vertMask > 0.001 ) {
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		// On large ribbon/curtain walls (w <= 0.5), carve clean dark architectural mullions between room bays
		float mullionMask = 1.0;
		if ( vLmWinInfo.w <= 0.5 ) {
			vec2 edge = min( bayUv, 1.0 - bayUv );
			mullionMask = smoothstep( 0.03, 0.065, edge.x ) * smoothstep( 0.05, 0.10, edge.y );
		}
		vec2 puv = vec2( bayUv.x, 1.0 - bayUv.y );
		diffuseColor.rgb *= mix( 1.0, 0.30, vertMask * mullionMask * fsLmNight );
		vec3 glow = fsLmEvalRoomGlow( puv, 1.0, rh, 0.18 );
		totalEmissiveRadiance += glow * ( 0.90 * vertMask * mullionMask * fsLmNight );
	}
}
)GLSL";

/** Tinted dark glass (DarkGlassSkylight): strictly vertical upper-story ribbon glass (y > 1.7m); cellars & roof skylights = 0! */
const char* const LM_NIGHT_FRAG_DARKGLASS = R"GLSL(
if ( fsLmNight > 0.001 ) {
	float vertMask = 1.0 - smoothstep( 0.30, 0.50, abs( normalize( vLmWorldN ).y ) );
	float aboveCellar = smoothstep( 1.60, 2.15, vLmLocalPos.y );
	float mask = vertMask * aboveCellar;
	if ( mask > 0.001 ) {
		vec2 bayUv;
		vec4 rh = fsLmRoomHash( vLmLocalPos, vLmWinInfo, fsLmSeed, bayUv );
		// Low commercial/hall occupancy (~24%) so dark architectural glass stays sleek and restrained
		if ( rh.x > 0.76 ) {
			vec2 edge = min( bayUv, 1.0 - bayUv );
			float mullion = smoothstep( 0.03, 0.07, edge.x ) * smoothstep( 0.06, 0.12, edge.y );
			float vertGrad = mix( 1.0, 0.45, 1.0 - bayUv.y );
			vec3 col = mix( vec3( 1.0, 0.66, 0.26 ), vec3( 0.84, 0.88, 0.96 ), rh.y );
			totalEmissiveRadiance += col * ( mix( 0.26, 0.46, rh.w ) * vertGrad * mullion * mask * fsLmNight );
		}
	}
}
)GLSL";

/** Static pre-baked GLB emissive lamps / LEDs / foyers: softly dimmed in daylight, full warm radiance at dusk & night. */
const char* const LM_NIGHT_FRAG_STATIC_PARS = R"GLSL(
uniform float fsLmNight;
)GLSL";

const char* const LM_NIGHT_FRAG_STATIC_BODY = R"GLSL(
totalEmissiveRadiance *= mix( 0.10, 1.0, fsLmNight );
)GLSL";

/** Attach the night-lighting shader patch onto a landmark material while preserving skinmat PBR shading intact. */
void applyLandmarkNightPatch(Material& m, LandmarkNightKind kind, const UniformPtr& uNight,
                             const UniformPtr& uSkyZenith, const UniformPtr& uSkyHorizon, double buildingSeed) {
  if (kind == LandmarkNightKind::None) return;
  auto patch = m.patch ? std::make_shared<ShaderPatch>(*m.patch) : std::make_shared<ShaderPatch>();
  patch->key += std::string("|lmnight:") + landmarkNightKey(kind);
  patch->uniform("fsLmNight", uNight);
  if (kind == LandmarkNightKind::StaticEmissive) {
    patch->after(ShaderPatch::Fragment, "emissivemap_pars_fragment", LM_NIGHT_FRAG_STATIC_PARS);
    patch->after(ShaderPatch::Fragment, "emissivemap_fragment", LM_NIGHT_FRAG_STATIC_BODY);
    m.patch = std::move(patch);
    m.needsUpdate();
    return;
  }

  patch->after(ShaderPatch::Vertex, "common", LM_NIGHT_VERT_PARS);
  patch->after(ShaderPatch::Vertex, "begin_vertex", LM_NIGHT_VERT_BODY);
  patch->after(ShaderPatch::Fragment, "emissivemap_pars_fragment", LM_NIGHT_FRAG_COMMON);
  patch->uniform("fsLmSeed", uniform(buildingSeed));
  patch->uniform("fsLmSkyZenith", uSkyZenith);
  patch->uniform("fsLmSkyHorizon", uSkyHorizon);

  const char* body = nullptr;
  switch (kind) {
    case LandmarkNightKind::WindowAtlasDE: body = LM_NIGHT_FRAG_WINATLAS; break;
    case LandmarkNightKind::WindowAtlas4x2DE: body = LM_NIGHT_FRAG_WINATLAS4X2; break;
    case LandmarkNightKind::EntranceDoorDE: body = LM_NIGHT_FRAG_ENTDOOR; break;
    case LandmarkNightKind::ShopfrontsAtlasDE: body = LM_NIGHT_FRAG_SHOPATLAS; break;
    case LandmarkNightKind::EntranceDetailsDE: body = LM_NIGHT_FRAG_ENTDETAILS; break;
    case LandmarkNightKind::ArchWindowGlass: body = LM_NIGHT_FRAG_ARCHGLASS; break;
    case LandmarkNightKind::SubtleDarkGlass: body = LM_NIGHT_FRAG_DARKGLASS; break;
    default: break;
  }
  if (body) patch->after(ShaderPatch::Fragment, "emissivemap_fragment", body);
  m.patch = std::move(patch);
  m.needsUpdate();
}

/**
 * Compute per-window connected-component centroids (`aLmWinInfo = vec4(cx, cy, cz, isDiscrete)`)
 * so every pane of a discrete 2-pane/3-pane/balcony/stairwell window shares one coherent room hash
 * with zero mid-window seam splits regardless of building rotation or floating-origin shifts.
 */
void populateLandmarkWindowInfo(BufferGeometry& geo) {
  const AttrPtr pos = geo.position();
  if (!pos || pos->count() == 0 || pos->itemSize < 3 || pos->type != AttrType::F32) return;
  const size_t n = pos->count();
  std::vector<uint32_t> parent(n);
  std::iota(parent.begin(), parent.end(), 0u);
  auto findRoot = [&](uint32_t x) -> uint32_t {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  auto unite = [&](uint32_t a, uint32_t b) {
    a = findRoot(a);
    b = findRoot(b);
    if (a != b) parent[a] = b;
  };

  // Unite vertices sharing triangle connectivity.
  if (geo.index && geo.index->count() >= 3) {
    const size_t ic = geo.index->count();
    auto idxAt = [&](size_t i) -> uint32_t {
      if (geo.index->type == AttrType::U32) return geo.index->u32[i];
      if (geo.index->type == AttrType::U16) return geo.index->u16[i];
      return 0u;
    };
    for (size_t i = 0; i + 2 < ic; i += 3) {
      const uint32_t a = idxAt(i), b = idxAt(i + 1), c = idxAt(i + 2);
      if (a < n && b < n && c < n) {
        unite(a, b);
        unite(b, c);
      }
    }
  } else {
    for (size_t i = 0; i + 2 < n; i += 3) {
      unite(static_cast<uint32_t>(i), static_cast<uint32_t>(i + 1));
      unite(static_cast<uint32_t>(i + 1), static_cast<uint32_t>(i + 2));
    }
  }

  // Also merge coincident positions quantized to 2 mm so split-normal quads unite cleanly.
  struct QuantKey {
    int32_t x, y, z;
    bool operator==(const QuantKey& o) const = default;
  };
  struct QuantHash {
    size_t operator()(const QuantKey& k) const noexcept {
      size_t h = static_cast<size_t>(k.x) * 73856093u;
      h ^= static_cast<size_t>(k.y) * 19349663u;
      h ^= static_cast<size_t>(k.z) * 83492791u;
      return h;
    }
  };
  std::unordered_map<QuantKey, uint32_t, QuantHash> posMap;
  posMap.reserve(n);
  const float* pData = pos->f32.data();
  for (size_t i = 0; i < n; i++) {
    const QuantKey k{
        static_cast<int32_t>(std::lround(pData[i * 3 + 0] * 500.0f)),
        static_cast<int32_t>(std::lround(pData[i * 3 + 1] * 500.0f)),
        static_cast<int32_t>(std::lround(pData[i * 3 + 2] * 500.0f)),
    };
    auto [it, ins] = posMap.emplace(k, static_cast<uint32_t>(i));
    if (!ins) unite(static_cast<uint32_t>(i), it->second);
  }

  struct CompBounds {
    float minX = 1e9f, maxX = -1e9f;
    float minY = 1e9f, maxY = -1e9f;
    float minZ = 1e9f, maxZ = -1e9f;
  };
  std::unordered_map<uint32_t, CompBounds> bounds;
  bounds.reserve(std::min<size_t>(n, 256));
  for (size_t i = 0; i < n; i++) {
    const uint32_t r = findRoot(static_cast<uint32_t>(i));
    CompBounds& b = bounds[r];
    const float x = pData[i * 3 + 0];
    const float y = pData[i * 3 + 1];
    const float z = pData[i * 3 + 2];
    b.minX = std::min(b.minX, x);
    b.maxX = std::max(b.maxX, x);
    b.minY = std::min(b.minY, y);
    b.maxY = std::max(b.maxY, y);
    b.minZ = std::min(b.minZ, z);
    b.maxZ = std::max(b.maxZ, z);
  }

  std::vector<float> winInfo(n * 4u, 0.0f);
  for (size_t i = 0; i < n; i++) {
    const CompBounds& b = bounds[findRoot(static_cast<uint32_t>(i))];
    const float spanH = std::max(b.maxX - b.minX, b.maxZ - b.minZ);
    const float spanY = b.maxY - b.minY;
    if (spanH <= 3.4f && spanY <= 3.6f) {
      winInfo[i * 4u + 0] = 0.5f * (b.minX + b.maxX);
      winInfo[i * 4u + 1] = 0.5f * (b.minY + b.maxY);
      winInfo[i * 4u + 2] = 0.5f * (b.minZ + b.maxZ);
      winInfo[i * 4u + 3] = 1.0f;
    }
  }
  geo.setAttribute("aLmWinInfo", attr(std::move(winInfo), 4));
}

double hashBuildingSeed(const LandmarkBuildingDef& d) {
  uint64_t h = 14695981039346656037ull;
  for (unsigned char c : d.id) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ull;
  }
  const int64_t qx = static_cast<int64_t>(std::llround(d.x * 10.0));
  const int64_t qz = static_cast<int64_t>(std::llround(d.z * 10.0));
  h ^= static_cast<uint64_t>(qx) * 0x9e3779b97f4a7c15ull;
  h ^= static_cast<uint64_t>(qz) * 0xbf58476d1ce4e5b9ull;
  h ^= (h >> 33);
  return static_cast<double>(h & 0xffffu) / 65535.0;
}

/** Clean PBR material builder matching AssetModels / VehicleStream sRGB, linear and roughness discipline. */
gltf::MaterialMaker makeLandmarkMaterialMaker(const std::shared_ptr<const gltf::Model>& kept,
                                              const std::shared_ptr<std::vector<TexturePtr>>& maps,
                                              const std::shared_ptr<SharedTexMap>& sharedTex,
                                              const UniformPtr& uNight,
                                              const UniformPtr& uSkyZenith,
                                              const UniformPtr& uSkyHorizon,
                                              double buildingSeed,
                                              const std::shared_ptr<std::unordered_set<const Material*>>& winInfoMats) {
  return [maps, kept, sharedTex, uNight, uSkyZenith, uSkyHorizon, buildingSeed, winInfoMats](
             const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    // Deduplicate baseColor and emissive textures across landmarks before uploading to GL.
    MaterialParams dedup = plain;
    if (dedup.map && of.baseTex >= 0 && static_cast<size_t>(of.baseTex) < kept->images.size()) {
      TexturePtr shared = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(of.baseTex)], true, dedup.map);
      if (shared && shared != dedup.map) {
        dedup.map->dispose();
        dedup.map = std::move(shared);
      }
    }
    if (dedup.emissiveMap && of.emissiveTex >= 0 && static_cast<size_t>(of.emissiveTex) < kept->images.size()) {
      TexturePtr shared = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(of.emissiveTex)], true, dedup.emissiveMap);
      if (shared && shared != dedup.emissiveMap) {
        dedup.emissiveMap->dispose();
        dedup.emissiveMap = std::move(shared);
      }
    }

    const bool isBlend = of.alphaMode == "BLEND";
    const bool isMaskFoliage = isFoliageMaterialName(of.name) && (of.alphaMode == "MASK" || of.doubleSided);
    const bool hasEmissive = of.emissive[0] > 0.25 || of.emissive[1] > 0.25 || of.emissive[2] > 0.25 || of.emissiveTex >= 0;
    // Alpha-tested foliage cards keep a plain Lambert shader: full GGX PBR + double-sided card
    // overdraw was collapsing WASM frame rate when looking close at hedges/shrubs while driving.
    const bool wantPbr = !isBlend && !isMaskFoliage && !hasEmissive &&
                         (of.normalTex >= 0 || of.roughTex >= 0 || of.roughness <= 0.96 || of.metallic > 0.05);
    const double roughness = std::clamp(of.roughness, 0.04, 1.0);
    // Match AssetModels / Blender convention: omit metallicFactor=1 fallback when no metallicRoughness texture exists.
    const double metallic = of.roughTex >= 0 ? std::clamp(of.metallic, 0.0, 1.0)
                                             : (of.metallic < 0.999 ? std::clamp(of.metallic, 0.0, 1.0) : 0.0);
    const LandmarkNightKind nightKind =
        classifyLandmarkNightMaterial(of.name, dedup.map != nullptr, hasEmissive, isBlend, roughness, metallic);

    MaterialPtr m;
    if (!wantPbr) {
      m = lambert(dedup);
    } else {
      const int normal = of.normalTex;
      const int rough = of.roughTex;
      const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
      m = skinmat::make(dedup, [maps, kept, sharedTex, normal, rough, occlusion, roughness, metallic] {
        const auto tex = [&](int i) -> TexturePtr {
          if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
          if (!(*maps)[static_cast<size_t>(i)]) {
            (*maps)[static_cast<size_t>(i)] = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(i)], false);
          }
          return (*maps)[static_cast<size_t>(i)];
        };
        skinmat::Maps out;
        out.normal = tex(normal);
        out.arm = tex(rough);
        out.occlusion = occlusion;
        out.gltf = true;
        out.roughness = roughness;
        out.metallic = metallic;
        out.allowNoMap = true;
        return out;
      });
    }
    if (m) {
      if (m->name.empty()) m->name = of.name;
      // Road-surface micro-decals / flush castings (RM_* materials, e.g. bz_redzone_road_markings_v2):
      // FSB ground uses polygonOffset(-1,-1) and FSB paint uses (-2,-4); give RM_* the same paint bias
      // so +20..28 mm markings never lose the 24-bit depth test to tilted asphalt at grazing angles.
      if (of.name.rfind("RM_", 0) == 0) {
        m->polygonOffset = true;
        m->polygonOffsetFactor = -2.0;
        m->polygonOffsetUnits = -4.0;
      }
      if (nightKind != LandmarkNightKind::None) {
        applyLandmarkNightPatch(*m, nightKind, uNight, uSkyZenith, uSkyHorizon, buildingSeed);
        if (winInfoMats && landmarkNightNeedsWinInfo(nightKind)) winInfoMats->insert(m.get());
      }
    }
    return m;
  };
}

/** Estimate GPU buffer + texture memory footprint for LRU budget control (no double-counting; shared textures amortized). */
size_t estimateLandmarkBytes(Object3D& root, const std::shared_ptr<std::vector<TexturePtr>>& pbrMaps, const gltf::Model& model) {
  size_t bytes = 0;
  std::unordered_set<const BufferGeometry*> seenGeo;
  std::unordered_set<const Texture*> seenTex;
  auto addTexBytes = [&](const TexturePtr& t) {
    if (!t || !seenTex.insert(t.get()).second) return;
    size_t tb = 0;
    if (t->width > 0 && t->height > 0) {
      tb = static_cast<size_t>(t->width) * static_cast<size_t>(t->height) * 4u * 4u / 3u;
    } else {
      tb = 512u * 512u * 4u;  // conservative fallback until async decode populates dimensions
    }
    // Amortize textures shared across multiple live landmarks via sharedTextures_.
    const long refs = std::max<long>(1, t.use_count() - 1);
    bytes += tb / static_cast<size_t>(refs);
  };
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& mesh = static_cast<const Mesh&>(o);
    if (mesh.geometry && seenGeo.insert(mesh.geometry.get()).second) {
      size_t gb = 0;
      if (const AttrPtr p = mesh.geometry->position()) gb += p->count() * 12u;
      if (const AttrPtr n = mesh.geometry->normal()) gb += n->count() * 12u;
      if (const AttrPtr u = mesh.geometry->uv()) gb += u->count() * 8u;
      if (mesh.geometry->index) gb += mesh.geometry->index->count() * 4u;
      // Shared template geometry is counted once across all live clone slots.
      const size_t refs = static_cast<size_t>(std::max<long>(1, mesh.geometry.use_count() - 1));
      bytes += gb / refs;
    }
    if (mesh.material) {
      addTexBytes(mesh.material->map);
      addTexBytes(mesh.material->emissiveMap);
      addTexBytes(mesh.material->alphaMap);
    }
  });
  if (pbrMaps) {
    for (const TexturePtr& t : *pbrMaps) addTexBytes(t);
  }
  if (seenTex.empty() && !model.images.empty()) {
    for (const gltf::Image& img : model.images) {
      int w = 0, h = 0;
      if (!img.bytes.empty() && gltf::imageSize(img.bytes, w, h)) {
        bytes += static_cast<size_t>(w) * static_cast<size_t>(h) * 4u * 4u / 3u;
      }
    }
  }
  return std::max<size_t>(bytes, 64u * 1024u);
}

/** Collect unique BufferGeometry and Texture handles owned by a landmark subtree so unshared ones can be disposed safely. */
void collectLandmarkResources(Object3D& root, const std::shared_ptr<std::vector<TexturePtr>>& pbrMaps,
                              std::vector<GeometryPtr>& geos, std::vector<TexturePtr>& texs) {
  std::unordered_set<const BufferGeometry*> seenG;
  std::unordered_set<const Texture*> seenT;
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (mesh.geometry && seenG.insert(mesh.geometry.get()).second) geos.push_back(mesh.geometry);
    if (mesh.material) {
      for (const TexturePtr& t : {mesh.material->map, mesh.material->emissiveMap, mesh.material->alphaMap}) {
        if (t && seenT.insert(t.get()).second) texs.push_back(t);
      }
    }
  });
  if (pbrMaps) {
    for (const TexturePtr& t : *pbrMaps) {
      if (t && seenT.insert(t.get()).second) texs.push_back(t);
    }
  }
}

/** Crisp white German thermoplastic paint material for StVO Zeichen 299 zig-zag markings. */
const MaterialPtr& zigzagMaterial() {
  static const auto* mat = new MaterialPtr([] {
    MaterialParams p;
    p.color = Color(0xeeede8);
    p.polygonOffset = true;
    p.polygonOffsetFactor = -2.0;
    p.polygonOffsetUnits = -4.0;
    p.side = Side::Front;
    p.name = "landmark:zigzag299";
    return lambert(p);
  }());
  return *mat;
}

/**
 * Shared procedural ribbed concrete material for DIN 32984 dropped-kerb tactile ramps
 * (`Bordsteinabsenkung` ribbed slabs + flush concrete `Rinnensteine` gutter stones).
 */
const MaterialPtr& tactileRampMaterial() {
  static const auto* mat = new MaterialPtr([] {
    constexpr int W = 128;
    constexpr int H = 128;
    std::vector<uint8_t> albedo(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u, 255);
    std::vector<double> height(static_cast<size_t>(W) * static_cast<size_t>(H), 0.0);

    const auto noise = [](int x, int y) -> double {
      uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
      h = (h ^ (h >> 13)) * 1274126177u;
      h ^= (h >> 16);
      return static_cast<double>(h & 0xffffu) / 65535.0;
    };

    for (int y = 0; y < H; y++) {
      const double v = static_cast<double>(y) / static_cast<double>(H - 1);
      const bool gutter = v >= 0.72;
      for (int x = 0; x < W; x++) {
        const double u = static_cast<double>(x) / static_cast<double>(W);
        const double grain = (noise(x, y) - 0.5) * 10.0;
        double lum = 0.0;
        double hVal = 0.5;
        if (!gutter) {
          // Ribbed tactile slab (DIN 32984 Rippenplatte): 10 parallel ribs per 60 cm tile
          const double ribPhase = std::fmod(u * 10.0, 1.0);
          const double rib = (ribPhase > 0.22 && ribPhase < 0.72) ? 1.0 : 0.0;
          // Bevel transitions for crisp normal slope
          double bevel = rib;
          if (ribPhase >= 0.14 && ribPhase <= 0.22) bevel = (ribPhase - 0.14) / 0.08;
          else if (ribPhase >= 0.72 && ribPhase <= 0.80) bevel = 1.0 - (ribPhase - 0.72) / 0.08;
          hVal = 0.35 + 0.60 * bevel;
          lum = 172.0 + 38.0 * bevel + grain;

          // 30 cm concrete slab joint lines
          const bool jointU = (x < 2 || x >= W - 1 || std::abs(x - W / 2) <= 1);
          const bool jointV = (y < 2 || std::abs(y - static_cast<int>(0.36 * H)) <= 1 || std::abs(y - static_cast<int>(0.72 * H)) <= 1);
          if (jointU || jointV) {
            lum -= 42.0;
            hVal = 0.08;
          }
        } else {
          // Flush concrete gutter stones (Rinnensteine) along the road edge
          const double gv = (v - 0.72) / 0.28;
          const double channelDip = std::sin(gv * 3.14159265358979323846);
          hVal = 0.45 - 0.14 * channelDip;
          lum = 166.0 - 16.0 * channelDip + grain * 1.15;

          // Stone joints every ~24 cm along kerb
          const double stonePhase = std::fmod(u * 2.5, 1.0);
          const bool jointStone = (stonePhase < 0.04 || stonePhase > 0.96 || y >= H - 2);
          if (jointStone) {
            lum -= 36.0;
            hVal = 0.10;
          }
        }

        const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x);
        height[idx] = hVal;
        const auto clampByte = [](double val) -> uint8_t {
          return static_cast<uint8_t>(std::clamp(std::lround(val), 0l, 255l));
        };
        albedo[idx * 4 + 0] = clampByte(lum);
        albedo[idx * 4 + 1] = clampByte(lum + 1.5);
        albedo[idx * 4 + 2] = clampByte(lum - 2.5);
        albedo[idx * 4 + 3] = 255;
      }
    }

    // Derive tangent-space normal map from heightfield so sunlight catches the tactile ribs
    std::vector<uint8_t> normalPx(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u, 255);
    const auto sampleH = [&](int x, int y) -> double {
      const int wx = (x % W + W) % W;
      const int wy = std::clamp(y, 0, H - 1);
      return height[static_cast<size_t>(wy) * static_cast<size_t>(W) + static_cast<size_t>(wx)];
    };
    for (int y = 0; y < H; y++) {
      for (int x = 0; x < W; x++) {
        const double dx = (sampleH(x + 1, y) - sampleH(x - 1, y)) * 2.4;
        const double dy = (sampleH(x, y + 1) - sampleH(x, y - 1)) * 2.4;
        double nx = -dx, ny = -dy, nz = 1.0;
        const double inv = 1.0 / std::sqrt(nx * nx + ny * ny + nz * nz);
        nx *= inv;
        ny *= inv;
        nz *= inv;
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4u;
        normalPx[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround((nx * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround((ny * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround((nz * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 3] = 255;
      }
    }

    TexturePtr colTex = dataTexture(std::move(albedo), W, H, PixelFormat::RGBA);
    colTex->srgb = true;
    colTex->wrapS = Wrapping::Repeat;
    colTex->wrapT = Wrapping::ClampToEdge;
    colTex->anisotropy = 4;

    TexturePtr norTex = dataTexture(std::move(normalPx), W, H, PixelFormat::RGBA);
    norTex->srgb = false;
    norTex->wrapS = Wrapping::Repeat;
    norTex->wrapT = Wrapping::ClampToEdge;
    norTex->anisotropy = 4;

    MaterialParams p;
    p.color = Color(0xffffff);
    p.map = colTex;
    p.polygonOffset = true;
    p.polygonOffsetFactor = -1.5;
    p.polygonOffsetUnits = -3.0;
    p.side = Side::Front;
    p.name = "landmark:tactileRamp";
    return skinmat::make(p, [norTex] {
      skinmat::Maps maps;
      maps.normal = norTex;
      maps.roughness = 0.84;
      maps.metallic = 0.0;
      return maps;
    });
  }());
  return *mat;
}

/** Emit one upward-facing quad into `(pos, nor, uv, idx)` with automatic CCW +Y winding. */
void emitUpQuad(const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d,
                double ua, double va, double ub, double vb, double uc, double vc, double ud, double vd,
                std::vector<float>& pos, std::vector<float>& nor, std::vector<float>& uv, std::vector<uint32_t>& idx) {
  const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
  const Vector3 pts[4] = {a, b, c, d};
  const double uvs[4][2] = {{ua, va}, {ub, vb}, {uc, vc}, {ud, vd}};
  for (int k = 0; k < 4; k++) {
    pos.insert(pos.end(), {static_cast<float>(pts[k].x), static_cast<float>(pts[k].y), static_cast<float>(pts[k].z)});
    nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
    uv.insert(uv.end(), {static_cast<float>(uvs[k][0]), static_cast<float>(uvs[k][1])});
  }
  const double ux = b.x - a.x, uz = b.z - a.z;
  const double vx = c.x - a.x, vz = c.z - a.z;
  const double crossY = uz * vx - ux * vz;
  if (crossY >= 0.0) {
    idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  } else {
    idx.insert(idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
  }
}

double sampleDecalY(double x, double z, TileManager& tiles, const std::function<double(double, double)>& surfaceFn) {
  const double th = tiles.heightAt(x, z);
  const double sh = surfaceFn ? surfaceFn(x, z) : std::numeric_limits<double>::quiet_NaN();
  if (std::isfinite(th) && std::isfinite(sh)) return std::max(th, sh);
  return std::isfinite(sh) ? sh : th;
}

/** Append a terrain-conformed flat ribbon segment from `(ax, az)` to `(bx, bz)`. */
bool appendRibbonSegment(double ax, double az, double bx, double bz, double halfWidth, double liftY,
                         TileManager& tiles, const std::function<double(double, double)>& surfaceFn,
                         std::vector<float>& pos, std::vector<float>& nor,
                         std::vector<float>& uv, std::vector<uint32_t>& idx) {
  const double dx = bx - ax, dz = bz - az;
  const double len = std::hypot(dx, dz);
  if (len < 1e-4) return true;
  const double rx = -dz / len, rz = dx / len;
  const int steps = std::max(1, static_cast<int>(std::ceil(len / 0.6)));
  std::vector<Vector3> left(static_cast<size_t>(steps) + 1u);
  std::vector<Vector3> right(static_cast<size_t>(steps) + 1u);
  for (int i = 0; i <= steps; i++) {
    const double t = static_cast<double>(i) / static_cast<double>(steps);
    const double cx = ax + dx * t, cz = az + dz * t;
    const double lx = cx - rx * halfWidth, lz = cz - rz * halfWidth;
    const double px = cx + rx * halfWidth, pz = cz + rz * halfWidth;
    const double yl = sampleDecalY(lx, lz, tiles, surfaceFn);
    const double yr = sampleDecalY(px, pz, tiles, surfaceFn);
    if (!std::isfinite(yl) || !std::isfinite(yr)) return false;
    left[static_cast<size_t>(i)].set(lx, yl + liftY, lz);
    right[static_cast<size_t>(i)].set(px, yr + liftY, pz);
  }
  for (int i = 0; i < steps; i++) {
    const double v0 = static_cast<double>(i) / static_cast<double>(steps);
    const double v1 = static_cast<double>(i + 1) / static_cast<double>(steps);
    emitUpQuad(left[static_cast<size_t>(i)], right[static_cast<size_t>(i)],
               right[static_cast<size_t>(i + 1)], left[static_cast<size_t>(i + 1)],
               0.0, v0, 1.0, v0, 1.0, v1, 0.0, v1, pos, nor, uv, idx);
  }
  return true;
}

/** Build StVO Zeichen 299 open white zig-zag no-parking road marking conformed onto terrain/road. */
std::shared_ptr<Mesh> buildZigzag299Mesh(const LandmarkDecalDef& d, TileManager& tiles,
                                         const std::function<double(double, double)>& surfaceFn) {
  const double dx = d.x1 - d.x0, dz = d.z1 - d.z0;
  const double len = std::hypot(dx, dz);
  if (len < 0.4) return nullptr;
  const double tx = dx / len, tz = dz / len;
  const double nx = -tz, nz = tx;
  const double hw = std::clamp(d.width, 0.3, 6.0) * 0.5;
  const int cycles = std::clamp(d.cycles, 1, 32);
  const double halfSw = ZIGZAG_STROKE_W * 0.5;

  const auto pt = [&](double s, double across) -> std::pair<double, double> {
    return {d.x0 + tx * s + nx * across, d.z0 + tz * s + nz * across};
  };

  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;

  // 1. Solid transverse start bar and closing end bar
  {
    const auto [s0x, s0z] = pt(0.0, -hw - halfSw);
    const auto [s1x, s1z] = pt(0.0, hw + halfSw);
    if (!appendRibbonSegment(s0x, s0z, s1x, s1z, halfSw, ZIGZAG_LIFT_Y, tiles, surfaceFn, pos, nor, uv, idx)) return nullptr;
    const auto [e0x, e0z] = pt(len, -hw - halfSw);
    const auto [e1x, e1z] = pt(len, hw + halfSw);
    if (!appendRibbonSegment(e0x, e0z, e1x, e1z, halfSw, ZIGZAG_LIFT_Y, tiles, surfaceFn, pos, nor, uv, idx)) return nullptr;
  }

  // 2. N sharp zig-zag strokes (2*N mitered diagonal legs from s = 0 to s = len)
  const int nPts = cycles * 2 + 1;
  std::vector<std::pair<double, double>> spine(static_cast<size_t>(nPts));
  for (int i = 0; i < nPts; i++) {
    const double s = len * (static_cast<double>(i) / static_cast<double>(cycles * 2));
    const double side = (i % 2 == 0) ? -hw : hw;
    spine[static_cast<size_t>(i)] = pt(s, side);
  }

  // Compute clean mitered left/right corner offsets at each zig-zag vertex
  std::vector<std::pair<double, double>> leftV(static_cast<size_t>(nPts));
  std::vector<std::pair<double, double>> rightV(static_cast<size_t>(nPts));
  for (int i = 0; i < nPts; i++) {
    double n0x = 0.0, n0z = 0.0, n1x = 0.0, n1z = 0.0;
    if (i > 0) {
      const double sx = spine[static_cast<size_t>(i)].first - spine[static_cast<size_t>(i - 1)].first;
      const double sz = spine[static_cast<size_t>(i)].second - spine[static_cast<size_t>(i - 1)].second;
      const double sl = std::max(1e-6, std::hypot(sx, sz));
      n0x = -sz / sl;
      n0z = sx / sl;
    }
    if (i + 1 < nPts) {
      const double sx = spine[static_cast<size_t>(i + 1)].first - spine[static_cast<size_t>(i)].first;
      const double sz = spine[static_cast<size_t>(i + 1)].second - spine[static_cast<size_t>(i)].second;
      const double sl = std::max(1e-6, std::hypot(sx, sz));
      n1x = -sz / sl;
      n1z = sx / sl;
    }
    double ox = 0.0, oz = 0.0;
    if (i == 0) {
      ox = n1x * halfSw;
      oz = n1z * halfSw;
    } else if (i == nPts - 1) {
      ox = n0x * halfSw;
      oz = n0z * halfSw;
    } else {
      double mx = n0x + n1x, mz = n0z + n1z;
      const double ml = std::hypot(mx, mz);
      if (ml > 1e-4) {
        mx /= ml;
        mz /= ml;
        const double denom = std::max(0.45, mx * n0x + mz * n0z);
        const double miterLen = std::min(halfSw * 2.1, halfSw / denom);
        ox = mx * miterLen;
        oz = mz * miterLen;
      } else {
        ox = n0x * halfSw;
        oz = n0z * halfSw;
      }
    }
    leftV[static_cast<size_t>(i)] = {spine[static_cast<size_t>(i)].first - ox, spine[static_cast<size_t>(i)].second - oz};
    rightV[static_cast<size_t>(i)] = {spine[static_cast<size_t>(i)].first + ox, spine[static_cast<size_t>(i)].second + oz};
  }

  for (int i = 0; i + 1 < nPts; i++) {
    const auto [alx, alz] = leftV[static_cast<size_t>(i)];
    const auto [arx, arz] = rightV[static_cast<size_t>(i)];
    const auto [blx, blz] = leftV[static_cast<size_t>(i + 1)];
    const auto [brx, brz] = rightV[static_cast<size_t>(i + 1)];
    const double legLen = std::hypot(spine[static_cast<size_t>(i + 1)].first - spine[static_cast<size_t>(i)].first,
                                     spine[static_cast<size_t>(i + 1)].second - spine[static_cast<size_t>(i)].second);
    const int steps = std::max(1, static_cast<int>(std::ceil(legLen / 0.6)));
    std::vector<Vector3> lPts(static_cast<size_t>(steps) + 1u), rPts(static_cast<size_t>(steps) + 1u);
    for (int k = 0; k <= steps; k++) {
      const double f = static_cast<double>(k) / static_cast<double>(steps);
      const double lx = alx + (blx - alx) * f, lz = alz + (blz - alz) * f;
      const double rx = arx + (brx - arx) * f, rz = arz + (brz - arz) * f;
      const double yl = sampleDecalY(lx, lz, tiles, surfaceFn);
      const double yr = sampleDecalY(rx, rz, tiles, surfaceFn);
      if (!std::isfinite(yl) || !std::isfinite(yr)) return nullptr;
      lPts[static_cast<size_t>(k)].set(lx, yl + ZIGZAG_LIFT_Y, lz);
      rPts[static_cast<size_t>(k)].set(rx, yr + ZIGZAG_LIFT_Y, rz);
    }
    for (int k = 0; k < steps; k++) {
      const double v0 = static_cast<double>(k) / static_cast<double>(steps);
      const double v1 = static_cast<double>(k + 1) / static_cast<double>(steps);
      emitUpQuad(lPts[static_cast<size_t>(k)], rPts[static_cast<size_t>(k)],
                 rPts[static_cast<size_t>(k + 1)], lPts[static_cast<size_t>(k + 1)],
                 0.0, v0, 1.0, v0, 1.0, v1, 0.0, v1, pos, nor, uv, idx);
    }
  }

  if (idx.empty()) return nullptr;
  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("normal", attr(std::move(nor), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeBoundingSphere();

  auto mesh = make<Mesh>(geo, zigzagMaterial());
  mesh->name = "landmark:decal:" + d.id;
  mesh->renderOrder = 2;
  mesh->receiveShadow = true;
  mesh->castShadow = false;
  mesh->frustumCulled = true;
  return mesh;
}

/** Build a terrain/road-conformed DIN 32984 grooved tactile dropped-kerb ramp + flush gutter stone mesh. */
std::shared_ptr<Mesh> buildTactileRampMesh(const LandmarkDecalDef& d, TileManager& tiles,
                                           const std::function<double(double, double)>& surfaceFn) {
  const double length = std::clamp(d.length, 0.4, 20.0);
  const double width = std::clamp(d.width, 0.25, 6.0);
  const double yaw = d.yawDeg * DEG_TO_RAD;
  const double tx = std::cos(yaw), tz = -std::sin(yaw);
  const double wx = std::sin(yaw), wz = std::cos(yaw);

  const int segU = std::max(2, static_cast<int>(std::ceil(length / 0.30)));
  const int segV = std::max(2, static_cast<int>(std::ceil(width / 0.22)));

  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  pos.reserve(static_cast<size_t>(segU + 1) * static_cast<size_t>(segV + 1) * 3u);
  uv.reserve(static_cast<size_t>(segU + 1) * static_cast<size_t>(segV + 1) * 2u);
  idx.reserve(static_cast<size_t>(segU) * static_cast<size_t>(segV) * 6u);

  const double uRepeats = length / 0.60;
  for (int iv = 0; iv <= segV; iv++) {
    const double fv = static_cast<double>(iv) / static_cast<double>(segV);
    const double lv = (fv - 0.5) * width;
    // Slight concrete slab profile: gentle 4 mm crown on the tactile slab, flush gutter lip
    const double slabLift = fv < 0.72 ? 0.004 * std::sin((fv / 0.72) * 3.14159265358979323846) : 0.0;
    for (int iu = 0; iu <= segU; iu++) {
      const double fu = static_cast<double>(iu) / static_cast<double>(segU);
      const double lu = (fu - 0.5) * length;
      const double px = d.x + tx * lu + wx * lv;
      const double pz = d.z + tz * lu + wz * lv;
      const double py = sampleDecalY(px, pz, tiles, surfaceFn);
      if (!std::isfinite(py)) return nullptr;
      pos.insert(pos.end(), {static_cast<float>(px), static_cast<float>(py + TACTILE_LIFT_Y + slabLift), static_cast<float>(pz)});
      uv.insert(uv.end(), {static_cast<float>(fu * uRepeats), static_cast<float>(fv)});
    }
  }

  // Verify winding against +Y once on the first cell so normals always point skyward.
  const int stride = segU + 1;
  const double ux = static_cast<double>(pos[3]) - static_cast<double>(pos[0]);
  const double uz = static_cast<double>(pos[5]) - static_cast<double>(pos[2]);
  const double vx = static_cast<double>(pos[static_cast<size_t>(stride) * 3]) - static_cast<double>(pos[0]);
  const double vz = static_cast<double>(pos[static_cast<size_t>(stride) * 3 + 2]) - static_cast<double>(pos[2]);
  const bool flip = (uz * vx - ux * vz) < 0.0;

  for (int iv = 0; iv < segV; iv++) {
    for (int iu = 0; iu < segU; iu++) {
      const uint32_t a = static_cast<uint32_t>(iv * stride + iu);
      const uint32_t b = a + 1u;
      const uint32_t c = a + static_cast<uint32_t>(stride);
      const uint32_t e = c + 1u;
      if (!flip) idx.insert(idx.end(), {a, b, e, a, e, c});
      else idx.insert(idx.end(), {a, e, b, a, c, e});
    }
  }

  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeVertexNormals();
  geo->computeBoundingSphere();

  auto mesh = make<Mesh>(geo, tactileRampMaterial());
  mesh->name = "landmark:decal:" + d.id;
  mesh->renderOrder = 1;
  mesh->receiveShadow = true;
  mesh->castShadow = false;
  mesh->frustumCulled = true;
  return mesh;
}

}  // namespace

LandmarkNightKind classifyLandmarkNightMaterial(const std::string& name, bool hasBaseTex, bool hasEmissive,
                                                bool isBlend, double roughness, double metallic) {
  const std::string low = lowerMatAscii(name);
  // 1. Pre-baked GLB emissive lamps / LEDs / foyers: keep traffic signals always-on, dusk-gate architectural lights.
  if (hasEmissive) {
    if (containsAny(low, {"signal", "beacon", "traffic"})) return LandmarkNightKind::None;
    return LandmarkNightKind::StaticEmissive;
  }

  // 2. Hard deny-list: garage doors, spandrels (Bruestungen), frames, shutters, opaque walls/roofs, canopies NEVER glow!
  if (containsAny(low, {"garage", "spandrel", "brust", "bruest", "shutter", "rollladen", "frame", "mullion",
                        "sill", "plinth", "brick", "plaster", "stucco", "roof", "concrete", "balcony",
                        "asphalt", "paving", "grass", "lawn", "soil", "bark", "leaf", "foliage", "tree",
                        "wood", "steel", "galv", "iron", "rail", "fence", "sign", "plaque", "canopy",
                        "wheel", "ballast", "sleeper", "track", "trim", "paint", "mirror", "car", "bus"})) {
    return LandmarkNightKind::None;
  }

  // 3. Dedicated Baunatal textured atlases with pixel-exact glass-only UV masks.
  if (low.find("tha7windowatlas") != std::string::npos || low.find("windowatlas4x2") != std::string::npos) {
    return LandmarkNightKind::WindowAtlas4x2DE;
  }
  if (low.find("windowatlas") != std::string::npos) return LandmarkNightKind::WindowAtlasDE;
  if (low.find("entrancedooratlas") != std::string::npos) return LandmarkNightKind::EntranceDoorDE;
  if (low.find("shopfrontsatlas") != std::string::npos) return LandmarkNightKind::ShopfrontsAtlasDE;
  if (low.find("entrancedetailsatlas") != std::string::npos) return LandmarkNightKind::EntranceDetailsDE;

  // 4. Reject remaining generic doors, solid matte materials, metals, and blended transparent canopies.
  if (low.find("door") != std::string::npos) return LandmarkNightKind::None;
  if (isBlend || hasBaseTex || roughness > 0.32 || metallic > 0.45) return LandmarkNightKind::None;

  // 5. Tinted/dark architectural glass & skylights: vertical upper-story panes only (cellars & roof skylights strictly 0).
  if (containsAny(low, {"darkglass", "skylight", "glass_dark", "glassdark"})) return LandmarkNightKind::SubtleDarkGlass;

  // 6. Solid glazed architectural facade window materials (ReflectiveGlass*, BN_Glass_Win, W*_Glass, KW_Glass, etc.).
  if (containsAny(low, {"glass", "window", "glaz", "fenster", "vitrin"})) return LandmarkNightKind::ArchWindowGlass;
  return LandmarkNightKind::None;
}

double landmarkNightFactor(double sunElevationDeg) {
  return smoothstepRange(4.0, -3.5, sunElevationDeg);
}

double windowAtlasGlassMask(double u, double v, int* cellKindOut) {
  const double fu = u - std::floor(u);
  const double fv = v - std::floor(v);
  constexpr double epsU = 0.0018;
  constexpr double epsV = 0.0022;
  double best = 0.0;
  int bestKind = 0;
  for (const AtlasPaneRect& r : WINDOW_ATLAS_PANES) {
    const double mx = smoothstepRange(r.u0, r.u0 + epsU, fu) * (1.0 - smoothstepRange(r.u1 - epsU, r.u1, fu));
    const double my = smoothstepRange(r.v0, r.v0 + epsV, fv) * (1.0 - smoothstepRange(r.v1 - epsV, r.v1, fv));
    const double m = mx * my;
    if (m > best) {
      best = m;
      bestKind = r.kind;
    }
  }
  if (cellKindOut) *cellKindOut = best > 0.001 ? bestKind : 0;
  return best;
}

LandmarkRenderer::LandmarkRenderer() {
  group->name = "landmarks";
  group->visible = false;
  // Adaptive default streamed-memory cap: weaker devices (<= 3 GB) start well below the 1.5 GiB ceiling.
  if (plat::deviceMemory() <= 3.0) maxBytes_ = 512ull * 1024ull * 1024ull;
}

LandmarkRenderer::~LandmarkRenderer() {
  *alive_ = false;
  if (maskState_) maskState_->boxes.clear();
  cancelAllAsyncParses();
  pendingBodies_.clear();
  pendingInstalls_.clear();
  inflightUrls_.clear();
  coverBatchActive_ = false;
  for (BuildingSlot& slot : buildings_) {
    slot.loading = false;
    slot.pendingParse = false;
    slot.coversPending = false;
  }
  for (BuildingSlot& slot : buildings_) disposeBuilding(slot);
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  buildings_.clear();
  decals_.clear();
}

double LandmarkRenderer::lookAheadMeters(double vx, double vz) {
  const double speed = std::hypot(vx, vz);
  if (speed <= 1.5) return 0.0;
  return std::clamp(speed * 8.0, 120.0, 450.0);
}

double LandmarkRenderer::corridorDistance(double camX, double camZ, double px, double pz, double vx, double vz) {
  const double speed = std::hypot(vx, vz);
  if (speed <= 1e-6) return std::hypot(px - camX, pz - camZ);
  const double la = std::max(1.0, lookAheadMeters(vx, vz));
  const double dx = vx / speed, dz = vz / speed;
  const double rx = px - camX, rz = pz - camZ;
  const double t = std::clamp(rx * dx + rz * dz, 0.0, la);
  const double cx = camX + dx * t, cz = camZ + dz * t;
  return std::hypot(px - cx, pz - cz);
}

bool LandmarkRenderer::inPrefetchCorridor(double camX, double camZ, double px, double pz, double radius,
                                          double radiusScale, double vx, double vz) {
  const double effR = radius * std::clamp(radiusScale, 0.25, 2.0);
  const double d = std::hypot(px - camX, pz - camZ);
  if (d <= effR) return true;
  const double la = lookAheadMeters(vx, vz);
  if (la <= 0.0) return false;
  if (d > effR + la) return false;
  return corridorDistance(camX, camZ, px, pz, vx, vz) <= std::max(effR, radius);
}

double LandmarkRenderer::prefetchPriority(double camX, double camZ, double px, double pz, double radius,
                                          double radiusScale, double vx, double vz, bool isTree) {
  const double cd = corridorDistance(camX, camZ, px, pz, vx, vz);
  const double d = std::hypot(px - camX, pz - camZ);
  double score = cd + 0.08 * d;
  if (isTree) score += 20000.0;
  return score;
}

void LandmarkRenderer::setLayerVisible(bool on) {
  if (layerVisible_ != on) collisionRev_++;
  layerVisible_ = on;
  group->visible = lastActive_ && layerVisible_;
}

void LandmarkRenderer::setReflectionMode(bool on, bool aggressive) {
  for (BuildingSlot& slot : buildings_) {
    if (!slot.node || !slot.placed || slot.isInstancedTree) continue;
    if (!isReflectionMicroDetailSlot(slot.def.id)) continue;
    if (on) {
      slot.savedReflVisible = slot.node->visible;
      slot.node->visible = false;
    } else {
      slot.node->visible = slot.savedReflVisible;
    }
  }
  if (aggressive) {
    for (DecalSlot& d : decals_) {
      if (d.mesh) d.mesh->visible = on ? false : true;
    }
  }
}

void LandmarkRenderer::setNight(double nightFactor, const Vector3& sunDir, const Color& zenith, const Color& horizon) {
  (void)sunDir;
  nightFactor_ = std::clamp(nightFactor, 0.0, 1.0);
  uNight_->value = nightFactor_;
  std::get<Color>(uSkyZenith_->value).copy(zenith);
  std::get<Color>(uSkyHorizon_->value).copy(horizon);
}

bool LandmarkRenderer::setManifestJson(const std::string& json, const std::string& baseUrl) {
  manifestOverride_ = true;
  manifestAsked_ = true;
  manifestGen_++;
  inflightFetches_ = 0;
  cancelAllAsyncParses();
  pendingBodies_.clear();
  pendingInstalls_.clear();
  inflightUrls_.clear();
  templateCache_.clear();
  persistentTemplates_.clear();
  coverBatchActive_ = false;
  parsesThisFrame_ = 0;
  parseCooldownFrames_ = 0;
  maskedTileRev_.clear();
  maskedGroundRev_.clear();
  maskedStructRev_.clear();
  maskedTreeRev_.clear();

  // Release any previous buildings/decals and mark masks dirty for the next update()
  for (BuildingSlot& slot : buildings_) {
    slot.loading = false;
    slot.pendingParse = false;
    slot.coversPending = false;
  }
  for (BuildingSlot& slot : buildings_) disposeBuilding(slot);
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  buildings_.clear();
  decals_.clear();
  buildingDefs_.clear();
  decalDefs_.clear();
  groundSurfaces_.clear();
  drivableDeckSurfaces_.clear();
  drivableDeckTriCount_ = 0;
  drivableDirty_ = true;
  collisionRev_++;
  manifestLoaded_ = false;
  masksDirty_ = true;
  masksDirtyAll_ = true;

  if (!baseUrl.empty()) baseUrl_ = ensureTrailingSlash(baseUrl);
  else baseUrl_ = plat::locationBase() + "game_assets/";

  if (!parseManifest(json)) return false;
  manifestLoaded_ = true;
  lastSyncTileCount_ = static_cast<size_t>(-1);
  return true;
}

void LandmarkRenderer::attachSignRenderer(SignRenderer& signs) {
  if (signs_ == &signs) {
    signRebuildNeeded_ = true;
    return;
  }
  signs_ = &signs;
  signRebuildNeeded_ = true;
  auto prev = signs.editPost;
  const std::weak_ptr<MaskState> wState = maskState_;
  signs.editPost = [prev, wState](const SignPost& p) -> std::optional<SignPost> {
    std::optional<SignPost> edited = prev ? prev(p) : std::optional<SignPost>(p);
    if (!edited) return std::nullopt;
    const std::shared_ptr<MaskState> st = wState.lock();
    if (!st || st->signBoxes.empty()) return edited;
    for (const LandmarkSignMask& mask : st->signBoxes) {
      if (!mask.box.contains(edited->x, edited->z)) continue;
      if (mask.codes.empty()) return std::nullopt;
      const auto matches = [&](const std::string& code) {
        const std::string base = baseSignCode(code);
        return std::find(mask.codes.begin(), mask.codes.end(), base) != mask.codes.end();
      };
      edited->s.erase(std::remove_if(edited->s.begin(), edited->s.end(), matches), edited->s.end());
      if (edited->b) {
        edited->b->erase(std::remove_if(edited->b->begin(), edited->b->end(), matches), edited->b->end());
        if (edited->b->empty()) edited->b.reset();
      }
      if (edited->s.empty() && (!edited->b || edited->b->empty())) return std::nullopt;
    }
    return edited;
  };
}

std::optional<SignPost> LandmarkRenderer::filterSignPost(const SignPost& p) const {
  if (!maskState_ || maskState_->signBoxes.empty()) return p;
  std::optional<SignPost> edited = p;
  for (const LandmarkSignMask& mask : maskState_->signBoxes) {
    if (!mask.box.contains(edited->x, edited->z)) continue;
    if (mask.codes.empty()) return std::nullopt;
    const auto matches = [&](const std::string& code) {
      const std::string base = baseSignCode(code);
      return std::find(mask.codes.begin(), mask.codes.end(), base) != mask.codes.end();
    };
    edited->s.erase(std::remove_if(edited->s.begin(), edited->s.end(), matches), edited->s.end());
    if (edited->b) {
      edited->b->erase(std::remove_if(edited->b->begin(), edited->b->end(), matches), edited->b->end());
      if (edited->b->empty()) edited->b.reset();
    }
    if (edited->s.empty() && (!edited->b || edited->b->empty())) return std::nullopt;
  }
  return edited;
}

bool LandmarkRenderer::parseManifest(const std::string& json) {
  Json root;
  if (!Json::parse(json, root) || !root.isObject()) return false;

  std::vector<LandmarkBuildingDef> parsedBuildings;
  if (const Json& arr = root.at("buildings"); arr.isArray()) {
    parsedBuildings.reserve(arr.array.size());
    for (size_t i = 0; i < arr.array.size(); i++) {
      const Json& item = arr.array[i];
      if (!item.isObject()) continue;
      const Json& jGlb = item.at("glb");
      const Json& jX = item.at("x");
      const Json& jZ = item.at("z");
      if (!jGlb.isString() || jGlb.str.empty() || !jX.isNumber() || !jZ.isNumber()) continue;
      if (!std::isfinite(jX.number) || !std::isfinite(jZ.number)) continue;

      LandmarkBuildingDef b;
      b.id = (item.at("id").isString() && !item.at("id").str.empty()) ? item.at("id").str : ("landmark_" + std::to_string(i));
      b.glb = jGlb.str;
      b.x = jX.number;
      b.z = jZ.number;
      if (item.at("yOffset").isNumber() && std::isfinite(item.at("yOffset").number)) b.yOffset = item.at("yOffset").number;
      if (item.at("yawDeg").isNumber() && std::isfinite(item.at("yawDeg").number)) b.yawDeg = item.at("yawDeg").number;
      if (item.at("scale").isNumber() && std::isfinite(item.at("scale").number) && item.at("scale").number > 0.0)
        b.scale = std::clamp(item.at("scale").number, 0.01, 100.0);
      if (item.at("radius").isNumber() && std::isfinite(item.at("radius").number) && item.at("radius").number > 0.0)
        b.radius = std::clamp(item.at("radius").number, 20.0, 5000.0);
      if (const Json& ga = item.at("groundAnchor"); ga.isArray() && ga.array.size() >= 2 &&
          ga.array[0].isNumber() && ga.array[1].isNumber() &&
          std::isfinite(ga.array[0].number) && std::isfinite(ga.array[1].number)) {
        b.hasGroundAnchor = true;
        b.groundAnchorX = ga.array[0].number;
        b.groundAnchorZ = ga.array[1].number;
      }

      auto parseBox = [](const Json& obj, LandmarkMaskBox& out) -> bool {
        if (!obj.isObject()) return false;
        const Json& x0 = obj.at("minX");
        const Json& x1 = obj.at("maxX");
        const Json& z0 = obj.at("minZ");
        const Json& z1 = obj.at("maxZ");
        if (x0.isNumber() && x1.isNumber() && z0.isNumber() && z1.isNumber() &&
            std::isfinite(x0.number) && std::isfinite(x1.number) && std::isfinite(z0.number) && std::isfinite(z1.number)) {
          out.minX = std::min(x0.number, x1.number);
          out.maxX = std::max(x0.number, x1.number);
          out.minZ = std::min(z0.number, z1.number);
          out.maxZ = std::max(z0.number, z1.number);
          const Json& y0 = obj.at("minY");
          const Json& y1 = obj.at("maxY");
          if (y0.isNumber() && std::isfinite(y0.number)) {
            out.hasY = true;
            out.minY = y0.number;
          }
          if (y1.isNumber() && std::isfinite(y1.number)) {
            out.hasY = true;
            out.maxY = y1.number;
          }
          if (out.hasY && out.minY > out.maxY) std::swap(out.minY, out.maxY);
          return out.valid();
        }
        return false;
      };
      parseBox(item.at("mask"), b.mask);
      if (const Json& ms = item.at("masks"); ms.isArray()) {
        for (const Json& mbox : ms.array) {
          LandmarkMaskBox mb;
          if (parseBox(mbox, mb)) b.masks.push_back(mb);
        }
      }
      if (const Json& gm = item.at("groundMask"); gm.isArray()) {
        for (const Json& gbox : gm.array) {
          LandmarkMaskBox gb;
          if (parseBox(gbox, gb)) b.groundMasks.push_back(gb);
        }
        if (!b.groundMasks.empty()) b.groundMask = b.groundMasks.front();
      } else if (parseBox(gm, b.groundMask)) {
        b.groundMasks.push_back(b.groundMask);
      }
      if (const Json& gms = item.at("groundMasks"); gms.isArray()) {
        for (const Json& gbox : gms.array) {
          LandmarkMaskBox gb;
          if (parseBox(gbox, gb)) b.groundMasks.push_back(gb);
        }
        if (!b.groundMask.valid() && !b.groundMasks.empty()) b.groundMask = b.groundMasks.front();
      }
      if (const Json& ct = item.at("clearTrees"); ct.isArray()) {
        for (const Json& cbox : ct.array) {
          LandmarkMaskBox tb;
          if (parseBox(cbox, tb)) b.clearTrees.push_back(tb);
        }
      }
      if (const Json& cs = item.at("clearStops"); cs.isArray()) {
        for (const Json& cbox : cs.array) {
          LandmarkMaskBox sb;
          if (parseBox(cbox, sb)) b.clearStops.push_back(sb);
        }
      }
      for (const char* key : {"stopMask", "stopMasks"}) {
        const Json& sm = item.at(key);
        if (sm.isArray()) {
          for (const Json& sbox : sm.array) {
            LandmarkMaskBox sb;
            if (parseBox(sbox, sb)) b.stopMasks.push_back(sb);
          }
        } else {
          LandmarkMaskBox sb;
          if (parseBox(sm, sb)) b.stopMasks.push_back(sb);
        }
      }
      auto parseSignMask = [&](const Json& obj, LandmarkSignMask& out) -> bool {
        if (!parseBox(obj, out.box)) return false;
        const Json& cc = obj.at("codes");
        if (cc.isArray()) {
          for (const Json& c : cc.array) {
            if (c.isString() && !c.str.empty()) out.codes.push_back(c.str);
          }
        }
        return true;
      };
      {
        const Json& sm = item.at("signMask");
        if (sm.isArray()) {
          for (const Json& sbox : sm.array) {
            LandmarkSignMask m;
            if (parseSignMask(sbox, m)) b.signMasks.push_back(std::move(m));
          }
        } else {
          LandmarkSignMask m;
          if (parseSignMask(sm, m)) {
            b.signMask = m;
            b.signMasks.push_back(std::move(m));
          }
        }
      }
      if (const Json& sms = item.at("signMasks"); sms.isArray()) {
        for (const Json& sbox : sms.array) {
          LandmarkSignMask m;
          if (parseSignMask(sbox, m)) b.signMasks.push_back(std::move(m));
        }
      }
      if (!b.signMask && !b.signMasks.empty()) b.signMask = b.signMasks.front();
      for (const char* key : {"clearStruct", "clearBridgePiers"}) {
        if (const Json& cstr = item.at(key); cstr.isArray()) {
          for (const Json& cbox : cstr.array) {
            LandmarkMaskBox sb;
            if (parseBox(cbox, sb)) b.clearStruct.push_back(sb);
          }
        }
      }
      // Optional 3D vertical-bounded collision boxes (world XZ or rotated OBB; minY/maxY world Y or baseY-relative when relativeY=true)
      for (const char* key : {"collisionBoxes", "colliders"}) {
        if (const Json& cbs = item.at(key); cbs.isArray()) {
          for (const Json& cbox : cbs.array) {
            if (!cbox.isObject()) continue;
            LandmarkMaskBox cb;
            const Json& jCx = cbox.at("cx");
            const Json& jCz = cbox.at("cz");
            const Json& jLen = cbox.at("length");
            const Json& jWid = cbox.at("width");
            if (jCx.isNumber() && jCz.isNumber() && jLen.isNumber() && jWid.isNumber() &&
                std::isfinite(jCx.number) && std::isfinite(jCz.number) &&
                std::isfinite(jLen.number) && std::isfinite(jWid.number) &&
                jLen.number > 0.0 && jWid.number > 0.0) {
              cb.isObb = true;
              cb.obbCx = jCx.number;
              cb.obbCz = jCz.number;
              cb.obbHalfL = 0.5 * jLen.number;
              cb.obbHalfW = 0.5 * jWid.number;
              const Json& jYaw = cbox.at("yawDeg");
              cb.obbYawDeg = (jYaw.isNumber() && std::isfinite(jYaw.number)) ? jYaw.number : 0.0;
              const double rad = cb.obbYawDeg * DEG_TO_RAD;
              const double ca = std::abs(std::cos(rad)), sa = std::abs(std::sin(rad));
              const double rx = cb.obbHalfL * ca + cb.obbHalfW * sa;
              const double rz = cb.obbHalfL * sa + cb.obbHalfW * ca;
              cb.minX = cb.obbCx - rx;
              cb.maxX = cb.obbCx + rx;
              cb.minZ = cb.obbCz - rz;
              cb.maxZ = cb.obbCz + rz;
              const Json& y0 = cbox.at("minY");
              const Json& y1 = cbox.at("maxY");
              if (y0.isNumber() && std::isfinite(y0.number)) {
                cb.hasY = true;
                cb.minY = y0.number;
              }
              if (y1.isNumber() && std::isfinite(y1.number)) {
                cb.hasY = true;
                cb.maxY = y1.number;
              }
              if (cb.hasY && cb.minY > cb.maxY) std::swap(cb.minY, cb.maxY);
              if (!cb.valid()) continue;
            } else if (!parseBox(cbox, cb)) {
              continue;
            }
            const Json& ry = cbox.at("relativeY");
            const Json& rb = cbox.at("relativeToBase");
            cb.relativeY = (ry.isBool() && ry.boolean) || (rb.isBool() && rb.boolean);
            b.collisionBoxes.push_back(cb);
          }
        }
      }
      // Optional declarative multi-level drivable deck/ramp triangles & quads in world (x, y, z) coordinates
      auto parseDeckPoint = [](const Json& p, double& x, double& y, double& z) -> bool {
        if (p.isArray() && p.array.size() >= 3 && p.array[0].isNumber() && p.array[1].isNumber() && p.array[2].isNumber()) {
          x = p.array[0].number;
          y = p.array[1].number;
          z = p.array[2].number;
          return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
        }
        if (p.isObject() && p.at("x").isNumber() && p.at("y").isNumber() && p.at("z").isNumber()) {
          x = p.at("x").number;
          y = p.at("y").number;
          z = p.at("z").number;
          return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
        }
        return false;
      };
      auto parseDeckSurface = [](const Json& obj, int fallback) -> int {
        if (obj.isObject()) {
          const Json& s = obj.has("surface") ? obj.at("surface") : obj.at("surf");
          if (s.isNumber() && std::isfinite(s.number)) return std::clamp(static_cast<int>(std::lround(s.number)), 0, 6);
          if (s.isString()) {
            const std::string lo = lowerMatAscii(s.str);
            if (lo.find("asphalt") != std::string::npos) return 0;
            if (lo.find("paving") != std::string::npos || lo.find("pflaster") != std::string::npos ||
                lo.find("paver") != std::string::npos)
              return 2;
            if (lo.find("concrete") != std::string::npos || lo.find("beton") != std::string::npos) return 1;
          }
        }
        return fallback;
      };
      auto pushDeckTri = [&b](const std::array<double, 3>& a, const std::array<double, 3>& c1,
                              const std::array<double, 3>& c2, int surf) {
        b.drivableDecks.push_back(LandmarkDrivableTri{
            a[0], a[1], a[2], c1[0], c1[1], c1[2], c2[0], c2[1], c2[2], surf});
      };
      if (const Json& dds = item.at("drivableDecks"); dds.isArray()) {
        for (const Json& dd : dds.array) {
          if (!dd.isObject()) continue;
          const int surf = parseDeckSurface(dd, 1);
          auto emitPoly = [&](const Json& arr) {
            if (!arr.isArray() || arr.array.size() < 3) return;
            std::vector<std::array<double, 3>> pts;
            for (const Json& pt : arr.array) {
              double px = 0, py = 0, pz = 0;
              if (parseDeckPoint(pt, px, py, pz)) pts.push_back({px, py, pz});
            }
            if (pts.size() == 3) {
              pushDeckTri(pts[0], pts[1], pts[2], surf);
            } else if (pts.size() >= 4) {
              for (size_t k = 1; k + 1 < pts.size(); k++) pushDeckTri(pts[0], pts[k], pts[k + 1], surf);
            }
          };
          if (dd.at("v").isArray()) {
            emitPoly(dd.at("v"));
          } else if (dd.at("points").isArray()) {
            emitPoly(dd.at("points"));
          } else if (dd.at("quad").isArray()) {
            emitPoly(dd.at("quad"));
          } else if (dd.at("v0").isArray() && dd.at("v1").isArray() && dd.at("v2").isArray()) {
            double x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0, x2 = 0, y2 = 0, z2 = 0;
            if (parseDeckPoint(dd.at("v0"), x0, y0, z0) && parseDeckPoint(dd.at("v1"), x1, y1, z1) &&
                parseDeckPoint(dd.at("v2"), x2, y2, z2)) {
              pushDeckTri({x0, y0, z0}, {x1, y1, z1}, {x2, y2, z2}, surf);
            }
          } else if (dd.at("a").isArray() && dd.at("b").isArray() && dd.at("c").isArray()) {
            double x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0, x2 = 0, y2 = 0, z2 = 0;
            if (parseDeckPoint(dd.at("a"), x0, y0, z0) && parseDeckPoint(dd.at("b"), x1, y1, z1) &&
                parseDeckPoint(dd.at("c"), x2, y2, z2)) {
              pushDeckTri({x0, y0, z0}, {x1, y1, z1}, {x2, y2, z2}, surf);
            }
          } else if (dd.at("ax").isNumber() && dd.at("ay").isNumber() && dd.at("az").isNumber() &&
                     dd.at("bx").isNumber() && dd.at("by").isNumber() && dd.at("bz").isNumber() &&
                     dd.at("cx").isNumber() && dd.at("cy").isNumber() && dd.at("cz").isNumber()) {
            pushDeckTri({dd.at("ax").number, dd.at("ay").number, dd.at("az").number},
                        {dd.at("bx").number, dd.at("by").number, dd.at("bz").number},
                        {dd.at("cx").number, dd.at("cy").number, dd.at("cz").number}, surf);
          }
        }
      }
      parsedBuildings.push_back(std::move(b));
    }
  }

  std::vector<LandmarkDecalDef> parsedDecals;
  if (const Json& arr = root.at("decals"); arr.isArray()) {
    parsedDecals.reserve(arr.array.size());
    for (size_t i = 0; i < arr.array.size(); i++) {
      const Json& item = arr.array[i];
      if (!item.isObject()) continue;
      const Json& jKind = item.at("kind");
      if (!jKind.isString()) continue;
      const std::string& kind = jKind.str;
      if (kind != "zigzag299" && kind != "tactileRamp") continue;

      LandmarkDecalDef d;
      d.id = (item.at("id").isString() && !item.at("id").str.empty()) ? item.at("id").str : ("decal_" + std::to_string(i));
      d.kind = kind;
      if (kind == "zigzag299") {
        const Json& x0 = item.at("x0");
        const Json& z0 = item.at("z0");
        const Json& x1 = item.at("x1");
        const Json& z1 = item.at("z1");
        if (!x0.isNumber() || !z0.isNumber() || !x1.isNumber() || !z1.isNumber()) continue;
        if (!std::isfinite(x0.number) || !std::isfinite(z0.number) || !std::isfinite(x1.number) || !std::isfinite(z1.number)) continue;
        d.x0 = x0.number;
        d.z0 = z0.number;
        d.x1 = x1.number;
        d.z1 = z1.number;
        d.x = 0.5 * (d.x0 + d.x1);
        d.z = 0.5 * (d.z0 + d.z1);
        d.width = (item.at("width").isNumber() && std::isfinite(item.at("width").number)) ? std::clamp(item.at("width").number, 0.3, 6.0) : 1.8;
        d.cycles = (item.at("cycles").isNumber() && std::isfinite(item.at("cycles").number))
                       ? std::clamp(static_cast<int>(std::lround(item.at("cycles").number)), 1, 32)
                       : 4;
        d.radius = (item.at("radius").isNumber() && std::isfinite(item.at("radius").number)) ? std::clamp(item.at("radius").number, 20.0, 1200.0) : 220.0;
      } else {
        const Json& x = item.at("x");
        const Json& z = item.at("z");
        if (!x.isNumber() || !z.isNumber() || !std::isfinite(x.number) || !std::isfinite(z.number)) continue;
        d.x = x.number;
        d.z = z.number;
        d.yawDeg = (item.at("yawDeg").isNumber() && std::isfinite(item.at("yawDeg").number)) ? item.at("yawDeg").number : 0.0;
        d.length = (item.at("length").isNumber() && std::isfinite(item.at("length").number)) ? std::clamp(item.at("length").number, 0.4, 20.0) : 2.2;
        d.width = (item.at("width").isNumber() && std::isfinite(item.at("width").number)) ? std::clamp(item.at("width").number, 0.25, 6.0) : 0.9;
        d.radius = (item.at("radius").isNumber() && std::isfinite(item.at("radius").number)) ? std::clamp(item.at("radius").number, 20.0, 1200.0) : 180.0;
      }
      parsedDecals.push_back(std::move(d));
    }
  }

  buildingDefs_ = std::move(parsedBuildings);
  decalDefs_ = std::move(parsedDecals);
  buildings_.clear();
  buildings_.reserve(buildingDefs_.size());
  for (const LandmarkBuildingDef& def : buildingDefs_) {
    BuildingSlot slot;
    slot.def = def;
    buildings_.push_back(std::move(slot));
  }
  decals_.clear();
  decals_.reserve(decalDefs_.size());
  for (const LandmarkDecalDef& def : decalDefs_) {
    DecalSlot slot;
    slot.def = def;
    decals_.push_back(std::move(slot));
  }
  for (BuildingSlot& slot : buildings_) {
    slot.isTree = isTreeGlbPath(slot.def.glb);
  }
  return true;
}

Task<void> LandmarkRenderer::fetchManifestAsync(uint64_t gen) {
  const std::shared_ptr<bool> alive = alive_;
#ifndef __EMSCRIPTEN__
  // Prefer local bundled game_assets/ on native builds (matching VehicleStream search order).
  std::vector<std::string> localDirs;
  if (!VehicleStream::get().localDir().empty()) localDirs.push_back(VehicleStream::get().localDir());
  localDirs.push_back("game_assets");
  localDirs.push_back("../driving-simulator.blend/docs/game_assets");
  localDirs.push_back("../driving-simulator.blend/game_assets");
  if (const char* home = std::getenv("HOME"); home && *home) {
    localDirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
    localDirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
  }
  for (const std::string& dir : localDirs) {
    Bytes raw;
    const std::string base = ensureTrailingSlash(dir);
    if (readLocalFileBytes(base + "landmarks.json", raw) && !raw.empty()) {
      std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
      if (parseManifest(text)) {
        baseUrl_ = base;
        manifestLoaded_ = true;
        masksDirty_ = true;
        co_return;
      }
    }
  }
#endif
  // Try site-local game_assets/ first, then Hugging Face (canonical host of landmarks/*.glb),
  // then VehicleStream's CDN mirror for the gzipped manifest (routing GLBs to Hugging Face so
  // mirrors that only carry vehicles/trees never cause HTTP 404s on landmarks/*.glb).
  struct ManifestCandidate {
    std::string manifestBase;
    std::string assetBase;
    int timeoutMs;
  };
  std::vector<ManifestCandidate> candidates;
  const std::string localBase = plat::locationBase() + "game_assets/";
  candidates.push_back({localBase, localBase, 8000});
  const std::string cdn = ensureTrailingSlash(VehicleStream::get().baseUrl());
  const bool cdnIsBlendMirror = cdn.find("driving-simulator.blend") != std::string::npos;
  // Hugging Face hosts the canonical landmarks.json (~27 MB uncompressed) plus all landmarks/*.glb.
  // Give it a generous 45s timeout; if it fails/times out, fetch the gzipped mirror from cdn while
  // keeping assetBase pinned to LANDMARKS_HF_BASE when cdn is driving-simulator.blend.
  candidates.push_back({LANDMARKS_HF_BASE, LANDMARKS_HF_BASE, 45000});
  if (!cdn.empty() && cdn != localBase && cdn != LANDMARKS_HF_BASE) {
    candidates.push_back({cdn, cdnIsBlendMirror ? std::string(LANDMARKS_HF_BASE) : cdn, 25000});
  }

  for (const ManifestCandidate& cand : candidates) {
    const plat::Response res = co_await plat::within(plat::fetch(cand.manifestBase + "landmarks.json"), cand.timeoutMs);
    if (!*alive || gen != manifestGen_) co_return;
    if (res.ok() && !res.body.empty()) {
      baseUrl_ = cand.assetBase;
      if (parseManifest(res.text())) {
        manifestLoaded_ = true;
        manifestRetries_ = 0;
        manifestNextRetryMs_ = 0.0;
        masksDirty_ = true;
        co_return;
      }
    }
  }
  // Transient failure/timeout: allow bounded retries with exponential backoff instead of staying disabled forever.
  if (manifestRetries_ < 3) {
    const double backoffMs = 5000.0 * static_cast<double>(1 << manifestRetries_);
    manifestRetries_++;
    manifestNextRetryMs_ = plat::nowMs() + backoffMs;
    manifestAsked_ = false;
  }
}

namespace {

int deckSurfaceFromMatName(const std::string& raw) {
  const std::string lo = lowerMatAscii(raw);
  if (lo.find("asphalt") != std::string::npos || lo.find("tarmac") != std::string::npos) return 0;
  if (lo.find("paving") != std::string::npos || lo.find("pflaster") != std::string::npos ||
      lo.find("paver") != std::string::npos || lo.find("pav") != std::string::npos ||
      lo.find("cobble") != std::string::npos || lo.find("curb") != std::string::npos ||
      lo.find("kerb") != std::string::npos || lo.find("bordstein") != std::string::npos)
    return 2;
  if (lo.find("concrete") != std::string::npos || lo.find("beton") != std::string::npos) return 1;
  return 1;
}

bool containsAnyToken(const std::string& lo, std::initializer_list<const char*> tokens) {
  for (const char* tok : tokens) {
    if (lo.find(tok) != std::string::npos) return true;
  }
  return false;
}

bool isExcludedAutoWallMaterial(const std::string& rawName, const std::string& alphaMode) {
  const std::string lo = lowerMatAscii(rawName);
  if (alphaMode == "BLEND" &&
      containsAnyToken(lo, {"water", "puddle", "decal", "shadow", "glow", "beam", "smoke", "steam"})) {
    return true;
  }
  if (containsAnyToken(lo, {"asphalt", "tarmac", "road", "paver", "paving", "pflaster", "cobble",
                            "sidewalk", "footpath", "radweg", "layby", "shoulder", "apron",
                            "curb", "kerb", "bordstein", "gutter", "gully", "grate", "manhole",
                            "drain", "tactile", "marking", "paintwhite", "paint_white", "paintedwhite",
                            "stripe", "roadpaint", "grass", "lawn", "meadow", "verge", "berm",
                            "soil", "mulch", "dirt", "gravel", "ballast", "sand", "water", "river",
                            "pond", "wire", "catenary", "cable", "medianblock", "splitter",
                            "crossingpanel", "concreteblocks", "blockpave", "parkingconcrete",
                            "sleeper", "vignole", "rail", "decal", "poster", "signface", "dfi",
                            "busbay", "platformtop", "zebra", "crosswalk", "lane", "trackbed",
                            "island", "joint", "timber", "balise", "switch", "track"})) {
    return true;
  }
  // Exclude overhead tree leaf canopies in composite plaza GLBs while keeping solid hedges/shrubs.
  if (containsAnyToken(lo, {"canopy", "crown", "foliage", "leaf", "leaves"}) &&
      !containsAnyToken(lo, {"hedge", "privet", "shrub", "bush", "boxwood", "yew"})) {
    return true;
  }
  return false;
}

bool isAutoDrivableCurbMaterial(const std::string& rawName, const std::string& alphaMode) {
  if (!alphaMode.empty() && alphaMode != "OPAQUE") return false;
  const std::string lo = lowerMatAscii(rawName);
  if (lo.empty()) return false;
  if (containsAnyToken(lo, {"roof", "wall", "facade", "stucco", "plaster", "brick", "klinker", "fence",
                            "hedge", "privet", "shrub", "leaf", "foliage", "glass", "window", "door",
                            "shelter", "steel", "metal", "galv", "wood", "bench", "bin", "bollard",
                            "sign", "lamp", "pole", "cabinet", "wire", "catenary", "boulder", "rock"})) {
    return false;
  }
  return containsAnyToken(lo, {"curb", "kerb", "bordstein", "paver", "paving", "pflaster", "cobble",
                               "sidewalk", "footpath", "asphalt", "apron", "median", "splitter",
                               "plaza", "radweg", "layby", "gutter", "crossingpanel", "blockpave",
                               "parkingconcrete", "concreteblocks", "concretefootpath", "platform"});
}

uint64_t packCellKey(int gx, int gz) {
  return (static_cast<uint64_t>(static_cast<uint32_t>(gx + 0x400000)) << 32) |
         static_cast<uint32_t>(gz + 0x400000);
}

void unpackCellKey(uint64_t key, int& gx, int& gz) {
  gx = static_cast<int>(static_cast<uint32_t>(key >> 32)) - 0x400000;
  gz = static_cast<int>(static_cast<uint32_t>(key & 0xffffffffu)) - 0x400000;
}

/**
 * Pure-CPU extraction of explicit (`FS_DRIVABLE*`, `FS_COLLIDER*`) and automatic physical
 * geometry from a parsed glTF model. Runs off-thread inside `prepareGlbCpu` when worker
 * threads are available so automatic hitboxes add zero main-thread hitch.
 */
void extractGlbPhysics(const gltf::Model& model, bool isTree,
                       std::vector<LandmarkDrivableTri>& drivableTris,
                       std::vector<LandmarkMaskBox>& colliderBoxes,
                       std::vector<LandmarkDrivableTri>& autoDrivableTris,
                       std::vector<std::array<double, 6>>& autoColliderWalls,
                       std::vector<std::array<double, 5>>& autoColliderPosts) {
  drivableTris.clear();
  colliderBoxes.clear();
  autoDrivableTris.clear();
  autoColliderWalls.clear();
  autoColliderPosts.clear();

  for (const gltf::Primitive& pr : model.prims) {
    const size_t nv = pr.pos.size() / 3;
    if (pr.drivableTag) {
      int surf = 1;
      if (pr.material >= 0 && static_cast<size_t>(pr.material) < model.materials.size()) {
        surf = deckSurfaceFromMatName(model.materials[static_cast<size_t>(pr.material)].name);
      }
      for (size_t k = 0; k + 2 < pr.index.size(); k += 3) {
        const uint32_t i0 = pr.index[k], i1 = pr.index[k + 1], i2 = pr.index[k + 2];
        if (i0 >= nv || i1 >= nv || i2 >= nv) continue;
        drivableTris.push_back(LandmarkDrivableTri{
            pr.pos[i0 * 3], pr.pos[i0 * 3 + 1], pr.pos[i0 * 3 + 2],
            pr.pos[i1 * 3], pr.pos[i1 * 3 + 1], pr.pos[i1 * 3 + 2],
            pr.pos[i2 * 3], pr.pos[i2 * 3 + 1], pr.pos[i2 * 3 + 2],
            surf,
        });
      }
    }
    if (pr.colliderTag && nv > 0) {
      double x0 = 1e18, x1 = -1e18, y0 = 1e18, y1 = -1e18, z0 = 1e18, z1 = -1e18;
      for (size_t i = 0; i < nv; i++) {
        const double x = pr.pos[i * 3], y = pr.pos[i * 3 + 1], z = pr.pos[i * 3 + 2];
        x0 = std::min(x0, x); x1 = std::max(x1, x);
        y0 = std::min(y0, y); y1 = std::max(y1, y);
        z0 = std::min(z0, z); z1 = std::max(z1, z);
      }
      LandmarkMaskBox cb;
      cb.minX = x0; cb.maxX = x1; cb.minZ = z0; cb.maxZ = z1;
      cb.hasY = true; cb.minY = y0; cb.maxY = y1;
      if (cb.valid()) colliderBoxes.push_back(cb);
    }
  }

  if (isTree) return;

  const bool wantAutoDrivable = drivableTris.empty();
  const bool wantAutoColliders = colliderBoxes.empty();
  if (!wantAutoDrivable && !wantAutoColliders) return;

  struct CellSpan {
    double y0, y1;
    double minX, maxX, minZ, maxZ;
  };
  constexpr double CELL = 0.75;
  constexpr size_t MAX_CELLS = 32000;
  std::unordered_map<uint64_t, std::vector<CellSpan>> rawCells;
  if (wantAutoColliders) rawCells.reserve(1024);

  auto addSample = [&](double sx, double sz, double y0, double y1) {
    const int gx = static_cast<int>(std::floor(sx / CELL));
    const int gz = static_cast<int>(std::floor(sz / CELL));
    const uint64_t key = packCellKey(gx, gz);
    auto it = rawCells.find(key);
    if (it == rawCells.end()) {
      if (rawCells.size() >= MAX_CELLS) return;
      it = rawCells.emplace(key, std::vector<CellSpan>{}).first;
    }
    auto& spans = it->second;
    for (CellSpan& sp : spans) {
      if (y0 <= sp.y1 + 0.45 && y1 >= sp.y0 - 0.45) {
        sp.y0 = std::min(sp.y0, y0);
        sp.y1 = std::max(sp.y1, y1);
        sp.minX = std::min(sp.minX, sx);
        sp.maxX = std::max(sp.maxX, sx);
        sp.minZ = std::min(sp.minZ, sz);
        sp.maxZ = std::max(sp.maxZ, sz);
        return;
      }
    }
    if (spans.size() < 8) {
      spans.push_back(CellSpan{y0, y1, sx, sx, sz, sz});
    }
  };

  for (const gltf::Primitive& pr : model.prims) {
    const size_t nv = pr.pos.size() / 3;
    if (nv == 0 || pr.index.size() < 3) continue;
    std::string matName;
    std::string alphaMode = "OPAQUE";
    if (pr.material >= 0 && static_cast<size_t>(pr.material) < model.materials.size()) {
      matName = model.materials[static_cast<size_t>(pr.material)].name;
      alphaMode = model.materials[static_cast<size_t>(pr.material)].alphaMode;
    }
    const bool collectDriv = wantAutoDrivable && isAutoDrivableCurbMaterial(matName, alphaMode);
    const bool collectWall = wantAutoColliders && !isExcludedAutoWallMaterial(matName, alphaMode);
    if (!collectDriv && !collectWall) continue;
    const int surf = collectDriv ? deckSurfaceFromMatName(matName) : 1;

    for (size_t k = 0; k + 2 < pr.index.size(); k += 3) {
      const uint32_t i0 = pr.index[k], i1 = pr.index[k + 1], i2 = pr.index[k + 2];
      if (i0 >= nv || i1 >= nv || i2 >= nv) continue;
      const double ax = pr.pos[i0 * 3], ay = pr.pos[i0 * 3 + 1], az = pr.pos[i0 * 3 + 2];
      const double bx = pr.pos[i1 * 3], by = pr.pos[i1 * 3 + 1], bz = pr.pos[i1 * 3 + 2];
      const double cx = pr.pos[i2 * 3], cy = pr.pos[i2 * 3 + 1], cz = pr.pos[i2 * 3 + 2];
      const double e1x = bx - ax, e1y = by - ay, e1z = bz - az;
      const double e2x = cx - ax, e2y = cy - ay, e2z = cz - az;
      const double nx = e1y * e2z - e1z * e2y;
      const double ny = e1z * e2x - e1x * e2z;
      const double nz = e1x * e2y - e1y * e2x;
      const double nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (nLen < 1e-6) continue;
      const double nyAbs = std::abs(ny) / nLen;

      if (collectDriv && ny > 0.0 && nyAbs > 0.78 && nLen >= 0.02) {
        autoDrivableTris.push_back(LandmarkDrivableTri{ax, ay, az, bx, by, bz, cx, cy, cz, surf});
      }
      if (collectWall && nyAbs < 0.62 && nLen >= 0.01) {
        const double y0 = std::min({ay, by, cy});
        const double y1 = std::max({ay, by, cy});
        const double px[3] = {ax, bx, cx};
        const double pz[3] = {az, bz, cz};
        for (int e = 0; e < 3; e++) {
          const int eNext = (e + 1) % 3;
          const double dx = px[eNext] - px[e];
          const double dz = pz[eNext] - pz[e];
          const double dist = std::hypot(dx, dz);
          const int steps = std::clamp(static_cast<int>(std::ceil(dist / (CELL * 0.5))), 1, 128);
          for (int s = 0; s <= steps; s++) {
            const double t = static_cast<double>(s) / static_cast<double>(steps);
            addSample(px[e] + dx * t, pz[e] + dz * t, y0, y1);
          }
        }
      }
    }
  }

  if (!wantAutoColliders || rawCells.empty()) return;

  // Consolidate overlapping vertical spans per cell and reject low lips/curbs (< 0.35 m tall).
  std::unordered_map<uint64_t, std::vector<CellSpan>> occ;
  occ.reserve(rawCells.size());
  for (auto& [key, spans] : rawCells) {
    if (spans.empty()) continue;
    std::sort(spans.begin(), spans.end(), [](const CellSpan& a, const CellSpan& b) { return a.y0 < b.y0; });
    std::vector<CellSpan> merged;
    for (const CellSpan& sp : spans) {
      if (!merged.empty() && sp.y0 <= merged.back().y1 + 0.45) {
        CellSpan& m = merged.back();
        m.y1 = std::max(m.y1, sp.y1);
        m.minX = std::min(m.minX, sp.minX);
        m.maxX = std::max(m.maxX, sp.maxX);
        m.minZ = std::min(m.minZ, sp.minZ);
        m.maxZ = std::max(m.maxZ, sp.maxZ);
      } else {
        merged.push_back(sp);
      }
    }
    std::vector<CellSpan> valid;
    for (const CellSpan& sp : merged) {
      if (sp.y1 - sp.y0 >= 0.35) valid.push_back(sp);
    }
    if (!valid.empty()) occ.emplace(key, std::move(valid));
  }
  if (occ.empty()) return;

  auto hasOverlap = [&](int gx, int gz, double y0, double y1) -> bool {
    const auto it = occ.find(packCellKey(gx, gz));
    if (it == occ.end()) return false;
    for (const CellSpan& sp : it->second) {
      if (sp.y0 < y1 - 0.15 && sp.y1 > y0 + 0.15) return true;
    }
    return false;
  };

  struct EdgeUnit {
    int c;
    double y0, y1;
  };
  std::unordered_map<uint64_t, std::vector<EdgeUnit>> hEdges;  // key: (gzEdge, side) -> list of gx
  std::unordered_map<uint64_t, std::vector<EdgeUnit>> vEdges;  // key: (gxEdge, side) -> list of gz
  auto edgeBucketKey = [](int lineIdx, int side) -> uint64_t {
    return (static_cast<uint64_t>(static_cast<uint32_t>(lineIdx + 0x400000)) << 1) |
           static_cast<uint64_t>(side & 1);
  };

  for (const auto& [key, spans] : occ) {
    int gx = 0, gz = 0;
    unpackCellKey(key, gx, gz);
    for (const CellSpan& sp : spans) {
      const bool nN = hasOverlap(gx, gz - 1, sp.y0, sp.y1);
      const bool nS = hasOverlap(gx, gz + 1, sp.y0, sp.y1);
      const bool nW = hasOverlap(gx - 1, gz, sp.y0, sp.y1);
      const bool nE = hasOverlap(gx + 1, gz, sp.y0, sp.y1);
      if (!nN && !nS && !nW && !nE) {
        // Isolated narrow obstacle (bollard, sign/lamp post, bin, narrow pillar): tight bounding disc.
        const double cx = (sp.minX + sp.maxX) * 0.5;
        const double cz = (sp.minZ + sp.maxZ) * 0.5;
        const double r = std::clamp(0.5 * std::hypot(sp.maxX - sp.minX, sp.maxZ - sp.minZ), 0.08, 0.35);
        autoColliderPosts.push_back({cx, cz, r, sp.y0, sp.y1});
        continue;
      }
      if (!nN) hEdges[edgeBucketKey(gz, 0)].push_back({gx, sp.y0, sp.y1});
      if (!nS) hEdges[edgeBucketKey(gz + 1, 1)].push_back({gx, sp.y0, sp.y1});
      if (!nW) vEdges[edgeBucketKey(gx, 0)].push_back({gz, sp.y0, sp.y1});
      if (!nE) vEdges[edgeBucketKey(gx + 1, 1)].push_back({gz, sp.y0, sp.y1});
    }
  }

  auto emitMerged = [&](std::unordered_map<uint64_t, std::vector<EdgeUnit>>& buckets, bool horizontal) {
    for (auto& [bkey, list] : buckets) {
      if (list.empty()) continue;
      const int lineIdx = static_cast<int>(static_cast<uint32_t>(bkey >> 1)) - 0x400000;
      const double fixedCoord = static_cast<double>(lineIdx) * CELL;
      std::sort(list.begin(), list.end(), [](const EdgeUnit& a, const EdgeUnit& b) {
        if (a.c != b.c) return a.c < b.c;
        return a.y0 < b.y0;
      });
      bool active = false;
      int c0 = 0, c1 = 0;
      double y0 = 0.0, y1 = 0.0;
      auto flush = [&]() {
        if (!active) return;
        const double a0 = static_cast<double>(c0) * CELL;
        const double a1 = static_cast<double>(c1) * CELL;
        if (horizontal) autoColliderWalls.push_back({a0, fixedCoord, a1, fixedCoord, y0, y1});
        else autoColliderWalls.push_back({fixedCoord, a0, fixedCoord, a1, y0, y1});
      };
      for (const EdgeUnit& u : list) {
        if (active && u.c == c1 && std::abs(u.y0 - y0) <= 0.35 && std::abs(u.y1 - y1) <= 0.35) {
          c1 = u.c + 1;
          y0 = std::min(y0, u.y0);
          y1 = std::max(y1, u.y1);
        } else {
          flush();
          active = true;
          c0 = u.c;
          c1 = u.c + 1;
          y0 = u.y0;
          y1 = u.y1;
        }
      }
      flush();
    }
  };
  emitMerged(hEdges, true);
  emitMerged(vEdges, false);
}

}  // namespace

bool LandmarkRenderer::buildSlotFromGlb(BuildingSlot& slot, const Bytes& bytes) {
  if (!gltf::isGlb(bytes)) return false;
  auto model = std::make_shared<gltf::Model>();
  if (!gltf::parseGlb(bytes, *model)) return false;

  auto maps = std::make_shared<std::vector<TexturePtr>>(model->images.size());
  auto winInfoMats = std::make_shared<std::unordered_set<const Material*>>();
  const double buildingSeed = hashBuildingSeed(slot.def);
  ObjectPtr built = gltf::buildObject(
      *model, makeLandmarkMaterialMaker(model, maps, sharedTextures_, uNight_, uSkyZenith_, uSkyHorizon_, buildingSeed, winInfoMats));
  if (!built) return false;

  auto root = make<Group>();
  root->name = "landmark:" + slot.def.id;
  root->visible = false;
  // (a hub's model with a departure display of its own – its departures painted on: the stop's live display
  //  stands there instead, render/transit.cpp)
  const bool hub = !slot.def.clearStops.empty() || !slot.def.stopMasks.empty();
  built->traverse([&winInfoMats, hub](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (hub && mesh.material) {
      const std::string lo = lowerMatAscii(mesh.material->name);
      if (lo.find("dfi") != std::string::npos) {
        mesh.visible = false;
        return;
      }
    }
    const bool foliage = mesh.material && isFoliageMaterialName(mesh.material->name) &&
                         (mesh.material->alphaTest > 0.0 || mesh.material->side == Side::Double);
    const bool nonShadow = mesh.material && (mesh.material->transparent || isNonShadowCasterMaterialName(mesh.material->name));
    // Alpha-tested double-sided foliage cards and flat ground/curb/marking/wire submeshes should
    // not render into the shadow depth map (saves 50%+ shadow draw calls & avoids surface acne).
    mesh.castShadow = !foliage && !nonShadow;
    mesh.receiveShadow = !foliage && !(mesh.material && mesh.material->transparent);
    mesh.frustumCulled = true;
    if (mesh.material && mesh.geometry && winInfoMats->count(mesh.material.get())) {
      populateLandmarkWindowInfo(*mesh.geometry);
    }
    if (mesh.material) {
      for (const TexturePtr& t : {mesh.material->map, mesh.material->emissiveMap, mesh.material->alphaMap}) {
        if (t) {
          t->anisotropy = 4;
          t->releaseSourceAfterUpload = true;
          t->allowDeferredUpload = true;
        }
      }
    }
  });
  root->add(built);

  disposeBuilding(slot);
  extractGlbPhysics(*model, slot.isTree, slot.glbDrivableTris, slot.glbColliderBoxes,
                    slot.glbAutoDrivableTris, slot.glbAutoColliderWalls, slot.glbAutoColliderPosts);
  slot.node = root;
  slot.pbrMaps = maps;
  slot.localBox = model->box;
  slot.estimatedBytes = estimateLandmarkBytes(*root, maps, *model);
  slot.lastUsedTick = ++lruClock_;
  slot.loaded = true;
  slot.placed = false;
  slot.failed = false;
  slot.pendingParse = false;
  drivableDirty_ = true;
  collisionRev_++;
  group->add(root);
  return true;
}

std::shared_ptr<const LandmarkRenderer::TemplateData> LandmarkRenderer::lookupTemplate(const std::string& key) {
  if (const auto pit = persistentTemplates_.find(key); pit != persistentTemplates_.end()) {
    if (pit->second) pit->second->lastUsedTick = ++templateClock_;
    return pit->second;
  }
  const auto it = templateCache_.find(key);
  if (it == templateCache_.end() || !it->second) return nullptr;
  it->second->lastUsedTick = ++templateClock_;
  return it->second;
}

size_t LandmarkRenderer::templateCacheBytes() const {
  size_t total = 0;
  for (const auto& [key, tmpl] : templateCache_) {
    if (!tmpl) continue;
    if (persistentTemplates_.count(key)) continue;
    total += tmpl->baseBytes + tmpl->imageFallbackBytes;
  }
  return total;
}

void LandmarkRenderer::evictTemplates() {
  // Parsed templates are strongly cached so returning to an already-seen landmark
  // clones instantly instead of re-downloading/re-parsing a 2-3 MB GLB. Bound them
  // to a share of the unified keep-memory budget, evicting least-recently-used
  // templates that are not backing any currently installed slot.
  const size_t budget = std::max<size_t>(32ull * 1024ull * 1024ull, maxBytes_ * 3ull / 4ull);
  size_t total = templateCacheBytes();
  if (total <= budget) return;
  struct Cand { uint64_t tick; const std::string* key; size_t bytes; };
  std::vector<Cand> cands;
  cands.reserve(templateCache_.size());
  for (const auto& [key, tmpl] : templateCache_) {
    if (!tmpl || persistentTemplates_.count(key)) continue;
    bool inUse = false;
    for (const BuildingSlot& s : buildings_) {
      if (s.loaded && s.tmpl == tmpl) { inUse = true; break; }
    }
    if (inUse) continue;
    cands.push_back({tmpl->lastUsedTick, &key, tmpl->baseBytes + tmpl->imageFallbackBytes});
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.tick < b.tick; });
  for (const Cand& c : cands) {
    if (total <= budget) break;
    templateCache_.erase(*c.key);
    total = total > c.bytes ? total - c.bytes : 0;
  }
}

std::shared_ptr<LandmarkRenderer::PreparedGlb> LandmarkRenderer::prepareGlbCpu(const Bytes& bytes, bool isTree) {
  if (!gltf::isGlb(bytes)) return nullptr;
  auto model = std::make_shared<gltf::Model>();
  if (!gltf::parseGlb(bytes, *model)) return nullptr;

  auto prepared = std::make_shared<PreparedGlb>();
  prepared->model = model;
  prepared->geos = gltf::buildGeometries(*model);
  extractGlbPhysics(*model, isTree, prepared->drivableTris, prepared->colliderBoxes,
                    prepared->autoDrivableTris, prepared->autoColliderWalls, prepared->autoColliderPosts);
  for (const gltf::Image& img : model->images) {
    if (img.bytes.empty()) continue;
    int w = 0, h = 0;
    if (gltf::imageSize(img.bytes, w, h)) {
      prepared->imageFallbackBytes += static_cast<size_t>(w) * static_cast<size_t>(h) * 4u * 4u / 3u;
    }
  }
  return prepared;
}

std::shared_ptr<const LandmarkRenderer::TemplateData> LandmarkRenderer::finalizeTemplateFromPrepared(
    const std::string& templateKey, const std::shared_ptr<PreparedGlb>& prepared, const LandmarkBuildingDef& seedDef) {
  if (auto existing = lookupTemplate(templateKey)) return existing;
  if (!prepared || !prepared->model) return nullptr;
  const std::shared_ptr<gltf::Model>& model = prepared->model;

  auto maps = std::make_shared<std::vector<TexturePtr>>(model->images.size());
  auto winInfoMats = std::make_shared<std::unordered_set<const Material*>>();
  const double buildingSeed = hashBuildingSeed(seedDef);
  ObjectPtr built = gltf::buildObject(
      *model, prepared->geos,
      makeLandmarkMaterialMaker(model, maps, sharedTextures_, uNight_, uSkyZenith_, uSkyHorizon_, buildingSeed, winInfoMats));
  if (!built) return nullptr;

  auto tmpl = std::make_shared<TemplateData>();
  tmpl->key = templateKey;
  tmpl->pbrMaps = maps;
  tmpl->localBox = model->box;

  bool anyFoliage = false;
  const bool hub = !seedDef.clearStops.empty() || !seedDef.stopMasks.empty();
  built->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (hub && mesh.material) {
      if (lowerMatAscii(mesh.material->name).find("dfi") != std::string::npos) {
        mesh.visible = false;
        return;
      }
    }
    const bool foliage = mesh.material && isFoliageMaterialName(mesh.material->name) &&
                         (mesh.material->alphaTest > 0.0 || mesh.material->side == Side::Double);
    const bool nonShadow = mesh.material && (mesh.material->transparent || isNonShadowCasterMaterialName(mesh.material->name));
    if (foliage) anyFoliage = true;
    mesh.castShadow = !foliage && !nonShadow;
    mesh.receiveShadow = !foliage && !(mesh.material && mesh.material->transparent);
    mesh.frustumCulled = true;
    if (mesh.material && mesh.geometry && winInfoMats->count(mesh.material.get())) {
      populateLandmarkWindowInfo(*mesh.geometry);
    }
    if (mesh.material) {
      for (const TexturePtr& t : {mesh.material->map, mesh.material->emissiveMap, mesh.material->alphaMap}) {
        if (t) {
          t->anisotropy = 4;
          t->releaseSourceAfterUpload = true;
          t->allowDeferredUpload = true;
        }
      }
    }
  });
  tmpl->isFoliageHeavy = anyFoliage;
  auto protoRoot = make<Group>();
  protoRoot->name = "landmark-template";
  protoRoot->add(built);
  protoRoot->updateMatrixWorld(true);
  if (templateKey.rfind("tree:", 0) == 0) {
    protoRoot->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh || !o.visible) return;
      const auto& mesh = static_cast<const Mesh&>(o);
      if (!mesh.geometry || !mesh.material) return;
      TemplateData::InstancedPart part;
      part.geo = mesh.geometry;
      part.mat = mesh.material;
      part.localMatrix = mesh.matrixWorld;
      part.castShadow = mesh.castShadow;
      part.receiveShadow = mesh.receiveShadow;
      part.name = mesh.name;
      tmpl->parts.push_back(std::move(part));
    });
  }
  tmpl->prototype = protoRoot;
  tmpl->lastUsedTick = ++templateClock_;
  tmpl->drivableTris = prepared->drivableTris;
  tmpl->autoDrivableTris = prepared->autoDrivableTris;
  tmpl->colliderBoxes = prepared->colliderBoxes;
  tmpl->autoColliderWalls = prepared->autoColliderWalls;
  tmpl->autoColliderPosts = prepared->autoColliderPosts;
  tmpl->baseBytes = estimateLandmarkBytes(*tmpl->prototype, maps, *model);
  if (maps && !maps->empty()) tmpl->imageFallbackBytes = prepared->imageFallbackBytes;
  templateCache_[templateKey] = tmpl;
  if (templateKey.rfind("tree:", 0) == 0 && persistentTemplates_.size() < 16) persistentTemplates_[templateKey] = tmpl;
  evictTemplates();
  return tmpl;
}

std::shared_ptr<const LandmarkRenderer::TemplateData> LandmarkRenderer::buildTemplateFromGlb(
    const std::string& templateKey, const Bytes& bytes, const LandmarkBuildingDef& seedDef, bool isTree) {
  if (auto existing = lookupTemplate(templateKey)) return existing;
  return finalizeTemplateFromPrepared(templateKey, prepareGlbCpu(bytes, isTree), seedDef);
}

void LandmarkRenderer::cancelAllAsyncParses() {
  for (AsyncParseJob& job : asyncParses_) {
    if (job.cancel) job.cancel->store(true, std::memory_order_release);
  }
  asyncParses_.clear();
}

void LandmarkRenderer::dispatchAsyncParses(double camX, double camZ, double rScale, double vx, double vz) {
  if (!threadsAvailable()) return;
  auto prioritized = [&](double px, double pz, double radius, bool isTree) {
    return prefetchPriority(camX, camZ, px, pz, radius, rScale, vx, vz, isTree);
  };
  while (!pendingBodies_.empty() && asyncParses_.size() < MAX_ASYNC_PARSES) {
    size_t best = pendingBodies_.size();
    double bestScore = 1e30;
    for (size_t k = 0; k < pendingBodies_.size(); k++) {
      const PendingBody& pb = pendingBodies_[k];
      const double sc = prioritized(pb.px, pb.pz, pb.radius, pb.isTree);
      if (sc < bestScore) { bestScore = sc; best = k; }
    }
    if (best >= pendingBodies_.size()) break;
    PendingBody pb = std::move(pendingBodies_[best]);
    pendingBodies_.erase(pendingBodies_.begin() + static_cast<long>(best));
    if (pb.gen != manifestGen_) continue;
    std::vector<size_t> activeWaiters;
    for (size_t wi : pb.waiters) {
      if (wi >= buildings_.size()) continue;
      BuildingSlot& slot = buildings_[wi];
      if (slot.loaded || slot.failed) { slot.pendingParse = false; continue; }
      const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
      const double effR = slot.def.radius * rScale;
      if (d > effR * 1.5 && !inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, slot.def.radius, rScale, vx, vz)) {
        slot.pendingParse = false;
        slot.loading = false;
        continue;
      }
      activeWaiters.push_back(wi);
    }
    if (activeWaiters.empty()) continue;
    const std::string tkey = canonicalTemplateKey(buildings_[activeWaiters.front()]);
    // If the template is already cached, skip worker parsing and enqueue cheap clone installs directly.
    if (auto existing = lookupTemplate(tkey)) {
      for (size_t wi : activeWaiters) {
        const BuildingSlot& slot = buildings_[wi];
        PendingInstall pi;
        pi.index = wi;
        pi.gen = pb.gen;
        pi.isTree = slot.isTree;
        pi.px = slot.def.x;
        pi.pz = slot.def.z;
        pi.radius = slot.def.radius;
        pi.tmpl = existing;
        pendingInstalls_.push_back(std::move(pi));
      }
      continue;
    }
    // If the same template key is already being parsed off-thread, piggyback the waiters on it.
    bool mergedAsync = false;
    for (AsyncParseJob& job : asyncParses_) {
      if (job.glbKey == tkey && job.gen == pb.gen) {
        for (size_t wi : activeWaiters) {
          if (std::find(job.waiters.begin(), job.waiters.end(), wi) == job.waiters.end()) job.waiters.push_back(wi);
        }
        mergedAsync = true;
        break;
      }
    }
    if (mergedAsync) continue;

    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto promise = std::make_shared<std::promise<std::shared_ptr<PreparedGlb>>>();
    AsyncParseJob job;
    job.glbKey = tkey;
    job.seedDef = buildings_[activeWaiters.front()].def;
    job.waiters = std::move(activeWaiters);
    job.gen = pb.gen;
    job.isTree = pb.isTree;
    job.px = pb.px;
    job.pz = pb.pz;
    job.radius = pb.radius;
    job.cancel = cancel;
    job.future = promise->get_future();
    asyncParses_.push_back(std::move(job));
    // Worker never captures `this`: cancellation and destruction are lock-free and race-free.
    const bool jobIsTree = pb.isTree;
    ThreadPool::get().submit([bytes = std::move(pb.bytes), jobIsTree, cancel, promise]() mutable {
      std::shared_ptr<PreparedGlb> out;
      try {
        if (!cancel->load(std::memory_order_acquire)) out = prepareGlbCpu(bytes, jobIsTree);
      } catch (...) {
        out.reset();
      }
      promise->set_value(std::move(out));
    });
  }
}

bool LandmarkRenderer::installSlotFromTemplate(BuildingSlot& slot, const std::shared_ptr<const TemplateData>& tmpl) {
  if (!tmpl || !tmpl->prototype) return false;
  // Shared tree GLBs render through spatially batched InstancedMesh groups instead of per-tree
  // cloned scene nodes (reduces ~1,000 individual tree draw calls to ~20 instanced batches).
  if (slot.isTree && !tmpl->parts.empty()) {
    disposeBuilding(slot);
    slot.node.reset();
    slot.isInstancedTree = true;
    slot.pbrMaps = tmpl->pbrMaps;
    slot.localBox = tmpl->localBox;
    slot.tmpl = tmpl;
    slot.estimatedBytes = 512u;
    slot.lastUsedTick = ++lruClock_;
    slot.loaded = true;
    slot.placed = false;
    slot.failed = false;
    slot.pendingParse = false;
    collisionRev_++;
    treeBatchesDirty_ = true;
    return true;
  }
  auto root = make<Group>();
  root->name = "landmark:" + slot.def.id;
  root->visible = false;
  for (const ObjectPtr& ch : tmpl->prototype->children) {
    if (ch) root->add(cloneObjectShared(*ch));
  }
  disposeBuilding(slot);
  slot.node = root;
  slot.pbrMaps = tmpl->pbrMaps;
  slot.localBox = tmpl->localBox;
  slot.glbDrivableTris = tmpl->drivableTris;
  slot.glbAutoDrivableTris = tmpl->autoDrivableTris;
  slot.glbColliderBoxes = tmpl->colliderBoxes;
  slot.glbAutoColliderWalls = tmpl->autoColliderWalls;
  slot.glbAutoColliderPosts = tmpl->autoColliderPosts;
  slot.tmpl = tmpl;
  // Estimate this clone's incremental footprint: geometry/textures are shared via templates so count metadata only.
  size_t cloneBytes = 0;
  root->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& mesh = static_cast<const Mesh&>(o);
    if (mesh.geometry) {
      cloneBytes += 256u;
      const long refs = std::max<long>(1, mesh.geometry.use_count() - 1);
      if (refs == 1) {
        if (const AttrPtr p = mesh.geometry->position()) cloneBytes += p->count() * 12u;
        if (const AttrPtr n = mesh.geometry->normal()) cloneBytes += n->count() * 12u;
        if (const AttrPtr u = mesh.geometry->uv()) cloneBytes += u->count() * 8u;
        if (mesh.geometry->index) cloneBytes += mesh.geometry->index->count() * 4u;
      }
    }
    if (mesh.material) {
      auto addT = [&](const TexturePtr& t) {
        if (!t) return;
        const long refs = std::max<long>(1, t.use_count() - 1);
        if (refs == 1) {
          if (t->width > 0 && t->height > 0) cloneBytes += static_cast<size_t>(t->width) * static_cast<size_t>(t->height) * 4u * 4u / 3u;
          else cloneBytes += 512u * 512u * 4u;
        }
      };
      addT(mesh.material->map);
      addT(mesh.material->emissiveMap);
      addT(mesh.material->alphaMap);
    }
  });
  slot.estimatedBytes = std::max<size_t>(cloneBytes, 32u * 1024u);
  slot.lastUsedTick = ++lruClock_;
  slot.loaded = true;
  slot.placed = false;
  slot.failed = false;
  slot.pendingParse = false;
  drivableDirty_ = true;
  collisionRev_++;
  group->add(root);
  return true;
}

void LandmarkRenderer::cancelPendingSlot(size_t index) {
  for (auto it = pendingBodies_.begin(); it != pendingBodies_.end();) {
    auto& w = it->waiters;
    w.erase(std::remove(w.begin(), w.end(), index), w.end());
    if (w.empty() && !it->tmpl) it = pendingBodies_.erase(it);
    else ++it;
  }
  for (auto it = asyncParses_.begin(); it != asyncParses_.end();) {
    auto& w = it->waiters;
    w.erase(std::remove(w.begin(), w.end(), index), w.end());
    if (w.empty()) {
      if (it->cancel) it->cancel->store(true, std::memory_order_release);
      it = asyncParses_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = pendingInstalls_.begin(); it != pendingInstalls_.end();) {
    if (it->index == index) it = pendingInstalls_.erase(it);
    else ++it;
  }
  if (index < buildings_.size()) buildings_[index].pendingParse = false;
}

bool LandmarkRenderer::registerBuildingGlb(const std::string& id, const Bytes& glb, TileManager* tiles) {
  for (size_t idx = 0; idx < buildings_.size(); idx++) {
    BuildingSlot& slot = buildings_[idx];
    if (slot.def.id != id) continue;
    cancelPendingSlot(idx);
    slot.loading = false;
    if (!buildSlotFromGlb(slot, glb)) {
      slot.failed = true;
      return false;
    }
    if (tiles && lastActive_) {
      if (tryPlaceBuilding(slot, *tiles)) syncMasks(*tiles, true);
    }
    return true;
  }
  return false;
}

std::string LandmarkRenderer::canonicalTemplateKey(const BuildingSlot& slot) const {
  if (!slot.isTree) return slot.def.glb;
  const size_t slash = slot.def.glb.find_last_of("/\\");
  const std::string base = slash == std::string::npos ? slot.def.glb : slot.def.glb.substr(slash + 1);
  return "tree:" + base;
}

Task<void> LandmarkRenderer::fetchBuildingAsync(size_t index, std::string url, std::string rawGlb, uint64_t gen) {
  const std::shared_ptr<bool> alive = alive_;
  Bytes bytes;
#ifndef __EMSCRIPTEN__
  if (!isAbsoluteUrl(url)) {
    readLocalFileBytes(url, bytes);
    if (bytes.empty() && !rawGlb.empty() && !isAbsoluteUrl(rawGlb)) readLocalFileBytes(rawGlb, bytes);
  }
#endif
  if (bytes.empty()) {
    const plat::Response res = co_await plat::within(plat::fetch(url), 45000);
    if (!*alive || gen != manifestGen_) co_return;
    if (res.ok() && !res.body.empty()) {
      bytes = res.body;
    } else if (!rawGlb.empty() && !isAbsoluteUrl(rawGlb) && baseUrl_ != LANDMARKS_HF_BASE) {
      // Fallback to canonical Hugging Face dataset if a local/CDN mirror lacked this landmark GLB.
      const std::string hfUrl = joinUrl(LANDMARKS_HF_BASE, rawGlb);
      if (hfUrl != url) {
        const plat::Response hfRes = co_await plat::within(plat::fetch(hfUrl), 45000);
        if (!*alive || gen != manifestGen_) co_return;
        if (hfRes.ok() && !hfRes.body.empty()) {
          bytes = hfRes.body;
        }
      }
    }
  }
#ifdef __EMSCRIPTEN__
  (void)rawGlb;
#endif
  inflightFetches_ = std::max(0, inflightFetches_ - 1);
  if (index >= buildings_.size()) co_return;
  if (gen != manifestGen_ || !lastActive_) {
    auto it = inflightUrls_.find(url);
    if (it != inflightUrls_.end()) {
      for (size_t wi : it->second.waiters) {
        if (wi < buildings_.size()) {
          buildings_[wi].loading = false;
          buildings_[wi].pendingParse = false;
        }
      }
      if (it != inflightUrls_.end()) inflightUrls_.erase(it);
    } else if (index < buildings_.size()) {
      buildings_[index].loading = false;
    }
    co_return;
  }
  // Collect all slot indices waiting on this same URL (shared tree GLB dedup).
  std::vector<size_t> waiters;
  if (auto it = inflightUrls_.find(url); it != inflightUrls_.end()) {
    waiters = std::move(it->second.waiters);
    inflightUrls_.erase(it);
  }
  if (std::find(waiters.begin(), waiters.end(), index) == waiters.end()) waiters.push_back(index);
  for (size_t wi : waiters) {
    if (wi < buildings_.size()) {
      buildings_[wi].loading = false;
      buildings_[wi].pendingParse = true;
    }
  }
  if (bytes.empty()) {
    const double nowMs = plat::nowMs();
    for (size_t wi : waiters) {
      if (wi < buildings_.size()) {
        BuildingSlot& s = buildings_[wi];
        s.pendingParse = false;
        s.failCount++;
        if (s.failCount >= 3) {
          s.failed = true;
        } else {
          s.nextRetryMs = nowMs + (s.failCount == 1 ? 6000.0 : 18000.0);
        }
      }
    }
    co_return;
  }
  // Interactive driving: NEVER parse synchronously in the fetch coroutine; enqueue raw bytes
  // so update() parses at most maxParsesPerFrame_ within the frame time budget.
  if (interactive_) {
    PendingBody pb;
    pb.bytes = std::move(bytes);
    // Fixed manifest trees (e.g. 1,936 entries sharing 5 GLB files) share one template key; unique
    // custom buildings remain keyed by their exact slot GLB.  This guarantees shared tree GLBs are
    // parsed once and keep their template alive while any tree instance is loaded.
    const BuildingSlot& first = buildings_[waiters.front()];
    pb.glbKey = canonicalTemplateKey(first);
    pb.waiters = std::move(waiters);
    pb.gen = gen;
    pb.isTree = first.isTree;
    pb.px = first.def.x;
    pb.pz = first.def.z;
    pb.radius = first.def.radius;
    // Keep pending raw-body count and total raw bytes strictly bounded even under a fast 8+ MiB/s
    // network burst: drop the far-back queued body rather than letting WASM memory grow unbounded.
    constexpr size_t MAX_PENDING_BODY_BYTES = 128ull * 1024ull * 1024ull;
    size_t pendingBytes = pb.bytes.size();
    for (const PendingBody& other : pendingBodies_) pendingBytes += other.bytes.size();
    while (!pendingBodies_.empty() &&
           (pendingBodies_.size() >= MAX_PENDING_BODIES || pendingBytes > MAX_PENDING_BODY_BYTES)) {
      // Remove the farthest body from the player (use the first waiter's placement); its slots
      // reset to unloaded so they can be refetched later if still near.
      size_t worst = 0;
      double worstDist = -1.0;
      for (size_t k = 0; k < pendingBodies_.size(); k++) {
        const PendingBody& cand = pendingBodies_[k];
        const double d = std::hypot(cand.px - pb.px, cand.pz - pb.pz);
        if (d > worstDist) { worstDist = d; worst = k; }
      }
      const PendingBody& drop = pendingBodies_[worst];
      pendingBytes -= drop.bytes.size();
      for (size_t wi : drop.waiters) {
        if (wi < buildings_.size()) {
          buildings_[wi].pendingParse = false;
          buildings_[wi].loading = false;
        }
      }
      pendingBodies_.erase(pendingBodies_.begin() + static_cast<long>(worst));
    }
    pendingBodies_.push_back(std::move(pb));
    co_return;
  }
  // Settle/QA mode: parse once and install immediately on every waiter slot (deduped via template cache).
  for (size_t wi : waiters) {
    if (wi >= buildings_.size()) continue;
    BuildingSlot& slot = buildings_[wi];
    if (!slot.loaded && !slot.failed) {
      const std::string tkey = canonicalTemplateKey(slot);
      auto tmpl = buildTemplateFromGlb(tkey, bytes, slot.def, slot.isTree);
      if (!tmpl || !installSlotFromTemplate(slot, tmpl)) buildSlotFromGlb(slot, bytes);
    }
    if (!slot.loaded) slot.failed = true;
  }
}

void LandmarkRenderer::drainPendingStreaming(double camX, double camZ, TileManager& tiles, double rScale,
                                             double vx, double vz, bool budgeted, double frameStartMs,
                                             double& spentMs, size_t& parsesThisFrame) {
  (void)tiles;
  (void)rScale;
  parsesThisFrame = 0;
  if (!budgeted) {
    // Settle/QA mode: wait for any in-flight async parses and drain all pending queues synchronously.
    for (AsyncParseJob& job : asyncParses_) {
      std::shared_ptr<PreparedGlb> prepared;
      if (job.future.valid()) {
        job.future.wait();
        try { prepared = job.future.get(); } catch (...) { prepared.reset(); }
      }
      if (job.gen != manifestGen_) continue;
      auto tmpl = finalizeTemplateFromPrepared(job.glbKey, prepared, job.seedDef);
      for (size_t wi : job.waiters) {
        if (wi >= buildings_.size()) continue;
        BuildingSlot& slot = buildings_[wi];
        slot.pendingParse = false;
        if (slot.loading || slot.loaded || slot.failed) continue;
        if (!tmpl || !installSlotFromTemplate(slot, tmpl)) slot.failed = true;
      }
    }
    asyncParses_.clear();
    for (auto& pb : pendingBodies_) {
      if (pb.gen != manifestGen_) continue;
      for (size_t wi : pb.waiters) {
        if (wi >= buildings_.size()) continue;
        BuildingSlot& slot = buildings_[wi];
        slot.pendingParse = false;
        if (slot.loading || slot.loaded || slot.failed) continue;
        if (!buildSlotFromGlb(slot, pb.bytes)) slot.failed = true;
      }
    }
    pendingBodies_.clear();
    for (auto& pi : pendingInstalls_) {
      if (pi.gen != manifestGen_) continue;
      if (pi.index >= buildings_.size()) continue;
      BuildingSlot& slot = buildings_[pi.index];
      slot.pendingParse = false;
      if (slot.loading || slot.loaded || slot.failed) continue;
      if (!installSlotFromTemplate(slot, pi.tmpl)) slot.failed = true;
    }
    pendingInstalls_.clear();
    (void)camX; (void)camZ; (void)vx; (void)vz; (void)frameStartMs; (void)spentMs;
    return;
  }

  auto prioritized = [&](double px, double pz, double radius, bool isTree) {
    return prefetchPriority(camX, camZ, px, pz, radius, rScale, vx, vz, isTree);
  };
  size_t rawParses = 0;
  // Highest-priority queued template clones (shared trees/props) perform NO raw GLB parse; they
  // only shallow-clone the already-parsed template, so up to MAX_CLONES_PER_FRAME are installed
  // per frame within the wall-clock budget. Raw GLB parses below remain strictly 1/frame.
  constexpr size_t MAX_CLONES_PER_FRAME = 12;
  size_t clonesThisFrame = 0;
  while (!pendingInstalls_.empty()) {
    if (clonesThisFrame >= MAX_CLONES_PER_FRAME) break;
    if (plat::nowMs() - frameStartMs >= frameBudgetMs_) break;
    size_t best = pendingInstalls_.size();
    double bestScore = 1e30;
    for (size_t k = 0; k < pendingInstalls_.size(); k++) {
      const PendingInstall& pi = pendingInstalls_[k];
      const double sc = prioritized(pi.px, pi.pz, pi.radius, pi.isTree);
      if (sc < bestScore) { bestScore = sc; best = k; }
    }
    if (best >= pendingInstalls_.size()) break;
    PendingInstall pi = std::move(pendingInstalls_[best]);
    pendingInstalls_.erase(pendingInstalls_.begin() + static_cast<long>(best));
    if (pi.gen != manifestGen_ || pi.index >= buildings_.size()) continue;
    BuildingSlot& slot = buildings_[pi.index];
    slot.pendingParse = false;
    if (slot.loading || slot.loaded || slot.failed) continue;
    const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
    const double effR = slot.def.radius * rScale;
    if (d > effR * 1.5 && !inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, slot.def.radius, rScale, vx, vz)) continue;
    const double t0 = plat::nowMs();
    if (!installSlotFromTemplate(slot, pi.tmpl)) slot.failed = true;
    spentMs += plat::nowMs() - t0;
    clonesThisFrame++;
  }

  // Raw GLB bodies awaiting parse: parse off-thread on the ThreadPool and finalize ready results on the main thread.
  if (parseCooldownFrames_ > 0) parseCooldownFrames_--;
  if (threadsAvailable()) {
    while (!asyncParses_.empty()) {
      if (rawParses >= maxParsesPerFrame_) break;
      if (parseCooldownFrames_ > 0) break;
      if (plat::nowMs() - frameStartMs >= frameBudgetMs_) break;
      // Pick the highest-priority background parse that has already finished.
      size_t best = asyncParses_.size();
      double bestScore = 1e30;
      for (size_t k = 0; k < asyncParses_.size(); k++) {
        AsyncParseJob& job = asyncParses_[k];
        if (job.future.valid() && job.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
        const double sc = prioritized(job.px, job.pz, job.radius, job.isTree);
        if (sc < bestScore) { bestScore = sc; best = k; }
      }
      if (best >= asyncParses_.size()) break;
      AsyncParseJob job = std::move(asyncParses_[best]);
      asyncParses_.erase(asyncParses_.begin() + static_cast<long>(best));
      std::shared_ptr<PreparedGlb> prepared;
      if (job.future.valid()) {
        try { prepared = job.future.get(); } catch (...) { prepared.reset(); }
      }
      if (job.gen != manifestGen_) continue;
      std::vector<size_t> activeWaiters;
      for (size_t wi : job.waiters) {
        if (wi >= buildings_.size()) continue;
        BuildingSlot& slot = buildings_[wi];
        if (slot.loaded || slot.failed) { slot.pendingParse = false; continue; }
        const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
        const double effR = slot.def.radius * rScale;
        if (d > effR * 1.5 && !inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, slot.def.radius, rScale, vx, vz)) {
          slot.pendingParse = false;
          slot.loading = false;
          continue;
        }
        activeWaiters.push_back(wi);
      }
      if (activeWaiters.empty()) continue;
      const double t0 = plat::nowMs();
      const std::string tkey = canonicalTemplateKey(buildings_[activeWaiters.front()]);
      auto tmpl = lookupTemplate(tkey);
      if (!tmpl) tmpl = finalizeTemplateFromPrepared(tkey, prepared, buildings_[activeWaiters.front()].def);
      const double parseMs = plat::nowMs() - t0;
      spentMs += parseMs;
      rawParses++;
      if (parseMs > frameBudgetMs_) {
        const double overFrames = std::ceil(parseMs / std::max(0.5, frameBudgetMs_));
        parseCooldownFrames_ = std::max(parseCooldownFrames_, static_cast<size_t>(std::clamp(overFrames, 1.0, 24.0)));
      }
      if (!tmpl) {
        for (size_t wi : activeWaiters) {
          buildings_[wi].pendingParse = false;
          buildings_[wi].failed = true;
        }
        continue;
      }
      bool firstInstalled = false;
      for (size_t wi : activeWaiters) {
        BuildingSlot& slot = buildings_[wi];
        if (slot.loaded || slot.failed) { slot.pendingParse = false; continue; }
        if (!firstInstalled) {
          if (!installSlotFromTemplate(slot, tmpl)) slot.failed = true;
          firstInstalled = true;
          slot.pendingParse = false;
        } else {
          PendingInstall pi;
          pi.index = wi;
          pi.gen = job.gen;
          pi.isTree = slot.isTree;
          pi.px = slot.def.x;
          pi.pz = slot.def.z;
          pi.radius = slot.def.radius;
          pi.tmpl = tmpl;
          pendingInstalls_.push_back(std::move(pi));
        }
      }
    }
    dispatchAsyncParses(camX, camZ, rScale, vx, vz);
  } else while (!pendingBodies_.empty()) {
    if (rawParses >= maxParsesPerFrame_) break;
    if (parseCooldownFrames_ > 0) break;
    if (plat::nowMs() - frameStartMs >= frameBudgetMs_) break;
    size_t best = pendingBodies_.size();
    double bestScore = 1e30;
    for (size_t k = 0; k < pendingBodies_.size(); k++) {
      const PendingBody& pb = pendingBodies_[k];
      const double sc = prioritized(pb.px, pb.pz, pb.radius, pb.isTree);
      if (sc < bestScore) { bestScore = sc; best = k; }
    }
    if (best >= pendingBodies_.size()) break;
    PendingBody pb = std::move(pendingBodies_[best]);
    pendingBodies_.erase(pendingBodies_.begin() + static_cast<long>(best));
    if (pb.gen != manifestGen_) continue;
    // Filter waiters still active and in range; remove far ones to avoid wasted parse work.
    std::vector<size_t> activeWaiters;
    for (size_t wi : pb.waiters) {
      if (wi >= buildings_.size()) continue;
      BuildingSlot& slot = buildings_[wi];
      if (slot.loaded || slot.failed) { slot.pendingParse = false; continue; }
      const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
      const double effR = slot.def.radius * rScale;
      if (d > effR * 1.5 && !inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, slot.def.radius, rScale, vx, vz)) {
        slot.pendingParse = false;
        slot.loading = false;
        continue;
      }
      activeWaiters.push_back(wi);
    }
    if (activeWaiters.empty()) continue;
    const double t0 = plat::nowMs();
    // Check template cache first: already-parsed shared GLB only needs cheap clone installs.
    const std::string tkey = canonicalTemplateKey(buildings_[activeWaiters.front()]);
    auto tmpl = lookupTemplate(tkey);
    if (!tmpl) {
      tmpl = buildTemplateFromGlb(tkey, pb.bytes, buildings_[activeWaiters.front()].def,
                                  buildings_[activeWaiters.front()].isTree);
    }
    const double parseMs = plat::nowMs() - t0;
    spentMs += parseMs;
    rawParses++;
    if (parseMs > frameBudgetMs_) {
      // Space out the next raw GLB parse proportionally to how far over budget this one ran.
      const double overFrames = std::ceil(parseMs / std::max(0.5, frameBudgetMs_));
      parseCooldownFrames_ = std::max(parseCooldownFrames_, static_cast<size_t>(std::clamp(overFrames, 1.0, 24.0)));
    }
    if (!tmpl) {
      for (size_t wi : activeWaiters) {
        buildings_[wi].pendingParse = false;
        buildings_[wi].failed = true;
      }
      continue;
    }
    // Install first waiter immediately (already paid the parse cost), queue additional waiters as cheap installs.
    bool firstInstalled = false;
    for (size_t wi : activeWaiters) {
      BuildingSlot& slot = buildings_[wi];
      if (slot.loaded || slot.failed) { slot.pendingParse = false; continue; }
      if (!firstInstalled) {
        if (!installSlotFromTemplate(slot, tmpl)) slot.failed = true;
        firstInstalled = true;
        slot.pendingParse = false;
      } else {
        PendingInstall pi;
        pi.index = wi;
        pi.gen = pb.gen;
        pi.isTree = slot.isTree;
        pi.px = slot.def.x;
        pi.pz = slot.def.z;
        pi.radius = slot.def.radius;
        pi.tmpl = tmpl;
        pendingInstalls_.push_back(std::move(pi));
      }
    }
  }
  parsesThisFrame = rawParses + clonesThisFrame;
}

bool LandmarkRenderer::slotTouchesGround(const BuildingSlot& slot) const {
  if (!maskState_) return false;
  if (!slot.def.groundMasks.empty()) {
    for (const LandmarkMaskBox& gb : slot.def.groundMasks)
      if (gb.valid()) return true;
  } else if (slot.def.groundMask.valid()) {
    return true;
  }
  if (maskState_->groundBoxes.empty()) return false;
  double x0 = slot.def.x - slot.def.radius, x1 = slot.def.x + slot.def.radius;
  double z0 = slot.def.z - slot.def.radius, z1 = slot.def.z + slot.def.radius;
  if (slot.def.mask.valid()) {
    x0 = slot.def.mask.minX; x1 = slot.def.mask.maxX;
    z0 = slot.def.mask.minZ; z1 = slot.def.mask.maxZ;
  } else if (!slot.def.masks.empty()) {
    x0 = 1e30; x1 = -1e30; z0 = 1e30; z1 = -1e30;
    for (const LandmarkMaskBox& mb : slot.def.masks) {
      if (!mb.valid()) continue;
      x0 = std::min(x0, mb.minX); x1 = std::max(x1, mb.maxX);
      z0 = std::min(z0, mb.minZ); z1 = std::max(z1, mb.maxZ);
    }
    if (x0 > x1) { x0 = slot.def.x - slot.def.radius; x1 = slot.def.x + slot.def.radius; z0 = slot.def.z - slot.def.radius; z1 = slot.def.z + slot.def.radius; }
  }
  for (const LandmarkMaskBox& gb : maskState_->groundBoxes) {
    if (gb.valid() && gb.overlaps(x0, z0, x1, z1)) return true;
  }
  return false;
}

bool LandmarkRenderer::tryPlaceBuilding(BuildingSlot& slot, TileManager& tiles) {
  if (!slot.loaded || (!slot.node && !slot.isInstancedTree)) return false;
  const LandmarkBuildingDef& d = slot.def;
  std::vector<double> ys;
  ys.reserve(5);

  const auto sample = [&](double sx, double sz) {
    const double y = tiles.heightAt(sx, sz);
    if (std::isfinite(y)) ys.push_back(y);
  };
  sample(d.x, d.z);

  // Sample the four footprint corners so the plinth never floats on gently sloped terrain.
  const double bx0 = slot.localBox[0] * d.scale;
  const double bx1 = slot.localBox[3] * d.scale;
  const double bz0 = slot.localBox[2] * d.scale;
  const double bz1 = slot.localBox[5] * d.scale;
  const double glbSpan = std::max(bx1 - bx0, bz1 - bz0);
  if (glbSpan >= 1.0) {
    const double yaw = d.yawDeg * DEG_TO_RAD;
    const double c = std::cos(yaw), s = std::sin(yaw);
    const std::array<std::pair<double, double>, 4> corners = {{{bx0, bz0}, {bx1, bz0}, {bx1, bz1}, {bx0, bz1}}};
    for (const auto& [lx, lz] : corners) {
      double wx = d.x + lx * c + lz * s;
      double wz = d.z - lx * s + lz * c;
      if (d.mask.valid()) {
        wx = std::clamp(wx, d.mask.minX, d.mask.maxX);
        wz = std::clamp(wz, d.mask.minZ, d.mask.maxZ);
      }
      sample(wx, wz);
    }
  } else if (d.mask.valid()) {
    const double padX = std::min(0.75, (d.mask.maxX - d.mask.minX) * 0.15);
    const double padZ = std::min(0.75, (d.mask.maxZ - d.mask.minZ) * 0.15);
    sample(d.mask.minX + padX, d.mask.minZ + padZ);
    sample(d.mask.maxX - padX, d.mask.minZ + padZ);
    sample(d.mask.maxX - padX, d.mask.maxZ - padZ);
    sample(d.mask.minX + padX, d.mask.maxZ - padZ);
  }

  double groundY = std::numeric_limits<double>::quiet_NaN();
  if (d.hasGroundAnchor) {
    // Anchor-referenced GLBs (e.g. multi-tile streetscapes) MUST wait until the anchor tile is loaded;
    // falling back to a distant corner tile floats the entire mesh by metres until reload.
    groundY = tiles.heightAt(d.groundAnchorX, d.groundAnchorZ);
    if (!std::isfinite(groundY)) return false;
  }
  if (!std::isfinite(groundY)) {
    if (glbSpan >= 100.0 && !std::isfinite(tiles.heightAt(d.x, d.z))) return false;
    if (ys.empty()) return false;
    std::sort(ys.begin(), ys.end());
    // Use median footprint elevation (not minY) so uphill entrance stairs never sink underground on sloped streets.
    groundY = ys[ys.size() / 2];
  }

  const double targetY = groundY + d.yOffset;
  const bool posChanged = !slot.placed ||
                          std::abs(slot.placedBaseY - targetY) > 1e-4 ||
                          (slot.node && (std::abs(slot.node->position.x - d.x) > 1e-4 ||
                                         std::abs(slot.node->position.z - d.z) > 1e-4));
  if (slot.node) {
    slot.node->position.set(d.x, targetY, d.z);
    slot.node->rotation.set(0.0, d.yawDeg * DEG_TO_RAD, 0.0);
    slot.node->scale.set(d.scale, d.scale, d.scale);
    slot.node->visible = true;
    slot.node->updateMatrixWorld(true);
  } else if (slot.isInstancedTree && posChanged) {
    treeBatchesDirty_ = true;
  }
  slot.placedBaseY = targetY;
  const bool newlyPlaced = !slot.placed;
  slot.placed = true;
  const bool touchesGround = slotTouchesGround(slot);
  if (newlyPlaced) {
    if (!slot.isInstancedTree) {
      masksDirty_ = true;
      drivableDirty_ = true;
    }
    collisionRev_++;
  }
  if (posChanged) {
    if (!slot.isInstancedTree) {
      if (touchesGround) groundSurfacesDirty_ = true;
      drivableDirty_ = true;
    }
    collisionRev_++;
  }
  return true;
}

void LandmarkRenderer::clearTreeBatches() {
  for (std::shared_ptr<InstancedMesh>& m : treeBatches_) {
    if (!m) continue;
    group->remove(m);
    m->dispose();
  }
  treeBatches_.clear();
  treeBatchesDirty_ = false;
}

void LandmarkRenderer::rebuildTreeBatches() {
  clearTreeBatches();
  struct BatchKey {
    const TemplateData* tmpl = nullptr;
    int64_t cx = 0;
    int64_t cz = 0;
    bool operator==(const BatchKey& o) const { return tmpl == o.tmpl && cx == o.cx && cz == o.cz; }
  };
  struct BatchKeyHash {
    size_t operator()(const BatchKey& k) const {
      size_t h = std::hash<const void*>{}(k.tmpl);
      h ^= static_cast<size_t>(k.cx) * 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
      h ^= static_cast<size_t>(k.cz) * 0xbf58476d1ce4e5b9ull + (h << 6) + (h >> 2);
      return h;
    }
  };
  constexpr double CELL_M = 128.0;
  std::unordered_map<BatchKey, std::vector<const BuildingSlot*>, BatchKeyHash> groups;
  for (const BuildingSlot& s : buildings_) {
    if (!s.loaded || !s.placed || !s.isInstancedTree || !s.tmpl || s.tmpl->parts.empty()) continue;
    const int64_t cx = static_cast<int64_t>(std::floor(s.def.x / CELL_M));
    const int64_t cz = static_cast<int64_t>(std::floor(s.def.z / CELL_M));
    groups[{s.tmpl.get(), cx, cz}].push_back(&s);
  }
  Matrix4 worldMat, partMat;
  Quaternion q;
  const Vector3 up(0, 1, 0);
  for (const auto& [key, list] : groups) {
    if (list.empty() || !key.tmpl) continue;
    const int count = static_cast<int>(list.size());
    for (const TemplateData::InstancedPart& part : key.tmpl->parts) {
      auto im = make<InstancedMesh>(part.geo, part.mat, count);
      im->name = "landmark:tree-batch";
      im->castShadow = part.castShadow;
      im->receiveShadow = part.receiveShadow;
      im->frustumCulled = true;
      for (int i = 0; i < count; i++) {
        const BuildingSlot& s = *list[static_cast<size_t>(i)];
        q.setFromAxisAngle(up, s.def.yawDeg * DEG_TO_RAD);
        worldMat.compose(Vector3(s.def.x, s.placedBaseY, s.def.z), q, Vector3(s.def.scale, s.def.scale, s.def.scale));
        im->setMatrixAt(i, partMat.multiplyMatrices(worldMat, part.localMatrix));
      }
      im->count = count;
      im->instanceMatrix->needsUpdate();
      im->computeBoundingSphere();
      group->add(im);
      treeBatches_.push_back(std::move(im));
    }
  }
  treeBatchesDirty_ = false;
}

void LandmarkRenderer::disposeBuilding(BuildingSlot& slot) {
  std::vector<GeometryPtr> geos;
  std::vector<TexturePtr> texs;
  const bool wasInstancedTree = slot.isInstancedTree;
  slot.isInstancedTree = false;
  slot.tmpl.reset();
  if (slot.node) {
    group->remove(slot.node);
    collectLandmarkResources(*slot.node, slot.pbrMaps, geos, texs);
    slot.node.reset();
  }
  if (wasInstancedTree) treeBatchesDirty_ = true;
  slot.pbrMaps.reset();
  slot.glbDrivableTris.clear();
  slot.glbAutoDrivableTris.clear();
  slot.glbColliderBoxes.clear();
  slot.glbAutoColliderWalls.clear();
  slot.glbAutoColliderPosts.clear();
  slot.placedBaseY = 0.0;
  slot.covers.clear();
  slot.coversOf = {};
  slot.coversPending = false;
  for (GeometryPtr& g : geos) {
    if (g && g.use_count() == 1) g->dispose();
  }
  for (TexturePtr& t : texs) {
    if (t && t.use_count() == 1) t->dispose();
  }
  if (slot.estimatedBytes > 0) slot.lastEstimatedBytes = slot.estimatedBytes;
  slot.estimatedBytes = 0;
  slot.loaded = false;
  slot.pendingParse = false;
  if (slot.placed) {
    masksDirty_ = true;
    if (slotTouchesGround(slot)) groundSurfacesDirty_ = true;
    drivableDirty_ = true;
    collisionRev_++;
  }
  slot.placed = false;
}

void LandmarkRenderer::disposeDecal(DecalSlot& slot) {
  if (slot.mesh) {
    group->remove(slot.mesh);
    if (slot.mesh->geometry) slot.mesh->geometry->dispose();
    slot.mesh.reset();
  }
  slot.dirty = false;
}

void LandmarkRenderer::evictExcess(double camX, double camZ) {
  size_t loadedCount = 0, totalBytes = 0;
  for (const BuildingSlot& s : buildings_) {
    if (s.loaded) {
      loadedCount++;
      totalBytes += s.estimatedBytes;
    }
  }
  if (loadedCount <= maxActive_ && totalBytes <= maxBytes_) return;
  // Hysteresis: when over budget, evict down to ~87.5% of the cap so the next few loads do not
  // immediately trigger another eviction/re-download cycle (prevents LRU thrash on WASM).
  const size_t hysteresis = std::max<size_t>(1, maxActive_ / EVICT_HYSTERESIS_DIV);
  const size_t targetCount = maxActive_ > hysteresis ? maxActive_ - hysteresis : 1;
  const size_t byteHysteresis = maxBytes_ / EVICT_HYSTERESIS_DIV;
  const size_t targetBytes = maxBytes_ > byteHysteresis ? maxBytes_ - byteHysteresis : 0;

  // Single pass collect + sort by eviction score (O(K log K) instead of repeated O(N) rescans).
  // Recently-used landmarks get a recency bonus so turning around does not immediately evict and
  // re-download buildings just passed; custom buildings always outrank trees.
  struct Victim { double score; size_t index; };
  std::vector<Victim> victims;
  victims.reserve(loadedCount);
  for (size_t i = 0; i < buildings_.size(); i++) {
    const BuildingSlot& s = buildings_[i];
    if (!s.loaded) continue;
    const double dist = std::hypot(s.def.x - camX, s.def.z - camZ);
    const double age = static_cast<double>(lruClock_ >= s.lastUsedTick ? lruClock_ - s.lastUsedTick : 0);
    const double recencyBonus = 220.0 * std::exp(-age / 140.0);  // ~140 updates (~2-3 s driving) decay
    double score = dist - recencyBonus;
    if (s.isTree) score += 100000.0;
    victims.push_back({score, i});
  }
  std::sort(victims.begin(), victims.end(), [](const Victim& a, const Victim& b) { return a.score > b.score; });
  for (const Victim& v : victims) {
    if (loadedCount <= targetCount && (totalBytes <= targetBytes || loadedCount <= 1)) break;
    if (loadedCount <= 1) break;
    BuildingSlot& slot = buildings_[v.index];
    if (!slot.loaded) continue;
    // Never sacrifice a custom building below the active-slot cap when lightweight shared-GLB
    // trees pushed the total past the cap (trees are always evicted first). Byte-cap overflow
    // still evicts custom buildings as needed.
    if (!slot.isTree && loadedCount <= maxActive_ && totalBytes <= maxBytes_) break;
    totalBytes -= std::min(totalBytes, slot.estimatedBytes);
    loadedCount--;
    disposeBuilding(slot);
  }
}

void LandmarkRenderer::updateDecals(double camX, double camZ, TileManager& tiles, double radiusScale, double deadlineMs) {
  const double scale = std::clamp(radiusScale, 0.25, 2.0);
  int builtThisFrame = 0;
  const bool budgeted = deadlineMs < 1e299;
  for (DecalSlot& slot : decals_) {
    const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
    const double effR = slot.def.radius * scale;
    if (d > effR * 1.5) {
      if (slot.mesh) disposeDecal(slot);
      continue;
    }
    if (d > effR) continue;
    if (slot.mesh && !slot.dirty) continue;
    if (budgeted && (builtThisFrame >= 1 || plat::nowMs() > deadlineMs)) continue;

    std::shared_ptr<Mesh> built;
    if (slot.def.kind == "zigzag299") built = buildZigzag299Mesh(slot.def, tiles, surfaceHeight_);
    else if (slot.def.kind == "tactileRamp") built = buildTactileRampMesh(slot.def, tiles, surfaceHeight_);
    if (!built) continue;  // Terrain tiles not ready yet; retry on subsequent frame

    if (slot.mesh) disposeDecal(slot);
    slot.mesh = std::move(built);
    slot.dirty = false;
    group->add(slot.mesh);
    builtThisFrame++;
  }
}

void LandmarkRenderer::unmaskAll(TileManager& tiles) {
  if (coverBatchActive_) {
    coverBatchActive_ = false;
    for (BuildingSlot& s : buildings_) s.coversPending = false;
  }
  const std::vector<LandmarkSignMask> oldSignBoxes = maskState_ ? maskState_->signBoxes : std::vector<LandmarkSignMask>{};
  if (maskState_) {
    maskState_->boxes.clear();
    maskState_->groundBoxes.clear();
    maskState_->treeBoxes.clear();
    maskState_->stopBoxes.clear();
    maskState_->structBoxes.clear();
    maskState_->replacementBoxes.clear();
    maskState_->signBoxes.clear();
    maskState_->boxesHash = 0;
    maskState_->groundHash = 0;
    maskState_->structHash = 0;
    maskState_->rebuildGrid();
  }

  for (const auto& [key, ptr] : maskedTiles_) {
    const auto it = tiles.tiles.find(key);
    if (it == tiles.tiles.end() || !it->second) continue;
    tiles.remask(key, "bldg");
    tiles.remask(key, "ground");
    tiles.remask(key, "mark");
    tiles.remask(key, "struct");
    LoadedTile& tile = *it->second;
    if (auto* dm = tile.detailGone.target<DetailMaskHook>(); dm && dm->state.lock() == maskState_) {
      auto prev = std::move(dm->prev);
      tiles.maskFaces(key, "fdet", prev);
    }
  }
  maskedTiles_.clear();
  maskedTileRev_.clear();
  maskedGroundRev_.clear();
  maskedStructRev_.clear();
  maskedTreeRev_.clear();

  if (props_) {
    props_->treeSkip = {};
    for (const auto& [key, ptr] : treeMaskedTiles_) {
      const auto it = tiles.tiles.find(key);
      if (it == tiles.tiles.end() || !it->second) continue;
      props_->remove(*it->second);
      props_->add(*it->second);
    }
  }
  treeMaskedTiles_.clear();

  if (transit_) {
    const bool hadSkip = static_cast<bool>(transit_->skipStopFurniture);
    transit_->skipStopFurniture = {};
    if (hadSkip) transit_->rebuildStops();
  }

  if (auto* hook = tiles.maskAlso.target<MaskHook>(); hook && hook->state.lock() == maskState_) {
    auto prev = std::move(hook->prev);
    tiles.maskAlso = std::move(prev);
  }
  if (signs_ && !oldSignBoxes.empty()) {
    for (auto& [key, tilePtr] : tiles.tiles) {
      if (!tilePtr || tilePtr->header.signs.empty()) continue;
      const TileHeader& h = tilePtr->header;
      const double half = h.size * 0.5;
      const double tx0 = h.cx - half, tz0 = h.cz - half;
      const double tx1 = h.cx + half, tz1 = h.cz + half;
      bool hit = false;
      for (const LandmarkSignMask& m : oldSignBoxes) {
        if (m.box.overlaps(tx0, tz0, tx1, tz1)) {
          hit = true;
          break;
        }
      }
      if (hit) signs_->rebuildTile(*tilePtr);
    }
  }
  groundSurfaces_.clear();
  groundSurfacesBuilt_ = false;
  drivableDeckSurfaces_.clear();
  drivableDeckTriCount_ = 0;
  groundSurfacesDirty_ = false;
  drivableDirty_ = true;
  collisionRev_++;
  masksDirty_ = false;
}

struct LandmarkRenderer::DrivableDeckSurface {
  struct Tri {
    double ax, ay, az;
    double v0x, v0y, v0z;
    double v1x, v1y, v1z;
    double invDen;
    double minX, maxX, minZ, maxZ;
    double nx, ny, nz;
    int surface;
    bool autoSurface = false;
  };
  double x0 = 0.0;
  double z0 = 0.0;
  double cell = 4.0;
  int nx = 0;
  int nz = 0;
  std::vector<Tri> tris;
  std::vector<std::vector<uint32_t>> cells;
};

void LandmarkRenderer::rebuildDrivableDeckSurfaces(bool active) {
  if (!active) {
    if (!drivableDeckSurfaces_.empty() || drivableDeckTriCount_ != 0) {
      drivableDeckSurfaces_.clear();
      drivableDeckTriCount_ = 0;
      drivableDirty_ = true;
      collisionRev_++;
    }
    return;
  }
  if (!drivableDirty_) return;
  drivableDirty_ = false;
  drivableDeckSurfaces_.clear();
  drivableDeckTriCount_ = 0;

  std::vector<DrivableDeckSurface::Tri> allTris;
  double bMinX = 1e18, bMaxX = -1e18, bMinZ = 1e18, bMaxZ = -1e18;

  auto addTri = [&](double ax, double ay, double az, double bx, double by, double bz,
                    double cx, double cy, double cz, int surface, bool autoSurface) {
    const double v1x = bx - ax, v1y = by - ay, v1z = bz - az;
    const double v0x = cx - ax, v0y = cy - ay, v0z = cz - az;
    const double nxRaw = v1y * v0z - v1z * v0y;
    const double nyRaw = v1z * v0x - v1x * v0z;
    const double nzRaw = v1x * v0y - v1y * v0x;
    const double nLen = std::sqrt(nxRaw * nxRaw + nyRaw * nyRaw + nzRaw * nzRaw);
    if (nLen < 1e-8) return;
    // Reject vertical walls / near-vertical faces: only driveable decks and ramps (up to ~27 deg pitch).
    if (std::abs(nyRaw) < 0.45 * nLen) return;
    const double den = v0x * v1z - v1x * v0z;
    if (std::abs(den) < 1e-10) return;
    const double sgn = nyRaw >= 0.0 ? 1.0 : -1.0;
    const double invN = sgn / nLen;
    const double minX = std::min({ax, bx, cx});
    const double maxX = std::max({ax, bx, cx});
    const double minZ = std::min({az, bz, cz});
    const double maxZ = std::max({az, bz, cz});
    bMinX = std::min(bMinX, minX);
    bMaxX = std::max(bMaxX, maxX);
    bMinZ = std::min(bMinZ, minZ);
    bMaxZ = std::max(bMaxZ, maxZ);
    allTris.push_back(DrivableDeckSurface::Tri{
        ax, ay, az,
        v0x, v0y, v0z,
        v1x, v1y, v1z,
        1.0 / den,
        minX, maxX, minZ, maxZ,
        nxRaw * invN, nyRaw * invN, nzRaw * invN,
        std::clamp(surface, 0, 6),
        autoSurface,
    });
  };

  for (BuildingSlot& slot : buildings_) {
    if (!slot.loaded || !slot.placed || !slot.node || !slot.node->visible) continue;
    for (const LandmarkDrivableTri& t : slot.def.drivableDecks) {
      addTri(t.ax, t.ay, t.az, t.bx, t.by, t.bz, t.cx, t.cy, t.cz, t.surface, false);
    }
    const bool useAutoDriv = slot.def.drivableDecks.empty() && slot.glbDrivableTris.empty() && !slot.glbAutoDrivableTris.empty();
    const std::vector<LandmarkDrivableTri>& localTris = useAutoDriv ? slot.glbAutoDrivableTris : slot.glbDrivableTris;
    if (!localTris.empty()) {
      const double yaw = slot.def.yawDeg * DEG_TO_RAD;
      const double c = std::cos(yaw), sn = std::sin(yaw);
      const double sc = slot.def.scale;
      const double ox = slot.node->position.x;
      const double oy = slot.node->position.y;
      const double oz = slot.node->position.z;
      auto xform = [&](double lx, double ly, double lz, double& wx, double& wy, double& wz) {
        wx = ox + (lx * sc) * c + (lz * sc) * sn;
        wy = oy + ly * sc;
        wz = oz - (lx * sc) * sn + (lz * sc) * c;
      };
      for (const LandmarkDrivableTri& t : localTris) {
        double ax, ay, az, bx, by, bz, cx, cy, cz;
        xform(t.ax, t.ay, t.az, ax, ay, az);
        xform(t.bx, t.by, t.bz, bx, by, bz);
        xform(t.cx, t.cy, t.cz, cx, cy, cz);
        addTri(ax, ay, az, bx, by, bz, cx, cy, cz, t.surface, useAutoDriv);
      }
    }
  }

  if (allTris.empty()) return;

  auto surf = std::make_shared<DrivableDeckSurface>();
  constexpr double MARGIN = 0.0;
  surf->cell = 4.0;
  surf->x0 = bMinX - MARGIN;
  surf->z0 = bMinZ - MARGIN;
  const double w = std::max(1.0, (bMaxX + MARGIN) - surf->x0);
  const double d = std::max(1.0, (bMaxZ + MARGIN) - surf->z0);
  surf->nx = std::max(1, static_cast<int>(std::ceil(w / surf->cell)));
  surf->nz = std::max(1, static_cast<int>(std::ceil(d / surf->cell)));
  surf->cells.resize(static_cast<size_t>(surf->nx) * static_cast<size_t>(surf->nz));
  surf->tris.reserve(allTris.size());
  for (auto& tr : allTris) {
    const uint32_t tid = static_cast<uint32_t>(surf->tris.size());
    const int gx0 = std::clamp(static_cast<int>(std::floor((tr.minX - surf->x0) / surf->cell)), 0, surf->nx - 1);
    const int gx1 = std::clamp(static_cast<int>(std::floor((tr.maxX - surf->x0) / surf->cell)), 0, surf->nx - 1);
    const int gz0 = std::clamp(static_cast<int>(std::floor((tr.minZ - surf->z0) / surf->cell)), 0, surf->nz - 1);
    const int gz1 = std::clamp(static_cast<int>(std::floor((tr.maxZ - surf->z0) / surf->cell)), 0, surf->nz - 1);
    for (int gz = gz0; gz <= gz1; gz++) {
      for (int gx = gx0; gx <= gx1; gx++) {
        surf->cells[static_cast<size_t>(gz) * static_cast<size_t>(surf->nx) + static_cast<size_t>(gx)].push_back(tid);
      }
    }
    surf->tris.push_back(std::move(tr));
  }
  drivableDeckTriCount_ = surf->tris.size();
  drivableDeckSurfaces_.push_back(std::move(surf));
  collisionRev_++;
}

bool LandmarkRenderer::sampleDrivableDeckRaw(double x, double z, double yRef, double baseTerrainY,
                                             bool allowMargin, GroundHit& out) const {
  if (!layerVisible_ || !lastActive_ || drivableDeckSurfaces_.empty()) return false;
  const double yRefFinite = std::isfinite(yRef) ? yRef
                            : (std::isfinite(baseTerrainY) ? baseTerrainY + 0.3 : 0.0);
  const double yMax = yRefFinite + 1.15;
  const double pad = allowMargin ? 0.0 : 0.0;

  // Collect all covering triangles at (x, z) whose elevation <= yMax, then pick the highest
  // surface that is not an overhead ceiling slab lacking headroom above a lower active deck.
  struct Cand {
    double y;
    double nx, ny, nz;
    int surface;
  };
  std::vector<Cand> cands;
  cands.reserve(4);

  for (const std::shared_ptr<const DrivableDeckSurface>& gs : drivableDeckSurfaces_) {
    if (x < gs->x0 - pad || z < gs->z0 - pad) continue;
    const int gx = static_cast<int>(std::floor((x - gs->x0) / gs->cell));
    const int gz = static_cast<int>(std::floor((z - gs->z0) / gs->cell));
    if (gx < 0 || gx >= gs->nx || gz < 0 || gz >= gs->nz) continue;
    const auto& bucket = gs->cells[static_cast<size_t>(gz) * static_cast<size_t>(gs->nx) + static_cast<size_t>(gx)];
    for (uint32_t tid : bucket) {
      const DrivableDeckSurface::Tri& tr = gs->tris[tid];
      if (x < tr.minX - 1e-5 || x > tr.maxX + 1e-5 || z < tr.minZ - 1e-5 || z > tr.maxZ + 1e-5) continue;
      const double v2x = x - tr.ax;
      const double v2z = z - tr.az;
      const double u = (v2x * tr.v1z - tr.v1x * v2z) * tr.invDen;
      const double v = (tr.v0x * v2z - v2x * tr.v0z) * tr.invDen;
      if (u < -1e-4 || v < -1e-4 || (u + v) > 1.0001) continue;
      const double y = tr.ay + u * tr.v0y + v * tr.v1y;
      // Auto-extracted curb/sidewalk/median top surfaces stay within [-0.06, +0.55] m of local road
      // terrain so wheels mount raised curbs cleanly without ever sinking below roads or snapping to walls.
      if (tr.autoSurface && std::isfinite(baseTerrainY) && (y < baseTerrainY - 0.06 || y > baseTerrainY + 0.55)) continue;
      if (y <= yMax) cands.push_back(Cand{y, tr.nx, tr.ny, tr.nz, tr.surface});
    }
  }
  if (cands.empty()) return false;

  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.y > b.y; });
  // Filter out ceiling slabs that sit < 2.2 m above a lower covering deck while the vehicle's yRef
  // is clearly below the upper surface (climbing a ramp underneath an upper floor slab).
  const double MIN_HEADROOM = 2.2;
  for (const Cand& c : cands) {
    bool blockedByLowCeiling = false;
    if (yRefFinite < c.y - 0.55) {
      for (const Cand& low : cands) {
        if (low.y >= c.y - 1e-4) continue;
        const double gap = c.y - low.y;
        if (gap > 0.15 && gap < MIN_HEADROOM) {
          blockedByLowCeiling = true;
          break;
        }
      }
    }
    if (blockedByLowCeiling) continue;
    out = GroundHit{c.y, c.nx, c.ny, c.nz, c.surface};
    return true;
  }
  return false;
}

bool LandmarkRenderer::inCollisionReplacement(double x, double z) const {
  if (!layerVisible_ || !lastActive_ || !maskState_) return false;
  return maskState_->containsReplacement(x, z);
}

void LandmarkRenderer::collectCollisions(CollisionPrims& out) const {
  out.tallWalls.clear();
  out.tallPosts.clear();
  out.segments.clear();
  if (!layerVisible_ || !lastActive_) return;
  auto pushBox = [&out](const LandmarkMaskBox& cb, double ox, double oy, double oz,
                        double yaw, double sc, bool relativeY) {
    if (!cb.valid()) return;
    double y0 = cb.hasY ? cb.minY : -1e5;
    double y1 = cb.hasY ? cb.maxY : 1e5;
    if (relativeY) {
      y0 += oy;
      y1 += oy;
    }
    if (cb.isObb) {
      const double obbRad = cb.obbYawDeg * DEG_TO_RAD;
      const double ca = std::cos(obbRad), sa = std::sin(obbRad);
      const double lu[4] = {-cb.obbHalfL, cb.obbHalfL, cb.obbHalfL, -cb.obbHalfL};
      const double lv[4] = {-cb.obbHalfW, -cb.obbHalfW, cb.obbHalfW, cb.obbHalfW};
      double wx[4], wz[4];
      for (int i = 0; i < 4; i++) {
        wx[i] = cb.obbCx + lu[i] * ca + lv[i] * sa;
        wz[i] = cb.obbCz - lu[i] * sa + lv[i] * ca;
      }
      for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        out.tallWalls.insert(out.tallWalls.end(), {wx[i], wz[i], wx[j], wz[j], y0, y1});
      }
      return;
    }
    if (!cb.hasY && std::abs(yaw) < 1e-6 && std::abs(sc - 1.0) < 1e-6) {
      const double x0 = cb.minX + ox, x1 = cb.maxX + ox;
      const double z0 = cb.minZ + oz, z1 = cb.maxZ + oz;
      out.tallWalls.insert(out.tallWalls.end(), {
          x0, z0, x1, z0, y0, y1,
          x1, z0, x1, z1, y0, y1,
          x1, z1, x0, z1, y0, y1,
          x0, z1, x0, z0, y0, y1,
      });
      return;
    }
    const double c = std::cos(yaw), sn = std::sin(yaw);
    auto xform = [&](double lx, double lz, double& wx, double& wz) {
      const double sx = relativeY ? (lx * sc) : lx;
      const double sz = relativeY ? (lz * sc) : lz;
      const double px = relativeY ? ox : 0.0;
      const double pz = relativeY ? oz : 0.0;
      wx = px + sx * c + sz * sn;
      wz = pz - sx * sn + sz * c;
    };
    double cx[4], cz[4];
    xform(cb.minX, cb.minZ, cx[0], cz[0]);
    xform(cb.maxX, cb.minZ, cx[1], cz[1]);
    xform(cb.maxX, cb.maxZ, cx[2], cz[2]);
    xform(cb.minX, cb.maxZ, cx[3], cz[3]);
    for (int i = 0; i < 4; i++) {
      const int j = (i + 1) % 4;
      out.tallWalls.insert(out.tallWalls.end(), {cx[i], cz[i], cx[j], cz[j], y0, y1});
    }
  };
  for (const BuildingSlot& slot : buildings_) {
    const bool visible = slot.isInstancedTree || (slot.node && slot.node->visible);
    if (!slot.loaded || !slot.placed || !visible) continue;
    const double yaw = slot.def.yawDeg * DEG_TO_RAD;
    const double c = std::cos(yaw), sn = std::sin(yaw);
    const double sc = slot.def.scale;
    const double ox = slot.node ? slot.node->position.x : slot.def.x;
    const double oy = slot.node ? slot.node->position.y : slot.placedBaseY;
    const double oz = slot.node ? slot.node->position.z : slot.def.z;
    if (slot.isTree) {
      out.tallPosts.insert(out.tallPosts.end(), {ox, oz, 0.22 * sc, oy - 0.5, oy + 4.0 * sc});
      continue;
    }
    for (const LandmarkMaskBox& cb : slot.def.collisionBoxes) {
      pushBox(cb, ox, slot.placedBaseY, oz, 0.0, 1.0, cb.relativeY);
    }
    if (!slot.glbColliderBoxes.empty()) {
      for (const LandmarkMaskBox& lb : slot.glbColliderBoxes) {
        const double y0 = oy + lb.minY * sc;
        const double y1 = oy + lb.maxY * sc;
        double cx[4], cz[4];
        const double lx[4] = {lb.minX, lb.maxX, lb.maxX, lb.minX};
        const double lz[4] = {lb.minZ, lb.minZ, lb.maxZ, lb.maxZ};
        for (int i = 0; i < 4; i++) {
          cx[i] = ox + (lx[i] * sc) * c + (lz[i] * sc) * sn;
          cz[i] = oz - (lx[i] * sc) * sn + (lz[i] * sc) * c;
        }
        for (int i = 0; i < 4; i++) {
          const int j = (i + 1) % 4;
          out.tallWalls.insert(out.tallWalls.end(), {cx[i], cz[i], cx[j], cz[j], y0, y1});
        }
      }
    } else if (slot.def.collisionBoxes.empty()) {
      for (const auto& w : slot.glbAutoColliderWalls) {
        const double wx0 = ox + (w[0] * sc) * c + (w[1] * sc) * sn;
        const double wz0 = oz - (w[0] * sc) * sn + (w[1] * sc) * c;
        const double wx1 = ox + (w[2] * sc) * c + (w[3] * sc) * sn;
        const double wz1 = oz - (w[2] * sc) * sn + (w[3] * sc) * c;
        out.tallWalls.insert(out.tallWalls.end(), {wx0, wz0, wx1, wz1, oy + w[4] * sc, oy + w[5] * sc});
      }
      for (const auto& p : slot.glbAutoColliderPosts) {
        const double wx = ox + (p[0] * sc) * c + (p[1] * sc) * sn;
        const double wz = oz - (p[0] * sc) * sn + (p[1] * sc) * c;
        out.tallPosts.insert(out.tallPosts.end(), {wx, wz, p[2] * sc, oy + p[3] * sc, oy + p[4] * sc});
      }
    }
  }
}

size_t LandmarkRenderer::drivableDeckTriangleCount() const { return drivableDeckTriCount_; }

struct LandmarkRenderer::GroundSurface {
  struct Tri {
    double ax, ay, az;
    double v0x, v0y, v0z;
    double v1x, v1y, v1z;
    double invDen;
    double minX, maxX, minZ, maxZ;
    double nx, ny, nz;
    bool owner;
  };
  LandmarkMaskBox box;
  double x0 = 0.0;
  double z0 = 0.0;
  double cell = 2.0;
  int nx = 0;
  int nz = 0;
  std::vector<Tri> tris;
  std::vector<std::vector<uint32_t>> cells;
};

void LandmarkRenderer::rebuildGroundSurfaces(TileManager& tiles, bool active) {
  if (!active || !maskState_ || maskState_->groundBoxes.empty()) {
    if (!groundSurfaces_.empty()) {
      groundSurfaces_.clear();
      collisionRev_++;
    }
    groundSurfacesBuilt_ = false;
    groundSurfacesDirty_ = false;
    return;
  }

  auto slotGroundBoxes = [](const LandmarkBuildingDef& def) {
    std::vector<LandmarkMaskBox> boxes;
    if (!def.groundMasks.empty()) {
      for (const LandmarkMaskBox& gb : def.groundMasks)
        if (gb.valid()) boxes.push_back(gb);
    } else if (def.groundMask.valid()) {
      boxes.push_back(def.groundMask);
    }
    return boxes;
  };

  const size_t nSlots = buildings_.size();
  struct Bounds { double minX, maxX, minZ, maxZ; bool ok; };
  std::vector<Bounds> bounds(nSlots, Bounds{0, 0, 0, 0, false});
  for (size_t i = 0; i < nSlots; i++) {
    const BuildingSlot& s = buildings_[i];
    if (!s.loaded || !s.placed || !s.node || !s.node->visible) continue;
    const double bx0 = s.localBox[0] * s.def.scale;
    const double bx1 = s.localBox[3] * s.def.scale;
    const double bz0 = s.localBox[2] * s.def.scale;
    const double bz1 = s.localBox[5] * s.def.scale;
    const double yaw = s.def.yawDeg * DEG_TO_RAD;
    const double c = std::cos(yaw), sn = std::sin(yaw);
    double x0 = 1e18, x1 = -1e18, z0 = 1e18, z1 = -1e18;
    const std::array<std::pair<double, double>, 4> corners = {{{bx0, bz0}, {bx1, bz0}, {bx1, bz1}, {bx0, bz1}}};
    for (const auto& [lx, lz] : corners) {
      const double wx = s.def.x + lx * c + lz * sn;
      const double wz = s.def.z - lx * sn + lz * c;
      x0 = std::min(x0, wx); x1 = std::max(x1, wx);
      z0 = std::min(z0, wz); z1 = std::max(z1, wz);
    }
    if (x0 > x1) {
      x0 = s.def.x - s.def.radius; x1 = s.def.x + s.def.radius;
      z0 = s.def.z - s.def.radius; z1 = s.def.z + s.def.radius;
    }
    bounds[i] = Bounds{x0, x1, z0, z1, true};
  }

  constexpr double MARGIN = 0.6;
  constexpr double CELL = 2.0;
  std::vector<std::shared_ptr<const GroundSurface>> built;
  // Interactive driving: only index triangles near the player so a huge park/plaza ground mask
  // never synchronously scans every sibling landmark triangle on the main thread.
  constexpr double INTERACTIVE_LOCAL_RADIUS = 220.0;

  for (size_t ownerIdx = 0; ownerIdx < nSlots; ownerIdx++) {
    BuildingSlot& ownerSlot = buildings_[ownerIdx];
    if (!ownerSlot.loaded || !ownerSlot.placed || !ownerSlot.node || !ownerSlot.node->visible) continue;
    std::vector<LandmarkMaskBox> gBoxes = slotGroundBoxes(ownerSlot.def);
    if (gBoxes.empty()) continue;

    for (const LandmarkMaskBox& box : gBoxes) {
      if (interactive_) {
        // Skip scheduling a far-away ground mask until the player actually approaches it.
        const double dx = std::max({box.minX - lastCamX_, 0.0, lastCamX_ - box.maxX});
        const double dz = std::max({box.minZ - lastCamZ_, 0.0, lastCamZ_ - box.maxZ});
        if (dx > 900.0 || dz > 900.0) continue;
      }
      auto surf = std::make_shared<GroundSurface>();
      surf->box = box;
      surf->cell = CELL;
      surf->x0 = box.minX - MARGIN;
      surf->z0 = box.minZ - MARGIN;
      const double x1 = box.maxX + MARGIN;
      const double z1 = box.maxZ + MARGIN;
      surf->nx = std::max(1, static_cast<int>(std::ceil((x1 - surf->x0) / CELL)));
      surf->nz = std::max(1, static_cast<int>(std::ceil((z1 - surf->z0) / CELL)));
      // Guard against absurd boxes allocating gigabytes of empty cell vectors in interactive mode.
      if (interactive_ && static_cast<size_t>(surf->nx) * static_cast<size_t>(surf->nz) > 60000u) continue;
      surf->cells.resize(static_cast<size_t>(surf->nx) * static_cast<size_t>(surf->nz));

      auto appendSlot = [&](BuildingSlot& s, bool isOwner) {
        if (!s.loaded || !s.placed || !s.node || !s.node->visible) return;
        s.node->traverse([&](Object3D& obj) {
          if (obj.type != ObjectType::Mesh || !obj.visible) return;
          auto& mesh = static_cast<Mesh&>(obj);
          if (!mesh.geometry) return;
          if (mesh.material && (mesh.material->transparent || mesh.material->alphaTest > 0.0)) return;
          const BufferAttribute* pos = mesh.geometry->positionRaw();
          if (!pos || pos->count() < 3) return;
          const Matrix4& mw = mesh.matrixWorld;
          const double m00 = mw.elements[0], m01 = mw.elements[4], m02 = mw.elements[8], m03 = mw.elements[12];
          const double m10 = mw.elements[1], m11 = mw.elements[5], m12 = mw.elements[9], m13 = mw.elements[13];
          const double m20 = mw.elements[2], m21 = mw.elements[6], m22 = mw.elements[10], m23 = mw.elements[14];
          const AttrPtr idx = mesh.geometry->index;
          const size_t nIdx = idx ? idx->count() : pos->count();
          const size_t nTri = nIdx / 3;
          const double minCamX = lastCamX_ - INTERACTIVE_LOCAL_RADIUS, maxCamX = lastCamX_ + INTERACTIVE_LOCAL_RADIUS;
          const double minCamZ = lastCamZ_ - INTERACTIVE_LOCAL_RADIUS, maxCamZ = lastCamZ_ + INTERACTIVE_LOCAL_RADIUS;
          const size_t pcount = pos->count();
          for (size_t t = 0; t < nTri; t++) {
            const size_t i0 = idx ? static_cast<size_t>(idx->at(t * 3 + 0)) : (t * 3 + 0);
            const size_t i1 = idx ? static_cast<size_t>(idx->at(t * 3 + 1)) : (t * 3 + 1);
            const size_t i2 = idx ? static_cast<size_t>(idx->at(t * 3 + 2)) : (t * 3 + 2);
            if (i0 >= pcount || i1 >= pcount || i2 >= pcount) continue;
            const double l0x = pos->getX(i0), l0y = pos->getY(i0), l0z = pos->getZ(i0);
            const double l1x = pos->getX(i1), l1y = pos->getY(i1), l1z = pos->getZ(i1);
            const double l2x = pos->getX(i2), l2y = pos->getY(i2), l2z = pos->getZ(i2);
            const double ax = m00 * l0x + m01 * l0y + m02 * l0z + m03;
            const double ay = m10 * l0x + m11 * l0y + m12 * l0z + m13;
            const double az = m20 * l0x + m21 * l0y + m22 * l0z + m23;
            const double bx = m00 * l1x + m01 * l1y + m02 * l1z + m03;
            const double by = m10 * l1x + m11 * l1y + m12 * l1z + m13;
            const double bz = m20 * l1x + m21 * l1y + m22 * l1z + m23;
            const double cx = m00 * l2x + m01 * l2y + m02 * l2z + m03;
            const double cy = m10 * l2x + m11 * l2y + m12 * l2z + m13;
            const double cz = m20 * l2x + m21 * l2y + m22 * l2z + m23;
            const double minX = std::min({ax, bx, cx});
            const double maxX = std::max({ax, bx, cx});
            const double minZ = std::min({az, bz, cz});
            const double maxZ = std::max({az, bz, cz});
            if (maxX < surf->x0 || minX > x1 || maxZ < surf->z0 || minZ > z1) continue;
            if (interactive_ && (maxX < minCamX || minX > maxCamX || maxZ < minCamZ || minZ > maxCamZ)) continue;

            const double v1x = bx - ax, v1y = by - ay, v1z = bz - az;
            const double v0x = cx - ax, v0y = cy - ay, v0z = cz - az;
            const double nx = v1y * v0z - v1z * v0y;
            const double ny = v1z * v0x - v1x * v0z;
            const double nz = v1x * v0y - v1y * v0x;
            const double nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nLen < 1e-8) continue;
            const double absNy = std::abs(ny);
            if (absNy < 0.72 * nLen) continue;
            if (0.5 * absNy < 0.004) continue;

            const double tcx = (ax + bx + cx) * (1.0 / 3.0);
            const double tcz = (az + bz + cz) * (1.0 / 3.0);
            const double th = tiles.heightAt(tcx, tcz);
            if (std::isfinite(th)) {
              const double minY = std::min({ay, by, cy});
              const double maxY = std::max({ay, by, cy});
              if (maxY > th + 1.80 || minY < th - 2.50) continue;
            }

            const double den = v0x * v1z - v1x * v0z;
            if (std::abs(den) < 1e-10) continue;
            const double sgn = (ny >= 0.0) ? 1.0 : -1.0;
            const double invN = sgn / nLen;
            const uint32_t tid = static_cast<uint32_t>(surf->tris.size());
            surf->tris.push_back(GroundSurface::Tri{
                ax, ay, az,
                v0x, v0y, v0z,
                v1x, v1y, v1z,
                1.0 / den,
                minX, maxX, minZ, maxZ,
                nx * invN, ny * invN, nz * invN,
                isOwner,
            });

            const int gx0 = std::clamp(static_cast<int>(std::floor((minX - surf->x0) / CELL)), 0, surf->nx - 1);
            const int gx1 = std::clamp(static_cast<int>(std::floor((maxX - surf->x0) / CELL)), 0, surf->nx - 1);
            const int gz0 = std::clamp(static_cast<int>(std::floor((minZ - surf->z0) / CELL)), 0, surf->nz - 1);
            const int gz1 = std::clamp(static_cast<int>(std::floor((maxZ - surf->z0) / CELL)), 0, surf->nz - 1);
            for (int gz = gz0; gz <= gz1; gz++) {
              for (int gx = gx0; gx <= gx1; gx++) {
                surf->cells[static_cast<size_t>(gz) * static_cast<size_t>(surf->nx) + static_cast<size_t>(gx)].push_back(tid);
              }
            }
          }
        });
      };

      ownerSlot.node->updateMatrixWorld(true);
      appendSlot(ownerSlot, true);
      for (size_t sibIdx = 0; sibIdx < nSlots; sibIdx++) {
        if (sibIdx == ownerIdx) continue;
        BuildingSlot& sib = buildings_[sibIdx];
        if (!sib.loaded || !sib.placed || !sib.node || !sib.node->visible) continue;
        const Bounds& sb = bounds[sibIdx];
        if (!sb.ok) continue;
        if (sb.maxX < surf->x0 || sb.minX > x1 || sb.maxZ < surf->z0 || sb.minZ > z1) continue;
        if (interactive_) {
          const double dx = std::max({sb.minX - lastCamX_, 0.0, lastCamX_ - sb.maxX});
          const double dz = std::max({sb.minZ - lastCamZ_, 0.0, lastCamZ_ - sb.maxZ});
          if (dx > INTERACTIVE_LOCAL_RADIUS || dz > INTERACTIVE_LOCAL_RADIUS) continue;
        }
        sib.node->updateMatrixWorld(true);
        appendSlot(sib, false);
      }

      if (!surf->tris.empty()) built.push_back(std::move(surf));
    }
  }
  groundSurfaces_.swap(built);
  groundSurfacesDirty_ = false;
  collisionRev_++;
}

bool LandmarkRenderer::inGroundMask(double x, double z) const {
  if (!layerVisible_ || !lastActive_ || !maskState_) return false;
  return maskState_->containsGround(x, z);
}

bool LandmarkRenderer::sampleGroundRaw(double x, double z, double yRef, double baseTerrainY, bool allowMargin, GroundHit& out) const {
  if (!layerVisible_ || !lastActive_ || groundSurfaces_.empty()) return false;
  const double pad = allowMargin ? 0.55 : 0.0;
  const bool highRef = !std::isfinite(yRef) || (std::isfinite(baseTerrainY) && yRef > baseTerrainY + 2.5);
  const double ceiling = highRef ? (std::isfinite(baseTerrainY) ? baseTerrainY + 1.35 : 1e9) : (yRef + 0.35);
  const double sibCeiling = std::min(ceiling, std::isfinite(baseTerrainY) ? baseTerrainY + 0.65 : ceiling);

  bool hasOwner = false;
  GroundHit bestOwner;
  bool hasSib = false;
  GroundHit bestSib;

  for (const std::shared_ptr<const GroundSurface>& gs : groundSurfaces_) {
    const LandmarkMaskBox& b = gs->box;
    if (x < b.minX - pad || x > b.maxX + pad || z < b.minZ - pad || z > b.maxZ + pad) continue;
    const int gx = static_cast<int>(std::floor((x - gs->x0) / gs->cell));
    const int gz = static_cast<int>(std::floor((z - gs->z0) / gs->cell));
    if (gx < 0 || gx >= gs->nx || gz < 0 || gz >= gs->nz) continue;
    const auto& bucket = gs->cells[static_cast<size_t>(gz) * static_cast<size_t>(gs->nx) + static_cast<size_t>(gx)];
    for (uint32_t tid : bucket) {
      const GroundSurface::Tri& tr = gs->tris[tid];
      if (x < tr.minX - 1e-5 || x > tr.maxX + 1e-5 || z < tr.minZ - 1e-5 || z > tr.maxZ + 1e-5) continue;
      const double v2x = x - tr.ax;
      const double v2z = z - tr.az;
      const double u = (v2x * tr.v1z - tr.v1x * v2z) * tr.invDen;
      const double v = (tr.v0x * v2z - v2x * tr.v0z) * tr.invDen;
      if (u < -1e-4 || v < -1e-4 || (u + v) > 1.0001) continue;
      const double y = tr.ay + u * tr.v0y + v * tr.v1y;
      if (tr.owner) {
        if (y <= ceiling && (!hasOwner || y > bestOwner.y)) {
          hasOwner = true;
          bestOwner = GroundHit{y, tr.nx, tr.ny, tr.nz, -1};
        }
      } else {
        if (y <= sibCeiling && (!hasSib || y > bestSib.y)) {
          hasSib = true;
          bestSib = GroundHit{y, tr.nx, tr.ny, tr.nz, -1};
        }
      }
    }
  }

  if (hasOwner) {
    if (hasSib && bestSib.y >= bestOwner.y + 0.02 && bestSib.y <= bestOwner.y + 0.28 && bestSib.y <= ceiling) {
      out = bestSib;
    } else {
      out = bestOwner;
    }
    return true;
  }
  if (hasSib) {
    out = bestSib;
    return true;
  }
  return false;
}

bool LandmarkRenderer::sampleGround(double x, double z, double yRef, double baseTerrainY, GroundHit& out) const {
  // 1. Multi-level drivable decks/ramps (`drivableDecks` JSON + `FS_DRIVABLE*` GLB nodes) act
  //    with strict vertical floor selection (`y_surf <= yRef + 1.15`, highest eligible surface).
  if (sampleDrivableDeckRaw(x, z, yRef, baseTerrainY, false, out)) return true;
  // 2. Legacy groundMask plaza decks (flat/smooth single-level custom plazas).
  if (!sampleGroundRaw(x, z, yRef, baseTerrainY, false, out)) return false;
  constexpr double E = 0.45;
  GroundHit hx, hz;
  const double probeRef = out.y + 0.35;
  if (sampleGroundRaw(x + E, z, probeRef, baseTerrainY, true, hx) &&
      sampleGroundRaw(x, z + E, probeRef, baseTerrainY, true, hz) &&
      std::abs(hx.y - out.y) <= 0.14 && std::abs(hz.y - out.y) <= 0.14) {
    const double nx = -(hx.y - out.y) / E;
    const double nz = -(hz.y - out.y) / E;
    const double invL = 1.0 / std::sqrt(nx * nx + 1.0 + nz * nz);
    out.nx = nx * invL;
    out.ny = invL;
    out.nz = nz * invL;
  }
  return true;
}

namespace {

bool triIntersectsRect2D(double x0, double z0, double x1, double z1, double x2, double z2,
                         double rx0, double rz0, double rx1, double rz1) {
  const double tminX = std::min({x0, x1, x2}), tmaxX = std::max({x0, x1, x2});
  const double tminZ = std::min({z0, z1, z2}), tmaxZ = std::max({z0, z1, z2});
  if (tmaxX < rx0 || tminX > rx1 || tmaxZ < rz0 || tminZ > rz1) return false;
  const double px[3] = {x0, x1, x2};
  const double pz[3] = {z0, z1, z2};
  const double qx[4] = {rx0, rx1, rx1, rx0};
  const double qz[4] = {rz0, rz0, rz1, rz1};
  for (int i = 0; i < 3; i++) {
    const int j = (i + 1) % 3;
    const double ex = px[j] - px[i], ez = pz[j] - pz[i];
    const double nx = ez, nz = -ex;
    if (std::abs(nx) < 1e-12 && std::abs(nz) < 1e-12) continue;
    double tmin = px[i] * nx + pz[i] * nz;
    double tmax = tmin;
    for (int k = 0; k < 3; k++) {
      const double p = px[k] * nx + pz[k] * nz;
      tmin = std::min(tmin, p);
      tmax = std::max(tmax, p);
    }
    double rmin = 1e300, rmax = -1e300;
    for (int k = 0; k < 4; k++) {
      const double p = qx[k] * nx + qz[k] * nz;
      rmin = std::min(rmin, p);
      rmax = std::max(rmax, p);
    }
    if (tmax < rmin || rmax < tmin) return false;
  }
  return true;
}

std::shared_ptr<const LandmarkCover> computeCoverForBox(const std::vector<std::array<double, 7>>& tris, double floorY,
                                                        const LandmarkMaskBox& box) {
  if (box.maxX - box.minX <= 60.0 && box.maxZ - box.minZ <= 60.0) return nullptr;
  auto cover = std::make_shared<LandmarkCover>();
  LandmarkCover& c = *cover;
  c.cell = 5.0;
  c.x0 = box.minX;
  c.z0 = box.minZ;
  c.nx = std::max(1, static_cast<int>(std::ceil((box.maxX - box.minX) / c.cell)));
  c.nz = std::max(1, static_cast<int>(std::ceil((box.maxZ - box.minZ) / c.cell)));
  std::vector<uint8_t> raw(static_cast<size_t>(c.nx) * static_cast<size_t>(c.nz), 0);
  for (const auto& t : tris) {
    if (t[6] < floorY + 2.0) continue;
    const double x0 = t[0], z0 = t[1], x1 = t[2], z1 = t[3], x2 = t[4], z2 = t[5];
    if (std::max({x0, x1, x2}) < box.minX || std::min({x0, x1, x2}) > box.maxX ||
        std::max({z0, z1, z2}) < box.minZ || std::min({z0, z1, z2}) > box.maxZ)
      continue;
    const int cx0 = std::clamp(static_cast<int>(std::floor((std::min({x0, x1, x2}) - c.x0) / c.cell)), 0, c.nx - 1);
    const int cx1 = std::clamp(static_cast<int>(std::floor((std::max({x0, x1, x2}) - c.x0) / c.cell)), 0, c.nx - 1);
    const int cz0 = std::clamp(static_cast<int>(std::floor((std::min({z0, z1, z2}) - c.z0) / c.cell)), 0, c.nz - 1);
    const int cz1 = std::clamp(static_cast<int>(std::floor((std::max({z0, z1, z2}) - c.z0) / c.cell)), 0, c.nz - 1);
    for (int cz = cz0; cz <= cz1; cz++) {
      const double rz0 = c.z0 + cz * c.cell, rz1 = rz0 + c.cell;
      for (int cx = cx0; cx <= cx1; cx++) {
        const double rx0 = c.x0 + cx * c.cell, rx1 = rx0 + c.cell;
        if (triIntersectsRect2D(x0, z0, x1, z1, x2, z2, rx0, rz0, rx1, rz1)) {
          raw[static_cast<size_t>(cz) * static_cast<size_t>(c.nx) + static_cast<size_t>(cx)] = 1;
        }
      }
    }
  }
  if (std::find(raw.begin(), raw.end(), uint8_t{1}) == raw.end()) return nullptr;
  constexpr int GROW = 3;
  c.on.assign(raw.size(), 0);
  for (int z = c.nz - 1; z >= 0; z--) {
    for (int x = c.nx - 1; x >= 0; x--) {
      if (!raw[static_cast<size_t>(z) * static_cast<size_t>(c.nx) + static_cast<size_t>(x)]) continue;
      for (int dz = -GROW; dz <= GROW; dz++) {
        for (int dx = -GROW; dx <= GROW; dx++) {
          const int ex = x + dx, ez = z + dz;
          if (ex < 0 || ez < 0 || ex >= c.nx || ez >= c.nz || dx * dx + dz * dz > GROW * GROW + 1) continue;
          c.on[static_cast<size_t>(ez) * static_cast<size_t>(c.nx) + static_cast<size_t>(ex)] = 1;
        }
      }
    }
  }
  return cover;
}

/** Collect tall world-space triangles (above floorY + 3 m) once for all mask boxes of a placed landmark. */
void collectCoverTris(Object3D& node, double& floorYOut, std::vector<std::array<double, 7>>& trisOut) {
  trisOut.clear();
  node.updateMatrixWorld(true);
  double floorY = 1e18;
  node.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& m = static_cast<const Mesh&>(o);
    if (!m.geometry) return;
    const AttrPtr p = m.geometry->getAttribute("position");
    if (!p) return;
    const Matrix4& mw = m.matrixWorld;
    Vector3 v;
    const size_t n = p->count();
    for (size_t i = 0; i < n; i++) {
      v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(mw);
      floorY = std::min(floorY, v.y);
    }
  });
  floorYOut = std::isfinite(floorY) ? floorY : 0.0;
  const double minY = floorYOut + 2.0;
  node.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& m = static_cast<const Mesh&>(o);
    if (!m.geometry) return;
    const AttrPtr p = m.geometry->getAttribute("position");
    if (!p) return;
    const AttrPtr idx = m.geometry->index;
    const size_t n = idx ? idx->count() : p->count();
    const Matrix4& mw = m.matrixWorld;
    Vector3 a, b, d;
    for (size_t k = 0; k + 2 < n; k += 3) {
      const size_t vi0 = idx ? static_cast<size_t>(idx->at(k)) : k;
      const size_t vi1 = idx ? static_cast<size_t>(idx->at(k + 1)) : k + 1;
      const size_t vi2 = idx ? static_cast<size_t>(idx->at(k + 2)) : k + 2;
      a.set(p->getX(vi0), p->getY(vi0), p->getZ(vi0)).applyMatrix4(mw);
      b.set(p->getX(vi1), p->getY(vi1), p->getZ(vi1)).applyMatrix4(mw);
      d.set(p->getX(vi2), p->getY(vi2), p->getZ(vi2)).applyMatrix4(mw);
      const double maxY = std::max({a.y, b.y, d.y});
      if (maxY < minY) continue;
      trisOut.push_back({a.x, a.z, b.x, b.z, d.x, d.z, maxY});
    }
  });
}

}  // namespace

void LandmarkRenderer::advanceCoverBatch(double budgetMs, bool& refined) {
  refined = false;
  if (!coverBatchActive_) return;
  if (coverBatch_.of.expired() || coverBatch_.slotIndex >= buildings_.size()) {
    coverBatchActive_ = false;
    coverBatch_.meshNodes.clear();
    coverBatch_.tris.clear();
    return;
  }
  BuildingSlot& slot = buildings_[coverBatch_.slotIndex];
  if (!slot.loaded || !slot.node || slot.node != coverBatch_.of.lock()) {
    slot.coversPending = false;
    coverBatchActive_ = false;
    coverBatch_.meshNodes.clear();
    coverBatch_.tris.clear();
    return;
  }
  const double t0 = plat::nowMs();
  if (!coverBatch_.floorReady) {
    if (coverBatch_.meshNodes.empty()) {
      slot.node->updateMatrixWorld(true);
      slot.node->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        const auto& m = static_cast<const Mesh&>(o);
        if (!m.geometry || !m.geometry->getAttribute("position")) return;
        coverBatch_.meshNodes.push_back(o.shared_from_this());
      });
    }
    while (coverBatch_.meshIdx < coverBatch_.meshNodes.size()) {
      const auto& m = static_cast<const Mesh&>(*coverBatch_.meshNodes[coverBatch_.meshIdx]);
      const AttrPtr p = m.geometry->getAttribute("position");
      const AttrPtr idx = m.geometry->index;
      const size_t n = idx ? idx->count() : p->count();
      const size_t nTri = n / 3;
      const Matrix4& mw = m.matrixWorld;
      const size_t pcount = p->count();
      while (coverBatch_.triIdx < nTri) {
        const size_t k = coverBatch_.triIdx;
        const size_t vi0 = idx ? static_cast<size_t>(idx->at(k * 3)) : k * 3;
        const size_t vi1 = idx ? static_cast<size_t>(idx->at(k * 3 + 1)) : k * 3 + 1;
        const size_t vi2 = idx ? static_cast<size_t>(idx->at(k * 3 + 2)) : k * 3 + 2;
        coverBatch_.triIdx++;
        if (vi0 >= pcount || vi1 >= pcount || vi2 >= pcount) continue;
        Vector3 a, b, d;
        a.set(p->getX(vi0), p->getY(vi0), p->getZ(vi0)).applyMatrix4(mw);
        b.set(p->getX(vi1), p->getY(vi1), p->getZ(vi1)).applyMatrix4(mw);
        d.set(p->getX(vi2), p->getY(vi2), p->getZ(vi2)).applyMatrix4(mw);
        coverBatch_.minY = std::min({coverBatch_.minY, a.y, b.y, d.y});
        const double maxY = std::max({a.y, b.y, d.y});
        // Store all triangles during collection; floor filter applies in computeCoverForBox.
        coverBatch_.tris.push_back({a.x, a.z, b.x, b.z, d.x, d.z, maxY});
        if ((coverBatch_.triIdx & 0x3FFu) == 0u && plat::nowMs() - t0 >= budgetMs) break;
      }
      if (coverBatch_.triIdx < nTri) break;
      coverBatch_.meshIdx++;
      coverBatch_.triIdx = 0;
      if (plat::nowMs() - t0 >= budgetMs) break;
    }
    if (coverBatch_.meshIdx >= coverBatch_.meshNodes.size()) {
      coverBatch_.floorY = std::isfinite(coverBatch_.minY) ? coverBatch_.minY : 0.0;
      coverBatch_.floorReady = true;
    }
  }
  if (!coverBatch_.floorReady) {
    refined = true;
    return;
  }
  while (coverBatch_.next < coverBatch_.boxes.size()) {
    const size_t k = coverBatch_.next;
    auto cov = computeCoverForBox(coverBatch_.tris, coverBatch_.floorY, coverBatch_.boxes[k]);
    if (k < slot.covers.size()) slot.covers[k] = cov;
    if (k < coverBatch_.covers.size()) coverBatch_.covers[k] = std::move(cov);
    coverBatch_.next++;
    refined = true;
    if (plat::nowMs() - t0 >= budgetMs) break;
  }
  if (coverBatch_.next >= coverBatch_.boxes.size()) {
    slot.covers = coverBatch_.covers;
    slot.coversOf = slot.node;
    slot.coversPending = false;
    coverBatch_.ready = true;
    coverBatchActive_ = false;
    coverBatch_.meshNodes.clear();
    coverBatch_.tris.clear();
    masksDirty_ = true;
  }
}



void LandmarkRenderer::syncMasks(TileManager& tiles, bool active) {
  if (interactive_) ++lruClock_;
  bool treeDeferred = false;
  std::vector<LandmarkMaskBox> activeBoxes;
  std::vector<LandmarkMaskBox> activeGroundBoxes;
  std::vector<LandmarkMaskBox> activeTreeBoxes;
  std::vector<LandmarkMaskBox> activeStopBoxes;
  std::vector<LandmarkMaskBox> activeStructBoxes;
  std::vector<LandmarkMaskBox> activeReplacementBoxes;
  std::vector<LandmarkSignMask> activeSignBoxes;
  if (active) {
    for (BuildingSlot& slot : buildings_) {
      if (slot.loaded && slot.placed && slot.node && slot.node->visible) {
        // (the houses under a mask go only where the model stands: measured once for the model as it is placed)
        std::vector<LandmarkMaskBox> own;
        if (!slot.def.masks.empty()) {
          for (const LandmarkMaskBox& mb : slot.def.masks)
            if (mb.valid()) own.push_back(mb);
        } else if (slot.def.mask.valid()) {
          own.push_back(slot.def.mask);
        }
        if (slot.coversPending) {
          // Incremental cover batch still running; preserve covers refined so far (null = full box).
          if (slot.covers.size() != own.size()) slot.covers.assign(own.size(), nullptr);
        } else if (slot.coversOf.lock() != slot.node || slot.covers.size() != own.size()) {
          size_t largeCount = 0;
          for (const LandmarkMaskBox& mb : own)
            if (mb.valid() && (mb.maxX - mb.minX > 60.0 || mb.maxZ - mb.minZ > 60.0)) largeCount++;
          if (interactive_ && largeCount >= 1) {
            // Giant single/multi-box landmarks: rasterize covers incrementally across frames
            // instead of blocking one frame on the main thread.
            if (!coverBatchActive_) {
              coverBatchActive_ = true;
              coverBatch_ = CoverBatch{};
              coverBatch_.slotIndex = &slot - buildings_.data();
              coverBatch_.of = slot.node;
              coverBatch_.boxes = own;
              coverBatch_.covers.assign(own.size(), nullptr);
              coverBatch_.next = 0;
              slot.coversPending = true;
              slot.covers.assign(own.size(), nullptr);
              slot.coversOf = {};
            } else if (!slot.coversPending) {
              // Another landmark's cover batch is active: keep simple full boxes for now and
              // retry this landmark's incremental batch when the current one finishes.
              slot.covers.assign(own.size(), nullptr);
              slot.coversOf = {};
            }
          } else if (largeCount > 0) {
            // Compute world-space tall triangles once for all masks of this landmark instead of
            // re-traversing every triangle per mask box (prevents O(masks * triangles) spikes).
            double floorY = 0.0;
            std::vector<std::array<double, 7>> tris;
            collectCoverTris(*slot.node, floorY, tris);
            slot.covers.clear();
            slot.covers.reserve(own.size());
            for (const LandmarkMaskBox& mb : own) {
              if (mb.maxX - mb.minX <= 60.0 && mb.maxZ - mb.minZ <= 60.0) slot.covers.push_back(nullptr);
              else slot.covers.push_back(computeCoverForBox(tris, floorY, mb));
            }
            slot.coversOf = slot.node;
          } else {
            slot.covers.assign(own.size(), nullptr);
            slot.coversOf = slot.node;
          }
        }
        const bool replacesCollision = slot.def.hasOwnCollision() || !slot.glbColliderBoxes.empty() ||
                                       !slot.glbAutoColliderWalls.empty() || !slot.glbAutoColliderPosts.empty();
        for (size_t i = 0; i < own.size(); i++) {
          own[i].cover = slot.covers[i];
          activeBoxes.push_back(own[i]);
          if (replacesCollision) {
            LandmarkMaskBox rb = own[i];
            rb.cover.reset();
            activeReplacementBoxes.push_back(std::move(rb));
          }
        }
        if (!slot.def.groundMasks.empty()) {
          for (const LandmarkMaskBox& gb : slot.def.groundMasks)
            if (gb.valid()) activeGroundBoxes.push_back(gb);
        } else if (slot.def.groundMask.valid()) {
          activeGroundBoxes.push_back(slot.def.groundMask);
        }
        for (const LandmarkMaskBox& tb : slot.def.clearTrees) {
          if (tb.valid()) activeTreeBoxes.push_back(tb);
        }
        for (const LandmarkMaskBox& sb : slot.def.clearStops) {
          if (sb.valid()) activeStopBoxes.push_back(sb);
        }
        for (const LandmarkMaskBox& sb : slot.def.stopMasks) {
          if (sb.valid()) activeStopBoxes.push_back(sb);
        }
        for (const LandmarkMaskBox& sb : slot.def.clearStruct) {
          if (sb.valid()) activeStructBoxes.push_back(sb);
        }
        for (const LandmarkSignMask& sm : slot.def.signMasks) {
          if (sm.box.valid()) activeSignBoxes.push_back(sm);
        }
        if (slot.def.signMasks.empty() && slot.def.signMask && slot.def.signMask->box.valid()) {
          activeSignBoxes.push_back(*slot.def.signMask);
        }
      }
    }
  }

  if (activeBoxes.empty() && activeGroundBoxes.empty() && activeTreeBoxes.empty() && activeStopBoxes.empty() &&
      activeStructBoxes.empty() && activeSignBoxes.empty()) {
    if (!maskedTiles_.empty() || !treeMaskedTiles_.empty() ||
        !maskState_->boxes.empty() || !maskState_->groundBoxes.empty() || !maskState_->treeBoxes.empty() ||
        !maskState_->stopBoxes.empty() || !maskState_->structBoxes.empty() ||
        !maskState_->replacementBoxes.empty() || !maskState_->signBoxes.empty()) {
      unmaskAll(tiles);
    } else {
      if (auto* hook = tiles.maskAlso.target<MaskHook>(); hook && hook->state.lock() == maskState_) {
        auto prev = std::move(hook->prev);
        tiles.maskAlso = std::move(prev);
      }
      groundSurfaces_.clear();
      groundSurfacesBuilt_ = false;
      groundSurfacesDirty_ = false;
      rebuildDrivableDeckSurfaces(active);
      masksDirty_ = false;
    }
    return;
  }

  const bool boxesChanged = (activeBoxes != maskState_->boxes);
  const bool groundChanged = (activeGroundBoxes != maskState_->groundBoxes);
  const bool treesChanged = (activeTreeBoxes != maskState_->treeBoxes);
  const bool stopsChanged = (activeStopBoxes != maskState_->stopBoxes);
  const bool structChanged = (activeStructBoxes != maskState_->structBoxes);
  const bool repChanged = (activeReplacementBoxes != maskState_->replacementBoxes);
  const std::vector<LandmarkSignMask> oldSignBoxes = maskState_->signBoxes;
  const bool signsChanged = (activeSignBoxes != maskState_->signBoxes);
  auto hashBoxes = [](const std::vector<LandmarkMaskBox>& boxes) -> uint64_t {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
    for (const LandmarkMaskBox& b : boxes) {
      uint64_t a, c, d, e;
      std::memcpy(&a, &b.minX, sizeof a);
      std::memcpy(&c, &b.maxX, sizeof c);
      std::memcpy(&d, &b.minZ, sizeof d);
      std::memcpy(&e, &b.maxZ, sizeof e);
      mix(a); mix(c); mix(d); mix(e);
      mix(b.hasY ? 1u : 0u);
      mix(reinterpret_cast<uintptr_t>(b.cover.get()));
    }
    return h;
  };
  // Move new mask lists in BEFORE hashing and rebuilding the spatial lookup grid,
  // so `maskState_->gridCells` and `maskRev_` are never one generation behind.
  maskState_->boxes = std::move(activeBoxes);
  maskState_->groundBoxes = std::move(activeGroundBoxes);
  maskState_->treeBoxes = std::move(activeTreeBoxes);
  maskState_->stopBoxes = std::move(activeStopBoxes);
  maskState_->structBoxes = std::move(activeStructBoxes);
  maskState_->replacementBoxes = std::move(activeReplacementBoxes);
  maskState_->signBoxes = std::move(activeSignBoxes);
  if (boxesChanged) {
    maskState_->boxesHash = hashBoxes(maskState_->boxes);
    maskState_->rebuildGrid();
    maskRev_++;
  }
  if (groundChanged) {
    maskState_->groundHash = hashBoxes(maskState_->groundBoxes);
    groundMaskRev_++;
    maskRev_++;
  }
  if (structChanged) {
    maskState_->structHash = hashBoxes(maskState_->structBoxes);
    structMaskRev_++;
    maskRev_++;
  }
  if (treesChanged) {
    treeMaskRev_++;
  }
  if (repChanged) collisionRev_++;

  // Ensure our non-destructive MaskHook is chained onto TileManager::maskAlso
  // (preserving RailPicture's "struct" mask if active).
  auto* existingHook = tiles.maskAlso.target<MaskHook>();
  const bool hookValid = existingHook && existingHook->state.lock() == maskState_;
  if (!hookValid) {
    auto prev = std::move(tiles.maskAlso);
    tiles.maskAlso = MaskHook{std::move(prev), maskState_};
  }

  // Drop stale entries for unloaded tiles.
  for (auto it = maskedTiles_.begin(); it != maskedTiles_.end();) {
    const auto found = tiles.tiles.find(it->first);
    if (found == tiles.tiles.end() || !found->second) it = maskedTiles_.erase(it);
    else ++it;
  }
  for (auto it = treeMaskedTiles_.begin(); it != treeMaskedTiles_.end();) {
    const auto found = tiles.tiles.find(it->first);
    if (found == tiles.tiles.end() || !found->second) it = treeMaskedTiles_.erase(it);
    else ++it;
  }

  // Find every currently loaded tile overlapping any active landmark building or ground mask AABB.
  std::unordered_set<std::string> wantTiles;
  std::unordered_set<std::string> wantGroundTiles;
  std::unordered_set<std::string> wantStructTiles;
  std::unordered_set<std::string> wantTreeTiles;
  for (const auto& [key, tilePtr] : tiles.tiles) {
    if (!tilePtr) continue;
    const TileHeader& h = tilePtr->header;
    const double half = h.size * 0.5;
    const double tx0 = h.cx - half, tz0 = h.cz - half;
    const double tx1 = h.cx + half, tz1 = h.cz + half;
    for (const LandmarkMaskBox& b : maskState_->boxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->groundBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        wantGroundTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->structBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        wantStructTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->treeBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTreeTiles.insert(key);
        break;
      }
    }
  }

  // 1. Unmask tiles that are no longer overlapped by any active landmark.
  std::vector<std::string> toUnmask;
  for (const auto& [key, ptr] : maskedTiles_) {
    if (!wantTiles.count(key)) toUnmask.push_back(key);
  }
  for (const std::string& key : toUnmask) {
    if (const auto it = tiles.tiles.find(key); it != tiles.tiles.end() && it->second) {
      tiles.remask(key, "bldg");
      tiles.remask(key, "ground");
      tiles.remask(key, "mark");
      tiles.remask(key, "struct");
      LoadedTile& tile = *it->second;
      if (auto* dm = tile.detailGone.target<DetailMaskHook>(); dm && dm->state.lock() == maskState_) {
        auto prev = std::move(dm->prev);
        tiles.maskFaces(key, "fdet", prev);
      }
    }
    maskedTiles_.erase(key);
    maskedTileRev_.erase(key);
    maskedGroundRev_.erase(key);
    maskedStructRev_.erase(key);
  }

  // 2. Mask newly loaded, reloaded, or dirty tiles overlapped by active landmarks.
  // In interactive driving, cap per-frame tile remasks to 1 tile so a burst of tile loads
  // or landmark placements never synchronously remeshes multiple tiles in one frame.
  size_t remasksDone = 0;
  bool remaskDeferred = false;
  // Interactive driving: allow at most 1 tile remesh per frame and stop at the frame deadline.
  for (const std::string& key : wantTiles) {
    const auto it = tiles.tiles.find(key);
    if (it == tiles.tiles.end() || !it->second) continue;
    LoadedTile& tile = *it->second;
    const auto prevEntry = maskedTiles_.find(key);
    const bool tileNewOrReloaded = (prevEntry == maskedTiles_.end() || prevEntry->second != &tile);
    const auto* dm = tile.detailGone.target<DetailMaskHook>();
    const bool detailHookMissing = !(dm && dm->state.lock() == maskState_);
    const auto revIt = maskedTileRev_.find(key);
    const auto gRevIt = maskedGroundRev_.find(key);
    const auto sRevIt = maskedStructRev_.find(key);
    const bool groundStale = tileNewOrReloaded || gRevIt == maskedGroundRev_.end() || gRevIt->second != groundMaskRev_;
    const bool structStale = tileNewOrReloaded || sRevIt == maskedStructRev_.end() || sRevIt->second != structMaskRev_;
    const bool revStale = tileNewOrReloaded || detailHookMissing ||
                          revIt == maskedTileRev_.end() || revIt->second != maskRev_ ||
                          groundStale || structStale;
    if (!revStale) continue;
    if (interactive_ && (remasksDone >= 1 || (frameDeadlineMs_ < 1e299 && plat::nowMs() > frameDeadlineMs_))) {
      remaskDeferred = true;
      masksDirty_ = true;
      break;
    }
    tiles.remask(key, "bldg");
    if (wantGroundTiles.count(key) || groundStale) {
      tiles.remask(key, "ground");
      tiles.remask(key, "mark");
    }
    if (wantStructTiles.count(key) || structStale) {
      tiles.remask(key, "struct");
    }
    // Always re-evaluate `fdet` (procedural facade detail) whenever this tile's mask revision is stale,
    // including on deferred interactive frames where single-frame `boxesChanged` has already reset to false.
    if (detailHookMissing) {
      auto prevDetail = tile.detailGone;
      tiles.maskFaces(key, "fdet", DetailMaskHook{std::move(prevDetail), maskState_});
    } else if (tile.detail) {
      auto copyFn = tile.detailGone;
      tiles.maskFaces(key, "fdet", copyFn);
    }
    maskedTiles_[key] = &tile;
    maskedTileRev_[key] = maskRev_;
    maskedGroundRev_[key] = groundMaskRev_;
    maskedStructRev_[key] = structMaskRev_;
    remasksDone++;
  }

  // 3. Synchronize PropRenderer tree suppression inside active custom plazas/turning islands.
  if (props_) {
    const std::weak_ptr<MaskState> wState = maskState_;
    if (maskState_->treeBoxes.empty()) {
      props_->treeSkip = {};
    } else {
      props_->treeSkip = [wState](double x, double z) {
        if (const std::shared_ptr<MaskState> s = wState.lock()) return s->containsTree(x, z);
        return false;
      };
    }
    std::vector<std::string> treeUnmask;
    for (const auto& [key, ptr] : treeMaskedTiles_) {
      if (!wantTreeTiles.count(key)) treeUnmask.push_back(key);
    }
    for (const std::string& key : treeUnmask) {
      if (const auto it = tiles.tiles.find(key); it != tiles.tiles.end() && it->second) {
        props_->remove(*it->second);
        props_->add(*it->second);
      }
      treeMaskedTiles_.erase(key);
      maskedTreeRev_.erase(key);
    }
    size_t treeRebuilds = 0;
    for (const std::string& key : wantTreeTiles) {
      const auto it = tiles.tiles.find(key);
      if (it == tiles.tiles.end() || !it->second) continue;
      LoadedTile& tile = *it->second;
      const auto prev = treeMaskedTiles_.find(key);
      const bool tileNew = (prev == treeMaskedTiles_.end() || prev->second != &tile);
      const auto tRevIt = maskedTreeRev_.find(key);
      const bool treeStale = tileNew || tRevIt == maskedTreeRev_.end() || tRevIt->second != treeMaskRev_;
      if (treeStale) {
        if (interactive_ && treeRebuilds >= 1) {
          treeDeferred = true;
          break;
        }
        props_->remove(tile);
        props_->add(tile);
        treeMaskedTiles_[key] = &tile;
        maskedTreeRev_[key] = treeMaskRev_;
        treeRebuilds++;
      }
    }
    if (treeDeferred) masksDirty_ = true;
  }

  // 4. Synchronize TransitScene stop-furniture suppression & ground re-snapping inside active custom landmarks.
  const bool needTransitAttach = transit_ && !maskState_->stopBoxes.empty() && !static_cast<bool>(transit_->skipStopFurniture);
  if (transit_ && (stopsChanged || groundChanged || needTransitAttach)) {
    const std::weak_ptr<MaskState> wState = maskState_;
    if (maskState_->stopBoxes.empty()) {
      const bool hadSkip = static_cast<bool>(transit_->skipStopFurniture);
      transit_->skipStopFurniture = {};
      if (hadSkip || groundChanged) transit_->rebuildStops();
    } else {
      transit_->skipStopFurniture = [wState](double x, double z) {
        if (const std::shared_ptr<MaskState> s = wState.lock()) return s->containsStop(x, z);
        return false;
      };
      transit_->rebuildStops();
    }
  }

  // 5. Synchronize SignRenderer posts against active landmark sign masks (selective code stripping or full suppression).
  if (signs_ && (signsChanged || signRebuildNeeded_)) {
    for (auto& [key, tilePtr] : tiles.tiles) {
      if (!tilePtr || tilePtr->header.signs.empty()) continue;
      const TileHeader& h = tilePtr->header;
      const double half = h.size * 0.5;
      const double tx0 = h.cx - half, tz0 = h.cz - half;
      const double tx1 = h.cx + half, tz1 = h.cz + half;
      bool hit = false;
      for (const LandmarkSignMask& m : oldSignBoxes) {
        if (m.box.overlaps(tx0, tz0, tx1, tz1)) {
          hit = true;
          break;
        }
      }
      if (!hit) {
        for (const LandmarkSignMask& m : maskState_->signBoxes) {
          if (m.box.overlaps(tx0, tz0, tx1, tz1)) {
            hit = true;
            break;
          }
        }
      }
      if (hit && std::find(pendingSignTiles_.begin(), pendingSignTiles_.end(), key) == pendingSignTiles_.end()) {
        pendingSignTiles_.push_back(key);
      }
    }
    signRebuildNeeded_ = false;
  }
  // Interactive driving: rebuild at most 1 sign tile per frame within the frame budget;
  // keep pending tiles queued so a landmark placement burst never rebuilds many tiles at once.
  if (signs_ && !pendingSignTiles_.empty()) {
    size_t signDone = 0;
    while (!pendingSignTiles_.empty()) {
      if (interactive_ && (signDone >= 1 || (frameDeadlineMs_ < 1e299 && plat::nowMs() > frameDeadlineMs_))) break;
      const std::string key = pendingSignTiles_.back();
      pendingSignTiles_.pop_back();
      if (const auto it = tiles.tiles.find(key); it != tiles.tiles.end() && it->second) {
        signs_->rebuildTile(*it->second);
      }
      signDone++;
    }
    if (!pendingSignTiles_.empty()) masksDirty_ = true;
  }

  if (interactive_ && groundSurfacesBuilt_ && !maskState_->groundBoxes.empty() &&
      std::hypot(lastCamX_ - groundBuiltX_, lastCamZ_ - groundBuiltZ_) > 140.0) {
    groundSurfacesDirty_ = true;
  }
  bool deferredGround = false;
  if (maskState_->groundBoxes.empty()) {
    if (!groundSurfaces_.empty()) {
      groundSurfaces_.clear();
      collisionRev_++;
    }
    groundSurfacesDirty_ = false;
    groundSurfacesBuilt_ = false;
  } else if (groundChanged || groundSurfacesDirty_ || !groundSurfacesBuilt_) {
    if (interactive_ && groundSurfacesBuilt_ && plat::nowMs() > frameDeadlineMs_) {
      groundSurfacesDirty_ = true;
      deferredGround = true;
    } else {
      rebuildGroundSurfaces(tiles, active);
      groundSurfacesBuilt_ = true;
      groundBuiltX_ = lastCamX_;
      groundBuiltZ_ = lastCamZ_;
    }
  }
  rebuildDrivableDeckSurfaces(active);

  masksDirty_ = deferredGround || remaskDeferred || treeDeferred;
}

void LandmarkRenderer::update(double camX, double camZ, TileManager& tiles, bool active, double radiusScale,
                              double vx, double vz, std::optional<bool> budgeted) {
  const bool effBudgeted = budgeted.value_or(interactive_);
  const double frameStartMs = plat::nowMs();
  double spentMs = 0.0;
  size_t parsesThisFrame = 0;
  if (!active) {
    group->visible = false;
    rebuildDrivableDeckSurfaces(false);
    if (coverBatchActive_) {
      coverBatchActive_ = false;
      if (coverBatch_.slotIndex < buildings_.size()) buildings_[coverBatch_.slotIndex].coversPending = false;
    }
    for (PendingBody& pb : pendingBodies_) {
      for (size_t wi : pb.waiters) {
        if (wi < buildings_.size()) buildings_[wi].pendingParse = false;
      }
    }
    for (AsyncParseJob& job : asyncParses_) {
      for (size_t wi : job.waiters) {
        if (wi < buildings_.size()) buildings_[wi].pendingParse = false;
      }
    }
    for (PendingInstall& pi : pendingInstalls_) {
      if (pi.index < buildings_.size()) buildings_[pi.index].pendingParse = false;
    }
    cancelAllAsyncParses();
    pendingBodies_.clear();
    pendingInstalls_.clear();
    if (lastActive_ || !maskedTiles_.empty() || !maskState_->boxes.empty() || !maskState_->signBoxes.empty()) {
      unmaskAll(tiles);
      for (BuildingSlot& slot : buildings_) {
        if (slot.loaded) disposeBuilding(slot);
      }
      clearTreeBatches();
      for (DecalSlot& slot : decals_) {
        if (slot.mesh) disposeDecal(slot);
      }
    }
    lastActive_ = false;
    parsesThisFrame_ = 0;
    return;
  }

  lastActive_ = true;
  lastCamX_ = camX;
  lastCamZ_ = camZ;
  group->visible = layerVisible_;

  // Fetch game_assets/landmarks.json once on first activation unless overridden (with bounded retry backoff).
  if (!manifestAsked_ && !manifestOverride_ && !manifestLoaded_) {
    if (manifestNextRetryMs_ <= 0.0 || plat::nowMs() >= manifestNextRetryMs_) {
      manifestAsked_ = true;
      fetchManifestAsync(manifestGen_).detach();
    }
  }

  if (!manifestLoaded_) {
    if (!maskedTiles_.empty() || !maskState_->boxes.empty() || !maskState_->signBoxes.empty()) unmaskAll(tiles);
    return;
  }

  const double rScale = std::clamp(radiusScale, 0.25, 2.0);
  const double la = lookAheadMeters(vx, vz);
  const uint64_t nowTick = ++lruClock_;
  const double retryNowMs = plat::nowMs();
  struct Candidate {
    double score;
    double dist;
    size_t index;
    bool isTree;
  };
  std::vector<Candidate> toLoad;
  toLoad.reserve(32);

  for (size_t i = 0; i < buildings_.size(); i++) {
    BuildingSlot& slot = buildings_[i];
    const double dx = slot.def.x - camX;
    const double dz = slot.def.z - camZ;
    const double d2 = dx * dx + dz * dz;
    // Guarantee compact streetscape/roundabout GLBs (e.g. radius=130 m) start streaming well before arrival.
    const double baseRadius = slot.isTree ? slot.def.radius : std::max(slot.def.radius, 220.0);
    const double effR = baseRadius * rScale;
    // Quick reject for far-out slots before calling corridorDistance/hypot.
    const double maxReach = std::max(effR * 1.5, effR + la) + 1.0;
    const bool nearEnough = d2 <= maxReach * maxReach;

    if (slot.loaded) {
      const bool aheadCorridor = inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, baseRadius, rScale, vx, vz);
      const bool tooFar = !nearEnough || (d2 > effR * effR * 2.25 && !aheadCorridor);
      if (tooFar) {
        // Hysteresis: keep recently used buildings within a compact behind-radius so turning
        // around does not immediately unload and re-download them; LRU budget eviction frees
        // them when active-slot/memory pressure actually requires it.
        const uint64_t age = lruClock_ >= slot.lastUsedTick ? lruClock_ - slot.lastUsedTick : 0;
        const double keepR = effR * 2.0;
        const bool recentlyPassed = slot.placed && age <= 240 && d2 <= keepR * keepR;
        if (!recentlyPassed) {
          disposeBuilding(slot);
          continue;
        }
      }
      const bool within = d2 <= effR * effR || aheadCorridor;
      if (within) slot.lastUsedTick = nowTick;
      if (!slot.placed) tryPlaceBuilding(slot, tiles);
    } else if (!slot.loading && !slot.failed && !slot.pendingParse) {
      if (slot.nextRetryMs > 0.0 && retryNowMs < slot.nextRetryMs) continue;
      if (nearEnough) {
        const double d = std::sqrt(d2);
        if (d <= effR || inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, baseRadius, rScale, vx, vz)) {
          double prio = prefetchPriority(camX, camZ, slot.def.x, slot.def.z, baseRadius, rScale, vx, vz, slot.isTree);
          if (!slot.isTree && (slot.def.id.find("roundabout") != std::string::npos ||
                               slot.def.id.find("streetscape") != std::string::npos)) {
            prio -= 80.0;
          }
          toLoad.push_back({prio, d, i, slot.isTree});
        }
      }
    }
  }

  // Drain any queued raw GLB bodies / shared template clones under the strict per-frame budget.
  drainPendingStreaming(camX, camZ, tiles, rScale, vx, vz, effBudgeted, frameStartMs, spentMs, parsesThisFrame);

  // Stream nearest/upcoming buildings ahead of trees within concurrent fetch cap and LRU budget
  // (skip distant candidates that would immediately be evicted by evictExcess to prevent thrash).
  auto queueLimitReached = [&]() {
    size_t nonTreeInstalls = 0;
    for (const PendingInstall& pi : pendingInstalls_)
      if (!pi.isTree) nonTreeInstalls++;
    return inflightFetches_ >= MAX_CONCURRENT_FETCHES ||
           (pendingBodies_.size() + asyncParses_.size()) >= MAX_PENDING_BODIES ||
           nonTreeInstalls >= MAX_PENDING_INSTALLS;
  };
  if (!toLoad.empty() && !queueLimitReached()) {
    std::sort(toLoad.begin(), toLoad.end(), [](const Candidate& a, const Candidate& b) {
      if (std::abs(a.score - b.score) > 1e-3) return a.score < b.score;
      return a.dist < b.dist;
    });
    auto countLoaded = [&]() -> std::pair<size_t, size_t> {
      size_t cnt = 0, bytes = 0;
      for (const BuildingSlot& s : buildings_) {
        if (s.loaded) {
          cnt++;
          bytes += s.estimatedBytes;
        }
      }
      return {cnt, bytes};
    };
    auto [loadedCount, loadedBytes] = countLoaded();
    for (const Candidate& c : toLoad) {
      if (queueLimitReached()) break;
      if (effBudgeted && (plat::nowMs() - frameStartMs) >= frameBudgetMs_) break;
      BuildingSlot& slot = buildings_[c.index];
      if (slot.loading || slot.loaded || slot.failed || slot.pendingParse) continue;

      // Fast path: template already parsed for this GLB path (e.g. shared tree GLB): clone without network.
      if (auto tmpl = lookupTemplate(canonicalTemplateKey(slot))) {
        if (effBudgeted) {
          if (slot.isTree && pendingInstalls_.size() >= 48) continue;
          if ((pendingInstalls_.size() & 7u) == 0u && (plat::nowMs() - frameStartMs) >= frameBudgetMs_) break;
          PendingInstall pi;
          pi.index = c.index;
          pi.gen = manifestGen_;
          pi.isTree = slot.isTree;
          pi.px = slot.def.x;
          pi.pz = slot.def.z;
          pi.radius = slot.def.radius;
          pi.tmpl = std::move(tmpl);
          slot.pendingParse = true;
          pendingInstalls_.push_back(std::move(pi));
        } else {
          if (!installSlotFromTemplate(slot, tmpl)) slot.failed = true;
        }
        std::tie(loadedCount, loadedBytes) = countLoaded();
        continue;
      }

      const std::string url = joinUrl(baseUrl_, slot.def.glb);
      // URL dedup: if the exact GLB is already being fetched for another slot, piggyback on it.
      if (auto it = inflightUrls_.find(url); it != inflightUrls_.end()) {
        if (std::find(it->second.waiters.begin(), it->second.waiters.end(), c.index) == it->second.waiters.end()) {
          it->second.waiters.push_back(c.index);
          slot.loading = true;
        }
        continue;
      }
      // Also piggyback on an already-downloaded PendingBody for the same GLB path (e.g. native
      // synchronous local fetch or previous frame's queued body) to avoid duplicate parses.
      bool mergedPending = false;
      const std::string wantKey = canonicalTemplateKey(slot);
      for (PendingBody& pb : pendingBodies_) {
        if (pb.glbKey != wantKey || pb.gen != manifestGen_) continue;
        if (std::find(pb.waiters.begin(), pb.waiters.end(), c.index) == pb.waiters.end()) {
          pb.waiters.push_back(c.index);
          slot.pendingParse = true;
        }
        mergedPending = true;
        break;
      }
      if (!mergedPending) {
        for (AsyncParseJob& job : asyncParses_) {
          if (job.glbKey != wantKey || job.gen != manifestGen_) continue;
          if (std::find(job.waiters.begin(), job.waiters.end(), c.index) == job.waiters.end()) {
            job.waiters.push_back(c.index);
            slot.pendingParse = true;
          }
          mergedPending = true;
          break;
        }
      }
      if (mergedPending) continue;

      size_t evictableFarCount = 0;
      size_t evictableFarBytes = 0;
      for (const BuildingSlot& s : buildings_) {
        if (!s.loaded) continue;
        const double sd = std::hypot(s.def.x - camX, s.def.z - camZ);
        if (sd > c.dist + 20.0 || s.isTree) {
          evictableFarCount++;
          evictableFarBytes += s.estimatedBytes;
        }
      }
      if (loadedCount >= maxActive_ && evictableFarCount == 0) continue;
      const size_t minResidentBytes = loadedBytes > evictableFarBytes ? (loadedBytes - evictableFarBytes) : 0;
      if (slot.lastEstimatedBytes > 0) {
        if (minResidentBytes + slot.lastEstimatedBytes > maxBytes_ && loadedCount > 0) continue;
      } else if (loadedBytes >= maxBytes_ && evictableFarCount == 0) {
        continue;
      }
      slot.loading = true;
      inflightFetches_++;
      InflightUrl& iu = inflightUrls_[url];
      iu.waiters.push_back(c.index);
      fetchBuildingAsync(c.index, url, slot.def.glb, manifestGen_).detach();
      // Settle mode / synchronous native local fetch installs immediately: place right away so
      // terrain-snapped decals and masks are ready in the same update.
      if (slot.loaded && !slot.placed) tryPlaceBuilding(slot, tiles);
      // Re-sample totals in case native local fetch completed synchronously.
      std::tie(loadedCount, loadedBytes) = countLoaded();
    }
  }
  // Kick off background parses for newly fetched bodies so they are ready by the next frame.
  if (effBudgeted && threadsAvailable() && !pendingBodies_.empty()) {
    dispatchAsyncParses(camX, camZ, rScale, vx, vz);
  }

  // Newly installed/parsed slots from drainPendingStreaming need placement & masking immediately
  // so prefetched landmarks snap to terrain before the player reaches them.
  if (parsesThisFrame > 0) {
    for (BuildingSlot& slot : buildings_) {
      if (!slot.loaded || slot.placed || (!slot.node && !slot.isInstancedTree)) continue;
      const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
      const double effR = slot.def.radius * rScale;
      if (d <= effR * 1.5 || inPrefetchCorridor(camX, camZ, slot.def.x, slot.def.z, slot.def.radius, rScale, vx, vz)) {
        tryPlaceBuilding(slot, tiles);
      }
    }
  }

  // Amortize LandmarkCover rasterization for huge multi-box landmarks within remaining frame budget.
  if (coverBatchActive_ && effBudgeted) {
    const double spentNow = spentMs + (plat::nowMs() - frameStartMs);
    const double remaining = std::max(0.0, frameBudgetMs_ - spentNow);
    bool refined = false;
    advanceCoverBatch(std::max(0.25, remaining), refined);
  } else if (coverBatchActive_ && !effBudgeted) {
    bool refined = false;
    do { advanceCoverBatch(1e9, refined); } while (coverBatchActive_);
  }

  // Enforce active count & memory LRU budget (with hysteresis and building-over-tree priority).
  evictExcess(camX, camZ);
  evictTemplates();
  if (treeBatchesDirty_) rebuildTreeBatches();

  // Build / maintain ground-conformed German street decals only when dirty or near (keep frame cost low).
  updateDecals(camX, camZ, tiles, rScale, effBudgeted ? (frameStartMs + frameBudgetMs_) : 1e300);

  // Interactive driving: refresh near-player ground surfaces when the vehicle moves >140 m.
  if (interactive_ && groundSurfacesBuilt_ && !maskState_->groundBoxes.empty() &&
      std::hypot(camX - groundBuiltX_, camZ - groundBuiltZ_) > 140.0) {
    groundSurfacesDirty_ = true;
    masksDirty_ = true;
  }

  // Synchronize stock "bldg" and "fdet" tile masks ONLY when masks/signs/tiles changed.
  const double nowMs = plat::nowMs();
  const bool maskSyncDirty = masksDirty_ || masksDirtyAll_ || tiles.tiles.size() != lastSyncTileCount_;
  if (maskSyncDirty) {
    const bool canDefer = effBudgeted && (nowMs - frameStartMs) >= frameBudgetMs_ * 0.75;
    if (!canDefer) {
      frameDeadlineMs_ = frameStartMs + frameBudgetMs_;
      syncMasks(tiles, true);
      lastSyncTileCount_ = tiles.tiles.size();
      if (!masksDirty_) masksDirtyAll_ = false;
    }
  }
  parsesThisFrame_ = parsesThisFrame;
}

void LandmarkRenderer::onTile(TileManager& tiles, const std::string& key, bool loaded) {
  if (!loaded) {
    maskedTiles_.erase(key);
    maskedTileRev_.erase(key);
    treeMaskedTiles_.erase(key);
    masksDirtyAll_ = true;
    return;
  }
  if (!lastActive_ || !manifestLoaded_) return;
  if (interactive_) {
    // Interactive driving: never synchronously scan all 2530 slots and remesh tiles inside the
    // tile-load callback.  Placement, tile remasking and sign/decal refresh are time-sliced in
    // update() within the per-frame budget.
    masksDirty_ = true;
    masksDirtyAll_ = true;
    signRebuildNeeded_ = true;
    for (DecalSlot& slot : decals_) slot.dirty = true;
    return;
  }

  const auto it = tiles.tiles.find(key);
  if (it == tiles.tiles.end() || !it->second) return;
  const TileHeader& h = it->second->header;
  const double half = h.size * 0.5;
  const double tx0 = h.cx - half, tz0 = h.cz - half;
  const double tx1 = h.cx + half, tz1 = h.cz + half;

  bool needMaskSync = false;
  bool signTileHit = false;
  for (BuildingSlot& slot : buildings_) {
    if (!slot.loaded) continue;
    const bool inTile = (slot.def.x >= tx0 && slot.def.x <= tx1 && slot.def.z >= tz0 && slot.def.z <= tz1);
    const bool anchorInTile = slot.def.hasGroundAnchor &&
                              slot.def.groundAnchorX >= tx0 && slot.def.groundAnchorX <= tx1 &&
                              slot.def.groundAnchorZ >= tz0 && slot.def.groundAnchorZ <= tz1;
    if (inTile || anchorInTile) tryPlaceBuilding(slot, tiles);
    if (slot.placed) {
      for (const LandmarkSignMask& sm : slot.def.signMasks) {
        if (sm.box.overlaps(tx0, tz0, tx1, tz1)) {
          signTileHit = true;
          break;
        }
      }
      if (!signTileHit && slot.def.signMasks.empty() && slot.def.signMask && slot.def.signMask->box.overlaps(tx0, tz0, tx1, tz1)) signTileHit = true;
      bool groundHit = slot.def.groundMask.overlaps(tx0, tz0, tx1, tz1);
      for (const LandmarkMaskBox& gb : slot.def.groundMasks) {
        if (gb.overlaps(tx0, tz0, tx1, tz1)) {
          groundHit = true;
          break;
        }
      }
      if (slot.def.mask.overlaps(tx0, tz0, tx1, tz1) || groundHit) {
        needMaskSync = true;
      } else {
        for (const LandmarkMaskBox& sb : slot.def.masks) {
          if (sb.overlaps(tx0, tz0, tx1, tz1)) {
            needMaskSync = true;
            break;
          }
        }
        if (!needMaskSync) {
          for (const LandmarkMaskBox& cb : slot.def.collisionBoxes) {
            if (cb.overlaps(tx0, tz0, tx1, tz1)) {
              needMaskSync = true;
              break;
            }
          }
        }
        if (!needMaskSync) {
          for (const LandmarkDrivableTri& dt : slot.def.drivableDecks) {
            const double x0 = std::min({dt.ax, dt.bx, dt.cx}), x1 = std::max({dt.ax, dt.bx, dt.cx});
            const double z0 = std::min({dt.az, dt.bz, dt.cz}), z1 = std::max({dt.az, dt.bz, dt.cz});
            if (!(x1 < tx0 || x0 > tx1 || z1 < tz0 || z0 > tz1)) {
              needMaskSync = true;
              break;
            }
          }
        }
      }
      if (!needMaskSync) {
        for (const LandmarkMaskBox& sb : slot.def.clearStruct) {
          if (sb.overlaps(tx0, tz0, tx1, tz1)) {
            needMaskSync = true;
            break;
          }
        }
      }
    }
  }
  for (DecalSlot& slot : decals_) {
    if (slot.mesh && slot.def.x >= tx0 - 15.0 && slot.def.x <= tx1 + 15.0 && slot.def.z >= tz0 - 15.0 && slot.def.z <= tz1 + 15.0) {
      slot.dirty = true;
    }
  }
  if (signTileHit) {
    signRebuildNeeded_ = true;
    masksDirty_ = true;
  }
  if (needMaskSync) masksDirty_ = true;
  if (needMaskSync || signTileHit) {
    if (interactive_) {
      // Interactive driving: defer tile remeshing / prop rebuilds to update() so they are strictly
      // time-sliced (<= 1 tile per frame within the frame budget) instead of spiking inside the
      // tile-load callback.
      masksDirty_ = true;
      masksDirtyAll_ = true;
    } else {
      frameDeadlineMs_ = 1e300;
      syncMasks(tiles, true);
    }
  }
}

void LandmarkRenderer::clear(TileManager* tiles) {
  manifestGen_++;
  inflightFetches_ = 0;
  cancelAllAsyncParses();
  pendingBodies_.clear();
  pendingInstalls_.clear();
  inflightUrls_.clear();
  templateCache_.clear();
  persistentTemplates_.clear();
  coverBatchActive_ = false;
  parsesThisFrame_ = 0;
  parseCooldownFrames_ = 0;
  maskedTileRev_.clear();
  maskedGroundRev_.clear();
  maskedStructRev_.clear();
  maskedTreeRev_.clear();
  for (BuildingSlot& slot : buildings_) {
    slot.loading = false;
    slot.pendingParse = false;
    slot.coversPending = false;
    disposeBuilding(slot);
  }
  clearTreeBatches();
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  if (tiles) unmaskAll(*tiles);
  else {
    maskState_->boxes.clear();
    maskState_->groundBoxes.clear();
    maskState_->treeBoxes.clear();
    maskState_->stopBoxes.clear();
    maskState_->structBoxes.clear();
    maskState_->replacementBoxes.clear();
    maskState_->signBoxes.clear();
    maskState_->boxesHash = 0;
    maskState_->groundHash = 0;
    maskState_->structHash = 0;
    maskState_->rebuildGrid();
    maskedTiles_.clear();
    maskedTileRev_.clear();
    maskedGroundRev_.clear();
    maskedStructRev_.clear();
    maskedTreeRev_.clear();
    groundSurfaces_.clear();
    groundSurfacesBuilt_ = false;
    drivableDeckSurfaces_.clear();
    drivableDeckTriCount_ = 0;
    groundSurfacesDirty_ = false;
    drivableDirty_ = true;
    collisionRev_++;
  }
  lastActive_ = false;
  masksDirtyAll_ = true;
  lastSyncTileCount_ = static_cast<size_t>(-1);
  group->visible = false;
}

LandmarkRenderer::Stats LandmarkRenderer::stats() const {
  Stats st;
  st.manifestBuildings = buildingDefs_.size();
  st.manifestDecals = decalDefs_.size();
  st.inflightFetches = static_cast<size_t>(std::max(0, inflightFetches_)) +
                       pendingBodies_.size() + asyncParses_.size() + pendingInstalls_.size();
  st.pendingParses = pendingBodies_.size() + asyncParses_.size() + pendingInstalls_.size();
  st.parsesThisFrame = parsesThisFrame_;
  st.maskedTiles = maskedTiles_.size();
  for (const BuildingSlot& s : buildings_) {
    if (s.loaded) {
      if (s.isTree) st.loadedTrees++;
      else st.loadedBuildings++;
      st.estimatedBytes += s.estimatedBytes;
      if (s.placed && (s.isInstancedTree || (s.node && s.node->visible))) st.visibleBuildings++;
    }
  }
  for (const DecalSlot& d : decals_) {
    if (d.mesh && d.mesh->visible) st.loadedDecals++;
  }
  return st;
}

bool LandmarkRenderer::isBuildingReady(const std::string& id) const {
  for (const BuildingSlot& s : buildings_) {
    if (s.def.id == id) return s.loaded && s.placed && (s.isInstancedTree || (s.node && s.node->visible));
  }
  return false;
}

}  // namespace fs
