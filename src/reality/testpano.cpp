// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/reality/testpano.ts @ v1.7.7
#include "reality/testpano.h"

#include <cmath>

#include "core/js.h"
#include "platform/canvas.h"
#include "spatial/grid.h"

namespace fs {

std::optional<plat::ChosenFile> makeTestPanorama(double lat, double lon, double heading) {
  const int W = 2048;
  const int H = 1024;
  Canvas c(W, H);
  Ctx2D g = c.getContext2D();
  if (!g) return std::nullopt;
  CanvasGradient sky = g.createLinearGradient(0, 0, 0, H / 2.0);
  sky.addColorStop(0, "#245fb5");
  sky.addColorStop(1, "#c4def7");
  g.fillStyle(sky);
  g.fillRect(0, 0, W, H / 2.0);
  CanvasGradient ground = g.createLinearGradient(0, H / 2.0, 0, H);
  ground.addColorStop(0, "#7d8a66");
  ground.addColorStop(1, "#3f4a36");
  g.fillStyle(ground);
  g.fillRect(0, H / 2.0, W, H / 2.0);
  g.textAlign("center");
  g.textBaseline("middle");
  // the middle of the picture looks towards `heading`
  for (int d = 0; d < 360; d += 15) {
    const double x = (std::fmod(std::fmod(d - heading + 180, 360.0) + 360, 360.0) / 360) * W;
    const bool main = d % 90 == 0;
    g.fillStyle(main ? "#ffcc00" : "#ffffff");
    g.fillRect(x - (main ? 3 : 1), H / 2.0 - (main ? 60 : 24), main ? 6 : 2, main ? 120 : 48);
    g.font(main ? "bold 110px sans-serif" : "28px sans-serif");
    g.fillText(main ? std::string(1, "NOSW"[d / 90]) : std::to_string(d), x, H / 2.0 - (main ? 130 : 48));
  }
  g.fillStyle("#ffffff");
  g.font("34px sans-serif");
  g.fillText("Test panorama – no real picture", W / 2.0, H * 0.78);
  const std::string url = c.toDataURL("image/jpeg", 0.9);
  const size_t comma = url.find(',');
  if (!startsWith(url, "data:image/jpeg;base64,") || comma == std::string::npos) return std::nullopt;
  plat::ChosenFile f;
  f.name = "testpano_" + toFixed(lat, 5) + "_" + toFixed(lon, 5) + "_h" + jsStr(jsRound(heading)) + ".jpg";
  f.type = "image/jpeg";
  f.bytes = base64Decode(url.substr(comma + 1));
  f.size = static_cast<double>(f.bytes.size());
  f.url = url;
  return f;
}

}  // namespace fs
