// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui reality render engine game world geo sim i18n core platform
/**
 * The reality view: reading the metadata of picture files, placing the player's
 * own pictures, understanding the answers of the imagery services (recorded
 * answers in tests/fixtures/reality, no network) – tests/reality/reality.test.ts
 * of 1.7.7 (its indexing tool, tools/panos, is not part of the game) – and the
 * panel itself on the native page: services asked, pictures ranked and shown,
 * own files taken over, a drawn test panorama.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "core/date.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "reality/imagemeta.h"
#include "reality/local.h"
#include "reality/providers.h"
#include "reality/testpano.h"
#include "reality/types.h"
#include "ui/reality.h"

using namespace fs;

namespace {

void near(double a, double b, double eps, const char* what) {
  if (!(std::fabs(a - b) <= eps)) {
    std::fprintf(stderr, "%s: %.9f is not %.9f ± %g\n", what, a, b, eps);
    assert(false);
  }
}

Json fixture(const std::string& name) {
  std::ifstream f("tests/fixtures/reality/" + name);
  assert(f && "a fixture of tests/fixtures/reality");
  std::stringstream ss;
  ss << f.rdbuf();
  Json j;
  assert(Json::parse(ss.str(), j));
  return j;
}

std::string fixtureText(const std::string& name) {
  std::ifstream f("tests/fixtures/reality/" + name);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

using V = std::vector<uint8_t>;

void push(V& b, std::string_view s) { b.insert(b.end(), s.begin(), s.end()); }

/** EXIF block: position 51°15'19.044" N, 9°24'39.96" E, looking 123.5°, taken 2023-09-29 17:22:02. */
V exifBlock(bool le, bool south = false) {
  V b;
  const auto u16 = [&](uint32_t v) {
    if (le) b.insert(b.end(), {uint8_t(v & 255), uint8_t(v >> 8)});
    else b.insert(b.end(), {uint8_t(v >> 8), uint8_t(v & 255)});
  };
  const auto u32 = [&](uint32_t v) {
    if (le) b.insert(b.end(), {uint8_t(v & 255), uint8_t((v >> 8) & 255), uint8_t((v >> 16) & 255), uint8_t(v >> 24)});
    else b.insert(b.end(), {uint8_t(v >> 24), uint8_t((v >> 16) & 255), uint8_t((v >> 8) & 255), uint8_t(v & 255)});
  };
  const auto entry = [&](uint32_t tag, uint32_t type, uint32_t count, uint32_t value) {
    u16(tag);
    u16(type);
    u32(count);
    u32(value);
  };
  const auto inl = [&](uint32_t tag, char c) {
    u16(tag);
    u16(2);
    u32(2);
    b.insert(b.end(), {uint8_t(c), 0, 0, 0});
  };
  if (le) b.insert(b.end(), {0x49, 0x49});
  else b.insert(b.end(), {0x4d, 0x4d});
  u16(42);
  u32(8);
  u16(2);
  entry(0x8769, 4, 1, 38);
  entry(0x8825, 4, 1, 76);
  u32(0);
  u16(1);
  entry(0x9003, 2, 20, 56);
  u32(0);
  push(b, "2023:09:29 17:22:02");
  b.push_back(0);
  u16(5);
  inl(1, south ? 'S' : 'N');
  entry(2, 5, 3, 142);
  inl(3, 'E');
  entry(4, 5, 3, 166);
  entry(17, 5, 1, 190);
  u32(0);
  for (auto [n, d] : std::vector<std::pair<uint32_t, uint32_t>>{{51, 1}, {15, 1}, {19044, 1000}, {9, 1}, {24, 1}, {3996, 100}, {247, 2}}) {
    u32(n);
    u32(d);
  }
  assert(b.size() == 198);
  return b;
}

std::string XMP(const std::string& extra = "") {
  return std::string(R"(<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?><x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">)") +
         R"(<rdf:Description rdf:about="" xmlns:GPano="http://ns.google.com/photos/1.0/panorama/" GPano:ProjectionType="equirectangular" GPano:UsePanoramaViewer="True" )" +
         R"(GPano:FullPanoWidthPixels="8192" GPano:FullPanoHeightPixels="4096" GPano:CroppedAreaImageWidthPixels="8192" GPano:PoseHeadingDegrees="271.5")" + extra +
         R"(/></rdf:RDF></x:xmpmeta><?xpacket end="w"?>)";
}

