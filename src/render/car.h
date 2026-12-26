// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The cars you see: body shell, wheels, lights – and for the player's car the
 * complete cockpit (dashboard, instruments, steering wheel, gear lever,
 * handbrake, pedals, seats, door trims) plus the three mirrors.
 *
 * Car frame: origin on the ground below the middle of the wheelbase,
 * +X right, +Y up, -Z forward.  Left-hand drive.
 *
 * Everything is built from code: no model files, no textures other than the
 * ones drawn here on a canvas.
 *
 * Origin: src/render/car.ts @ v1.7.7
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/engine.h"
#include "platform/canvas.h"
#include "render/carBody.h"
#include "render/cardetail.h"
#include "render/caropen.h"
#include "render/fleet.h"
#include "render/instruments.h"
#include "engine/mirrors.h"

namespace fs {

class ExpVehicleRig;
enum class ModelLod : int;

struct CarVisualState : DashState {
  /** steering wheel angle in rad, + = clockwise / right */
  double steerWheel = 0;
  /** road wheel steer angles (rad, + = right) and spin angles (rad) FL, FR, RL, RR */
  std::vector<double> wheelSteer;
  std::vector<double> wheelSpin;
  /** wheel centre height above the car origin plane, per wheel */
  std::vector<double> wheelY;
  double clutch = 0;
  double brake = 0;
  double throttle = 0;
  double handbrakeLever = 0;
  bool braking = false;
  bool reversing = false;
  /** windscreen wiper stalk level: 0 = off, 1 = intermittent, 2 = normal, 3 = fast */
  int wiperLevel = 0;
};

/** What the vehicles carry on every side (2.1.3: the game's site – until 2.1.2 "maureranton.com", as in 1.7.7, on the bumpers only). */
inline const std::string LETTERING = "DriveSim.org";

struct CarExteriorOptions {
  /** null: COMPACT_DIMS.  (The car keeps pointing to them: they must live as long as it does.) */
  const CarDims* dims = nullptr;
  /** '': no number plates */
  std::string plate{};
  bool seeThroughGlass = false;
  bool roofSign = false;
  bool noMirrorHousings = false;
  /** lettering on the front and the rear bumper and along both flanks (2.1.3: the flanks too, and the traffic cars carry it as well) */
  std::string lettering{};
  /** own copies of the materials all cars share, for a car that changes them (see-through cabin) */
  bool ownMaterials = false;
  /**
   * 2.6 lane perf: the parts that draw alike merged into one mesh each (render/vehicleparts.h) – for the cars of the
   * traffic, which nothing takes apart: `solids` and `lampMeshes` then hold meshes that are no longer in the group
   */
  bool merged = false;
  /** 2.6 lane perf (part B): a merged car beyond this many metres drawn without its details (0: always with them) */
  double far = 0;
};

/** Body, wheels and lamps – everything a car shows from outside. */
class CarExterior {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  const CarDims& dims;
  const CarShell& shell;
  std::vector<std::shared_ptr<Group>> wheels;
  std::vector<std::shared_ptr<Group>> wheelSpinners;
  MaterialPtr paint;
  MaterialPtr glass;
  /** the opaque body and what is fixed to it (not wheels, glass, plates, lettering) */
  std::vector<std::shared_ptr<Mesh>> solids;
  /** the lamps as plain blocks (the finer model of render/cardetail.ts has its own, lit by the same materials) */
  std::vector<std::shared_ptr<Mesh>> lampMeshes;
  /** the plain front/rear number plates (hidden when CarDetail or an experimental GLB vehicle is active) */
  std::vector<std::shared_ptr<Mesh>> plateMeshes;
  MaterialPtr head;
  MaterialPtr tail;
  MaterialPtr reverse;
  MaterialPtr blinkL;
  MaterialPtr blinkR;
  /** the lettering's ink (null: the car carries none) – dark on light paint, light on dark */
  MaterialPtr ink;

