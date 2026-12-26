// SPDX-License-Identifier: AGPL-3.0-only
#include "render/vehiclestream.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <unordered_map>

#include "platform/plat.h"
#include "engine/skinmat.h"

namespace fs {

namespace {

std::string toLower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool singleLodModel(std::string_view id) {
  return id.rfind("cutaway_", 0) == 0 || id == "umbrella_3d" || id.rfind("driver_hand_", 0) == 0;
}

#ifndef __EMSCRIPTEN__
bool readFileBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

gltf::MaterialMaker makeVehicleMaterialMaker(const std::shared_ptr<const gltf::HierarchyModel>& kept) {
  const auto maps = std::make_shared<std::vector<TexturePtr>>(kept->images.size());
  return [maps, kept](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    // Keep translucent glass and pure emissive lamps on standard shaded materials so alpha/emissive stay crisp.
    const bool isGlass = of.alphaMode == "BLEND";
    const bool hasEmissive = of.emissive[0] > 0.25 || of.emissive[1] > 0.25 || of.emissive[2] > 0.25 || of.emissiveTex >= 0;
    // Widened roughness <= 0.96 threshold so headliners (beige_headliner 0.92), alcantara, and soft cabin plastics get smooth PBR shading.
    const bool wantPbr = !isGlass && !hasEmissive && (of.normalTex >= 0 || of.roughTex >= 0 || of.roughness <= 0.96 || of.metallic > 0.05);
    if (!wantPbr) return nullptr;

    const int normal = of.normalTex;
    const int rough = of.roughTex;
    const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
    const double roughness = std::clamp(of.roughness, 0.04, 1.0);
    // Blender glTF 2.0 exports metallicFactor=0 explicitly for non-metals and omits it only for metallic=1.0 (chrome/mirrors/alloys).
    const double metallic = std::clamp(of.metallic, 0.0, 1.0);

    MaterialPtr m = skinmat::make(plain, [maps, kept, normal, rough, occlusion, roughness, metallic] {
      const auto tex = [&](int i) -> TexturePtr {
        if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
        if (!(*maps)[static_cast<size_t>(i)]) (*maps)[static_cast<size_t>(i)] = gltf::mapTexture(kept->images[static_cast<size_t>(i)]);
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
    if (m && m->name.empty()) m->name = of.name;
    return m;
  };
}

bool containsAnyKey(const std::string& lo, std::initializer_list<const char*> keys) {
  for (const char* k : keys)
    if (lo.find(k) != std::string::npos) return true;
  return false;
}

/** Nodes whose transform or visibility is manipulated at runtime by ExpVehicleRig / PeopleRenderer / DrivetrainView. */
bool isArticulatedOrSpecialNode(const std::string& name, bool isHuman, ModelLod lod) {
  if (name.empty()) return false;
  const std::string lo = toLower(name);
  if (isHuman) {
    // At Far LOD (LOD2, >35m), merge across all limbs into 5-6 recolorable material batches!
    if (lod == ModelLod::Far) return false;
    return lo == "pelvis" || lo == "torso" || lo == "head" ||
           lo.rfind("upperarm", 0) == 0 || lo.rfind("forearm", 0) == 0 ||
           lo.rfind("thigh", 0) == 0 || lo.rfind("shin", 0) == 0 || lo.rfind("foot", 0) == 0 ||
           lo.find("umbrella") != std::string::npos || lo.find("pivot") != std::string::npos;
  }
  // Any explicit *_Pivot / Piv_* empty is an articulated joint boundary.
  if (lo.find("pivot") != std::string::npos || lo.rfind("piv_", 0) == 0) return true;
  // Exact short pivot names used across cars, trucks, vans, buses, trams, cranes, bikes, planes, trailers
  if (lo == "door_fl" || lo == "door_fr" || lo == "door_rl" || lo == "door_rr" ||
      lo == "door_front_r" || lo == "door_mid_r" || lo == "door_rear_r" ||
      lo == "hood" || lo == "bonnet" || lo == "trunk" || lo == "boot" || lo == "tailgate" ||
      lo == "reardoor_l" || lo == "reardoor_r" || lo == "boxdoor_l" || lo == "boxdoor_r" ||
      lo == "trailerramp" || lo == "rearramp" || lo == "landinglegs" || lo == "landinggear" || lo == "supportlegs" ||
      lo == "steeringwheel" || lo == "handlebar" || lo == "frontfork" || lo == "sprocket_f_spin" ||
      lo == "wheel_fl" || lo == "wheel_fr" || lo == "wheel_rl" || lo == "wheel_rr" ||
      lo == "wheel_ml" || lo == "wheel_mr" || lo == "wheel_l1" || lo == "wheel_r1" ||
      lo == "wheel_l2" || lo == "wheel_r2" || lo == "wheel_l3" || lo == "wheel_r3" ||
      lo == "wheel_f_spin" || lo == "wheel_r_spin" ||
      lo == "busramp" || lo == "wheelchairramp" || lo == "pantograph" || lo == "panto" ||
      lo == "turret" || lo == "slewing" || lo == "column" || lo == "boom" || lo == "mainboom" ||
      lo == "innerboom" || lo == "outerboom" || lo == "trolley" || lo == "hook" || lo == "hookblock" ||
      lo == "anemometer" || lo == "windrotor" || lo == "mast" || lo == "forks" || lo == "propeller" ||
      lo == "elevator" || lo == "rudder" || lo == "articulation" || lo == "tiller" || lo == "bucket" ||
      lo == "stopsign" || lo == "stoppolizei" || lo == "matrixsign" ||
      lo == "navscreen" || lo == "mfd_screen" || lo == "gps_screen")
    return true;
  // Specific articulated / visibility-toggled prefixes & substrings (NOT static sub-parts like Door_FL_Hinge or Wheel_FL_LugBoss!)
  if (lo.rfind("wheel_steer", 0) == 0 || lo.rfind("wheel_spin", 0) == 0 || lo.rfind("wheel_ax", 0) == 0 ||
      lo.rfind("wheel_tr_", 0) == 0 || lo.rfind("wheel_rl1", 0) == 0 || lo.rfind("wheel_rr1", 0) == 0 ||
      lo.rfind("wheel_rl2", 0) == 0 || lo.rfind("wheel_rr2", 0) == 0 ||
      lo.rfind("wheel_fl_steer", 0) == 0 || lo.rfind("wheel_fr_steer", 0) == 0 ||
      lo.rfind("wheel_rl_steer", 0) == 0 || lo.rfind("wheel_rr_steer", 0) == 0 ||
      lo.rfind("wheel_ml_steer", 0) == 0 || lo.rfind("wheel_mr_steer", 0) == 0 ||
      lo.rfind("wheel_fl_spin", 0) == 0 || lo.rfind("wheel_fr_spin", 0) == 0 ||
      lo.rfind("wheel_rl_spin", 0) == 0 || lo.rfind("wheel_rr_spin", 0) == 0 ||
      lo.rfind("wheel_ml_spin", 0) == 0 || lo.rfind("wheel_mr_spin", 0) == 0 ||
      lo.rfind("wheel_rl2_spin", 0) == 0 || lo.rfind("wheel_rr2_spin", 0) == 0 ||
      lo.rfind("wheel_rl_carrier", 0) == 0 || lo.rfind("wheel_rr_carrier", 0) == 0 ||
      lo.rfind("busdoor_", 0) == 0 || lo.rfind("boomext_", 0) == 0 || lo.rfind("tele_", 0) == 0 ||
      lo.rfind("outrig", 0) == 0 || lo.rfind("jack_", 0) == 0 || lo.rfind("flap_", 0) == 0 || lo.rfind("aileron_", 0) == 0)
    return true;
  if (lod == ModelLod::Full &&
      containsAnyKey(lo, {"trunk_vw", "front_vw", "grille_vw", "vw_emblem", "vw_badge", "emblem", "badge", "logo"}) &&
      !containsAnyKey(lo, {"steering", "wheel", "hub", "rim", "caliper", "cap", "interior", "dash", "cockpit", "cluster", "decal", "drivesim"}))
    return true;
  return containsAnyKey(lo, {
      "navscreen", "nav_screen", "mfd_screen", "comand_screen", "bordmonitor", "cid_display",
      "gauge_cluster", "vdv_cluster", "cab_cluster", "cockpit_gauges",
      "mirror_glass", "mirrorglass", "mirrormainglass", "mirrorwideglass",
      "mirror_head", "mirror_frameinner", "mirror_housing", "mirrorhousing",
      "mirror_arm", "mirrorarm", "mirror_sail", "mirror_stem", "mirror_triangle",
      "mirror_baseplate", "mirror_winghousing", "mirror_supportcore",
      "mirror_aerostem", "mirror_trianglebase", "mirror_cap", "mirror_bezel",
      "mirrorframe", "mirrormain", "mirrorwide",
      "lightbar", "bluebeacon",
      "turn_bulb", "turn_lens", "blinker", "indicator",
      "tarp", "canopy", "curtain", "spriegel", "decal_drivesim", "roofsign", "roof_sign", "drivingschool", "driving_school",
  });
}

/** Materials that must stay individual (recolorable paint, lamps, mirrors, screens, decals, glass, tarps). */
bool isSpecialVehicleMaterial(const Material& m, bool isHuman) {
  if (m.transparent || m.alphaTest > 0 || m.map || m.emissiveMap || m.alphaMap) return true;
  if (m.emissive.r > 0.05 || m.emissive.g > 0.05 || m.emissive.b > 0.05) return true;
  const std::string lo = toLower(m.name);
  if (isHuman) return VehicleStream::isHumanRecolorMaterial(m.name);
  if (VehicleStream::isVehicleRecolorMaterial(m.name) || VehicleStream::isDrivetrainHighlightMaterial(m.name)) return true;
  return containsAnyKey(lo, {
      "headlight", "headlamp", "taillight", "taillamp", "brake", "reverse", "backup", "blinker", "indicator",
      "turn", "amber", "repeater", "beacon", "strobe", "blue_", "lamp", "lens", "bulb", "led", "signal",
      "mirror", "screen", "display", "radio", "gauge", "cluster", "dash_top", "glass", "window",
      "tire", "tyre", "alloy", "wheel_rim",
      "tarp", "canopy", "curtain", "vinyl", "decal", "roof_sign", "driving_school",
  });
}

struct MergeBuf {
  std::vector<float> pos;
  std::vector<float> nor;
  std::vector<float> uv;
  std::vector<float> col;
  std::vector<uint32_t> idx;
  bool wantUv = false;
  bool wantCol = false;
  bool castShadow = false;
  bool receiveShadow = false;

  void append(const BufferGeometry& g, const Matrix4& xf, const Color* vertColor) {
    const AttrPtr p = g.position();
    if (!p || p->count() == 0) return;
    const AttrPtr n = g.normal();
    const AttrPtr u = g.uv();
    const bool flipWind = xf.determinant() < 0.0;
    Matrix3 nmat;
    nmat.getNormalMatrix(xf);
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    const size_t vc = p->count();
    pos.reserve(pos.size() + vc * 3);
    nor.reserve(nor.size() + vc * 3);
    if (wantUv) uv.reserve(uv.size() + vc * 2);
    if (wantCol) col.reserve(col.size() + vc * 3);
    Vector3 v;
    for (size_t i = 0; i < vc; i++) {
      v.set(p->getX(i), p->getY(i), p->getZ(i)).applyMatrix4(xf);
      pos.push_back(static_cast<float>(v.x));
      pos.push_back(static_cast<float>(v.y));
      pos.push_back(static_cast<float>(v.z));
      if (n && i < n->count()) {
        v.set(n->getX(i), n->getY(i), n->getZ(i)).applyMatrix3(nmat);
        if (v.lengthSq() > 1e-10) v.normalize();
        else v.set(0, 1, 0);
      } else {
        v.set(0, 1, 0);
      }
      nor.push_back(static_cast<float>(v.x));
      nor.push_back(static_cast<float>(v.y));
      nor.push_back(static_cast<float>(v.z));
      if (wantUv) {
        if (u && i < u->count()) {
          uv.push_back(static_cast<float>(u->getX(i)));
          uv.push_back(static_cast<float>(u->getY(i)));
        } else {
          uv.push_back(0.0f);
          uv.push_back(0.0f);
        }
      }
      if (wantCol && vertColor) {
        col.push_back(static_cast<float>(vertColor->r));
        col.push_back(static_cast<float>(vertColor->g));
        col.push_back(static_cast<float>(vertColor->b));
      }
    }
    if (g.index) {
      const size_t ic = g.index->count();
      idx.reserve(idx.size() + ic);
      for (size_t i = 0; i + 2 < ic; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(g.index->at(i));
        const uint32_t i1 = base + static_cast<uint32_t>(g.index->at(i + 1));
        const uint32_t i2 = base + static_cast<uint32_t>(g.index->at(i + 2));
        idx.push_back(i0);
        idx.push_back(flipWind ? i2 : i1);
        idx.push_back(flipWind ? i1 : i2);
      }
    } else {
      idx.reserve(idx.size() + vc);
      for (size_t i = 0; i + 2 < vc; i += 3) {
        const uint32_t i0 = base + static_cast<uint32_t>(i);
        const uint32_t i1 = base + static_cast<uint32_t>(i + 1);
        const uint32_t i2 = base + static_cast<uint32_t>(i + 2);
        idx.push_back(i0);
        idx.push_back(flipWind ? i2 : i1);
        idx.push_back(flipWind ? i1 : i2);
      }
    }
  }

  GeometryPtr finish() {
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    if (wantUv && !uv.empty()) g->setAttribute("uv", attr(std::move(uv), 2));
    if (wantCol && !col.empty()) g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }
};

/**
 * 3.0.0 Performance: Collapse redundant static sub-meshes inside each articulated pivot subtree!
 *  - Preserves every articulated pivot (doors, wheels, steering, booms, limbs), NavScreen, mirrors, lamps, decals & Paint recoloring.
 *  - Merges identical-material static siblings AND folds untextured non-special opaque materials into 1 vertex-colored Mesh per pivot.
 *  - Cuts draw calls 10x-30x (e.g. passat3bg LOD0: 567 -> ~45, LOD1: 456 -> ~16, LOD2: 42 -> 2; humans LOD2: 36 -> 6)!
 */
void compactVehicleHierarchy(gltf::BuiltHierarchy& built, const std::string& id, ModelLod lod) {
  if (!built.root) return;
  if (id.rfind("cutaway_", 0) == 0 || id == "umbrella_3d") return;
  const bool isHuman = (id.rfind("human_", 0) == 0);
  const bool foldPbrUntextured = (lod != ModelLod::Full);  // On LOD1/LOD2, fold untextured PBR trim into single vertex-colored mesh!

  // Update world matrices once so relative transforms inside each pivot are exact.
  built.root->updateMatrixWorld(true);

  std::function<void(const std::shared_ptr<Group>&)> compactBoundary = [&](const std::shared_ptr<Group>& boundary) {
    Matrix4 invBound;
    invBound.copy(boundary->matrixWorld).invert();

    struct Entry {
      Mesh* mesh = nullptr;
      Matrix4 rel;
    };
    std::vector<Entry> candidates;
    std::vector<std::shared_ptr<Group>> childBoundaries;
    std::vector<ObjectPtr> keepDirect;

    std::function<void(Object3D&, bool)> gather = [&](Object3D& node, bool isBoundaryRoot) {
      if (!isBoundaryRoot && node.type == ObjectType::Group && isArticulatedOrSpecialNode(node.name, isHuman, lod)) {
        // Detach nothing — keep child articulated pivot intact and compact its own subtree recursively!
        if (auto g = std::dynamic_pointer_cast<Group>(node.shared_from_this())) childBoundaries.push_back(g);
        return;
      }
      if (node.type == ObjectType::Mesh) {
        auto& m = static_cast<Mesh&>(node);
        if (m.geometry && m.material) {
          // Preserve single-mesh special nodes (mirrors, screens, turn lamps, decals, tarps) untouched
          const bool specialNode = isArticulatedOrSpecialNode(m.name, isHuman, lod) ||
                                   (m.parent && m.parent != boundary.get() && isArticulatedOrSpecialNode(m.parent->name, isHuman, lod));
          if (specialNode) {
            keepDirect.push_back(m.shared_from_this());
          } else {
            Matrix4 rel;
            rel.multiplyMatrices(invBound, m.matrixWorld);
            candidates.push_back({&m, rel});
          }
        }
        return;
      }
      for (const ObjectPtr& ch : node.children) gather(*ch, false);
    };
    gather(*boundary, true);

    // Compact child articulated pivots first (before rebuilding `boundary->children`)
    for (const auto& cb : childBoundaries) compactBoundary(cb);

    if (candidates.size() < 2) return;

    // Group candidates:
    //  (a) Vertex-color foldable untextured opaque non-special meshes -> 1 batch per Side (Front / Double)
    //  (b) Same-Material* meshes (e.g. Paint, chrome PBR, human clothing, lamps) -> 1 batch per Material*
    std::unordered_map<int, MergeBuf> vcBatches;
    std::unordered_map<const Material*, std::pair<MaterialPtr, MergeBuf>> matBatches;
    std::vector<Entry> unmerged;

    for (const Entry& e : candidates) {
      Material& mat = *e.mesh->material;
      const bool specialMat = isSpecialVehicleMaterial(mat, isHuman);
      const bool hasPbrPatch = (mat.patch != nullptr);
      // Fold untextured opaque non-recolorable/non-special materials into 1 vertex-colored Mesh per pivot
      // (including human non-recolorable details like Lips, EyeWhite, Iris, MetalTrim, Belt!)
      const bool canFoldVc = !specialMat && (!hasPbrPatch || foldPbrUntextured);
      if (canFoldVc) {
        const int sideKey = static_cast<int>(mat.side);
        MergeBuf& b = vcBatches[sideKey];
        b.wantCol = true;
        b.castShadow = b.castShadow || e.mesh->castShadow;
        b.receiveShadow = b.receiveShadow || e.mesh->receiveShadow;
        b.append(*e.mesh->geometry, e.rel, &mat.color);
      } else {
        // Merge meshes sharing the exact same Material* (even special mats like Paint, clothing, lamps, glass, chrome!)
        // Exception: skip merging NavScreen / mirrors / gauges (ExpVehicleRig fits oriented planes to them)
        const std::string mlo = toLower(mat.name);
        const bool keepExact = containsAnyKey(mlo, {"mirror", "screen", "display", "gauge", "cluster", "radio", "dash_top", "blinker", "indicator", "turn", "amber"});
        if (keepExact) {
          unmerged.push_back(e);
        } else {
          auto& pair = matBatches[&mat];
          if (!pair.first) {
            pair.first = e.mesh->material;
            pair.second.wantUv = (mat.map != nullptr || mat.emissiveMap != nullptr || mat.alphaMap != nullptr || mat.patch != nullptr);
          }
          pair.second.castShadow = pair.second.castShadow || e.mesh->castShadow;
          pair.second.receiveShadow = pair.second.receiveShadow || e.mesh->receiveShadow;
          pair.second.append(*e.mesh->geometry, e.rel, nullptr);
        }
      }
    }

    // Only replace boundary subtree if merging actually reduces draw calls!
    const size_t afterCount = vcBatches.size() + matBatches.size() + unmerged.size();
    if (afterCount >= candidates.size()) return;

    // Preserve any non-Group/non-Mesh children, plus childBoundaries (re-parented cleanly with local transform preserved!)
    // Note: childBoundaries might live deeper inside intermediate non-pivot groups; re-parenting them directly under `boundary`
    // with their relative matrix baked keeps the exact transform AND drops empty wrapper groups!
    std::vector<ObjectPtr> nextChildren;
    nextChildren.reserve(afterCount + keepDirect.size() + childBoundaries.size());
    for (const auto& cb : childBoundaries) {
      Matrix4 rel;
      rel.multiplyMatrices(invBound, cb->matrixWorld);
      rel.decompose(cb->position, cb->quaternion, cb->scale);
      cb->parent = nullptr;
      nextChildren.push_back(cb);
    }
    for (const ObjectPtr& kd : keepDirect) {
      Matrix4 rel;
      rel.multiplyMatrices(invBound, kd->matrixWorld);
      rel.decompose(kd->position, kd->quaternion, kd->scale);
      kd->parent = nullptr;
      nextChildren.push_back(kd);
    }
    for (const Entry& e : unmerged) {
      auto m = e.mesh->shared_from_this();
      e.rel.decompose(m->position, m->quaternion, m->scale);
      m->parent = nullptr;
      // Tiny cockpit/lamp/mirror/screen/trim parts never meaningfully affect exterior sun shadows
      if (e.mesh->geometry && e.mesh->geometry->index && e.mesh->geometry->index->count() < 900) m->castShadow = false;
      nextChildren.push_back(m);
    }
    for (auto& [sideKey, buf] : vcBatches) {
      if (buf.idx.empty()) continue;
      const size_t idxCount = buf.idx.size();
      MaterialParams mp;
      mp.color = Color(0xffffff);
      mp.vertexColors = true;
      mp.side = static_cast<Side>(sideKey);
      mp.name = "Batched_VC";
      auto mat = lambert(mp);
      auto mesh = make<Mesh>(buf.finish(), mat);
      mesh->name = boundary->name.empty() ? "Batched_VC" : (boundary->name + "_VC");
      mesh->castShadow = buf.castShadow && (idxCount >= 450 || !isHuman);
      mesh->receiveShadow = buf.receiveShadow;
      nextChildren.push_back(mesh);
    }
    for (auto& [matPtr, pair] : matBatches) {
      if (pair.second.idx.empty()) continue;
      const size_t idxCount = pair.second.idx.size();
      auto mesh = make<Mesh>(pair.second.finish(), pair.first);
      mesh->name = boundary->name.empty() ? pair.first->name : (boundary->name + "_" + pair.first->name);
      mesh->castShadow = pair.second.castShadow && (idxCount >= 450 || !isHuman);
      mesh->receiveShadow = pair.second.receiveShadow;
      nextChildren.push_back(mesh);
    }

    boundary->children.clear();
    for (const ObjectPtr& ch : nextChildren) boundary->add(ch);
  };

  compactBoundary(built.root);
  built.root->updateMatrixWorld(true);
}

/** Disable self-shadowing on vehicle interior and body meshes to avoid jagged shadow acne inside the cabin. */
void sanitizeVehicleShadows(gltf::BuiltHierarchy& built, bool isHuman) {
  if (!built.root) return;
  built.root->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!isHuman) {
      mesh.receiveShadow = false;
      return;
    }
    if (mesh.material && mesh.material->side == Side::Double) {
      mesh.receiveShadow = false;
    }
  });
}

/** Approximate CPU/GPU memory footprint (geometry + decoded mipmapped textures) of one template. */
size_t estimateTemplateBytes(const gltf::BuiltHierarchy& built, const gltf::HierarchyModel& model) {
  size_t total = 4096u + model.nodes.size() * 256u;
  if (built.root) {
    std::unordered_set<const BufferGeometry*> seenGeo;
    built.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      const auto& mesh = static_cast<const Mesh&>(o);
      if (!mesh.geometry || !seenGeo.insert(mesh.geometry.get()).second) return;
      for (const auto& [attrName, attrPtr] : mesh.geometry->attributes) {
        (void)attrName;
        if (attrPtr) total += attrPtr->length() * sizeof(float);
      }
      if (mesh.geometry->index) total += mesh.geometry->index->length() * sizeof(uint32_t);
    });
  }
  for (const gltf::Image& im : model.images) {
    if (im.bytes.empty()) continue;
    int w = 0, h = 0;
    if (gltf::imageSize(im.bytes, w, h)) {
      total += (static_cast<size_t>(w) * static_cast<size_t>(h) * 4u * 4u) / 3u;
    } else {
      total += im.bytes.size() * 4u;
    }
  }
  return total;
}

}  // namespace

