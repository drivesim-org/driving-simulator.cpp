// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/icons.h"

#include <cstring>

namespace fs::ed {

namespace {

struct Drawing {
  const char* name;
  const char* path;
};

// 24 × 24, drawn with a round pen of 2 (the stroke takes the button's colour)
const Drawing DRAWINGS[] = {
    {"close", "<path d='M6 6l12 12M18 6L6 18'/>"},
    {"undo", "<path d='M9 14L4 9l5-5'/><path d='M4 9h10a6 6 0 0 1 0 12h-3'/>"},
    {"redo", "<path d='M15 14l5-5-5-5'/><path d='M20 9H10a6 6 0 0 0 0 12h3'/>"},
    // from above: an eye looking down at a square of ground; from the side: the eye beside it
    {"viewTop", "<rect x='5' y='13' width='14' height='8' rx='1'/><path d='M12 3v7M9 7l3 3 3-3'/>"},
    {"viewSide", "<path d='M3 20h18'/><path d='M6 20v-7l5-4 5 4v7'/><path d='M21 6l-5 3M21 6h-4M21 6v4'/>"},
    {"add", "<path d='M12 5v14M5 12h14'/>"},
    {"layers", "<path d='M12 3l9 5-9 5-9-5 9-5z'/><path d='M3 12l9 5 9-5'/><path d='M3 16l9 5 9-5'/>"},
    {"changes", "<path d='M8 6h12M8 12h12M8 18h12'/><path d='M4 6h.01M4 12h.01M4 18h.01'/>"},
    {"more", "<path d='M5 12h.01M12 12h.01M19 12h.01' stroke-width='3'/>"},
    {"patches", "<path d='M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8l-5-5z'/><path d='M14 3v5h5'/><path d='M9 13h6M9 17h6'/>"},
    {"move", "<path d='M12 3v18M3 12h18'/><path d='M9 6l3-3 3 3M9 18l3 3 3-3M6 9l-3 3 3 3M18 9l3 3-3 3'/>"},
    {"duplicate", "<rect x='9' y='9' width='11' height='11' rx='2'/><path d='M5 15H4a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1h10a1 1 0 0 1 1 1v1'/>"},
    {"delete", "<path d='M4 7h16'/><path d='M9 7V4h6v3'/><path d='M6 7l1 13h10l1-13'/><path d='M10 11v6M14 11v6'/>"},
    {"download", "<path d='M12 4v11'/><path d='M7 11l5 5 5-5'/><path d='M5 20h14'/>"},
    {"upload", "<path d='M12 16V5'/><path d='M7 9l5-5 5 5'/><path d='M5 20h14'/>"},
    {"import", "<path d='M4 14v5a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-5'/><path d='M12 3v12'/><path d='M8 11l4 4 4-4'/>"},
    {"edit", "<path d='M4 20h4L19 9l-4-4L4 16v4z'/><path d='M13 7l4 4'/>"},
    {"goto", "<circle cx='12' cy='12' r='7'/><path d='M12 2v4M12 18v4M2 12h4M18 12h4'/><path d='M12 12h.01' stroke-width='3'/>"},
    {"rename", "<path d='M4 7V5h10v2M9 5v14M7 19h4'/><path d='M17 9v10M15 9h4M15 19h4'/>"},
    {"back", "<path d='M15 5l-7 7 7 7'/>"},
    {"left", "<path d='M14 6l-6 6 6 6'/>"},
    {"right", "<path d='M10 6l6 6-6 6'/>"},
    {"up", "<path d='M6 14l6-6 6 6'/>"},
    {"down", "<path d='M6 10l6 6 6-6'/>"},
    {"check", "<path d='M5 12l5 5 9-10'/>"},
    {"signal", "<rect x='8' y='2' width='8' height='20' rx='3'/><circle cx='12' cy='7' r='1.6'/><circle cx='12' cy='12' r='1.6'/><circle cx='12' cy='17' r='1.6'/>"},
    {"area", "<path d='M5 6l9-2 6 6-3 9-10 1-2-14z' stroke-dasharray='3 2.5'/>"},
    {"route", "<circle cx='6' cy='18' r='2.2'/><circle cx='18' cy='6' r='2.2'/><path d='M8 18h6a3 3 0 0 0 0-6h-4a3 3 0 0 1 0-6h6'/>"},
    {"note", "<path d='M5 4h14v11l-5 5H5V4z'/><path d='M14 20v-5h5'/><path d='M8 9h8M8 13h4'/>"},
    {"measure", "<path d='M3 16L16 3l5 5L8 21l-5-5z'/><path d='M7 12l2 2M10 9l2 2M13 6l2 2'/>"},
    {"aerial", "<rect x='3' y='5' width='18' height='14' rx='2'/><path d='M3 15l5-5 4 4 3-3 6 6'/><circle cx='16' cy='9' r='1.4'/>"},
    {"fuel", "<path d='M5 21V5a2 2 0 0 1 2-2h6a2 2 0 0 1 2 2v16'/><path d='M3 21h14'/><path d='M7 7h6v4H7z'/><path d='M15 10l3 3v5a1.5 1.5 0 0 0 3 0V8l-3-3'/>"},
    {"play", "<path d='M7 4l12 8-12 8V4z'/>"},
    {"pause", "<path d='M8 5v14M16 5v14' stroke-width='3'/>"},
    {"works", "<path d='M12 4l9 16H3L12 4z'/><path d='M12 10v5M12 17.5h.01'/>"},
};

}  // namespace

const char* iconPath(const std::string& name) {
  for (const Drawing& d : DRAWINGS)
    if (name == d.name) return d.path;
  return "";
}

dom::El icon(const std::string& name) {
  const dom::El span = dom::el("span", "ed-icon");
  span.setAttribute("aria-hidden", "true");
  span.dataset("icon", name);
  span.innerHTML(std::string("<svg viewBox='0 0 24 24' width='24' height='24' fill='none' stroke='currentColor' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>") +
                 iconPath(name) + "</svg>");
  return span;
}

dom::El iconButton(const std::string& cls, const std::string& iconName, const std::string& words, const std::string& title, std::function<void()> run) {
  const dom::El b = dom::el("button", "ed-btn " + cls);
  b.type("button");
  if (!iconName.empty()) b.append(icon(iconName));
  if (!words.empty()) b.append(dom::el("span", "ed-words", words));
  const std::string& says = title.empty() ? words : title;
  if (!says.empty()) {
    b.title(says);
    if (words.empty()) b.setAttribute("aria-label", says);
  }
  b.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  b.onclick([run = std::move(run)](dom::Event& e) {
    e.stopPropagation();
    if (run) run();
  });
  return b;
}

}  // namespace fs::ed