  /** `color`: the paint, 0xRRGGBB */
  explicit CarExterior(int color, const CarExteriorOptions& opts = CarExteriorOptions());
  ~CarExterior();
  CarExterior(const CarExterior&) = delete;
  CarExterior& operator=(const CarExterior&) = delete;

  /** 2.7.0: Sync optional experimental 3D Blender GLB overlay (`paintHex < 0` keeps model livery). */
  bool syncExperimental(const std::string& assetId, ModelLod lod, int paintHex = -1);
  bool experimentalActive() const;
  ExpVehicleRig* expRig() const { return expRig_.get(); }

  void setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y);
  /** Apply coilover ride-height drop to the chassis while keeping wheels planted on the road. */
  void setBodyDropY(double dy);

  struct Lamps {
    bool low = false;
    bool high = false;
    bool brake = false;
    bool reverse = false;
    bool left = false;
    bool right = false;
  };
  void setLamps(const Lamps& o);

  /** Another paint (a car of the traffic taken anew from the pool): the lettering's ink follows it. */
  void setPaint(int color);
  /** 3.0.0: "primitive" graphics preset – minimal 2-box car + 4 basic wheels. */
  void setPrimitive(bool on);
  bool primitive() const { return primitive_; }

 private:
  /**
   * Lettering on both bumpers: a strip lying just in front of the flat nose
   * face (above the number plate) and of the tail face (below it), as wide as
   * the face allows.  Each strip is turned to its own side, so the text reads
   * left to right from in front as well as from behind.  (2.1.3: and one on
   * each flank, on the doors between the wheel arches, reading left to right
   * from that side – the playtest of 2.1.2 asked for the name on every side.)
   */
  void addLettering(const std::string& text, int paint, bool withHood = false, bool hasPlate = false);
  std::unique_ptr<ExpVehicleRig> expRig_;
  bool expHidden_ = false;
  double bodyDropY_ = 0.0;
  int paintHex_ = -1;
  bool primitive_ = false;
  std::shared_ptr<Group> primitiveGroup_;
};

// ---------------------------------------------------------------- cockpit ----

/**
 * The cabin gets little direct light and the scene has no bounce light; a
 * self-lit share keeps it readable instead of a black hole (what your eyes do
 * when they adapt).  `hex` is roughly the colour the part shows in daylight.
 */
MaterialPtr cabinMaterial(int hex, double shine = 0);

/** the door panels inside: their material's mesh, the same without them (null: there is nothing else), and each door's own (fl fr rl rr; null: none) */
struct DoorTrim {
  std::shared_ptr<Mesh> mesh;
  GeometryPtr rest;
  std::vector<GeometryPtr> doors;
};

/** The driving-school car with its interior and mirrors. */
class PlayerCar : public VehicleModel {
 public:
  // (root, eye – the driver's eye point in car coordinates, the seat position –, mirrors: render/fleet.h VehicleModel)
  CarExterior exterior;
  const std::shared_ptr<Group> cockpit = make<Group>();
  /** the centre display: its picture of a map, or the live map (setMapOnScreen) drawn into `mapCanvas` */
  const Canvas mapCanvas = Canvas(512, 288);
  const TexturePtr mapTexture = canvasTexture(mapCanvas);
  /** the door panels inside: their material's mesh, the same without them, and each door's own (fl fr rl rr) */
  std::vector<DoorTrim> doorTrim;

  /** (2.6 lane cars) `dims`: one of the real cars' bodies (render/carshapes.h), outside – the cabin stays the driving-school car's; null: the compact */
  explicit PlayerCar(const CarDims* dims = nullptr);
  PlayerCar(const PlayerCar&) = delete;
  PlayerCar& operator=(const PlayerCar&) = delete;

  /** The centre display's picture (a tap on it in the driver's seat: ui/screentap.ts). */
  Object3D* screenMesh() const;

  /** The live map on the centre display (true), or its still picture. */
  void setMapOnScreen(bool on);