gltf::MaterialMaker vehicleMaterialMaker(const std::shared_ptr<const gltf::HierarchyModel>& model) { return makeVehicleMaterialMaker(model); }

VehicleStream& VehicleStream::get() {
  static auto* s = new VehicleStream();
  return *s;
}

VehicleStream::VehicleStream() : baseUrl_("https://drivesim-org.github.io/driving-simulator.blend/game_assets") {
#ifndef __EMSCRIPTEN__
  if (const char* url = std::getenv("FS_MODELS_URL"); url && *url) baseUrl_ = url;
  if (const char* dir = std::getenv("FS_MODELS_DIR"); dir && *dir) localDir_ = dir;
#endif
}

void VehicleStream::setBaseUrl(std::string url) {
  while (!url.empty() && url.back() == '/') url.pop_back();
  baseUrl_ = std::move(url);
}

void VehicleStream::setLocalDir(std::string dir) {
  while (!dir.empty() && dir.back() == '/') dir.pop_back();
  localDir_ = std::move(dir);
}

void VehicleStream::clear() {
  cache_.clear();
  loading_.clear();
  failed_.clear();
  failCounts_.clear();
  nextRetryMs_.clear();
  queue_.clear();
  cacheBytes_ = 0;
  lruClock_ = 0;
  version_++;
}

