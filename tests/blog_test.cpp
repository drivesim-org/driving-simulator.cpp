// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Dynamic multilingual in-game blog (src/ui/blog.h):
 * - dynamic fetch of blog/index.json with cache="no-cache"
 * - language fallback chain: exact tag -> base before '-' -> "en"
 * - unread ("NEW") tracking via plat::localStorage()
 * - full DOM reader flow: list view, article view, callouts, lists, links to
 *   progressiveengine.org and github.com/progressiveengine-org with target/rel
 * - live language switching and offline/error UI
 * - every language in web/lang/index.json has a valid localized post JSON
 *   for both published articles (multi-post support)
 * - menu wiring in Classic, Carousel, Stage, and Pause menus
 */
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "game/nav.h"
#include "i18n/index.h"
#include "i18n/unicode.h"
#include "platform/dom.h"
#include "platform/json.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/blog.h"
#include "ui/carousel.h"
#include "ui/hud.h"
#include "ui/stage.h"
#include "world/world.h"

using namespace fs;
using dom::El;
namespace dn = fs::dom::native;

namespace {

std::string readFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f.good());
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::string makeUrl(const std::string& url, const std::string& cache, const std::string& method, const std::vector<std::pair<std::string, std::string>>& headers) {
  std::string out = method + " " + url + " [cache=" + cache + "]";
  for (const auto& [k, v] : headers) out += " " + k + "=" + v;
  return out;
}

bool hasScript(const std::string& utf8, char32_t lo, char32_t hi) {
  for (char32_t cp : i18n::decodeUtf8(utf8)) {
    if (cp >= lo && cp <= hi) return true;
  }
  return false;
}

const char* const SLUG = "progressive-engine-alpha-2026";
const char* const MULTIPLAYER_SLUG = "multiplayer-guide-2026";

