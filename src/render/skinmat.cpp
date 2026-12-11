// SPDX-License-Identifier: AGPL-3.0-only
#include "render/skinmat.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platform/plat.h"

namespace fs::skinmat {

namespace {

struct Made {
  std::weak_ptr<Material> material;
  std::function<Maps()> maps;
};

struct State {
  bool read = false;
  std::optional<bool> chosen;
  bool phone = false;
  std::vector<Made> made;
};
State& state() {
  static auto* s = new State();
  if (!s->read) {
    s->read = true;
    const std::optional<std::string> v = plat::localStorage().getItem(DETAIL_KEY);
    if (v && (*v == "1" || *v == "0")) s->chosen = *v == "1";
  }
  return *s;
}

const char* const PARS = R"GLSL(
uniform sampler2D fsNormalMap;
uniform sampler2D fsArmMap;
uniform vec2 fsNormalScale;
uniform vec3 fsPbr;
float fsSkinRough = 1.0;
float fsSkinMetal = 0.0;
float fsSkinAo = 1.0;
vec3 fsSkinF0 = vec3( 0.04 );
vec3 fsSkinAlbedo = vec3( 1.0 );

mat3 fsTangentFrame( vec3 eye_pos, vec3 surf_norm, vec2 uv ) {
	vec3 q0 = dFdx( eye_pos.xyz );
	vec3 q1 = dFdy( eye_pos.xyz );
	vec2 st0 = dFdx( uv.st );
	vec2 st1 = dFdy( uv.st );
	vec3 N = surf_norm;
	vec3 q1perp = cross( q1, N );
	vec3 q0perp = cross( N, q0 );
	vec3 T = q1perp * st0.x + q0perp * st1.x;
	vec3 B = q1perp * st0.y + q0perp * st1.y;
	float det = max( dot( T, T ), dot( B, B ) );
	float scale = ( det == 0.0 ) ? 0.0 : inversesqrt( det );
	return mat3( T * scale, B * scale, N );
}

// Karis polynomial approximation of split-sum GGX BRDF lookup (no LUT texture needed)
vec2 fsSkinDfg( float rough, float nv ) {
	vec4 q = rough * vec4( - 1.0, - 0.0275, - 0.572, 0.022 ) + vec4( 1.0, 0.0425, 1.04, - 0.04 );
	float a004 = min( q.x * q.x, exp2( - 9.28 * nv ) ) * q.x + q.y;
	return vec2( - 1.04, 1.04 ) * a004 + q.zw;
}

// Physically based GGX direct lighting + Kulla-Conty multi-scattering for rough metals
void RE_Direct_FsSkin( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in BlinnPhongMaterial material, inout ReflectedLight reflectedLight ) {
	float dotNL = saturate( dot( geometryNormal, directLight.direction ) );
	vec3 irradiance = dotNL * directLight.color;
	reflectedLight.directDiffuse += irradiance * BRDF_Lambert( material.diffuseColor );

	vec3 h = normalize( directLight.direction + geometryViewDir );
	float dotNH = saturate( dot( geometryNormal, h ) );
	float dotNV = saturate( dot( geometryNormal, geometryViewDir ) ) + 1e-4;
	float dotVH = saturate( dot( geometryViewDir, h ) );

	float a = max( fsSkinRough * fsSkinRough, 0.0025 );
	float a2 = a * a;
	float dDen = dotNH * dotNH * ( a2 - 1.0 ) + 1.0;
	float D = a2 / ( PI * dDen * dDen );
	float k = a * 0.5;
	float vis = 0.25 / ( ( dotNL * ( 1.0 - k ) + k ) * ( dotNV * ( 1.0 - k ) + k ) );
	vec3 F = fsSkinF0 + ( vec3( 1.0 ) - fsSkinF0 ) * pow( 1.0 - dotVH, 5.0 );
	vec3 specSingle = min( D * vis, 64.0 ) * F;

	// Multi-scattering energy recovery on rough metals (prevents brushed/galvanised metals like Poly Haven shutters from collapsing in direct sunlight off-angle)
	vec2 dfg = fsSkinDfg( fsSkinRough, dotNV );
	float ems = max( 1.0 - ( dfg.x + dfg.y ), 0.0 );
	vec3 fAvg = fsSkinF0 + ( vec3( 1.0 ) - fsSkinF0 ) / 21.0;
	vec3 fms = ems * fAvg * fAvg / max( vec3( 1.0 ) - fAvg * ems, vec3( 0.001 ) );
	vec3 roughMetalBounce = fsSkinMetal * ( fms + fsSkinF0 * ( fsSkinRough * fsSkinRough * 0.58 ) );

	reflectedLight.directSpecular += irradiance * ( specSingle + BRDF_Lambert( roughMetalBounce ) );
}
#undef RE_Direct
#define RE_Direct RE_Direct_FsSkin
)GLSL";

const char* const NORMAL = R"GLSL(
#ifdef USE_MAP
{
	vec3 fsMapN = texture2D( fsNormalMap, vMapUv ).xyz * 2.0 - 1.0;
	fsMapN.xy *= fsNormalScale;
	mat3 fsTbn = fsTangentFrame( - vViewPosition, normal, vMapUv );
	#ifdef DOUBLE_SIDED
		fsTbn[0] *= faceDirection;
		fsTbn[1] *= faceDirection;
	#endif
	normal = normalize( fsTbn * fsMapN );
}
#endif
)GLSL";