  /**
   * How solid the cabin looks from the driver's seat: 1 = as built, smaller
   * values let the road show through dashboard, pillars, doors, roof, bonnet
   * and steering wheel (0.2 = strongly see-through).  Instruments, displays
   * and mirrors stay solid.  Seen from outside the car is always solid.
   *
   * The see-through parts are drawn as one layer: all of them first write
   * their depth only, then each is blended where it is the nearest of them.
   * So every pixel gets exactly one veil – no part shows through another, no
   * order to get wrong, nothing to flicker.  The controls in front (steering
   * wheel, stalks, levers) form a second layer of the same kind so that they
   * stand out against the dashboard behind them.
   */
  void setCabinOpacity(double opacity) override;

  void update(const CarVisualState& s, double dt, double now) override;

  /** The finer model, outside and in the cockpit (true), or the plain one. */
  void setDetail(bool on) override;
  void setPrimitive(bool on) override { exterior.setPrimitive(on); }

  /**
   * The doors, the bonnet and the tailgate (render/caropen.ts) – cut out of the body the first time this is asked for.
   */
  CarOpenings* openings();

  /** How far each part is open (fl fr rl rr bonnet boot, 0 … 1) – nothing is made while all of them are shut. */
  void setOpenings(const std::vector<double>& values);

  Mirror* instructorMirror() const override { return instructorMirror_.get(); }
  const ExpVehicleRig* experimentalRig() const override { return exterior.expRig(); }

  void dispose();

 private:
  std::shared_ptr<Mesh> screen_;
  std::shared_ptr<Group> displayGroup_;
  std::shared_ptr<Mesh> dialMesh_;
  TexturePtr screenStill_;
  InstrumentPanel panel_;
  const std::shared_ptr<Group> steering_ = make<Group>();
  const std::shared_ptr<Group> lever_ = make<Group>();
  const std::shared_ptr<Group> handbrake_ = make<Group>();
  std::vector<std::shared_ptr<Group>> pedals_;
  const std::shared_ptr<Group> stalk_ = make<Group>();
  /** the finer model of the "very high" graphics (render/cardetail.ts): made the first time it is asked for */
  std::unique_ptr<CarDetail> detail_;
  /** the doors, the bonnet and the tailgate as parts that open (render/caropen.ts): made the first time one opens */
  std::unique_ptr<CarOpenings> opener_;
  /** 2.7.3: own VehicleScreen adapter so EVERY PlayerCar instance (including real cars like passat3bg) gets live map & ScreenTap */
  std::unique_ptr<VehicleScreen> ownScreen_;
  /** Independent live driving-instructor rearview mirror (Zusatz-Innenspiegel) mounted on the passenger windshield. */
  std::unique_ptr<Mirror> instructorMirror_;
  bool instPrevCrewVis_ = false;
  bool instPrevExtVis_ = false;
  bool instPrevCockpitVis_ = false;
  bool instHidProc_ = false;
  bool insidePrevCrewVis_ = false;
  double leverX_ = 0;
  double leverZ_ = 0;
  double gate_ = 0;
  bool mapLive_ = false;
  bool expCockpitHidden_ = false;
  bool detailWanted_ = false;
  uint64_t expMirrorBuild_ = 0;
  Vector3 displayBasePos_;
  Euler displayBaseRot_;
  // ---- see-through cabin (setCabinOpacity) ----
  /** parts that turn see-through, each with a twin that only writes depth; layer 1 = the controls in front */
  struct Ghost {
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Mesh> twin;
    int layer = 0;
  };
  std::vector<Ghost> ghosts_;
  std::vector<MaterialPtr> ghostMaterials_;
  double cabinOpacity_ = 1;
  MaterialPtr depthOnly_;
  Vector3 tmp_;

  /** Register a part of the see-through cabin. */
  void ghost(const std::shared_ptr<Mesh>& mesh, int layer);
  bool seesFromInside(const Camera& camera);
};

}  // namespace fs