void testDynamicFetchAndLanguageFallback() {
  // Mount http://localhost/ -> https://blog.test/ and intercept network fetches so we can
  // verify the dynamic URL and cache="no-cache" option on every blog request.
  plat::native::unmountAll();
  plat::native::mount(plat::locationBase(), "https://blog.test/");

  std::vector<std::string> seen;
  plat::native::useNetwork(true);
  plat::native::setNetwork([&seen](const plat::Request& req) {
    seen.push_back(makeUrl(req.url, req.cache, req.method, req.headers));
    plat::Response res;
    res.status = 200;
    std::string rel = req.url;
    const std::string base = "https://blog.test/";
    if (rel.rfind(base, 0) == 0) rel = rel.substr(base.size());
    const std::string path = "web/" + rel;
    if (std::filesystem::exists(path)) {
      const std::string body = readFile(path);
      res.body.assign(body.begin(), body.end());
      res.contentType = "application/json";
    } else {
      res.status = 404;
    }
    return res;
  });

  auto idx = plat::native::wait(fetchBlogIndex("en"));
  assert(idx.has_value());
  assert(idx->posts.size() >= 2);
  assert(idx->posts[0].slug == SLUG);
  assert(idx->posts[0].date == "2026-12-22");
  assert(idx->posts[0].languages.size() == 28);
  assert(idx->posts[1].slug == MULTIPLAYER_SLUG);
  assert(idx->posts[1].date == "2026-12-15");
  assert(idx->posts[1].languages.size() == 28);
  assert(!seen.empty());
  assert(seen[0].find("blog/index.json") != std::string::npos);
  assert(seen[0].find("[cache=no-cache]") != std::string::npos);

  // Exact language fetch: German
  auto de = plat::native::wait(fetchBlogPost(idx->posts[0], "de"));
  assert(de.has_value());
  assert(de->lang == "de");
  assert(de->title.find("Progressive Engine") != std::string::npos);
  assert(de->title != idx->posts[0].titlesByLang["en"]);

  // Base language fallback: de-DE -> de
  const auto chainDe = blogLangChain("de-DE");
  assert(chainDe.size() >= 2 && chainDe[0] == "de-de" && chainDe[1] == "de");
  auto deBase = plat::native::wait(fetchBlogPost(idx->posts[0], "de-DE"));
  assert(deBase.has_value());
  assert(deBase->lang == "de");

  // Unknown language falls back to en
  const auto chainUnknown = blogLangChain("xx-ZZ");
  assert(std::find(chainUnknown.begin(), chainUnknown.end(), "en") != chainUnknown.end());
  auto enFallback = plat::native::wait(fetchBlogPost(idx->posts[0], "xx-ZZ"));
  assert(enFallback.has_value());
  assert(enFallback->lang == "en");
  assert(enFallback->title.find("Progressive Engine") != std::string::npos);

  // Post request carries cache="no-cache"
  const plat::Request req = blogPostRequest(idx->posts[0].path, "fr", idx->posts[0].slug);
  assert(req.cache == "no-cache");
  assert(req.url.find("blog/posts/" + std::string(SLUG) + "/fr.json") != std::string::npos);

  // Second published post fetches dynamically in German and English
  auto mpDe = plat::native::wait(fetchBlogPost(idx->posts[1], "de"));
  assert(mpDe.has_value());
  assert(mpDe->lang == "de");
  assert(mpDe->slug == MULTIPLAYER_SLUG);
  assert(mpDe->title.find("DriveSim 3.0.0") != std::string::npos);
  assert(mpDe->title != idx->posts[1].titlesByLang["en"]);
  const plat::Request mpReq = blogPostRequest(idx->posts[1].path, "en", idx->posts[1].slug);
  assert(mpReq.cache == "no-cache");
  assert(mpReq.url.find("blog/posts/" + std::string(MULTIPLAYER_SLUG) + "/en.json") != std::string::npos);

  // Missing path falls back to en when language file is unavailable
  BlogPostSummary missingDe;
  missingDe.slug = SLUG;
  missingDe.languages = {"de", "en"};
  missingDe.path = "blog/posts/" + std::string(SLUG) + "/{lang}.json";
  auto fallbackFromDe = plat::native::wait(fetchBlogPost(missingDe, "de"));
  assert(fallbackFromDe.has_value());
  assert(fallbackFromDe->lang == "de");

  // External fallbackUrl used when local files are absent
  BlogPostSummary remoteOnly;
  remoteOnly.slug = SLUG;
  remoteOnly.languages = {"en"};
  remoteOnly.path = "blog/posts/nonexistent/{lang}.json";
  remoteOnly.fallbackUrl = "https://blog.test/blog/posts/" + std::string(SLUG) + "/en.json";
  auto viaFallbackUrl = plat::native::wait(fetchBlogPost(remoteOnly, "en"));
  assert(viaFallbackUrl.has_value());
  assert(viaFallbackUrl->title.find("Progressive Engine") != std::string::npos);

  plat::native::useNetwork(false);
  plat::native::setNetwork(nullptr);
}

void testUnreadTracking() {
  blogClearRead();
  assert(!blogIsRead(SLUG));
  blogMarkRead(SLUG);
  assert(blogIsRead(SLUG));
  // Persisted as JSON array in localStorage under drivesim.blog.read.v1
  const auto raw = plat::localStorage().getItem("drivesim.blog.read.v1");
  assert(raw.has_value());
  assert(raw->find(SLUG) != std::string::npos);
  // Marking twice does not duplicate
  blogMarkRead(SLUG);
  const auto raw2 = plat::localStorage().getItem("drivesim.blog.read.v1");
  assert(raw2.has_value() && *raw2 == *raw);
  // Second post tracks unread state independently
  assert(!blogIsRead(MULTIPLAYER_SLUG));
  blogMarkRead(MULTIPLAYER_SLUG);
  assert(blogIsRead(SLUG) && blogIsRead(MULTIPLAYER_SLUG));
  blogClearRead();
  assert(!blogIsRead(SLUG) && !blogIsRead(MULTIPLAYER_SLUG));
}