/** (`FS_ARM`: the picture is there; else the factors alone) */
const char* const LIGHTS_ARM = R"GLSL(
#ifdef USE_MAP
	vec3 fsArm = texture2D( fsArmMap, vMapUv ).rgb;
#else
	vec3 fsArm = vec3( 1.0 );
#endif
)GLSL";
const char* const LIGHTS_PLAIN = R"GLSL(
	vec3 fsArm = vec3( 1.0 );
)GLSL";
const char* const LIGHTS = R"GLSL(
	fsSkinRough = clamp( fsArm.g * fsPbr.x, 0.045, 1.0 );
	fsSkinMetal = clamp( fsArm.b * fsPbr.y, 0.0, 1.0 );
	fsSkinAo = mix( 1.0, fsArm.r, fsPbr.z );
	fsSkinAlbedo = diffuseColor.rgb;
	fsSkinF0 = mix( vec3( 0.04 ), fsSkinAlbedo, fsSkinMetal );
	float fsAlpha = fsSkinRough * fsSkinRough;
	material.specularShininess = clamp( 2.0 / ( fsAlpha * fsAlpha ) - 2.0, 1.0, 4096.0 );
	material.specularColor = fsSkinF0;
	material.specularStrength = 1.0;
	material.diffuseColor = fsSkinAlbedo * ( 1.0 - fsSkinMetal );
)GLSL";

const char* const OCCLUSION = R"GLSL(
	reflectedLight.indirectDiffuse *= fsSkinAo;
)GLSL";

/**
 * Analytical environment / IBL reflection for metallic and glossy imported surfaces (fixes issue #10 and
 * the 2.6.4 dark-metal regression on Poly Haven shutters & metallic assets without needing a cubemap):
 * samples the scene's hemisphere sky/ground gradient along R = reflect(-V, N) with urban ground bounce,
 * softens downward slat darkening, adds subtle sky-sun dome reflection, and applies Karis split-sum +
 * Kulla-Conty multi-scattering energy conservation.
 */
const char* const REFLECTION = R"GLSL(
#if defined( RE_IndirectDiffuse )
{
	float fsNV = saturate( dot( geometryNormal, geometryViewDir ) );
	vec3 fsR = reflect( - geometryViewDir, geometryNormal );
	vec2 fsDfg = fsSkinDfg( fsSkinRough, fsNV );
	float fsEms = max( 1.0 - ( fsDfg.x + fsDfg.y ), 0.0 );
	vec3 fsFAvg = fsSkinF0 + ( vec3( 1.0 ) - fsSkinF0 ) / 21.0;
	vec3 fsFms = fsEms * fsFAvg * fsFAvg / max( vec3( 1.0 ) - fsFAvg * fsEms, vec3( 0.001 ) );

	vec3 fsEnv = ambientLightColor;
	#if NUM_HEMI_LIGHTS > 0
	{
		vec3 skyC = hemisphereLights[ 0 ].skyColor;
		// Urban ground/facade bounce so downward-tilted metal slats do not collapse into dark mud
		vec3 gndC = max( hemisphereLights[ 0 ].groundColor, skyC * 0.45 );
		float rUp = dot( fsR, hemisphereLights[ 0 ].direction ) * 0.5 + 0.5;
		// Crisp horizon contrast on smooth chrome and glossy automotive clearcoat
		float horzLo = mix( 0.36, 0.12, fsSkinRough );
		float horzHi = mix( 0.62, 0.85, fsSkinRough );
		vec3 sharpHemi = mix( gndC, skyC, smoothstep( horzLo, horzHi, rUp ) );
		vec3 roughHemi = mix( gndC, skyC, 0.56 );
		fsEnv += mix( sharpHemi, roughHemi, fsSkinRough * fsSkinRough );
	}
	#endif
	#if NUM_DIR_LIGHTS > 0
	{
		// Soft sky-dome sun glow reflected along R (metals + glossy automotive clearcoat)
		float rSun = saturate( dot( fsR, directionalLights[ 0 ].direction ) );
		float sunExp = mix( 26.0, 2.5, fsSkinRough );
		float sunWeight = mix( 0.24, 0.12, fsSkinRough );
		float clearcoatSun = ( 1.0 - fsSkinMetal ) * smoothstep( 0.38, 0.08, fsSkinRough ) * 0.65;
		fsEnv += directionalLights[ 0 ].color * pow( rSun, sunExp ) * sunWeight * max( fsSkinMetal, clearcoatSun );
	}
	#endif

	// Metals keep inter-reflected light inside grooves slightly better than matte diffuse cavities
	float fsSpecAo = mix( 1.0, fsArm.r, fsPbr.z * ( 1.0 - 0.35 * fsSkinMetal ) );
	// Matte dielectrics keep zero extra env specular so plain vs detailed matte matches closely
	float fsEnvVis = mix( smoothstep( 0.85, 0.15, fsSkinRough ), 1.0, fsSkinMetal );
	vec3 fsBrdf = fsSkinF0 * fsDfg.x + vec3( fsDfg.y ) + fsFms;
	// Subtle clearcoat grazing sheen on smooth painted bodywork (roughness < 0.35)
	float fsClearcoat = ( 1.0 - fsSkinMetal ) * smoothstep( 0.35, 0.08, fsSkinRough ) * ( 0.04 + 0.22 * pow( 1.0 - fsNV, 4.0 ) );
	fsBrdf += vec3( fsClearcoat );
	reflectedLight.indirectSpecular += ( fsEnv * RECIPROCAL_PI ) * fsBrdf * fsSpecAo * fsEnvVis;
}
#endif
)GLSL";