void VehicleStream::setMaxCacheBytes(size_t maxBytes) {
  maxCacheBytes_ = std::max<size_t>(8u * 1024u * 1024u, maxBytes);
  evictIfNeeded(Key{"", -1});
}

bool VehicleStream::hasCached(const std::string& id, ModelLod lod) const {
  const ModelLod eff = singleLodModel(id) ? ModelLod::Full : lod;
  return cache_.count(Key{id, static_cast<int>(eff)}) > 0;
}

void VehicleStream::setPinnedAsset(const std::string& id) {
  pinnedAssetId_ = id;
}

void VehicleStream::evictIfNeeded(const Key& keepKey) {
  if (cacheBytes_ <= maxCacheBytes_) return;
  auto pickVictim = [&](int targetLod, bool allowSingleLod) -> std::unordered_map<Key, std::unique_ptr<LoadedTemplate>, KeyHash>::iterator {
    auto best = cache_.end();
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
      if (it->first == keepKey) continue;
      if (!pinnedAssetId_.empty() && it->first.id == pinnedAssetId_) continue;
      if (it->first.lod != targetLod) continue;
      if (!allowSingleLod && singleLodModel(it->first.id)) continue;
      if (best == cache_.end() || it->second->lastUsedTick < best->second->lastUsedTick) best = it;
    }
    return best;
  };
  // Evict unused LOD0 (Full) templates of other models first, then LOD1 (Mid), keeping lightweight Far silhouettes.
  while (cacheBytes_ > maxCacheBytes_) {
    auto victim = pickVictim(static_cast<int>(ModelLod::Full), false);
    if (victim == cache_.end()) victim = pickVictim(static_cast<int>(ModelLod::Mid), false);
    if (victim == cache_.end() && cacheBytes_ > maxCacheBytes_ * 2u) victim = pickVictim(static_cast<int>(ModelLod::Full), true);
    if (victim == cache_.end()) break;
    const size_t freed = victim->second ? victim->second->estimatedBytes : 0u;
    cacheBytes_ = cacheBytes_ > freed ? (cacheBytes_ - freed) : 0u;
    cache_.erase(victim);
  }
}

