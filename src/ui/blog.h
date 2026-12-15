// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Dynamic multilingual in-game blog.
 *
 * Posts and metadata live beside the page under web/blog/:
 *   blog/index.json                              (list of posts, newest first)
 *   blog/posts/<slug>/<lang>.json                (one localized article per language)
 *
 * Everything is fetched at runtime with cache = "no-cache" so a new article
 * published beside the page shows up without rebuilding the binary.  Language
 * resolution follows the chain: exact tag -> base tag before '-' -> "en".
 * An optional external fallbackUrl on a post is tried when local files are
 * unavailable; otherwise the reader shows a clean offline/error view.
 */
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/plat.h"

namespace fs {

struct BlogLink {
  std::string label;
  std::string url;
};

struct BlogBlock {
  /** "paragraph" | "heading" | "list" | "callout" | "links" */
  std::string type;
  /** optional callout styling: "highlight" | "accent" */
  std::string variant;
  std::string title;
  std::string text;
  std::vector<std::string> items;
  std::vector<BlogLink> links;
};

struct BlogPostSummary {
  std::string id;
  std::string slug;
  /** ISO date (YYYY-MM-DD) */
  std::string date;
  std::vector<std::string> tags;
  std::vector<std::string> languages;
  /** Path pattern relative to the page, e.g. "blog/posts/<slug>/{lang}.json" */
  std::string path;
  /** Optional external fallback URL (e.g. EN post on progressiveengine.org) */
  std::string fallbackUrl;
  /** Resolved localized title, summary and tags for the requested language */
  std::string title;
  std::string summary;
  std::map<std::string, std::vector<std::string>> tagsByLang;
  std::map<std::string, std::string> titlesByLang;
  std::map<std::string, std::string> summariesByLang;
};

struct BlogIndex {
  int version = 1;
  std::string updated;
  std::vector<BlogPostSummary> posts;
};

struct BlogPost {
  std::string id;
  std::string slug;
  std::string lang;
  std::string date;
  int readTime = 0;
  std::string title;
  std::string summary;
  std::vector<std::string> tags;
  std::vector<BlogBlock> blocks;
  std::vector<BlogLink> links;
};

/** Language fallback chain: exact tag, base tag before '-', then "en". */
std::vector<std::string> blogLangChain(const std::string& lang);

/** Resolve a post path relative to the page's directory (absolute URLs pass through). */
std::string blogResolveUrl(const std::string& path);

/** Build the dynamic request for blog/index.json (cache = "no-cache"). */
plat::Request blogIndexRequest();

/** Build the dynamic request for a post path pattern replacing {lang} and {slug} (cache = "no-cache"). */
plat::Request blogPostRequest(const std::string& pathPattern, const std::string& lang, const std::string& slug = "");

/** Localized title/summary/tags for a summary entry, following the language fallback chain. */
std::string blogLocalizedTitle(const BlogPostSummary& post, const std::string& lang);
std::string blogLocalizedSummary(const BlogPostSummary& post, const std::string& lang);
std::vector<std::string> blogLocalizedTags(const BlogPostSummary& post, const std::string& lang);

/** Parse blog/index.json; fills localized fields for `lang`. */
bool parseBlogIndex(const std::string& jsonText, const std::string& lang, BlogIndex& out);

/** Parse a localized post JSON document. */
bool parseBlogPost(const std::string& jsonText, const std::string& expectedSlug, BlogPost& out);

/** Estimate reading time in minutes from post content. */
int estimateReadMinutes(const BlogPost& post);

/** Unread ("NEW") tracking persisted in plat::localStorage(). */
bool blogIsRead(const std::string& slug);
void blogMarkRead(const std::string& slug);
void blogClearRead();

/** Fetch blog/index.json dynamically. */
Task<std::optional<BlogIndex>> fetchBlogIndex(const std::string& lang);

/** Fetch a localized post with fallback chain and optional external fallbackUrl. */
Task<std::optional<BlogPost>> fetchBlogPost(const BlogPostSummary& meta, const std::string& lang);

struct BlogContext {
  std::function<std::string(const std::string& key, const TrParams& vars)> t;
  std::string lang;
  /** put a page on the screen */
  std::function<void(const dom::El& page)> show;
  /** back to the menu or pause screen */
  std::function<void()> back;
};

/** Build the list view DOM for an index. */
dom::El renderBlogList(const BlogIndex& index, const std::string& lang,
                       const std::function<std::string(const std::string&, const TrParams&)>& t,
                       const std::function<void(const BlogPostSummary&)>& openPost,
                       const std::function<void()>& back,
                       const std::function<void(const std::string&)>& onPickLang = nullptr);

/** Build the article reader DOM for a localized post. */
dom::El renderBlogArticle(const BlogPost& post, const std::string& lang,
                          const std::function<std::string(const std::string&, const TrParams&)>& t,
                          const std::function<void()>& backToList,
                          const std::function<void()>& backToMenu,
                          const std::vector<std::string>& availableLangs = {},
                          const std::function<void(const std::string&)>& onPickLang = nullptr);

/** Build a clean offline/error DOM with retry and back buttons. */
dom::El renderBlogError(const std::string& lang,
                        const std::function<std::string(const std::string&, const TrParams&)>& t,
                        const std::function<void()>& retry,
                        const std::function<void()>& back);

/** Open the blog list view and fetch blog/index.json dynamically. */
Task<void> openBlog(BlogContext c);

}  // namespace fs