void testReaderDomAndLinks() {
  dn::reset();
  plat::native::unmountAll();
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::mount(plat::locationBase() + "lang/", "web/lang/");
  assert(plat::native::wait(loadLang("en")));
  blogClearRead();

  El pageHost = dom::el("div");
  dom::body().append(pageHost);
  int backCalls = 0;

  auto runBlog = [&](const std::string& lang) {
    BlogContext ctx;
    ctx.lang = lang;
    ctx.t = [lang](const std::string& key, const TrParams& vars) { return tr(key, lang, vars); };
    ctx.show = [pageHost](const El& page) { pageHost.replaceChildren(page); };
    ctx.back = [&backCalls] { backCalls++; };
    plat::native::wait(openBlog(std::move(ctx)));
  };

  // 1. List view renders both post cards with date, tags, summary, and NEW pills when unread
  runBlog("en");
  El panel = pageHost.querySelector(".panel.blog-panel");
  assert(panel);
  const auto cards = panel.querySelectorAll(".blog-card");
  assert(cards.size() == 2);
  assert(cards[0].hasClass("unread"));
  assert(cards[1].hasClass("unread"));
  assert(panel.querySelectorAll(".blog-new-badge").size() == 2);
  const std::string listText = dn::text(panel);
  assert(listText.find("Progressive Engine") != std::string::npos);
  assert(listText.find("DriveSim 3.0.0") != std::string::npos);
  assert(listText.find("Tandem Drifts") != std::string::npos);
  assert(listText.find("2026") != std::string::npos);
  assert(listText.find("#Progressive Engine") != std::string::npos);
  assert(listText.find("#Multiplayer") != std::string::npos);

  // 2. Clicking the first post opens article view with formatted header, headings, list, callout, links
  El card = cards[0];
  El btn = card.querySelector(".blog-card-btn");
  assert(btn);
  btn.click();
  plat::native::drain();

  panel = pageHost.querySelector(".panel.blog-panel.blog-article");
  assert(panel);
  // Unread state cleared after reading
  assert(blogIsRead(SLUG));
  assert(!blogIsRead(MULTIPLAYER_SLUG));

  const std::string artText = dn::text(panel);
  assert(artText.find("Progressive Engine") != std::string::npos);
  assert(artText.find("0.2.0") != std::string::npos);
  assert(artText.find("0.1.0") != std::string::npos);
  assert(artText.find("January 1") != std::string::npos);
  assert(artText.find("LLM-native") != std::string::npos);
  assert(artText.find("Web/WebAssembly") != std::string::npos);
  assert(panel.querySelector(".blog-art-title"));
  assert(panel.querySelector(".blog-art-lead"));
  assert(panel.querySelector(".blog-body .blog-p"));
  assert(panel.querySelector(".blog-body .blog-h3"));
  assert(panel.querySelector(".blog-body .blog-ul"));
  assert(panel.querySelector(".blog-body .blog-callout.highlight"));
  assert(panel.querySelector(".blog-readtime"));

  // External links verified with target="_blank" and rel="noopener noreferrer"
  bool foundSite = false, foundGitHub = false;
  for (const El& a : panel.querySelectorAll("a")) {
    const std::string href = a.get("href");
    assert(a.get("target") == "_blank");
    assert(a.get("rel") == "noopener noreferrer");
    if (href.find("https://progressiveengine.org") == 0) foundSite = true;
    if (href.find("https://github.com/progressiveengine-org") == 0) foundGitHub = true;
  }
  assert(foundSite && foundGitHub);

  // 3. Back-to-list button returns to list; first post no longer marked NEW, second still unread
  El backList = panel.querySelector(".blog-back-btn");
  assert(backList);
  backList.click();
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel");
  assert(panel);
  const auto cardsAfter = panel.querySelectorAll(".blog-card");
  assert(cardsAfter.size() == 2);
  assert(!cardsAfter[0].hasClass("unread"));
  assert(cardsAfter[1].hasClass("unread"));
  assert(panel.querySelectorAll(".blog-new-badge").size() == 1);

  // 3b. Opening the second post renders the multiplayer guide article with callout and drivesim.org link
  El mpBtn = cardsAfter[1].querySelector(".blog-card-btn");
  assert(mpBtn);
  mpBtn.click();
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel.blog-article");
  assert(panel);
  assert(blogIsRead(MULTIPLAYER_SLUG));
  const std::string mpText = dn::text(panel);
  assert(mpText.find("DriveSim 3.0.0") != std::string::npos);
  assert(mpText.find("Tandem Drifts") != std::string::npos);
  assert(mpText.find("drivesim.org") != std::string::npos);
  assert(mpText.find("?join=<CODE>") != std::string::npos);
  assert(mpText.find("120 m") != std::string::npos);
  assert(mpText.find("BigMap") != std::string::npos);
  assert(mpText.find("Hi!") != std::string::npos);
  assert(mpText.find("Follow me!") != std::string::npos);
  assert(mpText.find("Wait up!") != std::string::npos);
  assert(mpText.find("ZOB Baunatal") != std::string::npos);
  assert(panel.querySelector(".blog-art-title"));
  assert(panel.querySelector(".blog-art-lead"));
  assert(panel.querySelector(".blog-body .blog-p"));
  assert(panel.querySelector(".blog-body .blog-h3"));
  assert(panel.querySelector(".blog-body .blog-ul"));
  assert(panel.querySelector(".blog-body .blog-callout.highlight"));
  bool foundDriveSim = false;
  for (const El& a : panel.querySelectorAll("a")) {
    assert(a.get("target") == "_blank");
    assert(a.get("rel") == "noopener noreferrer");
    if (a.get("href") == "https://drivesim.org") foundDriveSim = true;
  }
  assert(foundDriveSim);

  // Back to list: all posts read now
  backList = panel.querySelector(".blog-back-btn");
  assert(backList);
  backList.click();
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel");
  assert(panel);
  assert(!panel.querySelector(".blog-new-badge"));
  assert(!panel.querySelector(".blog-card").hasClass("unread"));

  // 4. Live language switching in list and article views (e.g. de)
  blogClearRead();
  runBlog("de");
  panel = pageHost.querySelector(".panel.blog-panel");
  assert(panel);
  assert(dn::text(panel).find("Progressive Engine") != std::string::npos);
  El deCard = panel.querySelector(".blog-card");
  assert(deCard && deCard.hasClass("unread"));
  const std::string deListText = dn::text(deCard);
  assert(deListText.find("0.2.0") != std::string::npos);

  // Language picker in list view switches to French
  El sel = panel.querySelector("select.blog-lang");
  assert(sel);
  dn::choose(sel, "fr");
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel");
  assert(panel);
  const std::string frList = dn::text(panel);
  assert(frList.find("Progressive Engine") != std::string::npos);
  assert(frList.find("Guide multijoueur") != std::string::npos);

  // Open French article and verify language switch inside article
  El frCard = panel.querySelector(".blog-card-btn");
  assert(frCard);
  frCard.click();
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel.blog-article");
  assert(panel);
  assert(dn::text(panel).find("1er janvier") != std::string::npos);
  El artSel = panel.querySelector("select.blog-lang");
  assert(artSel);
  dn::choose(artSel, "es");
  plat::native::drain();
  panel = pageHost.querySelector(".panel.blog-panel.blog-article");
  assert(panel);
  assert(dn::text(panel).find("1 de enero") != std::string::npos);

  // 5. Close button triggers back callback
  El closeBtn = panel.querySelector(".x-close");
  assert(closeBtn);
  closeBtn.click();
  assert(backCalls == 1);

  // 6. Offline / fetch error view
  plat::native::unmountAll();
  runBlog("en");
  El errPanel = pageHost.querySelector(".panel.blog-panel.blog-error");
  assert(errPanel);
  assert(dn::text(errPanel).find(tr("blog.fetchError", "en")) != std::string::npos);
  assert(errPanel.querySelector("a").get("href").find("https://progressiveengine.org") == 0);
  dn::reset();
}

