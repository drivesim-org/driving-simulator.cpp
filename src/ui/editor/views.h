// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 4): the panel "Views" of the world editor – the bar's camera button.
 *
 *  - **The camera**: from above, from the side, flying, walking (docs/EDITOR.md 4.2 – the last two are new).
 *  - **Save this view** under a name – in the patch (it travels with the map) or on this device – optionally with
 *    the hour of the day; each saved view: go there, take its picture, compare with its last picture, save here
 *    again (overwrite), up / down in the list, delete.
 *  - **Picture**: a PNG of what the camera shows, without the editor's screen, handed to the player as a file –
 *    of what is seen now, of one view, or of all views one after the other.  The same view gives the same picture
 *    again: that is what the request asks for.
 *  - **Compare**: the view's last picture blinks over the live picture from the same place – what changed since
 *    shows as what flickers.
 *
 * The camera's keyframes for a movie are these views (ui/editor/scene.h).
 */
#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "editor/camera.h"
#include "editor/editor.h"
#include "editor/tools/views.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/plat.h"

namespace fs::ed {

struct ViewsHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** the editor's camera (null: none yet) */
  std::function<EditCamera*()> camera;
  /**
   * A picture of what the camera shows, without the screen: `view` – go there first and wait until the world round
   * it is there (null: as it stands now).  `done`: the PNG file's bytes (empty: it could not be made).
   */
  std::function<void(const SavedView* view, std::function<void(Bytes png)> done)> shoot;
  /** the hour of the day the world shows now (0 … 24), and the world put to an hour */
  std::function<double()> hourNow;
  std::function<void(double hour)> setHour;
  /** where the picture to compare with is laid over the live one (the page's layer under the editor's screen) */
  std::function<dom::El()> overlay;
  /** words for the hint line */
  std::function<void(const std::string& words)> say;
  /** the drive-check camera: "Drive along the road here" begun (false: no road where the camera looks), stopped, running? */
  std::function<bool()> driveRoad;
  std::function<void()> stopRoad;
  std::function<bool()> drivingRoad;
};

class ViewsUi {
 public:
  explicit ViewsUi(ViewsHost host);

  /** The panel "Views". */
  void panel(const dom::El& into);
  /** The bar's button (a camera): opens the panel. */
  dom::El barButton(const std::function<void()>& open, bool on) const;

  /** The view of that id is where the camera stands now (and the world at its hour).  False: no such view. */
  bool goTo(const std::string& id);
  /** The camera as it stands saved as a new view; its id ('' : no name). */
  std::string saveNew(const std::string& name);
  /** A picture: of the view of that id, or ('' ) of what is seen now.  False: a picture is being made already. */
  bool picture(const std::string& id);
  /** Pictures of all views, one after the other.  How many were begun. */
  int pictureAll();
  /** The last picture of that view blinks over the live picture (the camera goes there); '' ends it. */
  void compare(const std::string& id);

  /** what the next view saved is kept in, and whether it keeps the hour */
  bool onDevice = false;
  bool withHour = false;
  /** the name typed */
  std::string typed;
  /** pictures still to be made, and how many of this run are done */
  std::vector<std::string> queue;
  int taken = 0;
  bool busy = false;
  /** the view whose last picture is laid over the live one ('' none) */
  std::string comparing;
  /** the last picture of a view (its id; "" what was seen): the file's bytes, kept while the game runs */
  std::unordered_map<std::string, Bytes> last;
  /** the files handed out so far (their names) */
  std::vector<std::string> files;

 private:
  const ViewsHost host;
  dom::El blink_;
  /** the views that have a last picture kept on the device (their ids) */
  std::vector<std::string> kept_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  void next();
  void took(const std::string& id, const SavedView* v, Bytes png);
  bool hasLast(const std::string& id) const;
  void showBlink(const Bytes& png);
};

}  // namespace fs::ed