struct JpegParts {
  V exif{};
  std::string xmp{};
  bool xmpFirst = false;
  int width = 0, height = 0;
};

V jpeg(const JpegParts& parts) {
  V out = {0xff, 0xd8};
  const auto segment = [&out](uint8_t marker, const V& body) {
    const size_t n = body.size() + 2;
    out.insert(out.end(), {0xff, marker, uint8_t((n >> 8) & 255), uint8_t(n & 255)});
    out.insert(out.end(), body.begin(), body.end());
  };
  V jfif;
  push(jfif, "JFIF");
  jfif.insert(jfif.end(), {0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
  segment(0xe0, jfif);
  const auto xmp = [&] {
    if (parts.xmp.empty()) return;
    V body;
    push(body, "http://ns.adobe.com/xap/1.0/");
    body.push_back(0);
    push(body, parts.xmp);
    segment(0xe1, body);
  };
  if (parts.xmpFirst) xmp();
  if (!parts.exif.empty()) {
    V body;
    push(body, "Exif");
    body.insert(body.end(), {0, 0});
    body.insert(body.end(), parts.exif.begin(), parts.exif.end());
    segment(0xe1, body);
  }
  if (!parts.xmpFirst) xmp();
  segment(0xc0, {8, uint8_t(parts.height >> 8), uint8_t(parts.height & 255), uint8_t(parts.width >> 8), uint8_t(parts.width & 255), 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
  segment(0xda, {3, 1, 0, 2, 0x11, 3, 0x11, 0, 0x3f, 0});
  out.insert(out.end(), {0x12, 0x34, 0xff, 0xd9});
  return out;
}

std::string isoOf(double ms) {
  const DateFields f = utcFields(ms);
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds, f.milliseconds);
  return buf;
}

void pictureMetadata() {
  // JPEG with EXIF position, direction and date
  for (bool le : {true, false}) {
    const ImageMeta m = readImageMeta(jpeg({.exif = exifBlock(le), .width = 4000, .height = 3000}));
    assert(m.kind == "jpeg");
    assert(m.width == 4000 && m.height == 3000);
    near(m.lat, 51.25529, 1e-6, "latitude");
    near(m.lon, 9.4111, 1e-6, "longitude");
    near(m.heading, 123.5, 1e-9, "direction");
    assert(isoOf(m.time) == "2023-09-29T17:22:02.000Z");
    assert(!m.pano.has_value() && "EXIF alone does not say whether it is a panorama");
    assert(!looksLikePanorama(m) && "a 4:3 photograph is none");
  }
  near(readImageMeta(jpeg({.exif = exifBlock(true, true), .width = 10, .height = 10})).lat, -51.25529, 1e-6, "southern latitude");

  // photo-sphere XMP as written by street-view download tools
  const ImageMeta m = readImageMeta(jpeg({.xmp = XMP(), .width = 8192, .height = 4096}));
  assert(m.pano == true);
  near(m.heading, 271.5, 1e-9, "pose heading");
  assert(std::isnan(m.lat));
  assert(looksLikePanorama(m));
  const ImageMeta both = readImageMeta(jpeg({.exif = exifBlock(true), .xmp = XMP(), .width = 8192, .height = 4096}));
  near(both.heading, 271.5, 1e-9, "heading with both blocks");
  near(both.lat, 51.25529, 1e-6, "latitude with both blocks");
  const ImageMeta swapped = readImageMeta(jpeg({.exif = exifBlock(true), .xmp = XMP(), .xmpFirst = true, .width = 8192, .height = 4096}));
  near(swapped.heading, 271.5, 1e-9, "the pose wins whichever block comes first");
  near(swapped.lon, 9.4111, 1e-6, "longitude with the blocks swapped");
  const ImageMeta el = readImageMeta(jpeg(
      {.xmp = "<x:xmpmeta><rdf:Description><GPano:ProjectionType>equirectangular</GPano:ProjectionType><GPano:PoseHeadingDegrees>12</GPano:PoseHeadingDegrees><exif:GPSLatitude>51,15.3174N</exif:GPSLatitude><exif:GPSLongitude>9,24.666E</exif:GPSLongitude></rdf:Description></x:xmpmeta>",
       .width = 6000,
       .height = 3000}));
  assert(el.pano == true);
  assert(el.heading == 12);
  near(el.lat, 51.25529, 1e-5, "XMP latitude");
  near(el.lon, 9.4111, 1e-5, "XMP longitude");
  std::string cropped = XMP();
  cropped.replace(cropped.find("CroppedAreaImageWidthPixels=\"8192\""), 35, "CroppedAreaImageWidthPixels=\"3000\"");
  assert(readImageMeta(jpeg({.xmp = cropped, .width = 3000, .height = 1200})).pano == false);

  // the shape decides when the file is silent; PNG and WebP; damaged files
  const ImageMeta plain = readImageMeta(jpeg({.width = 16384, .height = 8192}));
  assert(!plain.pano.has_value());
  assert(looksLikePanorama(plain));
  ImageMeta s;
  s.width = 1920;
  s.height = 1080;
  assert(!looksLikePanorama(s));
  s.width = 800;
  s.height = 400;
  assert(!looksLikePanorama(s) && "too small to be one");
  s.width = 8000;
  s.height = 4000;
  s.pano = false;
  assert(!looksLikePanorama(s) && "metadata overrules the shape");

  const auto be32 = [](uint32_t v) { return V{uint8_t(v >> 24), uint8_t((v >> 16) & 255), uint8_t((v >> 8) & 255), uint8_t(v & 255)}; };
  const auto chunk = [&be32](std::string_view type, const V& body) {
    V c = be32(static_cast<uint32_t>(body.size()));
    push(c, type);
    c.insert(c.end(), body.begin(), body.end());
    c.insert(c.end(), {0, 0, 0, 0});
    return c;
  };
  V png = {0x89};
  push(png, "PNG\r\n");
  png.insert(png.end(), {0x1a, 0x0a});
  V ihdr = be32(6000);
  const V h = be32(3000);
  ihdr.insert(ihdr.end(), h.begin(), h.end());
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
  V itxt;
  push(itxt, "XML:com.adobe.xmp");
  itxt.insert(itxt.end(), {0, 0, 0, 0, 0});
  push(itxt, XMP());
  for (const V& c : {chunk("IHDR", ihdr), chunk("iTXt", itxt), chunk("eXIf", exifBlock(false)), chunk("IDAT", {1, 2, 3})}) png.insert(png.end(), c.begin(), c.end());
  const ImageMeta p = readImageMeta(png);
  assert(p.kind == "png" && p.width == 6000 && p.height == 3000 && p.pano == true);
  near(p.lon, 9.4111, 1e-6, "PNG eXIf longitude");

  const std::string xmp = XMP();
  const auto le32 = [](uint32_t v) { return V{uint8_t(v & 255), uint8_t((v >> 8) & 255), uint8_t((v >> 16) & 255), uint8_t(v >> 24)}; };
  const auto le24 = [](uint32_t v) { return V{uint8_t(v & 255), uint8_t((v >> 8) & 255), uint8_t((v >> 16) & 255)}; };
  V webp;
  push(webp, "RIFF");
  for (const V& part : {le32(0)}) webp.insert(webp.end(), part.begin(), part.end());
  push(webp, "WEBP");
  push(webp, "VP8X");
  for (const V& part : {le32(10), V{0x04, 0, 0, 0}, le24(8191), le24(4095)}) webp.insert(webp.end(), part.begin(), part.end());
  push(webp, "XMP ");
  for (const V& part : {le32(static_cast<uint32_t>(xmp.size()))}) webp.insert(webp.end(), part.begin(), part.end());
  push(webp, xmp);
  if (xmp.size() & 1) webp.push_back(0);
  const ImageMeta w = readImageMeta(webp);
  assert(w.kind == "webp" && w.width == 8192 && w.height == 4096 && w.pano == true && w.heading == 271.5);

  // truncated or foreign bytes never throw
  const V full = jpeg({.exif = exifBlock(true), .xmp = XMP(), .width = 8192, .height = 4096});
  for (size_t n = 0; n < full.size(); n += 7) readImageMeta(V(full.begin(), full.begin() + static_cast<long>(n)));
  assert(readImageMeta({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}).kind.empty());
  assert(readImageMeta({}).kind.empty());
}

void fileNames() {
  const Plausible inMap = [](double lat, double lon) { return lat > 51.2 && lat < 51.3 && lon > 9.3 && lon < 9.5; };
  const NameInfo a = parseFileName("panos/51.25529,9.41110.jpg");
  assert(a.id == "51.25529,9.41110" && a.lat == 51.25529 && a.lon == 9.4111 && std::isnan(a.heading));
  const NameInfo lonFirst = parseFileName("pano_9.41110_51.25529_h090.jpeg", inMap);
  assert(lonFirst.lat == 51.25529 && lonFirst.lon == 9.4111 && lonFirst.heading == 90);
  assert(parseFileName("streetview 51.2553 9.4110 heading=271.5.png").heading == 271.5);
  const NameInfo still = parseFileName("C/CA/CAoSLEFGMVFpcE1fabcdefghijk_090.jpg");
  assert(still.id == "CAoSLEFGMVFpcE1fabcdefghijk" && still.heading == 90 && std::isnan(still.lat));
  const NameInfo cam = parseFileName("IMG_20230929_172202.jpg");
  assert(cam.id == "IMG_20230929_172202" && std::isnan(cam.lat) && std::isnan(cam.heading));
  assert(std::isnan(parseFileName("DSC_0421.JPG").heading) && "a picture counter is no direction");
  assert(std::isnan(parseFileName("200.300,400.500.jpg").lat) && "numbers that cannot be coordinates");
}

void lists() {
  const std::vector<ListEntry> geo = parseList(
      R"({"type":"FeatureCollection","features":[{"type":"Feature","geometry":{"type":"Point","coordinates":[9.4111,51.25529]},"properties":{"pano_id":"CAoSLEFGMVFpcE1fabcdefghijk","date":"2023-09","heading":45}},{"type":"Feature","geometry":{"type":"LineString","coordinates":[]},"properties":{"pano_id":"x"}}]})");
  assert(geo.size() == 1);
  assert(geo[0].key == "caoslefgmvfpce1fabcdefghijk" && geo[0].lat == 51.25529 && geo[0].lon == 9.4111 && geo[0].heading == 45);
  assert(isoOf(geo[0].time).substr(0, 7) == "2023-09");

  const std::vector<ListEntry> arr = parseList(R"([{"filename":"a.jpg","lat":"51.2","lng":"9.4","yaw":10},{"file":"b.jpg","location":{"lat":51.21,"lng":9.41}},{"nothing":1}])");
  assert(arr.size() == 2 && arr[0].key == "a" && arr[0].lat == 51.2 && arr[0].lon == 9.4 && arr[1].key == "b" && arr[1].lat == 51.21 && arr[1].lon == 9.41);

  const std::vector<ListEntry> byId = parseList(R"({"panoramas":{"abcdefgh1234":{"latitude":51.3,"longitude":9.5,"rotation":180}}})");
  assert(byId.size() == 1 && byId[0].key == "abcdefgh1234" && byId[0].lat == 51.3 && byId[0].lon == 9.5 && byId[0].heading == 180);

  const std::vector<ListEntry> csv = parseList("pano_id;lat;lon;heading;date\n\"abc;def12345\";51,25;9,41;270;2022-05-01\nbroken;;;;\n");
  assert(csv.size() == 1 && csv[0].key == "abc;def12345" && csv[0].lat == 51.25 && csv[0].lon == 9.41 && csv[0].heading == 270);
  assert(parseList("file,latitude,longitude\nx.jpg,51.1,9.2").size() == 1);
  assert(parseList("{ not json").empty());
  assert(parseList("").empty());

  const NameInfo info = parseFileName("CAoSLEFGMVFpcE1fabcdefghijk_090.jpg");
  const auto hit = findInList(geo, "CAoSLEFGMVFpcE1fabcdefghijk_090.jpg", info);
  assert(hit && hit->key == geo[0].key && "matched by panorama id");
  assert(!findInList(geo, "other.jpg", parseFileName("other.jpg")));

  // metadata first, then the list, then the file name
  const auto meta = [](double lat = JS_NAN, double lon = JS_NAN, double heading = JS_NAN, double width = 8192, double height = 4096) {
    ImageMeta m;
    m.kind = "jpeg";
    m.width = width;
    m.height = height;
    m.lat = lat;
    m.lon = lon;
    m.heading = heading;
    return m;
  };
  const std::vector<ListEntry> list = parseList(R"([{"file":"pano1.jpg","lat":51.26,"lon":9.42,"heading":30}])");
  const StreetImage a = describeLocal({"dir/pano1.jpg", meta(51.25, 9.41, 200), "blob:a", std::nullopt}, list);
  assert(a.lat == 51.25 && a.lon == 9.41 && a.heading == 200 && a.pano && a.located && a.title == "pano1.jpg" && a.source == "local" && a.thumb == "blob:a");
  const StreetImage b = describeLocal({"dir/pano1.jpg", meta(), "blob:b", std::nullopt}, list);
  assert(b.lat == 51.26 && b.lon == 9.42 && b.heading == 30);
  const StreetImage c = describeLocal({"51.2700_9.4300_h45.jpg", meta(JS_NAN, JS_NAN, JS_NAN, 4000, 3000), "blob:c", std::nullopt}, list);
  assert(c.lat == 51.27 && c.lon == 9.43 && c.heading == 45 && !c.pano);
  const StreetImage d = describeLocal({"IMG_0001.jpg", meta(), "blob:d", std::string()}, list);
  assert(!d.located && std::isnan(d.lat) && d.thumb.empty() && "no position anywhere: to be pinned by hand");

  // the index of a self-hosted panos/ folder
  Json idx;
  assert(Json::parse(
      R"({"images":[{"file":"a b/pano 1.jpg","lat":51.25,"lon":9.41,"heading":90,"time":1700000000000,"pano":true},{"file":"../../etc/passwd.jpg","lat":1,"lon":1},{"file":"notes.txt"},{"file":"x.png","lat":null,"lon":null,"heading":null,"time":null,"pano":false}]})",
      idx));
  const std::vector<StreetImage> imgs = imagesFromIndex(idx, "https://example.org/panos/");
  assert(imgs.size() == 2);
  assert(imgs[0].url == "https://example.org/panos/a%20b/pano%201.jpg" && imgs[0].pano && imgs[0].located && imgs[0].heading == 90);
  assert(!imgs[1].located);
  assert(imagesFromIndex(Json(), "x/").empty());
}

void services() {
  // Panoramax
  {
    const std::vector<StreetImage> imgs = parsePanoramax(fixture("panoramax.json"));
    assert(imgs.size() == 3);
    const StreetImage& a = imgs[0];
    assert(a.source == "panoramax" && !a.pano && a.heading == 90 && a.licence == "CC BY-SA 4.0" && a.author == "example-contributor");
    near(a.lat, 51.2589382, 1e-9, "latitude");
    near(a.lon, 9.4106562, 1e-9, "longitude");
    assert(isoOf(a.time) == "2023-09-29T15:22:02.645Z");
    assert(endsWith(a.thumb, "/thumb.jpg") && endsWith(a.url, "/sd.jpg") && endsWith(a.full, ".jpg") && a.full != a.url);
    assert(a.page == "https://api.panoramax.xyz/#focus=pic&pic=" + a.id);
    assert(!imgs[1].pano && "a 74° lens is no panorama");
    assert(imgs[2].pano && "field of view 360° is one");
    Json bad;
    assert(Json::parse(R"({"features":[{"id":"x","geometry":{"coordinates":[9,51]}},7,null]})", bad));
    assert(parsePanoramax(bad).empty());
    assert(parsePanoramax(Json("nonsense")).empty());
  }
  // KartaView
  {
    const std::vector<StreetImage> imgs = parseKartaView(fixture("kartaview.json"));
    assert(imgs.size() == 4);
    const StreetImage& a = imgs[0];
    assert(a.source == "kartaview" && !a.pano && a.licence == "CC BY-SA 4.0" && a.author.empty());
    near(a.lat, 51.2556, 1e-3, "latitude");
    near(a.lon, 9.411, 1e-3, "longitude");
    assert(a.heading >= 0 && a.heading < 360);
    assert(utcFields(a.time).year == 2025);
    assert(startsWith(a.thumb, "https://") && startsWith(a.url, "https://") && startsWith(a.full, "https://"));
    assert(startsWith(a.page, "https://kartaview.org/details/") && endsWith(a.page, "/track-info"));
    assert(imgs[3].pano && "projection SPHERE");
    Json j;
    assert(Json::parse(R"({"result":{"data":[{"id":"1","lat":"x","lng":"9"}]}})", j) && parseKartaView(j).empty());
    assert(Json::parse(R"({"result":{"data":[{"id":"1","lat":"51","lng":"9","fileurlLTh":"http://insecure.example/x.jpg"}]}})", j) && parseKartaView(j).empty());
  }
  // Mapillary
  {
    const std::vector<StreetImage> imgs = parseMapillary(fixture("mapillary.json"));
    assert(imgs.size() == 2 && "the record without position is skipped");
    const StreetImage& a = imgs[0];
    assert(a.source == "mapillary" && !a.pano && a.author == "example-contributor" && a.licence == "CC BY-SA 4.0");
    assert(a.lat == 51.255302 && a.lon == 9.411061 && "the corrected position is preferred");
    assert(a.heading == 268.9 && "and so is the corrected direction");
    assert(a.time == 1690000000000);
    assert(endsWith(a.thumb, "256.jpg") && endsWith(a.url, "1024.jpg") && endsWith(a.full, "2048.jpg"));
    assert(a.page == "https://www.mapillary.com/app/?pKey=1000000000000001&focus=photo");
    assert(imgs[1].pano && imgs[1].heading == 15);
  }
  // requests stay small, anonymous and inside the limits
  const SearchArea area{51.25529, 9.4111, 80};
  const auto box = areaBox(area);
  near(metresBetween(box[1], box[0], box[1], box[2]), 160, 0.5, "width of the search box");
  near(metresBetween(box[1], box[0], box[3], box[0]), 160, 0.5, "height of the search box");
  const std::string px = panoramaxUrl(area);
  assert(startsWith(px, "https://api.panoramax.xyz/api/search?bbox=9.4") && endsWith(px, "&limit=60"));
  assert(kartaviewUrl(area) == "https://api.kartaview.org/2.0/photo/?lat=51.255290&lng=9.411100&radius=80&itemsPerPage=60");
  assert(endsWith(kartaviewUrl({51.25529, 9.4111, 5000}, 500), "radius=500&itemsPerPage=150"));
  const std::string mly = mapillaryUrl(area, "MLY|1|secret");
  assert(mly.find("access_token=MLY%7C1%7Csecret&") != std::string::npos);
  {
    const std::string bb = mly.substr(mly.find("bbox=") + 5, mly.find("&limit") - mly.find("bbox=") - 5);
    const std::vector<std::string> v = split(bb, ",");
    assert((jsNumber(v[2]) - jsNumber(v[0])) * (jsNumber(v[3]) - jsNumber(v[1])) < 0.01);
  }

  std::vector<plat::Request> calls;
  const auto fake = [&calls](std::string body, int status) {
    return [&calls, body, status](plat::Request q) -> Task<plat::Response> {
      calls.push_back(q);
      plat::Response r;
      r.status = status;
      r.body.assign(body.begin(), body.end());
      co_return r;
    };
  };
  SearchResult got = plat::native::wait(searchImages("kartaview", area, {.token = "", .fetch = fake(fixtureText("kartaview.json"), 200)}));
  assert(got.ok() && got.images.size() == 4);
  assert(calls[0].anonymous && "no cookies, no referrer");
  got = plat::native::wait(searchImages("mapillary", area, {.token = "", .fetch = fake("{}", 200)}));
  assert(got.error == "token" && "Mapillary is not asked without a token");
  assert(calls.size() == 1);
  got = plat::native::wait(searchImages("mapillary", area, {.token = "bad", .fetch = fake(R"({"error":{"message":"Invalid OAuth 2.0 Access Token","code":190}})", 400)}));
  assert(startsWith(got.error, "Invalid OAuth"));
  got = plat::native::wait(searchImages("panoramax", area, {.token = "", .fetch = fake("null", 503)}));
  assert(got.error == "HTTP 503");

  // links to the same place on the web
  const std::vector<PlaceLink> links = placeLinks(51.25529, 9.4111, -90);
  const std::vector<std::string> ids = {"kartaview", "mapillary", "panoramax", "google", "googlemaps", "googleearth", "osm"};
  assert(links.size() == ids.size());
  for (size_t i = 0; i < links.size(); i++) {
    assert(links[i].id == ids[i]);
    assert(startsWith(links[i].url, "https://") && links[i].url.find("51.255290") != std::string::npos && links[i].url.find("9.411100") != std::string::npos);
  }
  assert(links[0].url == "https://kartaview.org/map/@51.255290,9.411100,18z");
  assert(endsWith(links[3].url, "&heading=270"));
  assert(links[4].url.find("basemap=satellite") != std::string::npos && links[5].url.find(",270h,") != std::string::npos);
}

StreetImagePtr img(const std::string& id, double dNorth, double heading, bool pano = false, bool located = true) {
  auto i = std::make_shared<StreetImage>();
  i->id = id;
  i->lat = 51.25 + dNorth / 111320;
  i->lon = 9.41;
  i->heading = heading;
  i->pano = pano;
  i->title = id;
  i->located = located;
  return i;
}

void ranking() {
  const auto order = [](const std::vector<StreetImagePtr>& list, double heading = 0) {
    std::vector<std::string> out;
    for (const RankedImage& r : rankImages(list, 51.25, 9.41, heading)) out.push_back(r.image->id);
    return out;
  };
  assert((order({img("far", 60, 0), img("near", 10, 0)}) == std::vector<std::string>{"near", "far"}));
  assert((order({img("behind", 10, 180), img("ahead", 25, 5)}) == std::vector<std::string>{"ahead", "behind"}));
  assert((order({img("photo", 10, 0), img("pano", 14, JS_NAN, true)}) == std::vector<std::string>{"pano", "photo"}));
  assert((order({img("unplaced", 0, 0, false, false), img("placed", 30, 0)}) == std::vector<std::string>{"placed"}));
  near(rankImages({img("a", 50, 0)}, 51.25, 9.41, 0)[0].dist, 50, 0.01, "distance");
  assert(headingDiff(350, 10) == 20 && headingDiff(10, 350) == 20 && headingDiff(90, 270) == 180 && headingDiff(0, 0) == 0);
}

/** the panel on the native page: what a player meets */
void panel() {
  Settings settings;
  settings.lang = "en";
  settings.reality.kartaview = true;
  int closed = 0, saved = 0, aerial = 0;
  std::vector<std::string> asked;
  RealityHost host;
  host.settings = &settings;
  host.saveSettings = [&saved] { saved++; };
  host.close = [&closed] { closed++; };
  host.plausible = [](double lat, double lon) { return lat > 51 && lat < 52 && lon > 9 && lon < 10; };
  host.maxTexture = 8192;
  host.openAerial = [&aerial] { aerial++; };
  host.fetch = [&asked](plat::Request q) -> Task<plat::Response> {
    asked.push_back(q.url);
    plat::Response r;
    r.status = 200;
    const std::string body = startsWith(q.url, "https://api.kartaview.org/") ? fixtureText("kartaview.json") : fixtureText("panoramax.json");
    r.body.assign(body.begin(), body.end());
    co_return r;
  };
  const dom::El root = dom::el("div", "ui");
  dom::body().append(root);
  RealityPanel p(root, host);
  p.open({51.2556, 9.411, 90, "Teststraße"});
  plat::native::drain();
  assert(p.isOpen() && root.querySelector(".overlay.reality"));
  assert(root.querySelector(".rv-where").textContent() == "Teststraße · 51.25560, 9.41100");
  // KartaView was asked (it is switched on), the others not
  assert(asked.size() == 1 && startsWith(asked[0], "https://api.kartaview.org/2.0/photo/?lat=51.255600&lng=9.411000&radius=90"));
  assert(!root.querySelectorAll(".rv-thumb").empty() && "the pictures nearby are listed");
  assert(p.currentImage() && p.currentImage()->source == "kartaview" && "the best one is shown");
  const Json info = p.debugInfo();
  assert(info.at("found").at("kartaview").asNum() == 4);
  assert(info.at("status").at("kartaview").asStr() == tr("realityCount", "en", {{"n", 4}}));
  // the links: seven places on the web, and the map from above
  assert(root.querySelectorAll(".rv-links a").size() == 7);
  // Panoramax switched on: it is asked and saved
  const std::vector<dom::El> boxes = root.querySelectorAll(".rv-source input[type=checkbox]");
  assert(boxes.size() == 3);
  boxes[0].checked(true);
  dom::native::dispatch(boxes[0], "change");
  plat::native::drain();
  assert(settings.reality.panoramax && saved == 1);
  assert(asked.size() == 2 && startsWith(asked[1], "https://api.panoramax.xyz/api/search?bbox="));
  assert(p.debugInfo().at("found").at("panoramax").asNum() == 3);
  // Mapillary without a token: not asked, the player is told
  boxes[2].checked(true);
  dom::native::dispatch(boxes[2], "change");
  plat::native::drain();
  assert(asked.size() == 2);
  assert(p.debugInfo().at("status").at("mapillary").asStr() == tr("realityNeedToken", "en"));

  // own pictures: a located photograph, a panorama in a list's place, one without any position
  std::vector<plat::ChosenFile> files;
  const auto file = [&files](const std::string& name, const V& bytes) {
    plat::ChosenFile f;
    f.name = name;
    f.type = endsWith(name, ".json") ? "application/json" : "image/jpeg";
    f.bytes = bytes;
    f.size = static_cast<double>(bytes.size());
    f.url = "blob:" + name;
    files.push_back(f);
  };
  file("trip/51.25561_9.41101_h90.jpg", jpeg({.width = 4000, .height = 3000}));
  file("trip/sphere.jpg", jpeg({.xmp = XMP(), .width = 8192, .height = 4096}));
  const std::string list = R"([{"file":"sphere.jpg","lat":51.25562,"lon":9.41102}])";
  file("trip/positions.json", V(list.begin(), list.end()));
  file("trip/IMG_0001.jpg", jpeg({.width = 4000, .height = 3000}));
  plat::native::wait(p.importFiles(files));
  assert(p.ownImages().size() == 3 && "the list is no picture");
  assert(p.debugInfo().at("note").asStr() == tr("realityImported", "en", {{"n", 3}, {"p", 2}}));
  // the panorama of the list is the best match now (a few metres away, and one can turn round in it)
  assert(p.currentImage() && p.currentImage()->title == "sphere.jpg" && p.currentImage()->pano);
  assert(root.querySelector(".rv-group") && "the one without a place is listed apart");
  // pinned to where the car is
  StreetImagePtr loose;
  for (const StreetImagePtr& i : p.ownImages())
    if (!i->located) loose = i;
  assert(loose);
  for (const dom::El& b : root.querySelectorAll(".rv-thumb"))
    if (b.get("title").find("IMG_0001.jpg") != std::string::npos) b.click();
  plat::native::drain();
  assert(p.currentImage() == loose);
  const dom::El pin = root.querySelector(".rv-cap button");
  assert(pin && pin.textContent() == tr("realityPinHere", "en"));
  pin.click();
  assert(loose->located && loose->lat == 51.2556 && loose->heading == 90);
  // the same files again are not taken twice
  plat::native::wait(p.importFiles(files));
  assert(p.ownImages().size() == 3);
  // 2.4 (lane p): a picture dropped onto the panel (a desktop browser) is taken over as a chosen one
  {
    const dom::El panel = root.querySelector(".overlay.reality");
    const V dropped = jpeg({.width = 4000, .height = 3000});
    assert(plat::native::dropOn(panel.handle(), {{"51.25563_9.41103_h180.jpg", dropped}}));
    plat::native::drain();
    assert(p.ownImages().size() == 4 && "the dropped one is there");
    // (and again: the panel waits for the next drop)
    assert(plat::native::dropOn(panel.handle(), {{"51.25564_9.41104_h0.jpg", jpeg({.width = 4000, .height = 3000})}}));
    plat::native::drain();
    assert(p.ownImages().size() == 5);
  }

  // the map from above, and closing
  const std::vector<dom::El> ghost = root.querySelectorAll(".rv-side .buttons .btn.ghost");
  assert(!ghost.empty());
  ghost[0].click();
  assert(aerial == 1);
  root.querySelector(".rv-head .btn").click();
  assert(closed == 1);
  const dom::El gone = root.querySelector(".overlay.reality");
  p.close();
  assert(!p.isOpen() && !root.querySelector(".overlay.reality"));
  plat::native::drain();
  assert(!plat::native::dropOn(gone.handle(), {{"x.jpg", V()}}) && "a panel that went takes no drops");

  // the drawn test panorama: a 2:1 JPEG named after where it pretends to be
  const std::optional<plat::ChosenFile> test = makeTestPanorama(51.25529, 9.4111, 45);
  assert(test && test->name == "testpano_51.25529_9.41110_h45.jpg");
  const ImageMeta tm = readImageMeta(test->bytes);
  assert(tm.kind == "jpeg" && tm.width == 2048 && tm.height == 1024 && looksLikePanorama(tm));
  settings.reality.kartaview = false;
  settings.reality.panoramax = false;
  settings.reality.mapillary = false;
  p.open({51.25529, 9.4111, 0, ""});
  plat::native::wait(p.importFiles({*test}));
  // (the pictures taken over before are kept while the page is open)
  assert(p.currentImage() && p.currentImage()->title == test->name && p.currentImage()->pano);
  plat::native::drain();
  p.close();
}

}  // namespace

int main() {
  pictureMetadata();
  fileNames();
  lists();
  services();
  ranking();
  panel();
  std::puts("reality_test: ok");
  return 0;
}
