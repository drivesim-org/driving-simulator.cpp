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
	float fsRough = clamp( fsArm.g * fsPbr.x, 0.045, 1.0 );
	float fsMetal = clamp( fsArm.b * fsPbr.y, 0.0, 1.0 );
	float fsAlpha = fsRough * fsRough;
	material.specularShininess = clamp( 2.0 / ( fsAlpha * fsAlpha ) - 2.0, 1.0, 4096.0 );
	material.specularColor = mix( vec3( 0.04 ), diffuseColor.rgb, fsMetal );
	material.specularStrength = 1.0;
	material.diffuseColor = diffuseColor.rgb * ( 1.0 - fsMetal );
)GLSL";
const char* const OCCLUSION = R"GLSL(
	reflectedLight.indirectDiffuse *= mix( 1.0, fsArm.r, fsPbr.z );
)GLSL";
/**
 * (2.6.x, issue #10: a metal reflects its surroundings – the standard material's environment map –, and the game has
 *  none: a metal drew its highlight alone and was black – Poly Haven's roller shutters, white on polyhaven.com.  The
 *  sky's light it reflects instead, as if all around were as bright as the sky's light that reaches it: what a
 *  surface of its colour gets from the sky – the occlusion on it as on that.)
 */
const char* const REFLECTION = R"GLSL(
#if defined( RE_IndirectDiffuse )
	reflectedLight.indirectSpecular += irradiance * BRDF_Lambert( material.specularColor ) * fsMetal * mix( 1.0, fsArm.r, fsPbr.z );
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
  if (!m.map) return;
  const bool factors = maps.roughness < 0.999 || maps.metallic > 0.001;
  if (!maps.normal && !maps.arm && !factors) return;
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = std::string("fspbr") + (maps.normal ? "n" : "") + (maps.arm ? "a" : "");
  patch->after(ShaderPatch::Fragment, "normalmap_pars_fragment", PARS);
  if (maps.normal) patch->after(ShaderPatch::Fragment, "normal_fragment_maps", NORMAL);
  patch->after(ShaderPatch::Fragment, "lights_phong_fragment", std::string(maps.arm ? LIGHTS_ARM : LIGHTS_PLAIN) + LIGHTS);
  patch->after(ShaderPatch::Fragment, "lights_fragment_end", std::string(OCCLUSION) + REFLECTION);
  if (maps.normal) patch->uniform("fsNormalMap", uniform(maps.normal));
  if (maps.arm) patch->uniform("fsArmMap", uniform(maps.arm));
  patch->uniform("fsNormalScale", uniform(Vector2(1, maps.gltf ? -1 : 1)));
  patch->uniform("fsPbr", uniform(Vector3(std::clamp(maps.roughness, 0.0, 1.0), std::clamp(maps.metallic, 0.0, 1.0), maps.arm && maps.occlusion ? 1.0 : 0.0)));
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
