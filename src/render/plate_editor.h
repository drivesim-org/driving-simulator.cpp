// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Live German license plate editing helpers:
 *  - text normalization and German plate formatting (Kuerzel + Buchstaben + Ziffern),
 *  - procedural crisp front/rear plate textures (EU band, stars, D, seals),
 *  - clean non-PBR plate/holder material repair + live texture swap on plain cars and GLB rigs,
 *  - 3D plate hit-testing for clicking the front/rear license plate in the scene.
 *
 * Header-only so render (car.cpp, expvehicle.cpp), game (settings.cpp, game_input.cpp) and tests
 * share one implementation without changing public vehicle headers.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "platform/canvas.h"

namespace fs::plate {

inline constexpr const char* DEFAULT_LICENSE_PLATE = "WOB BG 301";

namespace detail {

inline std::string lowerAscii(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

inline std::string compactUpper(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); i++) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    // Transcribe common German umlauts / sharp s to ASCII plate letters.
    if (c == 0xc3 && i + 1 < raw.size()) {
      const unsigned char n = static_cast<unsigned char>(raw[i + 1]);
      if (n == 0xa4 || n == 0x84) { out += "AE"; i++; continue; }  // ae / Ae
      if (n == 0xb6 || n == 0x96) { out += "OE"; i++; continue; }  // oe / Oe
      if (n == 0xbc || n == 0x9c) { out += "UE"; i++; continue; }  // ue / Ue
      if (n == 0x9f || n == 0x9e) { out += "SS"; i++; continue; }  // ss
    }
    if (c >= 'a' && c <= 'z') out += static_cast<char>(c - 'a' + 'A');
    else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out += static_cast<char>(c);
  }
  return out;
}

inline std::vector<std::string> splitSpaces(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  const auto flush = [&] {
    if (cur.empty()) return;
    const std::string up = compactUpper(cur);
    if (!up.empty()) out.push_back(up);
    cur.clear();
  };
  for (size_t i = 0; i < s.size(); i++) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (std::isspace(c)) {
      flush();
    } else if (c >= 0x80) {
      cur += static_cast<char>(c);
      // Include UTF-8 continuation bytes in the same token so umlauts transliterate whole.
      while (i + 1 < s.size() && (static_cast<unsigned char>(s[i + 1]) & 0xc0) == 0x80) cur += s[++i];
    } else if (std::isalnum(c) || c == '-') {
      cur += static_cast<char>(c);
    }
  }
  flush();
  return out;
}

inline bool allLetters(const std::string& s, size_t from, size_t to) {
  if (from >= to) return false;
  for (size_t i = from; i < to; i++)
    if (s[i] < 'A' || s[i] > 'Z') return false;
  return true;
}

inline bool allDigits(const std::string& s, size_t from, size_t to) {
  if (from >= to) return false;
  for (size_t i = from; i < to; i++)
    if (s[i] < '0' || s[i] > '9') return false;
  return true;
}

inline bool isPlateMaterialNameLower(const std::string& low) {
  if (low.find("plate_holder") != std::string::npos) return false;
  if (low.find("license") != std::string::npos && low.find("plate") != std::string::npos) return true;
  if (low.rfind("plate_rear", 0) == 0 || low.rfind("plate_front", 0) == 0 || low == "plate_de" || low == "number_plate" ||
      low == "plate" || low == "kennzeichen")
    return true;
  if (low.find("licenseplate") != std::string::npos) return true;
  return false;
}

inline bool isHolderMaterialNameLower(const std::string& low) {
  return low.find("plate_holder") != std::string::npos || low.find("kennzeichenhalter") != std::string::npos;
}

}  // namespace detail

/** Normalize arbitrary user input into compact uppercase ASCII alphanumerics (no spaces/punctuation). */
inline std::string normalizePlate(const std::string& raw) { return detail::compactUpper(raw); }

/**
 * Format a German license plate as "CITY LETTERS DIGITS" (e.g. "WOB BG 301", "KS FS 2026").
 * Explicitly spaced input keeps its group boundaries when valid; compact input is split using
 * German plate length rules (Kuerzel 1-3, Buchstaben 1-2, Ziffern 1-4, total <= 8 characters).
 * Returns `fallback` when the input cannot be parsed as a valid plate.
 */
