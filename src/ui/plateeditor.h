// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Live 3D license plate editor modal: click the front or rear plate of a vehicle
 * (or use the settings row) to edit its text with a live German plate preview.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "game/settings.h"
#include "platform/dom.h"

namespace fs {

namespace plateui {

/** Localized short labels for the plate editor UI (German and English, English for other languages). */
inline std::string text(const std::string& key, const std::string& lang) {
  const bool de = lang.rfind("de", 0) == 0;
  if (key == "title") return de ? "Kennzeichen" : "License plate";
  if (key == "hint") return de ? "Deutsches Kennzeichen eingeben, z. B. WOB BG 301" : "Enter a German plate, e.g. WOB BG 301";
  if (key == "apply") return de ? "Übernehmen" : "Apply";
  if (key == "reset") return de ? "Zurücksetzen" : "Reset";
  if (key == "cancel") return de ? "Abbrechen" : "Cancel";
  if (key == "close") return de ? "Schließen" : "Close";
  if (key == "preview") return de ? "Vorschau" : "Preview";
  return key;
}

}  // namespace plateui

class PlateEditorModal {
 public:
  /** Called after settings, persistence and plate::setLicensePlate were updated (on Apply and on Reset). */
  std::function<void(const std::string& next)> onApplied;
  /** Called once whenever the modal closes (Applied, Reset+cancel later, Escape, Cancel button, backdrop click). */
  std::function<void()> onClosed;

  PlateEditorModal(const dom::El& parent, Settings& settings, std::function<std::string()> langFn = {});
  ~PlateEditorModal();
  PlateEditorModal(const PlateEditorModal&) = delete;
  PlateEditorModal& operator=(const PlateEditorModal&) = delete;

  bool isOpen() const { return open_; }
  void open(const std::string& current);
  void open() { open(settings_.licensePlate); }
  void cancel();
  void apply();
  void reset();

  dom::El backdropEl() const { return backdrop_; }
  dom::El inputEl() const { return input_; }
  dom::El previewEl() const { return previewText_; }
  dom::El applyBtn() const { return applyBtn_; }
  dom::El resetBtn() const { return resetBtn_; }
  dom::El cancelBtn() const { return cancelBtn_; }
  dom::El closeBtn() const { return closeBtn_; }

 private:
  const dom::El parent_;
  Settings& settings_;
  std::function<std::string()> lang_;
  bool open_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  bool pointerInModal_ = false;
  int winKeyDownId_ = 0;
  int winKeyUpId_ = 0;
  int winPtrUpId_ = 0;

  dom::El backdrop_;
  dom::El card_;
  dom::El title_;
  dom::El hint_;
  dom::El preview_;
  dom::El previewEu_;
  dom::El previewText_;
  dom::El input_;
  dom::El applyBtn_;
  dom::El resetBtn_;
  dom::El cancelBtn_;
  dom::El closeBtn_;

  std::string lang() const { return lang_ ? lang_() : settings_.lang; }
  /** Localized modal label (German/English) via plateui::text. */
  std::string label(const char* key) const { return plateui::text(key, lang()); }
  void layoutTexts();
  void refreshPreview();
  void finish(bool applied, const std::string& next);
};

}  // namespace fs