std::string VehicleStream::fileNameFor(const std::string& id, ModelLod lod) const {
  if (singleLodModel(id)) return id + ".glb";
  const int n = static_cast<int>(lod);
  return id + "_lod" + std::to_string(n) + ".glb";
}

bool VehicleStream::failed(const std::string& id, ModelLod lod) const {
  const ModelLod eff = singleLodModel(id) ? ModelLod::Full : lod;
  return failed_.count(Key{id, static_cast<int>(eff)}) > 0;
}

bool VehicleStream::parseAndStore(const std::string& id, ModelLod lod, const Bytes& bytes, std::string* why) {
  auto model = std::make_shared<gltf::HierarchyModel>();
  if (!gltf::parseGlbHierarchy(bytes, *model, why)) return false;
  auto tpl = std::make_unique<LoadedTemplate>();
  tpl->id = id;
  tpl->lod = lod;
  tpl->box = model->box;
  tpl->triangles = model->triangles;
  tpl->built = gltf::buildHierarchy(*model, makeVehicleMaterialMaker(model));
  if (!tpl->built.root) {
    if (why) *why = "hierarchy root missing";
    return false;
  }
  const bool isHuman = (id.rfind("human_", 0) == 0);
  sanitizeVehicleShadows(tpl->built, isHuman);
  compactVehicleHierarchy(tpl->built, id, lod);
  sanitizeVehicleShadows(tpl->built, isHuman);
  tpl->estimatedBytes = estimateTemplateBytes(tpl->built, *model);
  tpl->lastUsedTick = ++lruClock_;
  const Key k{id, static_cast<int>(lod)};
  if (auto old = cache_.find(k); old != cache_.end() && old->second) {
    const size_t oldBytes = old->second->estimatedBytes;
    cacheBytes_ = cacheBytes_ > oldBytes ? (cacheBytes_ - oldBytes) : 0u;
  }
  cacheBytes_ += tpl->estimatedBytes;
  cache_[k] = std::move(tpl);
  failed_.erase(k);
  failCounts_.erase(k);
  nextRetryMs_.erase(k);
  evictIfNeeded(k);
  version_++;
  return true;
}

