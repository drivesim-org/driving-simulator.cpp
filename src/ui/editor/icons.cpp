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
    // (lane B: several things selected – a dashed frame with a hand's arrow in it; the things here – a magnifying glass over lines)
    {"select", "<rect x='3' y='3' width='14' height='14' rx='1' stroke-dasharray='3 2.5'/><path d='M12 12l9 3-4 1.5L15.5 21 12 12z'/>"},
    {"copy", "<rect x='9' y='9' width='11' height='11' rx='2'/><path d='M5 15H4a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1h10a1 1 0 0 1 1 1v1'/><path d='M14.5 12v5M12 14.5h5'/>"},
    {"repeat", "<path d='M3 18h18' stroke-dasharray='2 3'/><circle cx='5' cy='12' r='2.2'/><circle cx='12' cy='12' r='2.2'/><circle cx='19' cy='12' r='2.2'/>"},
    {"rows", "<circle cx='6' cy='7' r='2'/><circle cx='12' cy='7' r='2'/><circle cx='18' cy='7' r='2'/><circle cx='6' cy='16' r='2'/><circle cx='12' cy='16' r='2'/><circle cx='18' cy='16' r='2'/>"},
    {"show", "<path d='M3 12s3.5-6 9-6 9 6 9 6-3.5 6-9 6-9-6-9-6z'/><circle cx='12' cy='12' r='2.5'/>"},
    {"kindBuilding", "<path d='M4 21V8l8-5 8 5v13'/><path d='M3 21h18M9 21v-5h6v5M9 11h.01M15 11h.01'/>"},
    {"kindPaint", "<path d='M5 21L9 3M19 21L15 3'/><path d='M12 4v3M12 10.5v3M12 17v3'/>"},
    {"hide", "<path d='M3 12s3.5-6 9-6 9 6 9 6-3.5 6-9 6-9-6-9-6z'/><circle cx='12' cy='12' r='2.5'/><path d='M4 4l16 16'/>"},
    {"lasso", "<path d='M12 4c5 0 9 2.5 9 6s-4 6-9 6-9-2.5-9-6 4-6 9-6z' stroke-dasharray='3 2.5'/><path d='M8 15c-2 1-2 4 1 6'/>"},
    {"alike", "<circle cx='7' cy='8' r='3'/><circle cx='17' cy='8' r='3'/><circle cx='12' cy='17' r='3'/>"},
    // (the kinds of thing that are placed)
    {"kindSign", "<circle cx='12' cy='8' r='5.5'/><path d='M12 13.5V22'/><path d='M9 8h6'/>"},
    {"kindLamp", "<path d='M8 22V6a4 4 0 0 1 4-4h5'/><path d='M14 2h6v3h-6z'/><path d='M15 8l-1 3M18 8v3M21 8l1 3'/>"},
    {"kindMirror", "<circle cx='12' cy='8' r='6'/><path d='M12 14v8'/><path d='M9 6c1-1.5 3-2 4.5-1.5'/>"},
    {"kindBollard", "<path d='M9 22V7a3 3 0 0 1 6 0v15'/><path d='M9 11h6M9 15h6'/><path d='M6 22h12'/>"},
    {"kindBench", "<path d='M3 9h18M3 13h18'/><path d='M4 16h16'/><path d='M6 16v5M18 16v5M6 9v7M18 9v7'/>"},
    {"kindBin", "<path d='M6 7h12l-1.5 14h-9L6 7z'/><path d='M4 7h16'/><path d='M10 4h4'/>"},
    {"kindTree", "<circle cx='12' cy='9' r='6.5'/><path d='M12 15.5V22'/><path d='M12 12l3-3'/>"},
    {"kindForest", "<path d='M7 3l4.5 7h-9L7 3z'/><path d='M7 10v4'/><path d='M16 6l5.5 9h-11L16 6z'/><path d='M16 15v6'/><path d='M3 21h18'/>"},
    {"kindCar", "<path d='M3 16v-3l2.5-5.5h13L21 13v3'/><path d='M3 13h18'/><path d='M3 16h18'/><circle cx='7.5' cy='17.5' r='1.8'/><circle cx='16.5' cy='17.5' r='1.8'/>"},
    {"list", "<path d='M3 6h8M3 11h5M3 16h6'/><circle cx='15.5' cy='12.5' r='4.5'/><path d='M19 16l3 3'/>"},
    {"patches", "<path d='M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8l-5-5z'/><path d='M14 3v5h5'/><path d='M9 13h6M9 17h6'/>"},
    {"rotate", "<path d='M20 12a8 8 0 1 1-2.4-5.7'/><path d='M20 4v5h-5'/>"},
    {"corner", "<path d='M4 20V8h12v12z' stroke-dasharray='2 2'/><path d='M4 20l6-14h10l-4 14z'/><circle cx='20' cy='4' r='2.2'/><path d='M16 6l2.5-1'/>"},
    {"move", "<path d='M12 3v18M3 12h18'/><path d='M9 6l3-3 3 3M9 18l3 3 3-3M6 9l-3 3 3 3M18 9l3 3-3 3'/>"},
    {"duplicate", "<rect x='9' y='9' width='11' height='11' rx='2'/><path d='M5 15H4a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1h10a1 1 0 0 1 1 1v1'/>"},
    {"delete", "<path d='M4 7h16'/><path d='M9 7V4h6v3'/><path d='M6 7l1 13h10l1-13'/><path d='M10 11v6M14 11v6'/>"},
    {"download", "<path d='M12 4v11'/><path d='M7 11l5 5 5-5'/><path d='M5 20h14'/>"},
    // (2.5, G5: three dots joined – the usual sign of "share")
    {"share", "<circle cx='18' cy='5' r='2.5'/><circle cx='6' cy='12' r='2.5'/><circle cx='18' cy='19' r='2.5'/><path d='M8.2 10.8l7.6-4.4'/><path d='M8.2 13.2l7.6 4.4'/>"},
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
    {"tickOff", "<rect x='4' y='4' width='16' height='16' rx='3'/>"},
    {"tickOn", "<rect x='4' y='4' width='16' height='16' rx='3'/><path d='M8 12.5l3 3 5-6.5'/>"},
    {"signal", "<rect x='8' y='2' width='8' height='20' rx='3'/><circle cx='12' cy='7' r='1.6'/><circle cx='12' cy='12' r='1.6'/><circle cx='12' cy='17' r='1.6'/>"},
    {"area", "<path d='M5 6l9-2 6 6-3 9-10 1-2-14z' stroke-dasharray='3 2.5'/>"},
    {"route", "<circle cx='6' cy='18' r='2.2'/><circle cx='18' cy='6' r='2.2'/><path d='M8 18h6a3 3 0 0 0 0-6h-4a3 3 0 0 1 0-6h6'/>"},
    {"note", "<path d='M5 4h14v11l-5 5H5V4z'/><path d='M14 20v-5h5'/><path d='M8 9h8M8 13h4'/>"},
    {"measure", "<path d='M3 16L16 3l5 5L8 21l-5-5z'/><path d='M7 12l2 2M10 9l2 2M13 6l2 2'/>"},
    {"snap", "<path d='M6 4v7a6 6 0 0 0 12 0V4h-4v7a2 2 0 0 1-4 0V4z'/><path d='M6 8h4M14 8h4'/>"},
    {"aerial", "<rect x='3' y='5' width='18' height='14' rx='2'/><path d='M3 15l5-5 4 4 3-3 6 6'/><circle cx='16' cy='9' r='1.4'/>"},
    // (lane B, R4: a parking area – a P in a square; a footpath – a walker's two footprints on a dashed way; the ground
    //  painted – a brush over a patch)
    {"parking", "<rect x='3' y='3' width='18' height='18' rx='3'/><path d='M9 17V7h4a3 3 0 0 1 0 6H9'/>"},
    {"path", "<path d='M4 21c3-4 1-7 5-10s9-3 11-8' stroke-dasharray='3 2.5'/><ellipse cx='8' cy='16' rx='1.4' ry='2.2'/><ellipse cx='14' cy='9' rx='1.4' ry='2.2'/>"},
    {"brush", "<path d='M3 21c2 0 4-1 4-3a2 2 0 0 0-4 0c0 1-.5 2-1 3z'/><path d='M7 15l10-10a2 2 0 0 1 3 3L10 18'/>"},
    {"fuel", "<path d='M5 21V5a2 2 0 0 1 2-2h6a2 2 0 0 1 2 2v16'/><path d='M3 21h14'/><path d='M7 7h6v4H7z'/><path d='M15 10l3 3v5a1.5 1.5 0 0 0 3 0V8l-3-3'/>"},
    {"play", "<path d='M7 4l12 8-12 8V4z'/>"},
    // (2.5, G1: a lesson – the learner's plate "L"; a test place – a yard with a cone on it)
    {"lesson", "<rect x='4' y='4' width='16' height='16' rx='2'/><path d='M10 8v8h5'/>"},
    {"yard", "<rect x='3' y='6' width='18' height='14' rx='1' stroke-dasharray='3 2'/><path d='M12 9l-3 8h6l-3-8z'/>"},
    {"pause", "<path d='M8 5v14M16 5v14' stroke-width='3'/>"},
    {"works", "<path d='M12 4l9 16H3L12 4z'/><path d='M12 10v5M12 17.5h.01'/>"},
    // --- lane A (R2): a road's structure ---
    // (its middle line bent, with points to pull; cut by scissors; two roads made one; two junctions made one; both directions one road; a new road)
    {"reshape", "<path d='M3 19c4-1 4-12 9-12s5 9 9 8'/><circle cx='3' cy='19' r='1.6'/><circle cx='12' cy='7' r='1.6'/><circle cx='21' cy='15' r='1.6'/>"},
    {"cut", "<circle cx='6' cy='7' r='3'/><circle cx='6' cy='17' r='3'/><path d='M8.5 8.5L20 18M8.5 15.5L20 6'/>"},
    {"join", "<path d='M3 12h7M14 12h7'/><path d='M10 8l4 4-4 4'/>"},
    {"weld", "<circle cx='12' cy='12' r='3'/><path d='M3 4l6.5 6M21 4l-6.5 6M12 15v6'/>"},
    {"merge", "<path d='M6 3v6c0 3 6 4 6 7v5M18 3v6c0 3-6 4-6 7'/>"},
    // (2.4, lane x – N2: a bridge – a deck on an arch over a road; a tunnel – a mouth in a hill)
    {"bridge", "<path d='M2 9h20'/><path d='M4 9v10M20 9v10'/><path d='M4 19c0-5 4-7 8-7s8 2 8 7'/><path d='M2 21h20'/>"},
    {"tunnel", "<path d='M2 20c2-9 6-15 10-15s8 6 10 15'/><path d='M7 20v-4a5 5 0 0 1 10 0v4'/><path d='M2 20h20'/>"},
    {"road", "<path d='M7 21L10 3M17 21L14 3'/><path d='M12 6v2M12 11v2M12 16v2'/>"},
    // (the section strip: the sides swapped, one side onto the other, a section pasted, the presets – a road across)
    {"swap", "<path d='M4 8h15l-4-4M20 16H5l4 4'/>"},
    {"mirror", "<path d='M12 3v18' stroke-dasharray='2 2'/><path d='M9 7L4 12l5 5V7zM15 7l5 5-5 5V7z'/>"},
    {"paste", "<rect x='5' y='4' width='14' height='17' rx='2'/><path d='M9 4V3h6v1M9 11h6M9 15h6'/>"},
    {"section", "<path d='M2 16h20M2 16v-3h4v3M18 16v-3h4v3M9 16v-1M12 16v-1M15 16v-1'/><path d='M6 13h12'/>"},
    // --- lane A (R2): end ---
    // --- 2.4, lane t: a track (two rails on sleepers), a stop (the H of Zeichen 224 on its pole), a line (stops on a route) ---
    {"rail", "<path d='M9 2L7 22M15 2l2 20'/><path d='M6 6h12M5.5 11h13M5 16h14M4.5 21h15'/>"},
    {"stop", "<circle cx='12' cy='8' r='6'/><path d='M12 14v8M9.5 5v6M14.5 5v6M9.5 8h5'/>"},
    {"line", "<circle cx='5' cy='18' r='2'/><circle cx='12' cy='10' r='2'/><circle cx='19' cy='5' r='2'/><path d='M6.6 16.6l3.8-5.2M13.7 8.9l3.6-2.6'/>"},
    // --- lane t: end ---
    // (2.5.0, lane z: a bus seen from the front – its windscreen, its lights, its wheels)
    {"bus", "<rect x='5' y='3' width='14' height='16' rx='2'/><path d='M5 11h14M7 15h1M16 15h1M7 19v2M17 19v2'/>"},
    // --- lane C (R3): a junction (crossroads), a zebra crossing, a crossing without markings, a hump, a build-out ---
    {"junction", "<path d='M9 3v6H3M15 3v6h6M9 21v-6H3M15 21v-6h6'/>"},
    {"zebra", "<path d='M3 5h18M3 19h18'/><path d='M5 8v8M9.5 8v8M14 8v8M18.5 8v8' stroke-width='2.6'/>"},
    {"crossing", "<path d='M3 5h18M3 19h18'/><path d='M5 8v8M19 8v8' stroke-dasharray='2 2'/><circle cx='12' cy='9' r='1.6'/><path d='M12 11v4M10 17l2-2 2 2'/>"},
    {"hump", "<path d='M2 17h5c2 0 3-6 5-6s3 6 5 6h5'/><path d='M2 20h20'/>"},
    {"buildout", "<path d='M3 4h18M3 20h7c1 0 2-1 2-3v-2c0-2 1-3 2-3h7'/><circle cx='16' cy='16' r='2'/>"},
    // --- lane C (R3): end ---
    // --- 2.3, lane A: the arrows on a lane, a stretch of a road, priority signs, right before left ---
    {"turnLeft", "<path d='M15 21v-8a4 4 0 0 0-4-4H5'/><path d='M9 5L5 9l4 4'/>"},
    {"turnStraight", "<path d='M12 21V4'/><path d='M7 9l5-5 5 5'/>"},
    {"turnRight", "<path d='M9 21v-8a4 4 0 0 1 4-4h6'/><path d='M15 5l4 4-4 4'/>"},
    {"stretch", "<path d='M3 12h18'/><path d='M7 7v10M17 7v10'/><path d='M3 9v6M21 9v6' stroke-dasharray='1.5 1.5'/>"},
    {"priority", "<path d='M12 2l10 10-10 10L2 12z'/><path d='M12 7l5 5-5 5-5-5z'/>"},
    {"rbl", "<path d='M12 3L22 20H2L12 3z'/><path d='M12 9v7M8.5 12.5h7'/>"},
    // --- 2.3, lane A: end ---
    // --- lane F (B3, B5): a box of collision (a wire cube), a post (a cylinder), an area filled, a stamp ---
    {"collision", "<path d='M4 8l8-4 8 4v8l-8 4-8-4z'/><path d='M4 8l8 4 8-4M12 12v8' stroke-dasharray='2 2'/>"},
    {"cylinder", "<ellipse cx='12' cy='6' rx='6' ry='2.5'/><path d='M6 6v12c0 1.4 2.7 2.5 6 2.5s6-1.1 6-2.5V6'/>"},
    {"fill", "<rect x='3' y='3' width='18' height='18' rx='2' stroke-dasharray='3 2'/><circle cx='8' cy='8' r='1.5'/><circle cx='16' cy='8' r='1.5'/><circle cx='8' cy='16' r='1.5'/><circle cx='16' cy='16' r='1.5'/>"},
    {"stamp", "<path d='M9 3h6v5l-1 4h-4L9 8z'/><path d='M4 15h16v3H4zM6 21h12'/>"},
    // --- lane F: end ---
    // --- lane G (B4): an imported model (a box on a turntable), the asset library (a box of things), the swap of a model ---
    {"kindModel", "<path d='M12 3l8 4v8l-8 4-8-4V7z'/><path d='M4 7l8 4 8-4M12 11v8'/><path d='M3 21h18'/>"},
    {"asset", "<rect x='3' y='8' width='18' height='13' rx='1'/><path d='M3 12h18M10 12v3h4v-3'/><path d='M7 8l2-5h6l2 5'/>"},
    // --- lane G: end ---
    // --- lane D (R6): the findings of the validation (a clipboard with a mark of warning), a fix (a spanner) ---
    {"findings", "<path d='M9 3h6v3H9z'/><path d='M9 4.5H6v16.5h12V4.5h-3'/><path d='M12 9.5v5'/><path d='M12 17.5h.01' stroke-width='3'/>"},
    {"fix", "<path d='M14.5 4.5a4.5 4.5 0 0 0-5.6 5.6L3.5 15.5l5 5 5.4-5.4a4.5 4.5 0 0 0 5.6-5.6l-2.9 2.9-2.6-.6-.6-2.6 3.1-2.7z'/>"},
    // (lane C, R5: the terrain – two peaks over the ground; a ramp – a slope with an arrow up it; the ground sunk under a road – a road over an arrow down)
    {"mountain", "<path d='M2 20l7-12 4 6 3-4 6 10z'/><path d='M7.5 10.5l1.5 1.5 1.5-1.5'/>"},
    {"ramp", "<path d='M3 20h18L3 12z'/><path d='M8 11l5 2.5M13 13.5l-1.2-2.6M13 13.5l-2.8.4'/>"},
    {"sink", "<path d='M3 8h18M3 12h18'/><path d='M12 14v7M9 18l3 3 3-3'/>"},
    // --- lane D: end ---
    // --- lane H (N7): world rules (a globe with a ruler under it) ---
    {"rules", "<circle cx='12' cy='10' r='7'/><path d='M5 10h14M12 3c-2.5 2-2.5 12 0 14M12 3c2.5 2 2.5 12 0 14'/><path d='M3 21h18M7 21v-2M11 21v-2M15 21v-2M19 21v-2'/>"},
    // --- lane H: end ---
    // --- 2.4, lane e: a road text, zigzags, a driveway, the line shifted, the kerbs dragged, a sheet's grip ---
    {"roadText", "<path d='M3 3v18M21 3v18'/><path d='M8 17l4-10 4 10M9.6 13h4.8'/>"},
    {"zigzag", "<path d='M2 20h20'/><path d='M3 16l3-6 3 6 3-6 3 6 3-6 3 6'/>"},
    {"driveway", "<path d='M2 9h6l2 4h4l2-4h6'/><path d='M2 13h8M14 13h8'/><path d='M12 15v6M9.5 18.5L12 21l2.5-2.5'/>"},
    {"shift", "<path d='M12 3v18' stroke-dasharray='2 2'/><path d='M3 12h6M6 9l-3 3 3 3M21 12h-6M18 9l3 3-3 3'/>"},
    {"widen", "<path d='M3 3v18M21 3v18'/><path d='M6 12h12M9 9l-3 3 3 3M15 9l3 3-3 3'/>"},
    // --- lane e: end ---
    // 2.5 (lane nm): a map made in the editor – a folded map
    {"map", "<path d='M3 6l6-2 6 2 6-2v14l-6 2-6-2-6 2z'/><path d='M9 4v14M15 6v14'/>"},
    // --- 2.6 lane c: a camera (saved views), a framed picture, two pictures side by side (compare), a film strip ---
    {"camera", "<path d='M4 8h3l2-3h6l2 3h3v11H4z'/><circle cx='12' cy='13' r='3.5'/>"},
    {"picture", "<rect x='3' y='5' width='18' height='14' rx='1'/><path d='M3 16l5-5 4 4 3-3 6 5'/><circle cx='16' cy='9' r='1.3'/>"},
    {"compare", "<rect x='3' y='5' width='8' height='14' rx='1'/><rect x='13' y='5' width='8' height='14' rx='1' stroke-dasharray='3 2'/>"},
    {"movie", "<rect x='3' y='5' width='18' height='14' rx='1'/><path d='M7 5v14M17 5v14M3 9h4M3 15h4M17 9h4M17 15h4'/><path d='M10.5 9.5v5l4-2.5z'/>"},
    // --- end 2.6 lane c ---
    // --- 2.8.0: placed pedestrian ---
    {"person", "<circle cx='12' cy='5.5' r='2.5'/><path d='M12 8.5v6.5M8.5 11.5h7M12 15l-3 5.5M12 15l3 5.5'/>"},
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