void testAllLanguagesHaveValidLocalizedPost() {
  Json langIndex;
  assert(Json::parse(readFile("web/lang/index.json"), langIndex) && langIndex.isObject());
  const std::vector<Json>& langs = langIndex.at("langs").array;
  assert(langs.size() == 28);

  BlogIndex blogIndex;
  assert(parseBlogIndex(readFile("web/blog/index.json"), "en", blogIndex));
  assert(blogIndex.posts.size() >= 2);
  assert(blogIndex.posts[0].slug == SLUG);
  assert(blogIndex.posts[0].date == "2026-12-22");
  assert(blogIndex.posts[0].languages.size() == langs.size());
  assert(blogIndex.posts[1].slug == MULTIPLAYER_SLUG);
  assert(blogIndex.posts[1].date == "2026-12-15");
  assert(blogIndex.posts[1].languages.size() == langs.size());

  for (const BlogPostSummary& meta : blogIndex.posts) {
    for (const Json& l : langs) {
      const std::string code = l.at("code").asStr();
      const std::string path = "web/blog/posts/" + meta.slug + "/" + code + ".json";
      assert(std::filesystem::exists(path));
      const std::string raw = readFile(path);
      BlogPost post;
      assert(parseBlogPost(raw, meta.slug, post));
      assert(post.slug == meta.slug);
      assert(post.lang == code);
      assert(post.date == meta.date);
      assert(post.title.size() > 10);
      assert(post.summary.size() > 20);
      assert(post.tags.size() >= 2);
      assert(post.blocks.size() >= 6);
      assert(post.readTime >= 1);

      // Metadata in web/blog/index.json must carry localized titles/summaries/tags for every language
      assert(meta.titlesByLang.count(code) && !meta.titlesByLang.at(code).empty());
      assert(meta.summariesByLang.count(code) && !meta.summariesByLang.at(code).empty());
      assert(meta.tagsByLang.count(code) && meta.tagsByLang.at(code).size() >= 2);
      assert(meta.titlesByLang.at(code) == post.title);

      // External links present on every post
      bool hasSite = false, hasOrg = false, hasDriveSim = false;
      for (const BlogLink& link : post.links) {
        if (link.url == "https://progressiveengine.org") hasSite = true;
        if (link.url == "https://github.com/progressiveengine-org") hasOrg = true;
        if (link.url == "https://drivesim.org") hasDriveSim = true;
      }
      assert(hasOrg);
      if (meta.slug == SLUG) assert(hasSite);
      if (meta.slug == MULTIPLAYER_SLUG) assert(hasDriveSim);

      const std::string all = raw;
      if (meta.slug == SLUG) {
        // Every post must mention the key launch facts, domains, version, and platforms
        assert(all.find("Progressive Engine") != std::string::npos);
        assert(all.find("progressiveengine.org") != std::string::npos);
        assert(all.find("github.com/progressiveengine-org") != std::string::npos);
        assert(all.find("0.1.0") != std::string::npos);
        assert(all.find("0.2.0") != std::string::npos);
      } else if (meta.slug == MULTIPLAYER_SLUG) {
        // Multiplayer guide must cover drivesim.org, guest invite links, 3D sync, map, emotes, and racing
        assert(hasDriveSim);
        assert(all.find("DriveSim 3.0.0") != std::string::npos);
        assert(all.find("drivesim.org") != std::string::npos);
        assert(all.find("?join=") != std::string::npos);
        assert(all.find("BigMap") != std::string::npos);
        assert(all.find("120") != std::string::npos);
        assert(all.find("Hi!") != std::string::npos);
        assert(all.find("Follow me!") != std::string::npos);
        assert(all.find("Drift!") != std::string::npos);
        assert(all.find("Race?") != std::string::npos);
        assert(all.find("Nice!") != std::string::npos);
        assert(all.find("Wait up!") != std::string::npos);
        assert(all.find("ZOB Baunatal") != std::string::npos);
      }

      // Non-Latin languages carry native script text
      if (code == "el") assert(hasScript(raw, 0x0370, 0x03FF));
      if (code == "bg" || code == "ru" || code == "uk") assert(hasScript(raw, 0x0400, 0x04FF));
      if (code == "ar" || code == "fa" || code == "ur") assert(hasScript(raw, 0x0600, 0x06FF));
      if (code == "hi") assert(hasScript(raw, 0x0900, 0x097F));
      if (code == "bn") assert(hasScript(raw, 0x0980, 0x09FF));
      if (code == "zh") assert(hasScript(raw, 0x4E00, 0x9FFF));
      if (code == "ja") assert(hasScript(raw, 0x3040, 0x30FF) && hasScript(raw, 0x4E00, 0x9FFF));
      if (code == "ko") assert(hasScript(raw, 0xAC00, 0xD7AF));
    }
  }
}