bool VehicleStream::registerBytes(const std::string& id, ModelLod lod, const Bytes& glb, std::string* why) {
  const ModelLod eff = singleLodModel(id) ? ModelLod::Full : lod;
  return parseAndStore(id, eff, glb, why);
}

bool VehicleStream::tryLoadLocalSync(const std::string& id, ModelLod lod) {
#ifdef __EMSCRIPTEN__
  (void)id;
  (void)lod;
  return false;
#else
  std::vector<std::string> dirs;
  if (!localDir_.empty()) {
    dirs.push_back(localDir_);
  } else {
    if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) dirs.push_back(env);
    dirs.push_back("game_assets");
    dirs.push_back("docs/game_assets");
    dirs.push_back("web/game_assets");
    dirs.push_back("../driving-simulator.blend/docs/game_assets");
    dirs.push_back("../driving-simulator.blend/game_assets");
    if (const char* home = std::getenv("HOME"); home && *home) {
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
    }
  }
  const std::string primary = fileNameFor(id, lod);
  const std::string fallback = id + ".glb";
  Bytes bytes;
  for (const std::string& d : dirs) {
    if (readFileBytes(d + "/" + primary, bytes)) {
      std::string why;
      if (parseAndStore(id, lod, bytes, &why)) return true;
      plat::warn("[vstream] local GLB parse failed (" + d + "/" + primary + "): " + why);
      return false;
    }
    if (lod == ModelLod::Full && primary != fallback && readFileBytes(d + "/" + fallback, bytes)) {
      std::string why;
      if (parseAndStore(id, lod, bytes, &why)) return true;
    }
  }
  return false;