/** the plain material again */
void plain(Material& m) {
  if (m.type != MaterialType::Phong || !m.patch || m.patch->key.rfind("fspbr", 0) != 0) return;
  m.type = MaterialType::Lambert;
  m.patch = nullptr;
  m.needsUpdate();
}

void detail(Material& m, const Maps& maps) {
  if (!m.map && !maps.allowNoMap) return;
  const bool useNormal = maps.normal && m.map;
  const bool useArm = maps.arm && m.map;
  const bool factors = maps.roughness < 0.999 || maps.metallic > 0.001;
  if (!useNormal && !useArm && !factors) return;
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = std::string("fspbr") + (useNormal ? "n" : "") + (useArm ? "a" : "");
  patch->after(ShaderPatch::Fragment, "lights_phong_pars_fragment", PARS);
  if (useNormal) patch->after(ShaderPatch::Fragment, "normal_fragment_maps", NORMAL);
  patch->after(ShaderPatch::Fragment, "lights_phong_fragment", std::string(useArm ? LIGHTS_ARM : LIGHTS_PLAIN) + LIGHTS);
  patch->after(ShaderPatch::Fragment, "lights_fragment_end", std::string(OCCLUSION) + REFLECTION);
  if (useNormal) patch->uniform("fsNormalMap", uniform(maps.normal));
  if (useArm) patch->uniform("fsArmMap", uniform(maps.arm));
  patch->uniform("fsNormalScale", uniform(Vector2(1, maps.gltf ? -1 : 1)));
  patch->uniform("fsPbr", uniform(Vector3(std::clamp(maps.roughness, 0.0, 1.0), std::clamp(maps.metallic, 0.0, 1.0), useArm && maps.occlusion ? 1.0 : 0.0)));
  m.type = MaterialType::Phong;
  m.specular = Color(0.04, 0.04, 0.04);
  m.shininess = 30;
  m.patch = patch;
  m.needsUpdate();
}

void follow() {
  State& s = state();
  std::erase_if(s.made, [](const Made& e) { return e.material.expired(); });
  const bool on = detailed();
  for (const Made& e : s.made) {
    const MaterialPtr m = e.material.lock();
    if (!m) continue;
    if (on && e.maps) detail(*m, e.maps());
    else plain(*m);
  }
}

}  // namespace

bool detailed() {
  const State& s = state();
  return s.chosen ? *s.chosen : !s.phone;
}

bool detailedChosen() { return state().chosen.has_value(); }

void setPhone(bool phone) {
  State& s = state();
  if (s.phone == phone) return;
  const bool was = detailed();
  s.phone = phone;
  if (detailed() != was) follow();
}

void setDetailed(bool on) {
  State& s = state();
  const bool was = detailed();
  s.chosen = on;
  plat::localStorage().setItem(DETAIL_KEY, on ? "1" : "0");
  if (on != was) follow();
}

void forgetDetailed() {
  State& s = state();
  const bool was = detailed();
  s.chosen.reset();
  plat::localStorage().removeItem(DETAIL_KEY);
  if (detailed() != was) follow();
}

MaterialPtr make(const MaterialParams& params, std::function<Maps()> maps) {
  MaterialPtr m = lambert(params);
  if (!maps) return m;
  State& s = state();
  if (s.made.size() % 64 == 63) std::erase_if(s.made, [](const Made& e) { return e.material.expired(); });
  if (detailed()) detail(*m, maps());
  s.made.push_back(Made{m, std::move(maps)});
  return m;
}

bool isDetailed(const Material& m) { return m.type == MaterialType::Phong && m.patch && m.patch->key.rfind("fspbr", 0) == 0; }

size_t alive() {
  size_t n = 0;
  for (const Made& e : state().made) n += e.material.expired() ? 0 : 1;
  return n;
}

}  // namespace fs::skinmat