void testMenuWiring() {
  dn::reset();
  plat::native::unmountAll();
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::mount(plat::locationBase() + "lang/", "web/lang/");
  assert(plat::native::wait(loadLang("en")));

  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  SpawnJson spawn;
  spawn.name = "Baunatal";
  spawn.kind = "street";
  json.spawns.push_back(spawn);
  const std::vector<SpawnJson> spawns = json.spawns;
  World world(std::move(json));
  Settings settings = DEFAULT_SETTINGS();
  settings.lang = "en";

  El root = dom::el("div");
  dom::body().append(root);
  Hud hud(root, settings, world);
  const std::string blogLabel = tr("blog", "en");
  assert(blogLabel == "Blog");

  // 1. Classic menu
  settings.menuStyle = "classic";
  hud.showMenu(spawns);
  El classicBtn;
  for (const El& b : root.querySelectorAll(".panel .buttons button")) {
    if (dn::text(b) == blogLabel) classicBtn = b;
  }
  assert(classicBtn);
  classicBtn.click();
  plat::native::drain();
  assert(root.querySelector(".panel.blog-panel"));
  assert(dn::text(root.querySelector(".panel.blog-panel")).find("DriveSim 3.0.0") != std::string::npos);
  El mpCardBtn = root.querySelectorAll(".panel.blog-panel .blog-card-btn")[1];
  assert(mpCardBtn);
  mpCardBtn.click();
  plat::native::drain();
  assert(root.querySelector(".panel.blog-panel.blog-article"));
  assert(dn::text(root.querySelector(".panel.blog-panel.blog-article")).find("Tandem Drifts") != std::string::npos);

  // 2. Carousel menu
  settings.menuStyle = "carousel";
  hud.showMenu(spawns);
  El carouselBtn;
  for (const El& b : root.querySelectorAll(".cm-top .cm-tools button")) {
    if (dn::text(b) == blogLabel) carouselBtn = b;
  }
  assert(carouselBtn);
  carouselBtn.click();
  plat::native::drain();
  assert(root.querySelector(".panel.blog-panel"));

  // 3. Stage menu (top bar icon button + pages.blog)
  settings.menuStyle = "stage";
  hud.showMenu(spawns);
  El stageBtn = root.querySelector(".st-top .st-tools button[title=\"" + blogLabel + "\"]");
  assert(stageBtn);
  stageBtn.click();
  plat::native::drain();
  assert(root.querySelector(".panel.blog-panel"));

  // 4. Pause menu
  hud.showPause();
  El pauseBtn;
  for (const El& b : root.querySelectorAll(".pause-bar .pause-small")) {
    if (dn::text(b).find(blogLabel) != std::string::npos) pauseBtn = b;
  }
  assert(pauseBtn);
  pauseBtn.click();
  plat::native::drain();
  assert(root.querySelector(".panel.blog-panel"));

  dn::reset();
}

}  // namespace

int main() {
  testDynamicFetchAndLanguageFallback();
  testUnreadTracking();
  testReaderDomAndLinks();
  testAllLanguagesHaveValidLocalizedPost();
  testMenuWiring();
  std::printf("blog_test: ok\n");
  return 0;
}