#endif
}

const LoadedTemplate* VehicleStream::request(const std::string& id, ModelLod wanted) {
  if (id.empty()) return nullptr;
  const ModelLod effWanted = singleLodModel(id) ? ModelLod::Full : wanted;
  const int wantIdx = static_cast<int>(effWanted);

  // Fast path: exact wanted LOD already cached.
  if (auto it = cache_.find(Key{id, wantIdx}); it != cache_.end()) {
    it->second->lastUsedTick = ++lruClock_;
    return it->second.get();
  }

  // On native builds with local game_assets/ present, load synchronously right away.
  if (!failed_.count(Key{id, wantIdx}) && tryLoadLocalSync(id, effWanted)) {
    if (auto it = cache_.find(Key{id, wantIdx}); it != cache_.end()) {
      it->second->lastUsedTick = ++lruClock_;
      return it->second.get();
    }
  }

  // 2.7.3: For player / full-detail requests (`ModelLod::Full`), prioritize LOD0 (and pivoted LOD1)
  // ahead of traffic LOD2 silhouettes and skip pivotless LOD2 so cranes, cars, bikes, and trams
  // never freeze on a static pivotless LOD2 mesh while background traffic streams in.
  const bool highPrio = (effWanted == ModelLod::Full);
  if (singleLodModel(id)) {
    enqueueLoad(id, ModelLod::Full, true);
  } else if (highPrio) {
    for (int l = 0; l <= 1; ++l) {
      const Key k{id, l};
      if (cache_.count(k) == 0 && loading_.count(k) == 0 && failed_.count(k) == 0) {
        enqueueLoad(id, static_cast<ModelLod>(l), true);
      }
    }
  } else {
    for (int l = 2; l >= wantIdx; --l) {
      const Key k{id, l};
      if (cache_.count(k) == 0 && loading_.count(k) == 0 && failed_.count(k) == 0) {
        enqueueLoad(id, static_cast<ModelLod>(l), false);
      }
    }
  }

  // Return the best LOD already available in memory (prefer closest finer or coarser cached LOD;
  // for Full player requests, never downgrade to pivotless LOD2 when LOD1/LOD0 is on the way).
  const int maxFallback = highPrio ? 1 : 2;
  for (int l = wantIdx; l <= maxFallback; ++l) {
    if (auto it = cache_.find(Key{id, l}); it != cache_.end()) {
      it->second->lastUsedTick = ++lruClock_;
      return it->second.get();
    }
  }
  for (int l = wantIdx - 1; l >= 0; --l) {
    if (auto it = cache_.find(Key{id, l}); it != cache_.end()) {
      it->second->lastUsedTick = ++lruClock_;
      return it->second.get();
    }
  }
  return nullptr;
}