inline std::string formatGermanPlate(const std::string& raw, const std::string& fallback = DEFAULT_LICENSE_PLATE) {
  const std::string trimmed = [&] {
    size_t a = 0, b = raw.size();
    while (a < b && std::isspace(static_cast<unsigned char>(raw[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) b--;
    return raw.substr(a, b - a);
  }();
  const std::vector<std::string> tokens = detail::splitSpaces(trimmed);
  auto validParts = [](const std::string& city, const std::string& letters, const std::string& digits) {
    return city.size() >= 1 && city.size() <= 3 && letters.size() >= 1 && letters.size() <= 2 &&
           digits.size() >= 1 && digits.size() <= 4 && (city.size() + letters.size() + digits.size()) <= 8;
  };

  // 1) Three explicit groups: "WOB BG 301" / "ks-fs 2026" -> tokens KS, FS, 2026.
  if (tokens.size() == 3) {
    const std::string& a = tokens[0], &b = tokens[1], &c = tokens[2];
    if (detail::allLetters(a, 0, a.size()) && detail::allLetters(b, 0, b.size()) && detail::allDigits(c, 0, c.size()) &&
        validParts(a, b, c))
      return a + " " + b + " " + c;
  }
  // 2) Two explicit groups: "WOBBG 301" / "WOB 301" (city+letters then digits).
  if (tokens.size() == 2) {
    const std::string& l = tokens[0], &d = tokens[1];
    if (detail::allLetters(l, 0, l.size()) && detail::allDigits(d, 0, d.size())) {
      const size_t L = l.size();
      size_t cityLen = 0;
      if (L >= 5) cityLen = 3;
      else if (L == 4) cityLen = 2;
      else if (L == 3) cityLen = 1;
      else if (L == 2) cityLen = 1;
      if (cityLen > 0 && L - cityLen >= 1 && L - cityLen <= 2) {
        const std::string city = l.substr(0, cityLen), letters = l.substr(cityLen);
        if (validParts(city, letters, d)) return city + " " + letters + " " + d;
      }
    }
  }
  // 3) Compact form: leading letters, trailing digits (optionally ending in H/E seasonal suffix ignored).
  const std::string compact = detail::compactUpper(raw);
  if (compact.size() < 3 || compact.size() > 8) return fallback;
  size_t lettersEnd = 0;
  while (lettersEnd < compact.size() && compact[lettersEnd] >= 'A' && compact[lettersEnd] <= 'Z') lettersEnd++;
  size_t digitsStart = lettersEnd;
  size_t digitsEnd = digitsStart;
  while (digitsEnd < compact.size() && compact[digitsEnd] >= '0' && compact[digitsEnd] <= '9') digitsEnd++;
  if (lettersEnd < 1 || digitsStart >= compact.size()) return fallback;
  // Optional final seasonal letter H (historisch) or E (Elektro) after digits is excluded from digits.
  if (digitsEnd == compact.size() - 1 && (compact.back() == 'H' || compact.back() == 'E') && digitsEnd > digitsStart)
    return fallback;
  if (digitsEnd != compact.size()) return fallback;
  const std::string letters = compact.substr(0, lettersEnd);
  const std::string digits = compact.substr(digitsStart, digitsEnd - digitsStart);
  size_t cityLen = 0;
  if (letters.size() >= 5) cityLen = 3;
  else if (letters.size() == 4) cityLen = 2;
  else if (letters.size() == 3) cityLen = 1;
  else if (letters.size() == 2) cityLen = 1;
  if (cityLen == 0 || letters.size() - cityLen < 1 || letters.size() - cityLen > 2) return fallback;
  const std::string city = letters.substr(0, cityLen), rest = letters.substr(cityLen);
  if (!detail::allDigits(digits, 0, digits.size()) || !validParts(city, rest, digits)) return fallback;
  return city + " " + rest + " " + digits;
}

/** Format and fall back to the default plate when empty/invalid. */
inline std::string sanitizeLicensePlate(const std::string& raw, const std::string& fallback = DEFAULT_LICENSE_PLATE) {
  return formatGermanPlate(raw, fallback);
}

/** Global live license plate text used by every refreshed vehicle (starts at the Passat's WOB BG 301). */
inline std::string& currentText() {
  static std::string text = DEFAULT_LICENSE_PLATE;
  return text;
}

inline uint64_t& revision() {
  static uint64_t rev = 0;
  return rev;
}

inline void setLicensePlate(const std::string& raw) {
  const std::string next = sanitizeLicensePlate(raw, DEFAULT_LICENSE_PLATE);
  if (next == currentText()) return;
  currentText() = next;
  revision()++;
}

/** Crisp procedural German plate texture (EU band + optional rear seals) with requested GL orientation. */
inline TexturePtr makePlateTexture(const std::string& text, bool rear, bool flipY) {
  const std::string shown = sanitizeLicensePlate(text, DEFAULT_LICENSE_PLATE);
  const Canvas c(1040, 220);
  const Ctx2D x = c.getContext2D();
  x.fillStyle("#f7f7f3");
  x.fillRect(0, 0, 1040, 220);
  x.strokeStyle("#141414");
  x.lineWidth(10);
  x.strokeRect(5, 5, 1030, 210);
  // EU band with twelve stars and the country letter D.
  x.fillStyle("#1b3fa0");
  x.fillRect(10, 10, 90, 200);
  x.fillStyle("#ffd200");
  for (int i = 0; i < 12; i++) {
    const double a = (i / 12.0) * PI * 2;
    const double sx = 55 + std::cos(a) * 28;
    const double sy = 66 + std::sin(a) * 28;
    x.beginPath();
    for (int k = 0; k < 10; k++) {
      const double r = k % 2 == 0 ? 6 : 2.6;
      const double b = (k / 10.0) * PI * 2 - PI / 2;
      if (k == 0) x.moveTo(sx + std::cos(b) * r, sy + std::sin(b) * r);
      else x.lineTo(sx + std::cos(b) * r, sy + std::sin(b) * r);
    }
    x.fill();
  }
  x.fillStyle("#ffffff");
  x.font("700 60px \"DIN Alternate\", \"Bahnschrift\", \"Arial Narrow\", Arial, sans-serif");
  x.textAlign("center");
  x.textBaseline("middle");
  x.fillText("D", 55, 168);

  const std::vector<std::string> parts = detail::splitSpaces(shown);
  const std::string district = parts.empty() ? "" : parts[0];
  std::string rest;
  for (size_t i = 1; i < parts.size(); i++) rest += (i > 1 ? " " : "") + parts[i];
  x.font("700 150px \"DIN Alternate\", \"Bahnschrift\", \"Arial Narrow\", Arial, sans-serif");
  x.textAlign("left");
  const auto draw = [&](const std::string& t, double px) {
    x.fillStyle("rgba(0, 0, 0, 0.35)");
    x.fillText(t, px + 3, 122, 900);
    x.fillStyle("#101010");
    x.fillText(t, px, 118, 900);
  };
  draw(district, 130);
  const double dw = x.measureText(district).width;
  const double sealX = 130 + dw + 52;
  if (rear) {
    // TUEV-style inspection seal above the district seal on rear plates.
    x.fillStyle("#e8c32c");
    x.beginPath();
    x.arc(sealX, 72, 30, 0, PI * 2);
    x.fill();
    x.strokeStyle("#6d5a12");
    x.lineWidth(2);
    for (int i = 0; i < 12; i++) {
      const double a = (i / 12.0) * PI * 2;
      x.beginPath();
      x.moveTo(sealX + std::cos(a) * 18, 72 + std::sin(a) * 18);
      x.lineTo(sealX + std::cos(a) * 28, 72 + std::sin(a) * 28);
      x.stroke();
    }
  }
  x.fillStyle("#c9ccd0");
  x.beginPath();
  x.arc(sealX, rear ? 150 : 110, 30, 0, PI * 2);
  x.fill();
  x.fillStyle("#7d1f1f");
  x.fillRect(sealX - 9, (rear ? 150 : 110) - 14, 18, 22);
  draw(rest, sealX + 50);

  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 8;
  t->flipY = flipY;
  return t;
}

namespace detail {

inline bool meshIsPlate(const Mesh& m, const Object3D& o) {
  if (o.userData.find("plate") != o.userData.end()) return true;
  if (!m.material) return false;
  return isPlateMaterialNameLower(lowerAscii(m.material->name));
}

inline bool contextSaysFront(const Object3D& o) {
  std::string ctx = lowerAscii(o.name);
  const Object3D* p = o.parent;
  for (int depth = 0; depth < 4 && p; depth++, p = p->parent) {
    ctx += " ";
    ctx += lowerAscii(p->name);
  }
  if (ctx.find("front") != std::string::npos) return true;
  if (ctx.find("rear") != std::string::npos || ctx.find("back") != std::string::npos) return false;
  return false;
}

inline bool contextHasSide(const Object3D& o, bool& rear) {
  std::string ctx = lowerAscii(o.name);
  const Object3D* p = o.parent;
  for (int depth = 0; depth < 4 && p; depth++, p = p->parent) {
    ctx += " ";
    ctx += lowerAscii(p->name);
  }
  if (ctx.find("front") != std::string::npos) { rear = false; return true; }
  if (ctx.find("rear") != std::string::npos || ctx.find("back") != std::string::npos) { rear = true; return true; }
  return false;
}

inline bool meshRearSide(Object3D& o, Mesh& m, Object3D& root) {
  if (o.userData.find("plate") != o.userData.end()) return o.userData.at("plate") > 0.5;
  bool rear = true;
  if (contextHasSide(o, rear)) return rear;
  // Fallback: compare the mesh center in root-local space (front of a vehicle is -Z).
  if (m.geometry) {
    if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
    if (m.geometry->boundingBox) {
      const Vector3 wc((m.geometry->boundingBox->min.x + m.geometry->boundingBox->max.x) * 0.5,
                       (m.geometry->boundingBox->min.y + m.geometry->boundingBox->max.y) * 0.5,
                       (m.geometry->boundingBox->min.z + m.geometry->boundingBox->max.z) * 0.5);
      Vector3 lp = wc;
      lp.applyMatrix4(m.matrixWorld);
      root.worldToLocal(lp);
      return lp.z > 0.0;
    }
  }
  return true;
}

struct RootPlateState {
  std::weak_ptr<Object3D> owner;
  uint64_t revision = ~uint64_t(0);
};

inline std::unordered_map<const Object3D*, RootPlateState>& rootStates() {
  static auto* m = new std::unordered_map<const Object3D*, RootPlateState>();
  return *m;
}

}  // namespace detail

/**
 * Refresh every plate material/mesh under `root` to the global current license plate.
 * Plain cars (mesh.userData["plate"] = -1 front / +1 rear) receive normal canvas textures
 * (flipY=true); GLB plate meshes (license_plate / LicensePlate / plate_rear_de ...) are repaired
 * to clean opaque MeshBasicMaterial (no PBR normal/metallic/clearcoat film) with flipY=false
 * glTF orientation. Cheap when the revision has not changed for this root.
 */
inline void refreshPlateMeshes(Object3D& root, bool force = false) {
  uint64_t rev = revision();
  auto& states = detail::rootStates();
  auto itState = states.find(&root);
  if (itState != states.end()) {
    auto locked = itState->second.owner.lock();
    if (!force && locked.get() == &root && itState->second.revision == rev) return;
  } else if (rev == 0 && !force) {
    // Nothing edited yet: remember the baseline revision without overwriting the model's initial livery.
    states[&root] = detail::RootPlateState{root.weak_from_this(), rev};
    return;
  }
  states[&root] = detail::RootPlateState{root.weak_from_this(), rev};

  const std::string text = currentText();
  TexturePtr texPlainFront, texPlainRear, texGltfFront, texGltfRear;
  const auto getTex = [&](bool rear, bool flipY) -> TexturePtr {
    TexturePtr& slot = flipY ? (rear ? texPlainRear : texPlainFront) : (rear ? texGltfRear : texGltfFront);
    if (!slot) slot = makePlateTexture(text, rear, flipY);
    return slot;
  };

  root.updateMatrixWorld(true);
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    Mesh& m = static_cast<Mesh&>(o);
    const bool plain = o.userData.find("plate") != o.userData.end();
    if (!plain && !m.material) return;
    if (!plain) {
      const std::string mn = detail::lowerAscii(m.material->name);
      if (detail::isHolderMaterialNameLower(mn)) {
        // Repair the DriveSim.org plate holder strip too: PBR metallic/clearcoat turned it grey.
        if (m.material->map) {
          MaterialPtr clean = basic({.color = Color(0xffffff),
                                     .map = m.material->map,
                                     .transparent = false,
                                     .opacity = 1.0,
                                     .side = m.material->side,
                                     .depthWrite = true,
                                     .depthTest = true,
                                     .name = m.material->name});
          clean->toneMapped = true;
          m.material = clean;
        } else {
          // LOD1/LOD2 strip without its texture: hide the blank white/milky strip.
          o.visible = false;
        }
        return;
      }
      if (!detail::isPlateMaterialNameLower(mn)) return;
    }
    const bool rear = plain ? (o.userData["plate"] > 0.5) : detail::meshRearSide(o, m, root);
    TexturePtr want = getTex(rear, plain);
    // Bake the EU band text directly into the map; keep material opaque basic white so the plate reads bright.
    // Never force m.visible = true: CarExterior::syncExperimental(), setPrimitive(), CarDetail::show() and
    // TuningKitRig::trimPassatStockBumpers() intentionally hide unused/plain/stock plate meshes.
    const Side side = m.material ? m.material->side : Side::Double;
    const std::string keepName = plain ? std::string() : (m.material ? m.material->name : std::string());
    const bool keepPlainOffset = plain && m.material && m.material->polygonOffset;
    MaterialPtr clean = basic({.color = Color(0xffffff),
                               .map = want,
                               .transparent = false,
                               .opacity = 1.0,
                               .side = plain ? Side::Front : side,
                               .depthWrite = true,
                               .depthTest = true,
                               .polygonOffset = !plain || keepPlainOffset,
                               .polygonOffsetFactor = keepPlainOffset ? m.material->polygonOffsetFactor : -1.0,
                               .polygonOffsetUnits = keepPlainOffset ? m.material->polygonOffsetUnits : -2.0,
                               .name = keepName});
    clean->toneMapped = !plain;
    m.material = clean;
    m.renderOrder = 0;
  });
}

/** Forget cached refresh state for a destroyed/reloaded root (optional; weak_ptr handles reuse too). */
inline void forgetPlateRoot(const Object3D* root) {
  if (!root) return;
  detail::rootStates().erase(root);
}

/** Set the global plate text and force-refresh all plate meshes under `root`. */
inline void applyLicensePlateToRoot(Object3D& root, const std::string& raw, bool force = true) {
  setLicensePlate(raw);
  refreshPlateMeshes(root, force);
}

/** Result of a 3D license plate hit-test. */
struct PlateHit {
  bool hit = false;
  bool rear = false;
  double distance = 0.0;
  Vector3 point;
};

inline bool visibleInHierarchy(const Object3D& o, const Object3D* root) {
  const Object3D* cur = &o;
  while (cur) {
    if (!cur->visible) return false;
    if (cur == root) break;
    cur = cur->parent;
  }
  return true;
}

/** Raycast against the front/rear license plates under `root` (plain car and/or GLB rig). */
inline PlateHit hitTestPlate(Object3D& root, const Raycaster& ray) {
  PlateHit best;
  root.updateMatrixWorld(true);
  std::vector<Object3D*> candidates;
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    Mesh& m = static_cast<Mesh&>(o);
    if (!detail::meshIsPlate(m, o)) return;
    if (!visibleInHierarchy(o, &root)) return;
    candidates.push_back(&o);
  });
  for (Object3D* o : candidates) {
    if (!o) continue;
    Mesh& m = static_cast<Mesh&>(*o);
    const std::vector<Intersection> hits = ray.intersectObject(*o, false);
    for (const Intersection& h : hits) {
      if (best.hit && h.distance >= best.distance) continue;
      best.hit = true;
      best.distance = h.distance;
      best.point.copy(h.point);
      best.rear = detail::meshRearSide(*o, m, root);
    }
  }
  return best;
}

/** Screen-space NDC (-1..1) tap/click hit-test against the license plates under `root`. */
inline PlateHit pickPlateNdc(Object3D& root, const Camera& camera, const Vector2& ndc) {
  Raycaster ray;
  ray.setFromCamera(ndc, camera);
  return hitTestPlate(root, ray);
}

}  // namespace fs::plate
