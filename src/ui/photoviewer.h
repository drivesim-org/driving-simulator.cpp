// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/photoviewer.ts @ v1.7.7
/**
 * Looking at a photo or a 360° panorama of a server (net/images.h) over
 * the game: a photo fills the screen (a pinch or the wheel zooms it, a drag
 * moves it); a panorama is put on the inside of a sphere and looked round in
 * by dragging, pinching, the wheel – or, on a phone, by turning it (the
 * gyroscope, when the player switches it on: iOS asks first).
 *
 * (the port's) The panorama is drawn with the game's own renderer (render/panorama.h, as the
 * reality view does), not by a renderer of its own: the game's frame calls render() while the
 * viewer is open, and the viewer's stage is transparent where the picture is.  What covers
 * the window under it (the big map) is hidden meanwhile – `cover`.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/js.h"
#include "engine/renderer.h"
#include "platform/dom.h"
#include "reality/panorama.h"

namespace fs {

struct ViewerOptions {
  /** the picture's address (a data: one for private pictures) */
  std::string url;
  bool pano = false;
  /** compass direction of the middle of a panorama / the photo, degrees (NaN unknown) */
  double heading = 0;
  /** a line under the picture */
  std::string caption;
  /** labels */
  std::string closeLabel;
  std::string gyroLabel;
  /** a delete button (own pictures, or the admin's) – null: none */
  std::function<void()> onDelete;
  std::string deleteLabel;
  std::function<void()> onClose;
  /** widest texture the graphics chip takes */
  int maxTexture = 4096;
  /** (the port's) a panorama is showing (true) or the viewer is gone (false): what lies over the 3D canvas steps aside */
  std::function<void(bool on)> cover;
};

/** The viewer as an overlay; `close()` takes it away (and gives back what it held). */
class PhotoViewer {
 public:
  explicit PhotoViewer(ViewerOptions o);
  ~PhotoViewer();
  PhotoViewer(const PhotoViewer&) = delete;
  PhotoViewer& operator=(const PhotoViewer&) = delete;

  dom::El node;
  void close();
  bool closed() const { return closed_; }
  /** a panorama is loaded and to be drawn */
  bool panoActive() const { return sphere_ && sphere_->active(); }
  /** the panorama, if one is showing, drawn into the stage's rectangle of `canvas` (each frame while open) */
  void render(Renderer& renderer, const dom::El& canvas);

  /** For the tests: 'loading' | 'shown' | 'failed' */
  const std::string& status() const { return status_; }
  /** the photo's zoom, the panorama's view (for the tests) */
  double zoomK() const { return view_.k; }
  const PanoramaView* sphere() const { return sphere_.get(); }

 private:
  ViewerOptions o_;
  dom::El stage_, statusNode_, photo_;
  std::unique_ptr<PanoramaView> sphere_;
  bool closed_ = false;
  bool covered_ = false;
  std::string status_ = "loading";
  struct View {
    double k = 1, x = 0, y = 0;
  } view_;
  /** the phone's turning, when on: its angles at the moment it was switched on, and now */
  struct Gyro {
    bool on = false;
    double a0 = JS_NAN, a = 0, b = 90;
  } gyro_;
  int orientListener_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  void applyPhoto();
  void zoomBy(double f);
  void setGyro(bool on, dom::El button);
  void loaded(bool ok);
};

}  // namespace fs