gltf::BuiltHierarchy VehicleStream::instantiate(const std::string& id, ModelLod wanted,
                                                const std::function<bool(const std::string& matName)>& cloneMat,
                                                ModelLod* outLod, std::array<double, 6>* outBox) {
  const LoadedTemplate* tpl = request(id, wanted);
  if (!tpl) return {};
  if (outLod) *outLod = tpl->lod;
  if (outBox) *outBox = tpl->box;
  return gltf::cloneHierarchy(tpl->built, cloneMat);
}

void VehicleStream::enqueueLoad(const std::string& id, ModelLod lod, bool highPriority) {
  const Key k{id, static_cast<int>(lod)};
  if (cache_.count(k) || failed_.count(k)) return;
  if (auto rit = nextRetryMs_.find(k); rit != nextRetryMs_.end() && plat::nowMs() < rit->second) return;
  if (loading_.count(k)) {
    if (highPriority) {
      for (QueueEntry& e : queue_)
        if (e.key == k) e.highPriority = true;
    }
    return;
  }
  loading_.insert(k);
  queue_.push_back(QueueEntry{k, highPriority});
  pumpQueue();
}

void VehicleStream::pumpQueue() {
  while (inflight_ < MAX_INFLIGHT && !queue_.empty()) {
    // Player / high-priority requests (LOD0/LOD1) always download first; among background traffic,
    // prefer Far (LOD2) silhouettes so streets populate rapidly.
    auto bestIt = queue_.begin();
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
      if (it->highPriority != bestIt->highPriority) {
        if (it->highPriority) bestIt = it;
      } else if (it->highPriority) {
        if (it->key.lod < bestIt->key.lod) bestIt = it;
      } else {
        if (it->key.lod > bestIt->key.lod) bestIt = it;
      }
    }
    const Key k = bestIt->key;
    queue_.erase(bestIt);
    inflight_++;
    loadAsync(k.id, static_cast<ModelLod>(k.lod)).detach();
  }
}

Task<void> VehicleStream::loadAsync(std::string id, ModelLod lod) {
  const Key k{id, static_cast<int>(lod)};
  const std::string file = fileNameFor(id, lod);
  // (v301: the far models were made anew – what a browser kept of the old pack is not used, and is thrown out once)
  const std::string blobKey = "v301/models/" + file;
  bool ok = false;
  static bool swept = false;
  if (!swept) {
    swept = true;
    for (const std::string& old : co_await plat::blobs().keys("v300/models/")) co_await plat::blobs().remove(old);
  }

  // 1. Check persistent blob cache (IndexedDB in browser / local store natively).
  if (std::optional<Bytes> cached = co_await plat::blobs().get(blobKey); cached && !cached->empty()) {
    std::string why;
    if (parseAndStore(id, lod, *cached, &why)) ok = true;
  }

  // 2. Fetch remotely from configured game_assets base URL if not in cache.
  if (!ok && !baseUrl_.empty()) {
    const std::string url = baseUrl_ + "/" + file;
    plat::Response r = co_await plat::within(plat::fetch(url), 30000);
    if (r.ok() && !r.body.empty()) {
      std::string why;
      if (parseAndStore(id, lod, r.body, &why)) {
        ok = true;
        co_await plat::blobs().put(blobKey, std::move(r.body));
      } else {
        plat::warn("[vstream] remote GLB parse failed (" + url + "): " + why);
      }
    }
  }

  loading_.erase(k);
  if (!ok && cache_.count(k) == 0) {
    const int n = ++failCounts_[k];
    if (n >= 3) {
      failed_.insert(k);
      nextRetryMs_.erase(k);
    } else {
      nextRetryMs_[k] = plat::nowMs() + (n == 1 ? 6000.0 : 15000.0);
    }
  }
  inflight_ = std::max(0, inflight_ - 1);
  pumpQueue();
  co_return;
}

namespace {
int gLodBias = 0;
}

