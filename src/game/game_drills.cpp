// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (class B: the basic tasks on the practice yard – drillBegin, drillPlace, updateDrill, game.ts:2076–2131)
#include "audio/audio.h"
#include "audio/speech.h"
#include "game/drillplay.h"
#include "game/drills.h"
#include "game/game.h"
#include "game/testplace.h"
#include "i18n/index.h"
#include "input/input.h"
#include "render/drillyard.h"
#include "render/yard.h"
#include "sim/ground.h"
#include "sim/instructor.h"
#include "sim/rules.h"
#include "physics/vehicle/vehicle.h"
#include "ui/hud.h"

namespace fs {

namespace {

/** Map a class-B drill id to its spoken practical-exam briefing topic, if any. */
std::optional<InstructorTopic> drillIntroTopic(const DrillId& id) {
  if (id == "parallel") return InstructorTopic::ManeuverParallelPark;
  if (id == "backCorner") return InstructorTopic::ManeuverReverseCorner;
  if (id == "turn") return InstructorTopic::ManeuverThreePointTurn;
  if (id == "brake") return InstructorTopic::ManeuverEmergencyStopPrep;
  return std::nullopt;
}

}  // namespace

void Game::drillBegin(const std::vector<std::string>& ids) {
  const auto& o = def->outline;
  std::vector<DrillId> list;
  for (const std::string& id : ids) {
    if (id == "exam")
      for (const DrillId& d : examDrills()) list.push_back(d);
    else
      list.push_back(id);
  }
  // (2.5, G1: on a test place of a patch – its frame, and its own task "place")
  const YardFrame& frame = lessonYard ? lessonYard->frame : *yardFrame;
  drill = std::make_unique<DrillRun>(list, frame, CarShape{.front = o.front, .rear = o.rear, .hw = o.hw, .axles = def->axles, .track = def->track}, *yardScene, *drillScene,
                                     [this] { return settings.lang; });
  if (lessonYard) drill->placeLayout(lessonYard->layout);
  drillPlace();
  rules->yard = true;
  // the yard is asphalt while the lesson runs, the ramp of the hill start raises the ground
  DrillRun* d = drill.get();
  ground->paved = [d](double x, double z) { return d->paved(x, z); };
  ground->raise = [d](double x, double z) { return d->raise(x, z); };
  lessonLine = drill->line();
  taskSub = drill->sub();
  if (settings.voice && speech.supported() && !list.empty()) {
    if (const std::optional<InstructorTopic> intro = drillIntroTopic(list[0])) {
      InstructorConfig cfg;
      cfg.mode = (lesson && lesson->kind == "exam") ? InstructorMode::Exam : InstructorMode::Lesson;
      cfg.tone = cfg.mode == InstructorMode::Exam ? InstructorTone::Strict : InstructorTone::Calm;
      cfg.lang = settings.lang;
      cfg.recordMovie = false;
      InstructorDirector dir(cfg);
      InstructorContext ictx;
      ictx.timeSec = time;
      if (const auto utt = dir.triggerTopic(*intro, ictx, {}, std::nullopt, std::nullopt, true)) {
        speakUtterance(speech, *utt, speechSettingsOf(settings), settings.lang);
      }
    }
  }
}

void Game::drillPlace() {
  DrillRun& d = *drill;
  const Pose at = d.start();
  spawn = SpawnJson{.name = "", .x = at.x, .z = at.z, .yaw = at.yaw, .kind = "street", .rough = false, .g = ""};
  input->c.lookZoom = d.layout().zoom > 0 ? d.layout().zoom : def->zoom;
}

void Game::updateDrill(double dt) {
  DrillRun& d = *drill;
  Vehicle& v = *vehicle;
  const Controls& c = input->c;
  const std::string& lang = settings.lang;
  v.getModelPosition(drillPos.data());
  const DrillEvents& ev = d.update(dt, {.x = drillPos[0], .z = drillPos[2], .yaw = v.yaw, .speed = v.speed, .handbrake = c.handbrake > 0.5, .brake = c.brake, .engine = v.engineRunning},
                                   [this](double x, double z) { return app.tiles->heightAt(x, z); });
  for (const DrillFault& f : ev.faults) rules->note(f.id, f.severity, f.data, 0.5);
  if (ev.stop) {
    // (into a parked car: it stops there)
    v.vel = {0, 0, 0};
    v.angVel = {0, 0, 0};
    audio->click("bump");
  }
  const bool isExam = lesson && lesson->kind == "exam";
  const InstructorRole speakerRole = isExam ? InstructorRole::Pruefer : InstructorRole::Fahrlehrer;
  const InstructorTone speakerTone = isExam ? InstructorTone::Strict : InstructorTone::Calm;
  if (ev.signal) {
    // the instructor's signal for the emergency stop
    audio->click("beep");
    hud->message(tr("drill.signal", lang), tr("drill.signalSub", lang));
    if (settings.voice && speech.supported()) {
      InstructorUtterance sigUtt;
      sigUtt.role = speakerRole;
      sigUtt.tone = speakerTone;
      sigUtt.priority = UtterancePriority::Urgent;
      sigUtt.text = tr("inst.man.brakeNow", lang);
      speakUtterance(speech, sigUtt, speechSettingsOf(settings), lang);
    }
  }
  if (!ev.remark.empty()) {
    tipText = ev.remark;
    tipUntil = time + 6;
    if (settings.voice && speech.supported() && !ev.signal) {
      const SpeechSettings tuned = modulatedSpeechSettings(speechSettingsOf(settings), lang, speakerRole, speakerTone);
      speech.say(ev.remark, lang, tuned, true);
    }
  }
  lessonLine = d.line();
  taskSub = d.sub();
  const std::string next = ev.next;
  if (next == "again" || next == "next") {
    audio->click("chime");
    drillPlace();
    placeAgain();
  } else if (next == "over")
    finish();
}

}  // namespace fs
