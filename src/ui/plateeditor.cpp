// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/plateeditor.h"

#include <cctype>

#include "platform/plat.h"
#include "render/plate_editor.h"

namespace fs {

using dom::El;
using dom::el;

PlateEditorModal::PlateEditorModal(const El& parent, Settings& settings, std::function<std::string()> langFn)
    : parent_(parent), settings_(settings), lang_(std::move(langFn)) {
  backdrop_ = el("div", "plate-backdrop");
  backdrop_.hidden(true);
  backdrop_.setAttribute("role", "dialog");
  backdrop_.setAttribute("aria-modal", "true");

  card_ = el("div", "plate-card");

  El head = el("div", "plate-head");
  title_ = el("h2", "plate-title");
  closeBtn_ = el("button", "plate-x", "\xE2\x9C\x95");
  closeBtn_.type("button");
  closeBtn_.onclick([this](dom::Event& e) {
    e.stopPropagation();
    cancel();
  });
  head.append(title_, closeBtn_);

  hint_ = el("p", "plate-hint");

  preview_ = el("div", "plate-preview");
  preview_.setAttribute("dir", "ltr");
  previewEu_ = el("div", "plate-eu");
  El stars = el("span", "plate-stars", "\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85\xE2\x98\x85");
  El d = el("b", "plate-d", "D");
  previewEu_.append(stars, d);
  previewText_ = el("div", "plate-num");
  preview_.append(previewEu_, previewText_);

  input_ = el("input", "plate-input");
  input_.type("text");
  input_.setAttribute("maxlength", "12");
  input_.setAttribute("autocomplete", "off");
  input_.setAttribute("spellcheck", "false");
  input_.oninput([this] { refreshPreview(); });

  El actions = el("div", "plate-actions");
  resetBtn_ = el("button", "btn ghost plate-reset");
  resetBtn_.type("button");
  resetBtn_.onclick([this](dom::Event& e) {
    e.stopPropagation();
    reset();
  });
  cancelBtn_ = el("button", "btn ghost plate-cancel");
  cancelBtn_.type("button");
  cancelBtn_.onclick([this](dom::Event& e) {
    e.stopPropagation();
    cancel();
  });
  applyBtn_ = el("button", "btn plate-apply");
  applyBtn_.type("button");
  applyBtn_.onclick([this](dom::Event& e) {
    e.stopPropagation();
    apply();
  });
  actions.append(resetBtn_, cancelBtn_, applyBtn_);

  card_.append(head, preview_, hint_, input_, actions);
  backdrop_.append(card_);

  // Clicking the dark backdrop outside the card cancels the edit.
  backdrop_.onclick([this](dom::Event& e) {
    if (e.target() == backdrop_) cancel();
  });
  // Clicking a non-control part of the card keeps typing in the plate field.
  card_.on("pointerdown", [this](dom::Event& e) {
    pointerInModal_ = true;
    const El target = e.target();
    if (target && target != input_ && !target.closest("button") && !target.closest("input")) input_.focus();
  });
  // SDL / native host blurs a field on Escape without forwarding keydown to the page:
  // treat a blur that leaves focus outside the modal (and was not caused by a press inside) as a cancel.
  input_.on("blur", [this](dom::Event&) {
    if (!open_ || pointerInModal_) return;
    const El active = dom::activeElement();
    if (!active || active == dom::body() || (backdrop_ && !backdrop_.contains(active))) cancel();
  });

  if (parent_) parent_.append(backdrop_);

  // Capture every key while the modal is open: typing W/A/S/D/P/R/... edits the plate
  // instead of steering, revving, pausing or triggering menu shortcuts.
  winKeyDownId_ = dom::window().on(
      "keydown",
      [this](dom::Event& e) {
        if (!open_) return;
        const std::string& code = e.code;
        if (code == "Escape" || code == "BrowserBack" || code == "GoBack") {
          e.preventDefault();
          e.stopPropagation();
          cancel();
          return;
        }
        if (code == "Enter" || code == "NumpadEnter") {
          e.preventDefault();
          e.stopPropagation();
          apply();
          return;
        }
        e.stopPropagation();
        const El target = e.target();
        const bool inInput = target && (target == input_ || target.closest(".plate-input") == input_);
        if (!inInput) {
          if (code == "Space") e.preventDefault();
          if (code != "Tab" && code != "ShiftLeft" && code != "ShiftRight" && code != "ControlLeft" && code != "ControlRight" &&
              code != "AltLeft" && code != "AltRight") {
            input_.focus();
          }
        }
        // Game function keys / browser back should not fire behind the modal.
        if (code.rfind("F", 0) == 0 && code.size() >= 2 && code.size() <= 3 && std::isdigit(static_cast<unsigned char>(code[1]))) e.preventDefault();
      },
      dom::ListenOptions{.capture = true, .passive = false, .once = false});
  winKeyUpId_ = dom::window().on(
      "keyup",
      [this](dom::Event& e) {
        if (open_) e.stopPropagation();
      },
      dom::ListenOptions{.capture = true, .passive = false, .once = false});
  winPtrUpId_ = dom::window().on(
      "pointerup",
      [this](dom::Event&) { pointerInModal_ = false; },
      dom::ListenOptions{.capture = true, .passive = false, .once = false});

  layoutTexts();
}

PlateEditorModal::~PlateEditorModal() {
  if (alive_) *alive_ = false;
  if (winKeyDownId_) dom::window().off("keydown", winKeyDownId_, true);
  if (winKeyUpId_) dom::window().off("keyup", winKeyUpId_, true);
  if (winPtrUpId_) dom::window().off("pointerup", winPtrUpId_, true);
  if (backdrop_) backdrop_.remove();
}

void PlateEditorModal::layoutTexts() {
  const std::string title = label("title");
  title_.textContent(title);
  hint_.textContent(label("hint"));
  input_.placeholder(fs::plate::DEFAULT_LICENSE_PLATE);
  input_.setAttribute("aria-label", title);
  applyBtn_.textContent(label("apply"));
  resetBtn_.textContent(label("reset"));
  cancelBtn_.textContent(label("cancel"));
  closeBtn_.title(label("close"));
  closeBtn_.setAttribute("aria-label", label("close"));
}

void PlateEditorModal::refreshPreview() {
  const std::string raw = input_.value();
  const std::string formatted = fs::plate::formatGermanPlate(raw, "");
  std::string shown = formatted;
  if (shown.empty()) shown = fs::plate::normalizePlate(raw);
  if (shown.empty()) shown = fs::plate::DEFAULT_LICENSE_PLATE;
  previewText_.textContent(shown);
  preview_.toggleClass("invalid", !raw.empty() && formatted.empty());
}

void PlateEditorModal::open(const std::string& current) {
  open_ = true;
  pointerInModal_ = false;
  layoutTexts();
  const std::string cur = fs::plate::sanitizeLicensePlate(current, fs::plate::DEFAULT_LICENSE_PLATE);
  input_.value(cur);
  refreshPreview();
  backdrop_.hidden(false);
  input_.focus();
  input_.select();
}

void PlateEditorModal::finish(bool applied, const std::string& next) {
  if (!open_) return;
  open_ = false;
  backdrop_.hidden(true);
  const El active = dom::activeElement();
  if (active && (active == input_ || (backdrop_ && backdrop_.contains(active)))) active.blur();
  input_.blur();
  if (applied && onApplied) onApplied(next);
  if (onClosed) onClosed();
}

void PlateEditorModal::cancel() {
  if (!open_) return;
  finish(false, {});
}

void PlateEditorModal::apply() {
  if (!open_) return;
  const std::string next = fs::plate::sanitizeLicensePlate(input_.value(), fs::plate::DEFAULT_LICENSE_PLATE);
  input_.value(next);
  refreshPreview();
  settings_.licensePlate = next;
  saveSettings(settings_);
  fs::plate::setLicensePlate(next);
  finish(true, next);
}

void PlateEditorModal::reset() {
  if (!open_) return;
  const std::string def = fs::plate::DEFAULT_LICENSE_PLATE;
  input_.value(def);
  refreshPreview();
  settings_.licensePlate = def;
  saveSettings(settings_);
  fs::plate::setLicensePlate(def);
  if (onApplied) onApplied(def);
  input_.focus();
}

}  // namespace fs