void VehicleStream::setLodBias(int bias) { gLodBias = std::clamp(bias, 0, 2); }
int VehicleStream::lodBias() { return gLodBias; }

ModelLod VehicleStream::pickLod(double distanceMetres, bool isPlayer) {
  if (gLodBias >= 1) {
    // 3.0.0 High preset simplification: keep 100% 3D models but drop to Mid/Far at tighter distance
    if (isPlayer) return distanceMetres < 20.0 ? ModelLod::Full : (distanceMetres < 60.0 ? ModelLod::Mid : ModelLod::Far);
    if (distanceMetres < 12.0) return ModelLod::Full;
    if (distanceMetres < 40.0) return ModelLod::Mid;
    return ModelLod::Far;
  }
  if (isPlayer) return distanceMetres < 45.0 ? ModelLod::Full : (distanceMetres < 120.0 ? ModelLod::Mid : ModelLod::Far);
  if (distanceMetres < 28.0) return ModelLod::Full;
  if (distanceMetres < 75.0) return ModelLod::Mid;
  return ModelLod::Far;
}

bool VehicleStream::isVehicleRecolorMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  if (lo == "paint" || lo == "bodypaint" || lo == "carpaint" || lo == "body_paint") return true;
  if (lo.find("unpainted") != std::string::npos || lo.find("glass") != std::string::npos || lo.find("chrome") != std::string::npos ||
      lo.find("rubber") != std::string::npos || lo.find("trim") != std::string::npos || lo.find("tire") != std::string::npos ||
      lo.find("tyre") != std::string::npos || lo.find("wheel") != std::string::npos || lo.find("interior") != std::string::npos ||
      lo.find("stripe") != std::string::npos || lo.find("police") != std::string::npos || lo.find("livery") != std::string::npos)
    return false;
  return lo.find("paint") != std::string::npos || lo.find("car_body") != std::string::npos || lo.find("mat_body") != std::string::npos;
}

bool VehicleStream::isHumanRecolorMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  return lo == "skin" || lo == "hair" || lo == "top" || lo == "bottom" || lo == "shoes" || lo == "accessory" || lo == "umbrellacanopy" ||
         lo.rfind("skin", 0) == 0 || lo.rfind("hair", 0) == 0 || lo.rfind("top", 0) == 0 || lo.rfind("bottom", 0) == 0 ||
         lo.rfind("shoes", 0) == 0 || lo.rfind("umbrella", 0) == 0;
}

bool VehicleStream::isDrivetrainHighlightMaterial(const std::string& name) {
  const std::string lo = toLower(name);
  return lo.find("glow") != std::string::npos || lo.find("synchro") != std::string::npos || lo.find("clutch") != std::string::npos ||
         lo.find("band") != std::string::npos || lo.find("active") != std::string::npos || lo.find("gear") != std::string::npos;
}

std::string VehicleStream::carAssetId(std::string_view carModelId) {
  if (carModelId.empty()) return "passat3bg";
  if (carModelId == "passat3bg") return "passat3bg";
  if (carModelId == "passat3b") return "passat3b";
  if (carModelId == "golf4") return "golf4";
  if (carModelId == "golf4v") return "golf4v";
  if (carModelId == "bora") return "bora";
  if (carModelId == "polo3") return "polo3";
  if (carModelId == "lupo") return "lupo";
  if (carModelId == "t4") return "t4";
  if (carModelId == "kastenwagen") return "kastenwagen";
  if (carModelId == "sharan") return "sharan";
  if (carModelId == "a3") return "a3";
  if (carModelId == "a4") return "a4";
  if (carModelId == "a4avant") return "a4avant";
  if (carModelId == "e39") return "e39";
  if (carModelId == "e39m5") return "e39m5";
  if (carModelId == "e39t") return "e39t";
  if (carModelId == "e38") return "e38";
  if (carModelId == "w202") return "w202";
  if (carModelId == "w210") return "w210";
  if (carModelId == "w140") return "w140";
  if (carModelId == "astrag") return "astrag";
  if (carModelId == "astragc") return "astragc";
  if (carModelId == "zafira") return "zafira";
  if (carModelId == "vectrab") return "vectrab";
  if (carModelId == "corsab") return "corsab";
  if (carModelId == "omegab") return "omegab";
  if (carModelId == "omegabc") return "omegabc";
  return std::string(carModelId);
}

std::string VehicleStream::fleetAssetId(std::string_view modelKind, std::string_view carBody) {
  if (modelKind == "car") return carAssetId(carBody);
  if (modelKind == "truckLight") return "box_truck_7t5";
  if (modelKind == "truck") return "box_truck_12t";
  if (modelKind == "truckHeavy") return "box_truck_26t";
  if (modelKind == "semi") return "semi_tractor";
  if (modelKind == "bus") return "bus_citaro";
  if (modelKind == "minibus") return "minibus_sprinter";
  if (modelKind == "tractor") return "tractor_fendt";
  if (modelKind == "motorcycle") return "motorcycle_650";
  if (modelKind == "tram") return "tram_ngt6c";
  if (modelKind == "plane") return "plane_c172";
  if (modelKind == "mobileCrane") return "mobile_crane";
  if (modelKind == "loaderCrane") return "loader_crane_truck";
  if (modelKind == "towerCrane") return "tower_crane";
  if (modelKind == "forklift") return "forklift_25";
  if (modelKind == "offroad_4x4" || modelKind == "offroad_6x6" || modelKind == "offroad_8x8") return std::string(modelKind);
  return "";
}

}  // namespace fs
