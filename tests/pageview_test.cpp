// SPDX-License-Identifier: AGPL-3.0-only
// LINK: platform core
/**
 * The page seen without a browser (platform/native/pageview): style sheets matched and cascaded, the
 * boxes laid out (block, lines, flex, grid, absolute), written back to the page (getBoundingClientRect),
 * painted, and touched – a tap clicks, a finger scrolls, a field is typed into, a select chooses.  Then
 * the site's own sheets (web/css) over a page made like the game's menu.
 *
 *   tools/t.sh pageview_test [folder]   – with a folder: the pictures as PNG files there
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/pagecss.h"
#include "platform/native/pageview.h"
#include "platform/plat.h"

using namespace fs;
using dom::El;
using dom::el;

static void save(const pageview::Picture& p, const std::string& path) {
  const Canvas c(p.width, p.height);
  ImageData d;
  d.width = p.width;
  d.height = p.height;
  d.data.assign(p.rgba, p.rgba + static_cast<size_t>(p.width) * static_cast<size_t>(p.height) * 4);
  for (size_t i = 0; i < d.data.size(); i += 4) {
    const int a = d.data[i + 3];
    if (a > 0 && a < 255)
      for (int k = 0; k < 3; k++) d.data[i + static_cast<size_t>(k)] = static_cast<uint8_t>(std::min(255, d.data[i + static_cast<size_t>(k)] * 255 / a));
  }
  c.getContext2D().putImageData(d, 0, 0);
  assert(canvasNative::savePng(c, path));
  std::printf("  %s\n", path.c_str());
}

static const uint8_t* px(const pageview::Picture& p, int x, int y) { return p.rgba + (static_cast<size_t>(y) * static_cast<size_t>(p.width) + static_cast<size_t>(x)) * 4; }

static bool near(double a, double b, double eps = 0.6) { return std::abs(a - b) <= eps; }

static void tap(double x, double y, int64_t id = 7) {
  OverlayPointer p;
  p.id = id;
  p.x = x;
  p.y = y;
  p.type = "down";
  pageview::pointer(p, false);
  p.type = "up";
  pageview::pointer(p, false);
}

int main(int argc, char** argv) {
  const std::string out = argc > 1 ? argv[1] : "";
  plat::native::setViewport(400, 300, 1);
  const El view = el("canvas");
  view.id("view");
  const El ui = el("div");
  ui.id("ui");
  dom::body().append(view, ui);

  // --- selectors and the cascade --------------------------------------------------------------
  {
    pageview::useSheets({R"(
      :root { --gap: 6px; --accent: #ffcc00; }
      * { box-sizing: border-box; }
      html, body { margin: 0; height: 100%; }
      #ui { position: fixed; inset: 0; pointer-events: none; }
      #ui > * { pointer-events: auto; }
      .row { display: flex; gap: var(--gap); padding: 10px; }
      .row > .grow { flex: 1; }
      .row button { width: 60px; height: 44px; }
      .grid { display: grid; grid-template-columns: repeat(3, 1fr); gap: 4px; width: 304px; }
      .grid > :nth-child(2) { grid-column: span 2; }
      .abs { position: absolute; right: 8px; bottom: 8px; width: 50px; height: 20px; background: var(--accent); }
      .lines { width: 100px; font-size: 10px; line-height: 12px; }
      .hide:not(.keep) { display: none; }
      .scroll { height: 50px; overflow: auto; }
      .scroll div { height: 40px; }
      .panel:has(> .flag) { border: 2px solid red; }
      @media (max-width: 500px) { .wide-only { display: none; } }
    )"});
    const El row = el("div", "row");
    const El a = el("button", "", "A"), grow = el("div", "grow", "x"), b = el("button", "", "B");
    row.append(a, grow, b);
    const El grid = el("div", "grid");
    for (int i = 0; i < 4; i++) grid.append(el("div", "", std::to_string(i)));
    const El abs = el("div", "abs");
    const El lines = el("div", "lines", "one two three four five six seven eight nine ten");
    const El gone = el("div", "hide", "gone"), kept = el("div", "hide keep", "kept"), wide = el("div", "wide-only", "wide");
    const El scroll = el("div", "scroll");
    for (int i = 0; i < 5; i++) scroll.append(el("div", "", "item " + std::to_string(i)));
    const El panel = el("div", "panel");
    panel.append(el("span", "flag", "!"));
    ui.append(row, grid, abs, lines, gone, kept, wide, scroll, panel);
    pageview::layoutNow(400, 300);

    // flex: 10 px padding, the buttons 60 px, the middle takes the rest (400 - 20 - 120 - 12)
    dom::Rect r = a.getBoundingClientRect();
    assert(near(r.left, 10) && near(r.top, 10) && near(r.width, 60) && near(r.height, 44));
    r = grow.getBoundingClientRect();
    assert(near(r.left, 76) && near(r.width, 248));
    r = b.getBoundingClientRect();
    assert(near(r.left, 330));
    assert(near(row.getBoundingClientRect().height, 64));
    // grid: three columns of 98.67; the second item spans two
    r = grid.child(1).getBoundingClientRect();
    assert(near(r.left, 304.0 / 3 + 4 / 3.0 - 0.0, 1.5) && near(r.width, 2 * (296.0 / 3) + 4, 1));
    r = grid.child(2).getBoundingClientRect();
    assert(near(r.left, 0) && r.top > grid.child(0).getBoundingClientRect().top);
    // absolute: bottom right of the window (#ui is fixed and fills it)
    r = abs.getBoundingClientRect();
    assert(near(r.left, 400 - 8 - 50) && near(r.top, 300 - 8 - 20));
    // lines: the words wrap inside 100 px, 12 px a line
    r = lines.getBoundingClientRect();
    assert(r.height >= 24 && std::fmod(r.height, 12) < 0.01);
    // display: none, :not(), @media
    assert(gone.getBoundingClientRect().width == 0 && kept.getBoundingClientRect().width > 0 && wide.getBoundingClientRect().width == 0);
    // scrolling: 5 × 40 px in a box of 50 px
    assert(near(scroll.scrollHeight(), 200) && near(scroll.clientHeight(), 50));

    // a tap on a button clicks it; on nothing of the interface: not taken
    int clicks = 0;
    a.onclick([&clicks] { clicks++; });
    tap(40, 30);
    assert(clicks == 1);
    OverlayPointer p;
    p.id = 3;
    p.x = 200;
    p.y = 290;
    p.type = "down";
    assert(!pageview::pointer(p, false));
    assert(pageview::elementAt(40, 30) == a.handle());

    // a finger dragged up in the scrolling box scrolls it, and clicks nothing
    {
      const dom::Rect sr = scroll.getBoundingClientRect();
      int scrollClicks = 0;
      scroll.onclick([&scrollClicks] { scrollClicks++; });
      OverlayPointer d;
      d.id = 9;
      d.x = sr.left + 20;
      d.y = sr.top + 40;
      d.type = "down";
      assert(pageview::pointer(d, false));
      d.type = "move";
      d.y -= 30;
      pageview::pointer(d, false);
      d.type = "up";
      pageview::pointer(d, false);
      assert(scrollClicks == 0);
      assert(scroll.scrollTop() > 15);
      pageview::layoutNow(400, 300);
      assert(scroll.child(0).getBoundingClientRect().top < sr.top);
    }
    // the picture: the yellow box bottom right, transparent where nothing is
    const pageview::Picture pic = pageview::paint(400, 300, 1);
    assert(pic.rgba && pic.width == 400 && pic.height == 300);
    {
      const uint8_t* y = px(pic, 400 - 8 - 25, 300 - 8 - 10);
      assert(y[0] > 240 && y[1] > 180 && y[2] < 40 && y[3] == 255);
    }
    assert(px(pic, 200, 200)[3] == 0);
    if (!out.empty()) save(pic, out + "/pageview_basics.png");
    // the same again: not painted anew
    assert(pageview::paint(400, 300, 1).version == pic.version);
    ui.replaceChildren();
  }

  // --- grid areas by name (the stage menu's foot) -------------------------------------------------
  {
    pageview::useSheets({R"(
      * { box-sizing: border-box; }
      html, body { margin: 0; height: 100%; }
      #ui { position: fixed; inset: 0; }
      .foot { display: grid; width: 300px; grid-template-columns: minmax(0, 1fr) auto minmax(0, 1fr); grid-template-areas: 'kinds kinds kinds' 'place go mode'; gap: 10px; }
      .kinds { grid-area: kinds; height: 20px; }
      .go { grid-area: go; width: 40px; height: 40px; }
      .place { grid-area: place; height: 30px; }
      .mode { grid-area: mode; height: 30px; }
    )"});
    const El foot = el("div", "foot");
    const El go = el("div", "go"), place = el("div", "place"), mode = el("div", "mode"), kinds = el("div", "kinds");
    foot.append(place, go, mode, kinds);   // (not in the areas' order)
    ui.append(foot);
    pageview::layoutNow(400, 300);
    const dom::Rect k = kinds.getBoundingClientRect(), g = go.getBoundingClientRect(), p = place.getBoundingClientRect(), m = mode.getBoundingClientRect();
    assert(near(k.left, 0) && near(k.width, 300) && near(k.top, 0));
    assert(near(g.top, 30) && near(g.left, 130) && near(g.width, 40));
    assert(near(p.left, 0) && near(p.width, 120) && near(m.left, 180) && near(m.width, 120));
    // a round button that holds its picture in the middle (the stage menu's start: display grid, place-items center)
    pageview::useSheets({R"(
      #ui { position: fixed; inset: 0; }
      .go { display: grid; place-items: center; width: 84px; height: 84px; padding: 0; border: 0; border-radius: 50%; }
      .go svg { width: 44%; height: 44%; }
    )"});
    ui.replaceChildren();
    const El round = el("button", "go");
    const El pic = el("svg");
    pic.setAttribute("viewBox", "0 0 24 24");
    pic.innerHTML(R"(<path d="M8 5v14l11-7z" fill="currentColor"/>)");
    round.append(pic);
    ui.append(round);
    pageview::layoutNow(400, 300);
    const dom::Rect rr = round.getBoundingClientRect(), pr = pic.getBoundingClientRect();
    std::printf("  the round button: %.1f %.1f %.1f × %.1f, its picture %.1f %.1f %.1f × %.1f\n", rr.left, rr.top, rr.width, rr.height, pr.left, pr.top, pr.width, pr.height);
    assert(near(rr.width, 84) && near(rr.height, 84));
    assert(near(pr.width, 84 * 0.44) && near(pr.height, 84 * 0.44) && near(pr.left - rr.left, 84 * 0.28) && near(pr.top - rr.top, 84 * 0.28));
    ui.replaceChildren();
  }

  // --- forms: a field typed into, a check box, a select -------------------------------------------
  {
    const El field = el("input");
    field.type("text");
    const El box = el("input");
    box.type("checkbox");
    const El sel = el("select");
    for (const char* o : {"de", "en", "fr"}) {
      const El opt = el("option", "", o);
      opt.value(o);
      sel.append(opt);
    }
    sel.value("de");
    const El label = el("label", "", "tick");
    const El labelled = el("input");
    labelled.type("checkbox");
    label.prepend(labelled);
    ui.append(field, el("br"), box, el("br"), sel, el("br"), label);
    std::string typed;
    field.on("input", [&typed, field] { typed = field.value(); });
    std::string chosen;
    sel.on("change", [&chosen, sel] { chosen = sel.value(); });
    pageview::layoutNow(400, 300);
    dom::Rect r = field.getBoundingClientRect();
    tap(r.left + 5, r.top + r.height / 2);
    assert(pageview::wantsText());
    pageview::text("Kassel");
    pageview::key("Backspace", true);
    assert(typed == "Kasse");
    r = box.getBoundingClientRect();
    tap(r.left + r.width / 2, r.top + r.height / 2);
    assert(box.checked() && !pageview::wantsText());
    r = label.getBoundingClientRect();
    tap(r.right() - 3, r.top + r.height / 2);
    assert(labelled.checked());
    r = sel.getBoundingClientRect();
    tap(r.left + 5, r.top + r.height / 2);
    // the list of options over everything: the second row ("en")
    pageview::Picture pic = pageview::paint(400, 300, 1);
    if (!out.empty()) save(pic, out + "/pageview_select.png");
    const double listH = 3 * 48, top = (300 - listH) / 2;
    tap(200, top + 48 + 24);
    assert(chosen == "en");
    ui.replaceChildren();
  }

  // --- the site's own sheets over a page made as the game's menu is -------------------------------
  {
    plat::native::mount(plat::locationBase(), "web");
    pageview::install(view, plat::locationBase());
    const El o = el("div", "overlay");
    const El panel = el("div", "panel narrow");
    panel.innerHTML("<h1>DriveSim<span>:</span> Your Streets</h1><p>Practise the traffic rules on real streets.</p>");
    const El buttons = el("div", "buttons");
    const El go = el("button", "btn", "Drive");
    const El more = el("button", "btn ghost", "Settings");
    buttons.append(go, more);
    panel.append(buttons);
    o.append(panel);
    ui.append(o);
    plat::native::setViewport(390, 844, 1);
    pageview::layoutNow(390, 844);
    const dom::Rect pr = panel.getBoundingClientRect();
    std::printf("  the menu's panel: %.1f %.1f %.1f × %.1f\n", pr.left, pr.top, pr.width, pr.height);
    // the panel in the middle of the phone, inside it with the overlay's 16 px
    assert(pr.left >= 15.5 && pr.right() <= 390 - 15.5 && pr.top > 0 && pr.bottom() < 844);
    const dom::Rect gr = go.getBoundingClientRect();
    assert(gr.height >= 40 && gr.width > 40);
    int started = 0;
    go.onclick([&started] { started++; });
    double x, y;
    int h;
    assert(pageview::find("button", "Drive", x, y, h) && h == go.handle());
    tap(x, y);
    assert(started == 1);
    const pageview::Picture pic = pageview::paint(390, 844, 1);
    // the panel is the page's solid colour (#18222e), the overlay darkens the rest
    {
      const uint8_t* c = px(pic, static_cast<int>(pr.left + 8), static_cast<int>(pr.top + 8));
      assert(c[3] == 255 && c[0] < 40 && c[2] < 60);
    }
    if (!out.empty()) save(pic, out + "/pageview_menu.png");
    pageview::uninstall();
  }
  std::printf("pageview_test: ok\n");
  return 0;
}
