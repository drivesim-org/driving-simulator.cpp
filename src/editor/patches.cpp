// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor and the player's patches on the device (docs/EDITOR.md 3.7, 4.11; lane C, S5):
 * a stored patch opened again to go on editing, switched on and off, renamed, deleted, taken
 * from a file and handed out as one.  Whatever changes which patches apply is seen at once:
 * the map's set is changed and the things the patch touches are made anew, exactly as after
 * a step of the editor.
 */
#include "patch/store_upload.h"  // (2.6 lane x: withoutOwnNotes)
#include "editor/editor.h"

#include <algorithm>

#include "patch/refresh.h"
#include "platform/plat.h"

namespace fs::ed {

void Editor::usePatch(const std::shared_ptr<patch::PatchDoc>& doc, bool on) {
  if (!doc || !host_.patches) return;
  if (on) host_.patches->add(doc, true);
  else host_.patches->remove(doc->id);
  // (the work in progress applies after every finished patch)
  if (!session.empty() && session.id != doc->id) {
    host_.patches->remove(session.id);
    sync();
  }
  regen(doc->ops);
}

bool Editor::openPatch(const std::string& id) {
  if (!host_.store || !session.empty()) return false;
  const patch::StoredPatch* kept = host_.store->byId(id);
  if (!kept || kept->region != host_.region) return false;
  const std::shared_ptr<patch::PatchDoc> doc = host_.store->get(id);
  if (!doc) return false;
  // (what the session before left in the set – nothing, or a stored patch of its id – stays as it is)
  session = Session(host_.region, session.generated, session.patched);
  session.adopt(*doc);
  sync();
  regen(doc->ops);
  selected = std::nullopt;
  changed();
  return true;
}

bool Editor::setPatchOn(const std::string& id, bool on) {
  if (!host_.store) return false;
  const patch::StoredPatch* kept = host_.store->byId(id);
  if (!kept) return false;
  const bool here = kept->region == host_.region;
  if (kept->on == on) return true;
  if (!host_.store->setOn(id, on)) return false;
  // (the one being worked on applies as the session, whatever the switch says)
  if (here && !(session.id == id && !session.empty())) usePatch(host_.store->get(id), on);
  if (selected && selected->editable()) reselect(patch::Ref(selected->ref));
  changed();
  return true;
}

bool Editor::deletePatch(const std::string& id) {
  if (!host_.store || editing(id)) return false;
  const patch::StoredPatch* kept = host_.store->byId(id);
  if (!kept) return false;
  const bool applied = kept->on && kept->region == host_.region;
  const std::shared_ptr<patch::PatchDoc> doc = applied ? host_.store->get(id) : nullptr;
  if (!host_.store->remove(id)) return false;
  if (doc) usePatch(doc, false);
  if (selected && selected->editable()) reselect(patch::Ref(selected->ref));
  changed();
  return true;
}

bool Editor::renamePatch(const std::string& id, const std::string& title) {
  if (!host_.store || title.empty() || !host_.store->rename(id, title)) return false;
  if (session.id == id) {
    session.title = title;
    session.save();
  }
  // (the set holds the patch as it was read: the one with the new title takes its place)
  const patch::StoredPatch* kept = host_.store->byId(id);
  if (host_.patches && host_.patches->byId(id) && kept && !(session.id == id && !session.empty())) {
    // (the same operations: nothing has to be made anew, and what is known of them stays true)
    std::shared_ptr<patch::PatchDoc> doc = host_.store->get(id);
    for (patch::Loaded& l : host_.patches->patches)
      if (l.doc->id == id && doc) l.doc = doc;
  }
  changed();
  return true;
}

std::string Editor::importPatch(const Bytes& file, std::string* why) {
  if (!host_.store) return "";
  // (not over the work in progress: its steps would no longer be those of the patch kept)
  {
    patch::PatchDoc peek;
    if (patch::readPatch(file, peek) && editing(peek.id)) {
      if (why) *why = "this patch is being edited";
      return "";
    }
  }
  const std::string id = host_.store->import(file, host_.region, why);
  if (id.empty()) return "";
  const patch::StoredPatch* kept = host_.store->byId(id);
  if (kept && kept->on && kept->region == host_.region) usePatch(host_.store->get(id), true);
  changed();
  return id;
}

std::string Editor::mergePatches(const std::vector<std::string>& ids, const std::string& title, std::string* why) {
  const auto no = [&](const char* reason) {
    if (why) *why = reason;
    return std::string();
  };
  if (!host_.store) return no("nothing is kept here");
  // in the order they were made (the store's), each once
  std::vector<std::string> order;
  for (const patch::StoredPatch& p : host_.store->list)
    if (std::find(ids.begin(), ids.end(), p.id) != ids.end()) order.push_back(p.id);
  if (order.size() < 2) return no("two patches or more are merged");
  std::vector<std::shared_ptr<const patch::PatchDoc>> docs;
  bool anyOn = false;
  for (const std::string& id : order) {
    const patch::StoredPatch* kept = host_.store->byId(id);
    if (!kept || kept->region != host_.region) return no("a patch of another map");
    if (editing(id)) return no("a patch that is being worked on");
    const std::shared_ptr<patch::PatchDoc> doc = host_.store->get(id);
    if (!doc) return no("a patch could not be read");
    anyOn = anyOn || kept->on;
    docs.push_back(doc);
  }
  const std::shared_ptr<patch::PatchDoc> all = patch::mergePatches(docs, title);
  if (!all || all->ops.size() > patch::MAX_OPS) return no("too many operations for one patch");
  if (host_.author) all->author = all->author.empty() ? host_.author() : all->author;
  if (!host_.store->put(*all, host_.region)) return no("the merged patch could not be kept (too large?)");
  if (!anyOn) host_.store->setOn(all->id, false);
  // the old ones go – out of the store and out of what applies –, the new one comes
  for (size_t i = 0; i < order.size(); i++) {
    const patch::StoredPatch* kept = host_.store->byId(order[i]);
    const bool applied = kept && kept->on;
    host_.store->remove(order[i]);
    if (applied) usePatch(std::const_pointer_cast<patch::PatchDoc>(docs[i]), false);
  }
  if (anyOn) usePatch(all, true);
  if (selected && selected->editable()) reselect(patch::Ref(selected->ref));
  changed();
  return all->id;
}

std::string Editor::exportPatch(const std::string& id, bool share) {
  if (!host_.store) return "";
  const patch::StoredPatch* kept = host_.store->byId(id);
  const std::shared_ptr<patch::PatchDoc> doc = host_.store->get(id);
  if (!kept || !doc) return "";
  // (named as "Done" names it: the map, the day it was made, the beginning of its id)
  std::string day;
  for (char c : doc->created.substr(0, std::min<size_t>(10, doc->created.size())))
    if (c >= '0' && c <= '9') day += c;
  const std::string name = "fahrsim-" + (kept->region.empty() ? std::string("map") : kept->region) + "-" + (day.empty() ? std::string("patch") : day) + "-" +
                           (doc->id.size() > 8 ? doc->id.substr(2, 6) : doc->id) + patch::patchFileEnding(*doc);
  const std::string mime = patch::patchFileEnding(*doc) == ".fspatch.json" ? "application/json" : "application/octet-stream";
  // (2.6 lane x: a file for somebody else – without the notes that are to the player alone)
  const Bytes file = patch::patchFile(patch::withoutOwnNotes(*doc));
  // (2.5, G5: or handed to another app – the share sheet of a phone)
  if (share) return plat::shareFile(name, mime, file) ? name : std::string();
  return plat::saveFile(name, mime, file) ? name : std::string();
}

}  // namespace fs::ed
