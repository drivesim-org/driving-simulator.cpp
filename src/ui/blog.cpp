// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/blog.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>

#include "core/date.h"
#include "core/js.h"
#include "platform/intl.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "ui/closex.h"

namespace fs {

namespace {

constexpr const char* READ_STORE_KEY = "drivesim.blog.read.v1";
constexpr double BLOG_FETCH_TIMEOUT_MS = 10000.0;

using dom::El;
using dom::el;

std::string trimCopy(const std::string& s) { return trim(s); }

/** Parse YYYY-MM-DD (or ISO date prefix) into UTC noon milliseconds for locale formatting. */
double isoDateMs(const std::string& iso) {
  int y = 0, m = 0, d = 0;
  if (std::sscanf(iso.c_str(), "%4d-%2d-%2d", &y, &m, &d) >= 3 && y > 1900 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
    return utcMs(y, m - 1, d, 12, 0, 0);
  }
  return JS_NAN;
}

/** Format ISO date in the reader's locale with a safe fallback when Intl lacks the locale. */
std::string formatBlogDate(const std::string& iso, const std::string& lang) {
  const double ms = isoDateMs(iso);
  if (std::isfinite(ms)) {
    try {
      return plat::formatDate(ms, localeOf(lang), {.day = "numeric", .month = "long", .year = "numeric"});
    } catch (const plat::IntlError&) {
      // fall through to plain ISO text
    }
  }
  return iso;
}

/** Count whitespace-separated words in UTF-8 text (approximates CJK by character count as well). */
size_t countWords(const std::string& text) {
  size_t words = 0;
  bool inWord = false;
  bool hasHighByte = false;
  for (unsigned char ch : text) {
    if (ch >= 0x80) hasHighByte = true;
    if (std::isspace(ch)) {
      inWord = false;
    } else if (!inWord) {
      inWord = true;
      words++;
    }
  }
  // For CJK/Hangul where words are not space-separated, 1 word per 2 UTF-8 leading bytes is closer.
  size_t highLead = 0;
  for (unsigned char ch : text) {
    if ((ch & 0xC0) == 0xC0) highLead++;
  }
  if (hasHighByte && highLead > words * 2 && highLead > 40) {
    return std::max(words, highLead / 2);
  }
  return words;
}

/** Extract the language subtag from a map keyed by language codes. */
struct LocalizedPair {
  std::vector<std::pair<std::string, std::string>> entries;
  const std::string* find(const std::string& lang) const {
    for (const std::string& code : blogLangChain(lang)) {
      for (const auto& [k, v] : entries) {
        if (k == code) return &v;
      }
    }
    if (!entries.empty()) return &entries.front().second;
    return nullptr;
  }
};

void readLocalizedMap(const Json& obj, const char* key, LocalizedPair& out) {
  const Json& node = obj.at(key);
  if (!node.isObject()) return;
  for (const auto& [k, v] : node.object) {
    if (v.isString() && !v.str.empty()) out.entries.emplace_back(k, v.str);
  }
}

void readLocalizedTags(const Json& obj, const char* key, std::map<std::string, std::vector<std::string>>& out) {
  const Json& node = obj.at(key);
  if (!node.isObject()) return;
  for (const auto& [k, v] : node.object) {
    if (!v.isArray()) continue;
    std::vector<std::string> list;
    for (const Json& item : v.array) {
      if (item.isString() && !item.str.empty()) list.push_back(item.str);
    }
    if (!list.empty()) out.emplace(k, std::move(list));
  }
}

std::vector<std::string> readStringArray(const Json& node) {
  std::vector<std::string> out;
  if (!node.isArray()) return out;
  for (const Json& item : node.array) {
    if (item.isString() && !item.str.empty()) out.push_back(item.str);
  }
  return out;
}

bool isSafeExternalUrl(const std::string& url) {
  return startsWith(url, "https://") || startsWith(url, "http://");
}

El svgIcon(const char* pathData) {
  El span = el("span", "blog-svg");
  span.innerHTML(std::string("<svg viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" aria-hidden=\"true\">") + pathData + "</svg>");
  return span;
}

}  // namespace

std::vector<std::string> blogLangChain(const std::string& lang) {
  std::vector<std::string> chain;
  auto push = [&](const std::string& code) {
    if (!code.empty() && std::find(chain.begin(), chain.end(), code) == chain.end()) chain.push_back(code);
  };
  const std::string lower = toLowerAscii(trimCopy(lang));
  if (!lower.empty()) {
    push(lower);
    const size_t dash = lower.find('-');
    if (dash != std::string::npos && dash > 0) push(lower.substr(0, dash));
    const size_t under = lower.find('_');
    if (under != std::string::npos && under > 0) push(lower.substr(0, under));
  }
  push("en");
  return chain;
}

std::string blogResolveUrl(const std::string& path) {
  if (startsWith(path, "https://") || startsWith(path, "http://")) return path;
  std::string base = plat::locationBase();
  const size_t scheme = base.find("://");
  const size_t slash = base.rfind('/');
  if (slash == std::string::npos || (scheme != std::string::npos && slash < scheme + 3)) {
    if (!base.empty() && base.back() != '/') base += '/';
  } else {
    base.resize(slash + 1);
  }
  std::string rel = path;
  while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
  return base + rel;
}

plat::Request blogIndexRequest() {
  plat::Request req;
  req.url = blogResolveUrl("blog/index.json");
  req.cache = "no-cache";
  return req;
}

plat::Request blogPostRequest(const std::string& pathPattern, const std::string& lang, const std::string& slug) {
  std::string path = pathPattern.empty() ? "blog/posts/" + slug + "/{lang}.json" : pathPattern;
  path = replaceAll(std::move(path), "{lang}", encodeURIComponent(lang));
  if (!slug.empty()) path = replaceAll(std::move(path), "{slug}", encodeURIComponent(slug));
  plat::Request req;
  req.url = blogResolveUrl(path);
  req.cache = "no-cache";
  return req;
}

std::string blogLocalizedTitle(const BlogPostSummary& post, const std::string& lang) {
  for (const std::string& code : blogLangChain(lang)) {
    auto it = post.titlesByLang.find(code);
    if (it != post.titlesByLang.end() && !it->second.empty()) return it->second;
  }
  if (!post.title.empty()) return post.title;
  for (const auto& [k, v] : post.titlesByLang) {
    if (!v.empty()) return v;
  }
  return post.slug;
}

std::string blogLocalizedSummary(const BlogPostSummary& post, const std::string& lang) {
  for (const std::string& code : blogLangChain(lang)) {
    auto it = post.summariesByLang.find(code);
    if (it != post.summariesByLang.end() && !it->second.empty()) return it->second;
  }
  if (!post.summary.empty()) return post.summary;
  for (const auto& [k, v] : post.summariesByLang) {
    if (!v.empty()) return v;
  }
  return "";
}

std::vector<std::string> blogLocalizedTags(const BlogPostSummary& post, const std::string& lang) {
  for (const std::string& code : blogLangChain(lang)) {
    auto it = post.tagsByLang.find(code);
    if (it != post.tagsByLang.end() && !it->second.empty()) return it->second;
  }
  return post.tags;
}

bool parseBlogIndex(const std::string& jsonText, const std::string& lang, BlogIndex& out) {
  Json doc;
  if (!Json::parse(jsonText, doc) || !doc.isObject()) return false;
  BlogIndex idx;
  idx.version = static_cast<int>(doc.at("version").asNum());
  if (idx.version <= 0) idx.version = 1;
  idx.updated = doc.at("updated").asStr();
  const Json& posts = doc.at("posts");
  if (!posts.isArray()) return false;
  for (const Json& item : posts.array) {
    if (!item.isObject()) continue;
    BlogPostSummary p;
    p.id = item.at("id").asStr();
    p.slug = item.at("slug").asStr();
    if (p.slug.empty()) p.slug = p.id;
    if (p.id.empty()) p.id = p.slug;
    if (p.slug.empty()) continue;
    p.date = item.at("date").asStr();
    p.tags = readStringArray(item.at("tags"));
    p.languages = readStringArray(item.at("languages"));
    p.path = item.at("path").asStr();
    if (p.path.empty()) p.path = "blog/posts/" + p.slug + "/{lang}.json";
    p.fallbackUrl = item.at("fallbackUrl").asStr();
    LocalizedPair titleMap, summaryMap;
    readLocalizedMap(item, "titles", titleMap);
    readLocalizedMap(item, "title", titleMap);
    readLocalizedMap(item, "summaries", summaryMap);
    readLocalizedMap(item, "summary", summaryMap);
    for (const auto& [k, v] : titleMap.entries) p.titlesByLang[k] = v;
    for (const auto& [k, v] : summaryMap.entries) p.summariesByLang[k] = v;
    readLocalizedTags(item, "tagsByLang", p.tagsByLang);
    p.title = blogLocalizedTitle(p, lang);
    p.summary = blogLocalizedSummary(p, lang);
    if (const std::vector<std::string> localizedTags = blogLocalizedTags(p, lang); !localizedTags.empty()) p.tags = localizedTags;
    idx.posts.push_back(std::move(p));
  }
  out = std::move(idx);
  return true;
}

int estimateReadMinutes(const BlogPost& post) {
  size_t words = countWords(post.title) + countWords(post.summary);
  for (const BlogBlock& b : post.blocks) {
    words += countWords(b.title) + countWords(b.text);
    for (const std::string& item : b.items) words += countWords(item);
    for (const BlogLink& link : b.links) words += countWords(link.label);
  }
  const int minutes = static_cast<int>(std::ceil(static_cast<double>(words) / 180.0));
  return std::max(1, minutes);
}

bool parseBlogPost(const std::string& jsonText, const std::string& expectedSlug, BlogPost& out) {
  Json doc;
  if (!Json::parse(jsonText, doc) || !doc.isObject()) return false;
  BlogPost post;
  post.id = doc.at("id").asStr();
  post.slug = doc.at("slug").asStr();
  if (post.slug.empty()) post.slug = post.id;
  if (post.slug.empty()) post.slug = expectedSlug;
  if (post.id.empty()) post.id = post.slug;
  post.lang = doc.at("lang").asStr();
  post.date = doc.at("date").asStr();
  post.title = doc.at("title").asStr();
  post.summary = doc.at("summary").asStr();
  if (post.title.empty()) return false;
  post.readTime = static_cast<int>(doc.at("readTime").asNum());
  post.tags = readStringArray(doc.at("tags"));
  const Json& blocks = doc.at("blocks");
  if (!blocks.isArray()) return false;
  for (const Json& b : blocks.array) {
    if (!b.isObject()) continue;
    BlogBlock block;
    block.type = b.at("type").asStr();
    block.variant = b.at("variant").asStr();
    block.title = b.at("title").asStr();
    block.text = b.at("text").asStr();
    block.items = readStringArray(b.at("items"));
    const Json& links = b.at("links");
    if (links.isArray()) {
      for (const Json& l : links.array) {
        if (!l.isObject()) continue;
        BlogLink link;
        link.label = l.at("label").asStr();
        link.url = l.at("url").asStr();
        if (!link.url.empty() && isSafeExternalUrl(link.url)) block.links.push_back(std::move(link));
      }
    }
    if (block.type.empty()) {
      if (!block.text.empty()) block.type = "paragraph";
      else if (!block.items.empty()) block.type = "list";
      else continue;
    }
    post.blocks.push_back(std::move(block));
  }
  if (post.blocks.empty()) return false;
  const Json& topLinks = doc.at("links");
  if (topLinks.isArray()) {
    for (const Json& l : topLinks.array) {
      if (!l.isObject()) continue;
      BlogLink link;
      link.label = l.at("label").asStr();
      link.url = l.at("url").asStr();
      if (!link.url.empty() && isSafeExternalUrl(link.url)) post.links.push_back(std::move(link));
    }
  }
  if (post.readTime <= 0) post.readTime = estimateReadMinutes(post);
  out = std::move(post);
  return true;
}

bool blogIsRead(const std::string& slug) {
  if (slug.empty()) return true;
  const std::optional<std::string> raw = plat::localStorage().getItem(READ_STORE_KEY);
  if (!raw || raw->empty()) return false;
  Json doc;
  if (Json::parse(*raw, doc) && doc.isArray()) {
    for (const Json& item : doc.array) {
      if (item.isString() && item.str == slug) return true;
    }
    return false;
  }
  std::vector<std::string> ids = split(*raw, "\n");
  return std::find(ids.begin(), ids.end(), slug) != ids.end();
}

void blogMarkRead(const std::string& slug) {
  if (slug.empty()) return;
  Json arr = Json::makeArray();
  const std::optional<std::string> raw = plat::localStorage().getItem(READ_STORE_KEY);
  if (raw && !raw->empty()) {
    Json old;
    if (Json::parse(*raw, old) && old.isArray()) {
      for (const Json& item : old.array) {
        if (item.isString() && !item.str.empty()) arr.push(item.str);
      }
    } else {
      for (const std::string& id : split(*raw, "\n"))
        if (!id.empty()) arr.push(id);
    }
  }
  for (const Json& item : arr.array) {
    if (item.isString() && item.str == slug) return;
  }
  arr.push(slug);
  plat::localStorage().setItem(READ_STORE_KEY, arr.stringify());
}

void blogClearRead() { plat::localStorage().removeItem(READ_STORE_KEY); }

Task<std::optional<BlogIndex>> fetchBlogIndex(const std::string& lang) {
  plat::Response res = co_await plat::within(plat::fetch(blogIndexRequest()), BLOG_FETCH_TIMEOUT_MS);
  if (!res.ok()) co_return std::nullopt;
  BlogIndex idx;
  if (!parseBlogIndex(res.text(), lang, idx)) co_return std::nullopt;
  co_return idx;
}

Task<std::optional<BlogPost>> fetchBlogPost(const BlogPostSummary& meta, const std::string& lang) {
  const std::vector<std::string> chain = blogLangChain(lang);
  std::vector<std::string> candidates;
  for (const std::string& code : chain) {
    if (meta.languages.empty() || std::find(meta.languages.begin(), meta.languages.end(), code) != meta.languages.end()) {
      candidates.push_back(code);
    }
  }
  if (candidates.empty()) candidates = chain;
  for (const std::string& code : candidates) {
    plat::Response res = co_await plat::within(plat::fetch(blogPostRequest(meta.path, code, meta.slug)), BLOG_FETCH_TIMEOUT_MS);
    if (!res.ok()) continue;
    BlogPost post;
    if (parseBlogPost(res.text(), meta.slug, post)) {
      post.lang = code;
      if (post.title.empty()) post.title = blogLocalizedTitle(meta, code);
      co_return post;
    }
  }
  // Optional fallback URL (e.g. pre-built EN mirror on progressiveengine.org)
  if (!meta.fallbackUrl.empty() && isSafeExternalUrl(meta.fallbackUrl)) {
    plat::Request req;
    req.url = meta.fallbackUrl;
    req.cache = "no-cache";
    plat::Response res = co_await plat::within(plat::fetch(std::move(req)), BLOG_FETCH_TIMEOUT_MS);
    if (res.ok()) {
      BlogPost post;
      if (parseBlogPost(res.text(), meta.slug, post)) {
        if (post.lang.empty()) post.lang = "en";
        co_return post;
      }
    }
  }
  co_return std::nullopt;
}

El renderBlogList(const BlogIndex& index, const std::string& lang,
                  const std::function<std::string(const std::string&, const TrParams&)>& t,
                  const std::function<void(const BlogPostSummary&)>& openPost,
                  const std::function<void()>& back,
                  const std::function<void(const std::string&)>& onPickLang) {
  El o = el("div", "overlay");
  El p = el("div", "panel blog-panel");
  p.setAttribute("dir", isRtl(lang) ? "rtl" : "ltr");
  p.append(closeX(t("back", {}), back));
  El head = el("div", "blog-head");
  El titleGroup = el("div", "blog-title-group");
  titleGroup.append(el("h1", "", t("blog", {})), el("p", "blog-sub", t("blogSub", {})));
  El actions = el("div", "blog-head-actions");
  if (onPickLang) {
    El ls = el("label", "blog-lang-wrap");
    El globe = svgIcon(R"(<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c2.4 2.6 3.7 5.6 3.7 9s-1.3 6.4-3.7 9c-2.4-2.6-3.7-5.6-3.7-9S9.6 5.6 12 3z"/>)");
    ls.append(globe);
    El sel = el("select", "blog-lang");
    sel.setAttribute("aria-label", t("language", {}));
    for (const LangInfo& l : LANGS) {
      El op = el("option");
      op.value(l.code);
      op.textContent(l.name);
      op.lang(l.code);
      sel.append(op);
    }
    sel.value(lang);
    sel.onchange([sel, onPickLang] { onPickLang(sel.value()); });
    ls.append(sel);
    actions.append(ls);
  }
  El extLink = el("a", "blog-ext-chip");
  extLink.href("https://progressiveengine.org");
  extLink.set("target", "_blank");
  extLink.set("rel", "noopener noreferrer");
  extLink.textContent("progressiveengine.org ↗");
  actions.append(extLink);
  head.append(titleGroup, actions);
  p.append(head);

  El list = el("div", "blog-list");
  if (index.posts.empty()) {
    list.append(el("p", "note", t("blogEmpty", {})));
  } else {
    for (const BlogPostSummary& meta : index.posts) {
      const bool isNew = !blogIsRead(meta.slug);
      El card = el("article", std::string("blog-card") + (isNew ? " unread" : ""));
      card.dataset("slug", meta.slug);
      El btn = el("button", "blog-card-btn");
      btn.type("button");
      btn.setAttribute("aria-label", blogLocalizedTitle(meta, lang));

      El metaRow = el("div", "blog-card-meta");
      const std::string dateText = formatBlogDate(meta.date, lang);
      if (!dateText.empty()) metaRow.append(el("span", "blog-date", dateText));
      if (isNew) {
        El badge = el("span", "blog-new-badge", t("blog.new", {}));
        metaRow.append(badge);
      }
      const std::vector<std::string> tags = blogLocalizedTags(meta, lang);
      for (const std::string& tag : tags) {
        metaRow.append(el("span", "blog-tag", "#" + tag));
      }

      El h = el("h2", "blog-card-title", blogLocalizedTitle(meta, lang));
      const std::string summary = blogLocalizedSummary(meta, lang);
      btn.append(metaRow, h);
      if (!summary.empty()) btn.append(el("p", "blog-card-summary", summary));
      El foot = el("span", "blog-card-more", t("blog.readMore", {}) + " →");
      btn.append(foot);
      btn.onclick([openPost, meta] {
        if (openPost) openPost(meta);
      });
      card.append(btn);
      list.append(card);
    }
  }
  p.append(list);

  El footBar = el("div", "buttons blog-foot");
  El backBtn = el("button", "btn", t("back", {}));
  backBtn.type("button");
  backBtn.onclick(back);
  footBar.append(backBtn);
  p.append(footBar);

  o.append(p);
  return o;
}

El renderBlogArticle(const BlogPost& post, const std::string& lang,
                     const std::function<std::string(const std::string&, const TrParams&)>& t,
                     const std::function<void()>& backToList,
                     const std::function<void()>& backToMenu,
                     const std::vector<std::string>& availableLangs,
                     const std::function<void(const std::string&)>& onPickLang) {
  El o = el("div", "overlay");
  El p = el("div", "panel blog-panel blog-article");
  const std::string displayLang = post.lang.empty() ? lang : post.lang;
  p.setAttribute("dir", isRtl(displayLang) ? "rtl" : "ltr");
  p.dataset("slug", post.slug);
  if (backToMenu) p.append(closeX(t("back", {}), backToMenu));

  El topBar = el("div", "blog-art-head");
  El backList = el("button", "btn ghost blog-back-btn", "‹ " + t("blog.backToList", {}));
  backList.type("button");
  backList.onclick(backToList);
  topBar.append(backList);

  if (onPickLang && !availableLangs.empty() && availableLangs.size() > 1) {
    El ls = el("label", "blog-lang-wrap");
    ls.append(svgIcon(R"(<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c2.4 2.6 3.7 5.6 3.7 9s-1.3 6.4-3.7 9c-2.4-2.6-3.7-5.6-3.7-9S9.6 5.6 12 3z"/>)"));
    El sel = el("select", "blog-lang");
    sel.setAttribute("aria-label", t("language", {}));
    for (const std::string& code : availableLangs) {
      El op = el("option");
      op.value(code);
      op.textContent(langInfo(code).name);
      op.lang(code);
      sel.append(op);
    }
    sel.value(displayLang);
    sel.onchange([sel, onPickLang] { onPickLang(sel.value()); });
    ls.append(sel);
    topBar.append(ls);
  }
  p.append(topBar);

  El header = el("header", "blog-art-header");
  El chips = el("div", "blog-card-meta");
  const std::string dateText = formatBlogDate(post.date, displayLang);
  if (!dateText.empty()) chips.append(el("span", "blog-date", dateText));
  chips.append(el("span", "blog-readtime", t("blog.minutes", {{"n", post.readTime}})));
  for (const std::string& tag : post.tags) chips.append(el("span", "blog-tag", "#" + tag));
  header.append(chips, el("h1", "blog-art-title", post.title));
  if (!post.summary.empty()) header.append(el("p", "blog-art-lead", post.summary));
  p.append(header);

  El body = el("div", "blog-body");
  for (const BlogBlock& b : post.blocks) {
    if (b.type == "heading") {
      body.append(el("h3", "blog-h3", b.text.empty() ? b.title : b.text));
    } else if (b.type == "list") {
      El ul = el("ul", "blog-ul");
      for (const std::string& item : b.items) ul.append(el("li", "", item));
      body.append(ul);
    } else if (b.type == "callout") {
      El box = el("div", std::string("blog-callout") + (!b.variant.empty() ? " " + b.variant : ""));
      if (!b.title.empty()) box.append(el("div", "blog-callout-title", b.title));
      if (!b.text.empty()) box.append(el("p", "blog-callout-text", b.text));
      if (!b.items.empty()) {
        El ul = el("ul", "blog-ul");
        for (const std::string& item : b.items) ul.append(el("li", "", item));
        box.append(ul);
      }
      if (!b.links.empty()) {
        El linkRow = el("div", "blog-links");
        for (const BlogLink& link : b.links) {
          if (!isSafeExternalUrl(link.url)) continue;
          El a = el("a", "blog-link-btn");
          a.href(link.url);
          a.set("target", "_blank");
          a.set("rel", "noopener noreferrer");
          a.textContent(link.label);
          linkRow.append(a);
        }
        box.append(linkRow);
      }
      body.append(box);
    } else if (b.type == "links") {
      El linkRow = el("div", "blog-links");
      for (const BlogLink& link : b.links) {
        if (!isSafeExternalUrl(link.url)) continue;
        El a = el("a", "blog-link-btn");
        a.href(link.url);
        a.set("target", "_blank");
        a.set("rel", "noopener noreferrer");
        a.textContent(link.label);
        linkRow.append(a);
      }
      body.append(linkRow);
    } else {
      // paragraph (default)
      if (!b.title.empty()) body.append(el("h3", "blog-h3", b.title));
      if (!b.text.empty()) body.append(el("p", "blog-p", b.text));
    }
  }
  p.append(body);

  // Article-level external links (site + org)
  std::vector<BlogLink> footerLinks = post.links;
  auto addUnique = [&footerLinks](const std::string& label, const std::string& url) {
    for (const BlogLink& l : footerLinks) {
      if (l.url == url) return;
    }
    footerLinks.push_back(BlogLink{label, url});
  };
  addUnique("progressiveengine.org", "https://progressiveengine.org");
  addUnique("github.com/progressiveengine-org", "https://github.com/progressiveengine-org");
  El linkRow = el("div", "blog-links blog-art-links");
  for (const BlogLink& link : footerLinks) {
    if (!isSafeExternalUrl(link.url)) continue;
    El a = el("a", "blog-link-btn");
    a.href(link.url);
    a.set("target", "_blank");
    a.set("rel", "noopener noreferrer");
    a.textContent(link.label);
    linkRow.append(a);
  }
  p.append(linkRow);

  El footBar = el("div", "buttons blog-foot");
  El backList2 = el("button", "btn ghost", "‹ " + t("blog.backToList", {}));
  backList2.type("button");
  backList2.onclick(backToList);
  El backMenu2 = el("button", "btn", t("back", {}));
  backMenu2.type("button");
  backMenu2.onclick(backToMenu ? backToMenu : backToList);
  footBar.append(backList2, backMenu2);
  p.append(footBar);

  o.append(p);
  return o;
}

El renderBlogError(const std::string& lang,
                   const std::function<std::string(const std::string&, const TrParams&)>& t,
                   const std::function<void()>& retry,
                   const std::function<void()>& back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow blog-panel blog-error");
  p.setAttribute("dir", isRtl(lang) ? "rtl" : "ltr");
  p.append(closeX(t("back", {}), back), el("h1", "", t("blog", {})));
  p.append(el("p", "note warn", t("blog.fetchError", {})));
  El linkRow = el("div", "blog-links");
  El a = el("a", "blog-link-btn");
  a.href("https://progressiveengine.org");
  a.set("target", "_blank");
  a.set("rel", "noopener noreferrer");
  a.textContent("progressiveengine.org ↗");
  linkRow.append(a);
  p.append(linkRow);
  El bar = el("div", "buttons");
  El retryBtn = el("button", "btn", t("loadStuck.retry", {}));
  retryBtn.type("button");
  retryBtn.onclick(retry);
  El backBtn = el("button", "btn ghost", t("back", {}));
  backBtn.type("button");
  backBtn.onclick(back);
  bar.append(retryBtn, backBtn);
  p.append(bar);
  o.append(p);
  return o;
}

Task<void> openBlog(BlogContext c) {
  struct State {
    BlogContext ctx;
    std::optional<BlogIndex> index;
    std::string currentLang;
    int generation = 0;
  };
  auto st = std::make_shared<State>();
  st->ctx = std::move(c);
  st->currentLang = st->ctx.lang;

  auto loadList = std::make_shared<std::function<Task<void>()>>();
  auto showArticle = std::make_shared<std::function<Task<void>(BlogPostSummary, std::string)>>();

  *showArticle = [st, loadList, showArticle](BlogPostSummary meta, std::string lang) -> Task<void> {
    const int gen = ++st->generation;
    const auto pt = st->ctx.t;
    const auto pshow = st->ctx.show;
    const auto pback = st->ctx.back;
    std::optional<BlogPost> post = co_await fetchBlogPost(meta, lang);
    if (gen != st->generation) co_return;
    if (!post) {
      auto retry = [st, showArticle, meta, lang] { (*showArticle)(meta, lang).detach(); };
      pshow(renderBlogError(lang, pt, retry, pback));
      co_return;
    }
    blogMarkRead(meta.slug);
    std::vector<std::string> avail = meta.languages;
    if (avail.empty()) avail = {"en"};
    const std::function<void()> backToList = [st, loadList] { (*loadList)().detach(); };
    const std::function<void(const std::string&)> pickLang = [st, showArticle, meta](const std::string& chosen) {
      st->currentLang = chosen;
      (*showArticle)(meta, chosen).detach();
    };
    pshow(renderBlogArticle(*post, lang, pt, backToList, pback, avail, pickLang));
  };

  *loadList = [st, loadList, showArticle]() -> Task<void> {
    const int gen = ++st->generation;
    const std::string lang = st->currentLang;
    const auto t = st->ctx.t;
    const auto show = st->ctx.show;
    const auto back = st->ctx.back;

    std::optional<BlogIndex> idx = co_await fetchBlogIndex(lang);
    if (!idx) {
      if (gen != st->generation) co_return;
      st->index.reset();
      show(renderBlogError(lang, t, [loadList] { (*loadList)().detach(); }, back));
      co_return;
    }
    if (gen != st->generation) co_return;
    st->index = *idx;

    const std::function<void(const BlogPostSummary&)> openPost = [st, showArticle](const BlogPostSummary& meta) {
      (*showArticle)(meta, st->currentLang).detach();
    };
    const std::function<void(const std::string&)> pickLang = [st, loadList](const std::string& newLang) {
      st->currentLang = newLang;
      (*loadList)().detach();
    };
    show(renderBlogList(*st->index, lang, t, openPost, back, pickLang));
  };

  co_await (*loadList)();
}

}  // namespace fs
