// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 4: "Save camera position. If i want to screenshot sometimes progress of building scene, i
 * want my camera on the same place where previous screenshot was."): saved views.
 *
 * A view is where the editor's camera stood – the eye, the way it looked, the field of view, which camera it was
 * (top, orbit, fly, walk) and how far away the place looked at lay – under a name, optionally with the hour of the
 * day the world is shown at.  It is kept
 *
 *   - **in the patch** – a `content` operation of kind `view` ({id, name, n, mode, x, y, z, yaw, pitch, fov, dist,
 *     hour}), so that it travels with the map: whoever opens the patch stands where its author stood; changing one
 *     writes it anew (the old one deleted), as a note – one step, undone like any other; or
 *   - **on the device** (plat::localStorage "fs.ed.views", by map): the player's own, in no patch.
 *
 * A game never applies a view: it is the editor's and the movie renderer's (a camera path's keyframes are views –
 * editor/tools/campath.h).  Free of the DOM.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/camera.h"
#include "editor/editor.h"
#include "patch/apply.h"
#include "patch/format.h"
#include "platform/json.h"
#include "world/world.h"

namespace fs::ed {

/** Where a camera stands: the eye, the heading (as a vehicle's yaw: 0 looks north, towards −z), the pitch (up positive) and the vertical field of view (degrees). */
struct CamPose {
  double x = 0, y = 0, z = 0;
  double yaw = 0;
  double pitch = 0;
  double fov = 50;
};

struct SavedView {
  /** "<patch id>:<its operation's id>" – '' while it is kept on the device (or is not kept yet) */
  std::string p;
  /** its own id ("v-…"), kept when it is overwritten: camera paths and scenes name it by this */
  std::string id;
  std::string name;
  /** its place in the list (ascending) */
  int n = 0;
  /** 'top' | 'orbit' | 'fly' | 'walk' */
  std::string mode = "orbit";
  CamPose pose;
  /** how far in front of the eye the place looked at lies (m) */
  double dist = 60;
  /** the hour of the day the world is shown at (0 … 24; −1: whatever it is) */
  double hour = -1;
  bool device = false;
};

Json viewJson(const SavedView& v);
/** false: not a view (no id, or its numbers are none) */
bool viewOf(const Json& j, SavedView& out);

/** The camera as a view, and a view put into the camera (the same picture again). */
SavedView viewOfCamera(const EditCamera& cam, const std::string& name);
void cameraToView(EditCamera& cam, const SavedView& v);

/** A name as it is kept: no control characters, trimmed, at most 60 characters' worth of bytes ('' stays ''). */
std::string cleanViewName(const std::string& name);
/** The file a view's picture is saved as: "view-<its name, as a file's name>.png". */
std::string viewFileName(const SavedView& v);

/** The views the patches of a set hold – without what a later operation deleted, of one id the later one –, in their order. */
std::vector<SavedView> readViews(const patch::PatchSet& set);
/** The views kept on the device for a map (its region; '' the site's own). */
std::vector<SavedView> deviceViews(const std::string& map);
void keepDeviceViews(const std::string& map, const std::vector<SavedView>& views);

/** Every view there is here: the patches' and the device's, in their order. */
std::vector<SavedView> allViews(const Editor& ed);
/**
 * A view saved: a new one (`v.id` empty: it gets one, and the last place in the list) or one overwritten (`v.id`
 * names it – its place and where it is kept stay unless `v.device` says otherwise).  In the patch: one step.
 * The id it has ('' : it has no name).
 */
std::string saveView(Editor& ed, SavedView v);
bool removeView(Editor& ed, const std::string& id);
/** One place up (−1) or down (+1) in the list.  False: it is at the end already. */
bool moveView(Editor& ed, const std::string& id, int by);

/**
 * The drive-check camera (§4.2 "Walk / drive check"): "Drive along the road here".  The course from the road nearest
 * (x, z) the way the camera looks (yaw as EditCamera's), in the right-hand lane, on through each junction to the road
 * that turns least (none beyond 120°, no road twice), `maxLen` metres at most; each point with the road's limit
 * (m/s; 50 km/h where it has none) and its metres from the start.  Empty: no road within 40 m.
 */
struct LaneRidePoint {
  double x = 0, y = 0, z = 0;
  double speed = 0;
  double m = 0;
};
std::vector<LaneRidePoint> laneCourse(World& world, double x, double z, double yaw, double maxLen = 1500);
/** Where the course is after `m` metres – the place, the heading as EditCamera's yaw, the limit there.  False: beyond its end. */
bool laneCourseAt(const std::vector<LaneRidePoint>& course, double m, double& x, double& y, double& z, double& yaw, double& speed);

}  // namespace fs::ed
