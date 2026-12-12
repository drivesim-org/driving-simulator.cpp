// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of the Driving Instructor & Practical Exam Movie Dialogue Engine
 * (`sim/instructor.h`).
 *
 * Keeps all variant selection deterministic via SplitMix64, enforces per-topic
 * anti-repetition (`kAntiRepeatWindow = 3`), arbitrates urgent safety warnings
 * ahead of ambient or positive chatter, supports all real TUV Hessen Kassel /
 * Baunatal exam traps and multi-camera `CameraCueMode` perspectives, and exports
 * strictly non-overlapping SubRip (`.srt`), structured director JSON, and
 * DriveSim `fsscene` v1 scripts (with smooth spiral `HelixDescent` `CamPath`s).
 */
#include "sim/instructor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

#include "game/nav.h"
#include "platform/json.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "world/types.h"

namespace fs {

namespace {

constexpr double kPi = 3.14159265358979323846;

/**
 * Portable SplitMix64 mixing step so identical seeds produce bit-identical
 * variant sequences across Linux, macOS, Windows, and WebAssembly builds.
 */
uint64_t splitMix64Next(uint64_t& state) {
  uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

/** Count Unicode codepoints in a UTF-8 string (for realistic TTS timing). */
size_t countUtf8Codepoints(std::string_view text) {
  size_t count = 0;
  for (unsigned char c : text) {
    if ((c & 0xC0u) != 0x80u) count++;
  }
  return count;
}

/** Round floating-point timestamps/coordinates cleanly for JSON readability. */
double round4(double v) { return std::round(v * 10000.0) / 10000.0; }
double round3(double v) { return std::round(v * 1000.0) / 1000.0; }
double round2(double v) { return std::round(v * 100.0) / 100.0; }

/**
 * Map a cinematic `CameraCueMode` to the closest native `fsscene` `"car"` camera
 * mode (`"cockpit"`, `"chase"`, `"side"`, `"front"`) understood by `fs_movie`.
 * (`HelixDescent` uses a generated `"path"` step instead of `"car"`.)
 */
const char* fsSceneCarModeForCue(CameraCueMode mode) {
  switch (mode) {
    case CameraCueMode::CabinStudent:
    case CameraCueMode::CabinInstructor:
    case CameraCueMode::CabinExaminer:
    case CameraCueMode::SchulterblickLeft:
    case CameraCueMode::SchulterblickRight:
    case CameraCueMode::MirrorFocus:
      return "cockpit";
    case CameraCueMode::Chase3rdPerson:
    case CameraCueMode::AlgoOverlay:
    case CameraCueMode::TitleCard:
    case CameraCueMode::HelixDescent:
      return "chase";
    case CameraCueMode::Orbit:
      return "side";
    case CameraCueMode::PedestrianPOV:
      return "front";
  }
  return "cockpit";
}

/**
 * Return the ordered candidate i18n key pool for `(topic, tone)`.
 *
 * High-frequency navigation topics (`NavContinueStraight`, `NavTurnRightPermitted`,
 * `NavTurnLeftPermitted`, `NavTempo30Zone`) each provide 4 distinct keys so the
 * anti-repetition ring buffer (`kAntiRepeatWindow = 3`) never repeats within 4
 * consecutive announcements. Tone-defining coaching, welcome, curb, and verdict
 * topics expose strictly tone-separated key pools so `Calm`, `Strict`, and
 * `Lively` personas always maintain an unmistakable voice.
 */
std::vector<const char*> variantPoolFor(InstructorTopic topic, InstructorTone tone) {
  switch (topic) {
    // --- 1. Opening Title & Pre-drive Inspection (Abfahrtskontrolle) ---
    case InstructorTopic::PreDriveTitleCard:
      return {"inst.film.title"};
    case InstructorTopic::PreDriveWelcome:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.pre.welcome.calm"};
        case InstructorTone::Strict: return {"inst.pre.welcome.strict"};
        case InstructorTone::Lively: return {"inst.pre.welcome.lively"};
      }
      break;
    case InstructorTopic::PreDriveWalkaroundTires:
      return {"inst.pre.walkaround.tires"};
    case InstructorTopic::PreDriveWalkaroundLights:
      return {"inst.pre.walkaround.lights"};
    case InstructorTopic::PreDriveSeatMirrors:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.pre.seat.calm"};
        case InstructorTone::Strict: return {"inst.pre.seat.strict"};
        case InstructorTone::Lively: return {"inst.pre.seat.lively"};
      }
      break;
    case InstructorTopic::PreDriveDashboardCheck:
      return {"inst.pre.dashboard"};
    case InstructorTopic::PreDriveGoldenRule:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.pre.goldenRule.calm"};
        case InstructorTone::Strict: return {"inst.pre.goldenRule.strict"};
        case InstructorTone::Lively: return {"inst.pre.goldenRule.lively"};
      }
      break;
    case InstructorTopic::PreDriveTechTires:
      return {"inst.pre.tech.tires"};
    case InstructorTopic::PreDriveTechBrakes:
      return {"inst.pre.tech.brakes"};
    case InstructorTopic::PreDriveTechSafetyKit:
      return {"inst.pre.tech.kit"};
    case InstructorTopic::PreDriveTechLights:
      return {"inst.pre.tech.lights"};
    case InstructorTopic::PreDrivePullOut:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.pre.pullOut.calm"};
        case InstructorTone::Strict: return {"inst.pre.pullOut.strict"};
        case InstructorTone::Lively: return {"inst.pre.pullOut.lively"};
      }
      break;

    // --- 2. Natural Human Navigation ---
    case InstructorTopic::NavContinueStraight:
      switch (tone) {
        case InstructorTone::Calm:
          return {"inst.nav.straight.0", "inst.nav.straight.2", "inst.nav.straight.1", "inst.nav.straight.3"};
        case InstructorTone::Strict:
          return {"inst.nav.straight.1", "inst.nav.straight.0", "inst.nav.straight.2", "inst.nav.straight.3"};
        case InstructorTone::Lively:
          return {"inst.nav.straight.3", "inst.nav.straight.0", "inst.nav.straight.2", "inst.nav.straight.1"};
      }
      break;
    case InstructorTopic::NavTurnRightPermitted:
      switch (tone) {
        case InstructorTone::Calm:
          return {"inst.nav.rightPerm.0", "inst.nav.rightPerm.1", "inst.nav.rightPerm.2", "inst.nav.rightPerm.3"};
        case InstructorTone::Strict:
          return {"inst.nav.rightPerm.2", "inst.nav.rightPerm.0", "inst.nav.rightPerm.1", "inst.nav.rightPerm.3"};
        case InstructorTone::Lively:
          return {"inst.nav.rightPerm.3", "inst.nav.rightPerm.0", "inst.nav.rightPerm.1", "inst.nav.rightPerm.2"};
      }
      break;
    case InstructorTopic::NavTurnLeftPermitted:
      switch (tone) {
        case InstructorTone::Calm:
          return {"inst.nav.leftPerm.0", "inst.nav.leftPerm.1", "inst.nav.leftPerm.2", "inst.nav.leftPerm.3"};
        case InstructorTone::Strict:
          return {"inst.nav.leftPerm.2", "inst.nav.leftPerm.1", "inst.nav.leftPerm.0", "inst.nav.leftPerm.3"};
        case InstructorTone::Lively:
          return {"inst.nav.leftPerm.3", "inst.nav.leftPerm.0", "inst.nav.leftPerm.1", "inst.nav.leftPerm.2"};
      }
      break;
    case InstructorTopic::NavTurnRightLights:
      return {"inst.nav.rightLights.0", "inst.nav.rightLights.1"};
    case InstructorTopic::NavTurnLeftLights:
      return {"inst.nav.leftLights.0", "inst.nav.leftLights.1"};
    case InstructorTopic::NavPriorityBendRight:
      return {"inst.nav.priorityBendRight"};
    case InstructorTopic::NavPriorityBendLeft:
      return {"inst.nav.priorityBendLeft"};
    case InstructorTopic::NavRoundaboutExit:
      return {"inst.nav.roundabout.0", "inst.nav.roundabout.1"};
    case InstructorTopic::NavFollowSign:
      return {"inst.nav.followSign.0", "inst.nav.followSign.1"};
    case InstructorTopic::NavTempo30Zone:
      switch (tone) {
        case InstructorTone::Calm:
          return {"inst.nav.tempo30.0", "inst.nav.tempo30.1", "inst.nav.tempo30.2", "inst.nav.tempo30.3"};
        case InstructorTone::Strict:
          return {"inst.nav.tempo30.2", "inst.nav.tempo30.0", "inst.nav.tempo30.1", "inst.nav.tempo30.3"};
        case InstructorTone::Lively:
          return {"inst.nav.tempo30.3", "inst.nav.tempo30.0", "inst.nav.tempo30.1", "inst.nav.tempo30.2"};
      }
      break;
    case InstructorTopic::NavSpielstrasse7Kmh:
      return {"inst.nav.spielstrasse"};
    case InstructorTopic::NavPullOverStop:
      return {"inst.nav.pullOver"};

    // --- 3. Real Kassel/Baunatal Exam Traps & Engine Showcase Beats ---
    case InstructorTopic::TrapMessehalle:
      return {"inst.trap.messehalle"};
    case InstructorTopic::TrapBrueckenhofTram:
      return {"inst.trap.brueckenhof"};
    case InstructorTopic::TrapThreeSecondGreen:
      return {"inst.trap.green3sec"};
    case InstructorTopic::TrapBaunatalHiddenSign:
      return {"inst.trap.hiddenSign"};
    case InstructorTopic::TrapLeftTurnDontFollow:
      return {"inst.trap.leftDontFollow"};
    case InstructorTopic::ShowcaseCrashComment:
      return {"inst.showcase.crash"};
    case InstructorTopic::ShowcaseMudComment:
      return {"inst.showcase.mud"};

    // --- 4. Live Coaching & Realistic Reactions ---
    case InstructorTopic::CoachMirrorShoulder:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.mirror.calm.0", "inst.coach.mirror.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.mirror.strict.0", "inst.coach.mirror.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.mirror.lively.0", "inst.coach.mirror.lively.1"};
      }
      break;
    case InstructorTopic::CoachMissingBlinker:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.blinker.calm.0", "inst.coach.blinker.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.blinker.strict.0", "inst.coach.blinker.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.blinker.lively.0", "inst.coach.blinker.lively.1"};
      }
      break;
    case InstructorTopic::CoachCyclistRightTurn:
      return {"inst.coach.cyclistRight"};
    case InstructorTopic::CoachSpeeding:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.speed.calm.0", "inst.coach.speed.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.speed.strict.0", "inst.coach.speed.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.speed.lively.0", "inst.coach.speed.lively.1"};
      }
      break;
    case InstructorTopic::CoachTooSlow:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.slow.calm.0", "inst.coach.slow.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.slow.strict.0", "inst.coach.slow.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.slow.lively.0", "inst.coach.slow.lively.1"};
      }
      break;
    case InstructorTopic::CoachSpielstrasseOver7:
      return {"inst.coach.spielstrasseFast"};
    case InstructorTopic::CoachStallRecovery:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.stall.calm.0", "inst.coach.stall.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.stall.strict.0", "inst.coach.stall.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.stall.lively.0", "inst.coach.stall.lively.1"};
      }
      break;
    case InstructorTopic::CoachUpshiftHighRpm:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.shift.calm.0", "inst.coach.shift.calm.1"};
        case InstructorTone::Strict: return {"inst.coach.shift.strict.0", "inst.coach.shift.strict.1"};
        case InstructorTone::Lively: return {"inst.coach.shift.lively.0", "inst.coach.shift.lively.1"};
      }
      break;
    case InstructorTopic::CoachWetIcyHeadway:
      return {"inst.coach.wet.0", "inst.coach.wet.1"};
    case InstructorTopic::CoachPedestrianCrosswalk:
      return {"inst.coach.ped.0", "inst.coach.ped.1"};
    case InstructorTopic::CoachTramPriority:
      return {"inst.coach.tram"};
    case InstructorTopic::CoachStopSignFullStop:
      return {"inst.coach.stopSign.0", "inst.coach.stopSign.1"};
    case InstructorTopic::CoachRedLightStop:
      return {"inst.coach.redLight.0", "inst.coach.redLight.1"};
    case InstructorTopic::CoachTailgating:
      return {"inst.coach.tailgate.0", "inst.coach.tailgate.1"};
    case InstructorTopic::CoachCurbProximity:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.coach.curb.calm"};
        case InstructorTone::Strict: return {"inst.coach.curb.strict"};
        case InstructorTone::Lively: return {"inst.coach.curb.lively"};
      }
      break;
    case InstructorTopic::CoachAutobahnCruise130:
      return {"inst.coach.autobahn130"};

    // --- 5. Practical Exam Manoeuvres ---
    case InstructorTopic::ManeuverParallelPark:
      return {"inst.man.parallel.0", "inst.man.parallel.1"};
    case InstructorTopic::ManeuverReverseCorner:
      return {"inst.man.reverseCorner.0", "inst.man.reverseCorner.1"};
    case InstructorTopic::ManeuverThreePointTurn:
      return {"inst.man.turn3pt.0", "inst.man.turn3pt.1"};
    case InstructorTopic::ManeuverEmergencyStopPrep:
      return {"inst.man.brakePrep"};
    case InstructorTopic::ManeuverEmergencyStopNow:
      return {"inst.man.brakeNow"};
    case InstructorTopic::ManeuverAutobahnMerge:
      return {"inst.man.autobahnMerge.0", "inst.man.autobahnMerge.1"};

    // --- 6. Genuine Positive Reinforcement / Praise ---
    case InstructorTopic::PraiseCleanMerge:
      return {"inst.praise.merge.0", "inst.praise.merge.1"};
    case InstructorTopic::PraiseShoulderCheck:
      return {"inst.praise.shoulder.0", "inst.praise.shoulder.1"};
    case InstructorTopic::PraiseSmoothBraking:
      return {"inst.praise.brake.0", "inst.praise.brake.1"};
    case InstructorTopic::PraiseParallelPark:
      return {"inst.praise.park"};
    case InstructorTopic::PraiseCalmStallRecovery:
      return {"inst.praise.stallRecover"};
    case InstructorTopic::PraiseLeftTurnIndependent:
      return {"inst.praise.leftIndependent"};

    // --- 7. Critical Intervention & Exam Verdict ---
    case InstructorTopic::UrgentBrakeIntervention:
      return {"inst.urgent.brake.0", "inst.urgent.brake.1"};
    case InstructorTopic::UrgentSteerIntervention:
      return {"inst.urgent.steer.0", "inst.urgent.steer.1"};
    case InstructorTopic::ExamPassed:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.verdict.pass.calm"};
        case InstructorTone::Strict: return {"inst.verdict.pass.strict"};
        case InstructorTone::Lively: return {"inst.verdict.pass.lively"};
      }
      break;
    case InstructorTopic::ExamPassedTuvCenter:
      return {"inst.verdict.pass.tuv"};
    case InstructorTopic::ExamFailed:
      switch (tone) {
        case InstructorTone::Calm: return {"inst.verdict.fail.calm"};
        case InstructorTone::Strict: return {"inst.verdict.fail.strict"};
        case InstructorTone::Lively: return {"inst.verdict.fail.lively"};
      }
      break;
  }
  return {"inst.nav.straight.0"};
}

}  // namespace

// ============================================================================
// Persona helpers & TTS modulation
// ============================================================================

VoiceProfile voiceProfileFor(InstructorRole role, InstructorTone tone) {
  if (role == InstructorRole::Pruefer) {
    // Deeper, measured rear-seat official TUV/DEKRA examiner voice
    switch (tone) {
      case InstructorTone::Calm: return {.voiceRateMod = 0.93, .voicePitchMod = 0.91};
      case InstructorTone::Strict: return {.voiceRateMod = 0.98, .voicePitchMod = 0.86};
      case InstructorTone::Lively: return {.voiceRateMod = 1.01, .voicePitchMod = 0.93};
    }
  }
  // Front-seat driving instructor (warmer / brighter timbre than Pruefer)
  switch (tone) {
    case InstructorTone::Calm: return {.voiceRateMod = 0.96, .voicePitchMod = 1.04};
    case InstructorTone::Strict: return {.voiceRateMod = 1.04, .voicePitchMod = 0.97};
    case InstructorTone::Lively: return {.voiceRateMod = 1.07, .voicePitchMod = 1.09};
  }
  return {};
}

SpeechSettings modulatedSpeechSettings(const SpeechSettings& base, const std::string& lang, InstructorRole role, InstructorTone tone) {
  SpeechSettings out = base;
  SpeechPref pref = prefOf(base.speech, lang);
  const VoiceProfile vp = voiceProfileFor(role, tone);
  pref.rate = std::clamp(pref.rate * vp.voiceRateMod, RATE_RANGE[0], RATE_RANGE[1]);
  pref.pitch = std::clamp(pref.pitch * vp.voicePitchMod, PITCH_RANGE[0], PITCH_RANGE[1]);
  out.speech[lang] = pref;
  return out;
}

bool speakUtterance(Speech& speaker, const InstructorUtterance& utterance, const SpeechSettings& baseSettings, const std::string& lang) {
  if (!baseSettings.voice || utterance.text.empty()) return false;
  const SpeechSettings tuned = modulatedSpeechSettings(baseSettings, lang, utterance.role, utterance.tone);
  const bool queue = utterance.priority < UtterancePriority::Urgent;
  return speaker.say(utterance.text, lang, tuned, queue);
}

const char* roleId(InstructorRole role) {
  return role == InstructorRole::Pruefer ? "pruefer" : "fahrlehrer";
}

const char* toneId(InstructorTone tone) {
  switch (tone) {
    case InstructorTone::Calm: return "calm";
    case InstructorTone::Strict: return "strict";
    case InstructorTone::Lively: return "lively";
  }
  return "calm";
}

const char* modeId(InstructorMode mode) {
  switch (mode) {
    case InstructorMode::Lesson: return "lesson";
    case InstructorMode::Exam: return "exam";
    case InstructorMode::FreeCoach: return "freeCoach";
  }
  return "exam";
}

const char* priorityId(UtterancePriority priority) {
  switch (priority) {
    case UtterancePriority::Ambient: return "ambient";
    case UtterancePriority::Praise: return "praise";
    case UtterancePriority::Coaching: return "coaching";
    case UtterancePriority::Navigation: return "navigation";
    case UtterancePriority::Maneuver: return "maneuver";
    case UtterancePriority::Urgent: return "urgent";
    case UtterancePriority::ExamVerdict: return "examVerdict";
  }
  return "navigation";
}

const char* topicId(InstructorTopic topic) {
  switch (topic) {
    case InstructorTopic::PreDriveTitleCard: return "preDriveTitleCard";
    case InstructorTopic::PreDriveWelcome: return "preDriveWelcome";
    case InstructorTopic::PreDriveWalkaroundTires: return "preDriveWalkaroundTires";
    case InstructorTopic::PreDriveWalkaroundLights: return "preDriveWalkaroundLights";
    case InstructorTopic::PreDriveSeatMirrors: return "preDriveSeatMirrors";
    case InstructorTopic::PreDriveDashboardCheck: return "preDriveDashboardCheck";
    case InstructorTopic::PreDriveGoldenRule: return "preDriveGoldenRule";
    case InstructorTopic::PreDriveTechTires: return "preDriveTechTires";
    case InstructorTopic::PreDriveTechBrakes: return "preDriveTechBrakes";
    case InstructorTopic::PreDriveTechSafetyKit: return "preDriveTechSafetyKit";
    case InstructorTopic::PreDriveTechLights: return "preDriveTechLights";
    case InstructorTopic::PreDrivePullOut: return "preDrivePullOut";
    case InstructorTopic::NavContinueStraight: return "navContinueStraight";
    case InstructorTopic::NavTurnRightPermitted: return "navTurnRightPermitted";
    case InstructorTopic::NavTurnLeftPermitted: return "navTurnLeftPermitted";
    case InstructorTopic::NavTurnRightLights: return "navTurnRightLights";
    case InstructorTopic::NavTurnLeftLights: return "navTurnLeftLights";
    case InstructorTopic::NavPriorityBendRight: return "navPriorityBendRight";
    case InstructorTopic::NavPriorityBendLeft: return "navPriorityBendLeft";
    case InstructorTopic::NavRoundaboutExit: return "navRoundaboutExit";
    case InstructorTopic::NavFollowSign: return "navFollowSign";
    case InstructorTopic::NavTempo30Zone: return "navTempo30Zone";
    case InstructorTopic::NavSpielstrasse7Kmh: return "navSpielstrasse7Kmh";
    case InstructorTopic::NavPullOverStop: return "navPullOverStop";
    case InstructorTopic::TrapMessehalle: return "trapMessehalle";
    case InstructorTopic::TrapBrueckenhofTram: return "trapBrueckenhofTram";
    case InstructorTopic::TrapThreeSecondGreen: return "trapThreeSecondGreen";
    case InstructorTopic::TrapBaunatalHiddenSign: return "trapBaunatalHiddenSign";
    case InstructorTopic::TrapLeftTurnDontFollow: return "trapLeftTurnDontFollow";
    case InstructorTopic::ShowcaseCrashComment: return "showcaseCrashComment";
    case InstructorTopic::ShowcaseMudComment: return "showcaseMudComment";
    case InstructorTopic::CoachMirrorShoulder: return "coachMirrorShoulder";
    case InstructorTopic::CoachMissingBlinker: return "coachMissingBlinker";
    case InstructorTopic::CoachCyclistRightTurn: return "coachCyclistRightTurn";
    case InstructorTopic::CoachSpeeding: return "coachSpeeding";
    case InstructorTopic::CoachTooSlow: return "coachTooSlow";
    case InstructorTopic::CoachSpielstrasseOver7: return "coachSpielstrasseOver7";
    case InstructorTopic::CoachStallRecovery: return "coachStallRecovery";
    case InstructorTopic::CoachUpshiftHighRpm: return "coachUpshiftHighRpm";
    case InstructorTopic::CoachWetIcyHeadway: return "coachWetIcyHeadway";
    case InstructorTopic::CoachPedestrianCrosswalk: return "coachPedestrianCrosswalk";
    case InstructorTopic::CoachTramPriority: return "coachTramPriority";
    case InstructorTopic::CoachStopSignFullStop: return "coachStopSignFullStop";
    case InstructorTopic::CoachRedLightStop: return "coachRedLightStop";
    case InstructorTopic::CoachTailgating: return "coachTailgating";
    case InstructorTopic::CoachCurbProximity: return "coachCurbProximity";
    case InstructorTopic::CoachAutobahnCruise130: return "coachAutobahnCruise130";
    case InstructorTopic::ManeuverParallelPark: return "maneuverParallelPark";
    case InstructorTopic::ManeuverReverseCorner: return "maneuverReverseCorner";
    case InstructorTopic::ManeuverThreePointTurn: return "maneuverThreePointTurn";
    case InstructorTopic::ManeuverEmergencyStopPrep: return "maneuverEmergencyStopPrep";
    case InstructorTopic::ManeuverEmergencyStopNow: return "maneuverEmergencyStopNow";
    case InstructorTopic::ManeuverAutobahnMerge: return "maneuverAutobahnMerge";
    case InstructorTopic::PraiseCleanMerge: return "praiseCleanMerge";
    case InstructorTopic::PraiseShoulderCheck: return "praiseShoulderCheck";
    case InstructorTopic::PraiseSmoothBraking: return "praiseSmoothBraking";
    case InstructorTopic::PraiseParallelPark: return "praiseParallelPark";
    case InstructorTopic::PraiseCalmStallRecovery: return "praiseCalmStallRecovery";
    case InstructorTopic::PraiseLeftTurnIndependent: return "praiseLeftTurnIndependent";
    case InstructorTopic::UrgentBrakeIntervention: return "urgentBrakeIntervention";
    case InstructorTopic::UrgentSteerIntervention: return "urgentSteerIntervention";
    case InstructorTopic::ExamPassed: return "examPassed";
    case InstructorTopic::ExamPassedTuvCenter: return "examPassedTuvCenter";
    case InstructorTopic::ExamFailed: return "examFailed";
  }
  return "navContinueStraight";
}

const char* cameraShotId(CameraShot shot) {
  switch (shot) {
    case CameraShot::CockpitDriver: return "CockpitDriver";
    case CameraShot::OverShoulderInstructor: return "OverShoulderInstructor";
    case CameraShot::MirrorCloseup: return "MirrorCloseup";
    case CameraShot::ExteriorChase: return "ExteriorChase";
    case CameraShot::JunctionWide: return "JunctionWide";
    case CameraShot::CurbParkLow: return "CurbParkLow";
    case CameraShot::ExamDebrief: return "ExamDebrief";
  }
  return "CockpitDriver";
}

const char* cameraCueModeId(CameraCueMode cueMode) {
  switch (cueMode) {
    case CameraCueMode::TitleCard: return "TitleCard";
    case CameraCueMode::HelixDescent: return "HelixDescent";
    case CameraCueMode::CabinStudent: return "CabinStudent";
    case CameraCueMode::CabinInstructor: return "CabinInstructor";
    case CameraCueMode::CabinExaminer: return "CabinExaminer";
    case CameraCueMode::SchulterblickLeft: return "SchulterblickLeft";
    case CameraCueMode::SchulterblickRight: return "SchulterblickRight";
    case CameraCueMode::MirrorFocus: return "MirrorFocus";
    case CameraCueMode::Chase3rdPerson: return "Chase3rdPerson";
    case CameraCueMode::Orbit: return "Orbit";
    case CameraCueMode::PedestrianPOV: return "PedestrianPOV";
    case CameraCueMode::AlgoOverlay: return "AlgoOverlay";
  }
  return "CabinStudent";
}

std::string localizedRoleName(InstructorRole role, std::string_view lang) {
  return tr(role == InstructorRole::Pruefer ? "inst.role.pruefer" : "inst.role.fahrlehrer", lang);
}

// ============================================================================
// RuleContext + PlayerSnapshot + NavHint adapter
// ============================================================================

void fillInstructorContext(InstructorContext& out, const RuleContext& rc, const PlayerSnapshot& player, const NavHint* nav) {
  out.worldX = player.x;
  out.worldZ = player.z;
  out.yaw = player.yaw;
  out.speedMps = player.speed;
  out.speedLimitKmh = rc.limit;
  out.indicator = player.indicator;
  out.lookYawRad = player.lookYaw;
  out.seatbeltFastened = player.seatbelt;
  out.handbrakeOn = player.handbrake > 0.5;
  out.engineStalled = player.stalled;
  out.engineRunning = !player.stalled;
  out.lowBeamOn = player.lowBeam;
  out.roadWetOrIcy = player.isWet || rc.wetLimitActive;
  out.urban = rc.urban;
  out.onMotorway = !rc.urban && rc.limit == 0.0;
  out.zoneLimitKmh = rc.zone;
  out.roadName = rc.roadName;

  out.upcomingHasTrafficLights = false;
  out.upcomingRightBeforeLeft = false;
  out.upcomingStopSign = false;
  out.upcomingRedLight = false;
  if (rc.junction) {
    const auto& j = *rc.junction;
    out.upcomingHasTrafficLights = (j.ctrl == CTRL_SIGNALS && !j.dark);
    out.upcomingRightBeforeLeft = (j.ctrl == CTRL_RBL || j.role == ROLE_RBL);
    out.upcomingStopSign = (j.role == ROLE_STOP);
    out.upcomingRedLight = (j.ctrl == CTRL_SIGNALS && !j.dark && j.signal == SIG_RED && j.arrow != SIG_GREEN);
    if (out.distToTurnM < 0.0) out.distToTurnM = j.dist;
  }

  if (nav) {
    out.distToTurnM = nav->dist;
    out.roundaboutExit = nav->n;
    if (nav->what == "navRight") {
      out.upcomingTurn = UpcomingTurnKind::Right;
    } else if (nav->what == "navLeft") {
      out.upcomingTurn = UpcomingTurnKind::Left;
    } else if (nav->what == "navStraight") {
      out.upcomingTurn = UpcomingTurnKind::Straight;
    } else if (nav->what == "navRoundabout") {
      out.upcomingTurn = UpcomingTurnKind::Roundabout;
    } else if (nav->what == "navMotorway") {
      out.upcomingTurn = UpcomingTurnKind::AutobahnMerge;
    } else if (nav->what == "routeDone") {
      out.upcomingTurn = UpcomingTurnKind::PullOver;
    } else {
      out.upcomingTurn = UpcomingTurnKind::None;
    }
  }
}

// ============================================================================
// ExamMovieScript — timeline, SubRip .srt, director JSON, fsscene JSON
// ============================================================================

double ExamMovieScript::estimateSpeechSeconds(std::string_view text, double voiceRateMod) {
  const size_t chars = countUtf8Codepoints(text);
  const double rate = std::clamp(voiceRateMod, 0.6, 1.6);
  const double raw = 0.75 + (static_cast<double>(chars) / (14.5 * rate));
  return std::clamp(round2(raw), 1.6, 11.0);
}

void ExamMovieScript::recordCue(MovieCue cue, double minGapSec) {
  const double gap = std::max(0.02, minGapSec);
  if (cue.startSec < 0.0) cue.startSec = 0.0;
  const double minDur = 1.2;
  if (cue.endSec <= cue.startSec + 0.05) {
    cue.endSec = cue.startSec + std::max(minDur, estimateSpeechSeconds(cue.text, cue.voiceRateMod));
  }
  const double desiredDur = std::max(minDur, cue.endSec - cue.startSec);

  if (!cues.empty()) {
    MovieCue& prev = cues.back();
    if (cue.startSec < prev.endSec + gap) {
      const bool urgentPreempt =
          (cue.priority >= UtterancePriority::Urgent && cue.priority > prev.priority) || cue.priority == UtterancePriority::ExamVerdict;
      if (urgentPreempt && cue.startSec >= prev.startSec + 0.5 + gap) {
        prev.endSec = round3(cue.startSec - gap);
      } else {
        cue.startSec = round3(prev.endSec + gap);
        cue.endSec = round3(cue.startSec + desiredDur);
      }
    }
  }

  cue.startSec = round3(cue.startSec);
  cue.endSec = round3(std::max(cue.endSec, cue.startSec + 0.5));
  cues.push_back(std::move(cue));
}

void ExamMovieScript::recordUtterance(const InstructorUtterance& utterance, double minGapSec) {
  MovieCue cue;
  cue.startSec = utterance.timeSec;
  cue.endSec = utterance.timeSec + utterance.estimatedDurationSec;
  cue.worldX = utterance.worldX;
  cue.worldZ = utterance.worldZ;
  cue.speaker = utterance.speaker;
  cue.role = utterance.role;
  cue.tone = utterance.tone;
  cue.priority = utterance.priority;
  cue.topic = utterance.topic;
  cue.key = utterance.key;
  cue.text = utterance.text;
  cue.cameraShot = utterance.cameraShot;
  cue.cameraCue = utterance.cameraCue;
  cue.voiceRateMod = utterance.voiceRateMod;
  cue.voicePitchMod = utterance.voicePitchMod;
  recordCue(std::move(cue), minGapSec);
}

double ExamMovieScript::durationSec() const {
  if (cues.empty()) return 0.0;
  return cues.back().endSec;
}

std::string ExamMovieScript::formatSrtTimestamp(double seconds) {
  const double clamped = std::max(0.0, seconds);
  const uint64_t totalMs = static_cast<uint64_t>(std::llround(clamped * 1000.0));
  const uint64_t ms = totalMs % 1000ULL;
  const uint64_t totalSec = totalMs / 1000ULL;
  const uint64_t sec = totalSec % 60ULL;
  const uint64_t totalMin = totalSec / 60ULL;
  const uint64_t min = totalMin % 60ULL;
  const uint64_t hrs = totalMin / 60ULL;
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu,%03llu", static_cast<unsigned long long>(hrs),
                static_cast<unsigned long long>(min), static_cast<unsigned long long>(sec), static_cast<unsigned long long>(ms));
  return std::string(buf);
}

std::string ExamMovieScript::exportSrt() const {
  std::string out;
  out.reserve(cues.size() * 140);
  double lastEnd = -1.0;
  for (size_t i = 0; i < cues.size(); i++) {
    const MovieCue& c = cues[i];
    double start = std::max(0.0, c.startSec);
    if (lastEnd >= 0.0 && start < lastEnd) start = lastEnd;
    const double end = std::max(start + 0.25, c.endSec);
    lastEnd = end;

    out += std::to_string(i + 1);
    out += '\n';
    out += formatSrtTimestamp(start);
    out += " --> ";
    out += formatSrtTimestamp(end);
    out += '\n';
    if (!c.speaker.empty()) {
      out += '[';
      out += c.speaker;
      out += "] ";
    }
    out += c.text;
    out += "\n\n";
  }
  return out;
}

std::string ExamMovieScript::exportDirectorJson() const {
  JsonWriter w;
  w.beginObject();
  w.key("format");
  w.string("drivesim-exam-director-v2");
  w.key("title");
  w.string(title);
  w.key("lang");
  w.string(lang);
  w.key("seed");
  w.number(static_cast<double>(seed));
  w.key("width");
  w.number(width);
  w.key("height");
  w.number(height);
  w.key("fps");
  w.number(fps);
  w.key("durationSec");
  w.number(round3(durationSec()));
  w.key("cueCount");
  w.number(static_cast<double>(cues.size()));
  w.key("cues");
  w.beginArray();
  for (size_t i = 0; i < cues.size(); i++) {
    const MovieCue& c = cues[i];
    w.beginObject();
    w.key("index");
    w.number(static_cast<double>(i + 1));
    if (!c.beatId.empty()) {
      w.key("beatId");
      w.string(c.beatId);
    }
    if (!c.locationTag.empty()) {
      w.key("locationTag");
      w.string(c.locationTag);
    }
    w.key("startSec");
    w.number(round3(c.startSec));
    w.key("endSec");
    w.number(round3(c.endSec));
    w.key("worldX");
    w.number(round2(c.worldX));
    w.key("worldZ");
    w.number(round2(c.worldZ));
    w.key("speaker");
    w.string(c.speaker);
    w.key("role");
    w.string(roleId(c.role));
    w.key("tone");
    w.string(toneId(c.tone));
    w.key("priority");
    w.string(priorityId(c.priority));
    w.key("topic");
    w.string(topicId(c.topic));
    w.key("cameraShot");
    w.string(cameraShotId(c.cameraShot));
    w.key("cameraCue");
    w.string(cameraCueModeId(c.cameraCue));
    if (!c.visualShowcase.empty()) {
      w.key("visualShowcase");
      w.string(c.visualShowcase);
    }
    if (c.standingCastCount > 0) {
      w.key("standingCastCount");
      w.number(c.standingCastCount);
    }
    if (c.algoOverlayActive) {
      w.key("algoOverlayActive");
      w.boolean(true);
    }
    if (c.helixTurns > 0.0 || c.cameraCue == CameraCueMode::HelixDescent) {
      w.key("helix");
      w.beginObject();
      w.key("radiusM");
      w.number(round2(c.helixRadiusM > 0.0 ? c.helixRadiusM : 28.0));
      w.key("startHeightM");
      w.number(round2(c.helixStartHeightM > 0.0 ? c.helixStartHeightM : 38.0));
      w.key("turns");
      w.number(round2(c.helixTurns > 0.0 ? c.helixTurns : 1.35));
      w.endObject();
    }
    w.key("voiceRateMod");
    w.number(round3(c.voiceRateMod));
    w.key("voicePitchMod");
    w.number(round3(c.voicePitchMod));
    w.key("key");
    w.string(c.key);
    w.key("text");
    w.string(c.text);
    w.endObject();
  }
  w.endArray();
  w.endObject();
  return w.take();
}

std::string ExamMovieScript::exportFsSceneJson() const {
  // Collect spiral camera paths for any HelixDescent cues
  struct SpiralSpec {
    std::string id;
    double cx = 0.0;
    double cz = 0.0;
    double radius = 28.0;
    double startH = 38.0;
    double turns = 1.35;
    double dur = 6.0;
  };
  std::vector<SpiralSpec> spirals;
  std::vector<std::string> cuePathId(cues.size());

  double camCursorPlan = 0.0;
  for (size_t i = 0; i < cues.size(); i++) {
    const MovieCue& c = cues[i];
    const double nextStart = (i + 1 < cues.size()) ? cues[i + 1].startSec : c.endSec + 1.0;
    const double segEnd = std::max(camCursorPlan + 0.5, nextStart);
    const double dur = round2(segEnd - camCursorPlan);
    if (c.cameraCue == CameraCueMode::HelixDescent) {
      SpiralSpec sp;
      sp.id = "p-helix-" + std::to_string(spirals.size() + 1);
      sp.cx = c.worldX;
      sp.cz = c.worldZ;
      sp.radius = c.helixRadiusM > 0.0 ? c.helixRadiusM : 28.0;
      sp.startH = c.helixStartHeightM > 0.0 ? c.helixStartHeightM : 38.0;
      sp.turns = c.helixTurns > 0.0 ? c.helixTurns : 1.35;
      sp.dur = std::max(2.0, dur);
      cuePathId[i] = sp.id;
      spirals.push_back(std::move(sp));
    }
    camCursorPlan = segEnd;
  }

  JsonWriter w;
  w.beginObject();
  w.key("fsscene");
  w.number(1);
  w.key("scene");
  w.beginObject();
  w.key("id");
  w.string("s-exam-film");
  w.key("name");
  w.string(title);
  if (!cues.empty()) {
    w.key("start");
    w.beginObject();
    w.key("x");
    w.number(round2(cues.front().worldX));
    w.key("z");
    w.number(round2(cues.front().worldZ));
    w.key("yaw");
    w.number(0);
    w.endObject();
  }
  w.key("w");
  w.number(width);
  w.key("h");
  w.number(height);
  w.key("fps");
  w.number(fps);
  w.key("steps");
  w.beginArray();

  double camCursor = 0.0;
  if (cues.empty()) {
    w.beginObject();
    w.key("k");
    w.string("car");
    w.key("t");
    w.number(0);
    w.key("d");
    w.number(4.0);
    w.key("mode");
    w.string("cockpit");
    w.endObject();
  } else {
    for (size_t i = 0; i < cues.size(); i++) {
      const MovieCue& c = cues[i];
      const double nextStart = (i + 1 < cues.size()) ? cues[i + 1].startSec : c.endSec + 1.0;
      const double segEnd = std::max(camCursor + 0.5, nextStart);
      const double dur = round2(segEnd - camCursor);
      w.beginObject();
      if (!cuePathId[i].empty()) {
        w.key("k");
        w.string("path");
        w.key("t");
        w.number(round2(camCursor));
        w.key("d");
        w.number(dur);
        w.key("ref");
        w.string(cuePathId[i]);
      } else {
        w.key("k");
        w.string("car");
        w.key("t");
        w.number(round2(camCursor));
        w.key("d");
        w.number(dur);
        w.key("mode");
        w.string(fsSceneCarModeForCue(c.cameraCue));
      }
      w.endObject();
      camCursor = segEnd;
    }

    for (const MovieCue& c : cues) {
      w.beginObject();
      w.key("k");
      w.string("title");
      w.key("t");
      w.number(round2(c.startSec));
      w.key("d");
      w.number(round2(std::max(0.5, c.endSec - c.startSec)));
      w.key("text");
      w.string(c.speaker.empty() ? std::string(cameraCueModeId(c.cameraCue)) : ("[" + c.speaker + "]"));
      w.key("sub");
      w.string(c.text);
      w.endObject();
    }
  }

  w.endArray();
  w.endObject();
  w.key("views");
  w.beginArray();
  w.endArray();

  // Emit smooth 16-keyframe descending spiral crane paths for HelixDescent cues
  w.key("paths");
  w.beginArray();
  for (const SpiralSpec& sp : spirals) {
    w.beginObject();
    w.key("id");
    w.string(sp.id);
    w.key("name");
    w.string("Helix Descent");
    w.key("ease");
    w.string("inout");
    w.key("look");
    w.beginObject();
    w.key("k");
    w.string("car");
    w.endObject();
    w.key("keys");
    w.beginArray();
    constexpr int kSteps = 16;
    for (int k = 0; k < kSteps; k++) {
      const double u = static_cast<double>(k) / static_cast<double>(kSteps - 1);
      const double angle = u * sp.turns * 2.0 * kPi;
      const double r = sp.radius * (1.0 - 0.80 * u);
      const double h = 2.2 + (sp.startH - 2.2) * std::pow(1.0 - u, 1.45);
      const double px = sp.cx + std::sin(angle) * r;
      const double pz = sp.cz + std::cos(angle) * r;
      const double yaw = std::atan2(-(sp.cx - px), -(sp.cz - pz));
      const double pitch = std::atan2(1.4 - h, std::max(0.5, r));
      w.beginObject();
      w.key("t");
      w.number(round2(u * sp.dur));
      w.key("x");
      w.number(round2(px));
      w.key("y");
      w.number(round2(h));
      w.key("z");
      w.number(round2(pz));
      w.key("yaw");
      w.number(round4(yaw));
      w.key("pitch");
      w.number(round4(pitch));
      w.key("fov");
      w.number(round2(52.0 - 4.0 * u));
      w.endObject();
    }
    w.endArray();
    w.endObject();
  }
  w.endArray();
  w.endObject();
  return w.take();
}

// ============================================================================
// InstructorDirector — situational logic, anti-repeat, priority arbitration
// ============================================================================

InstructorDirector::InstructorDirector(InstructorConfig config) : config_(std::move(config)) {
  reset(config_.seed);
}

void InstructorDirector::reset(std::optional<uint64_t> newSeed) {
  if (newSeed) config_.seed = *newSeed;
  rngState_ = config_.seed == 0 ? 0x243F6A8885A308D3ULL : config_.seed;
  nextSeq_ = 1;
  lastTimeSec_ = 0.0;
  activeUntilSec_ = -1000.0;
  active_.reset();
  queue_.clear();
  topicCooldownUntil_.clear();
  categoryCooldownUntil_.fill(-1000.0);
  recentVariants_.clear();

  speedingTimer_ = 0.0;
  slowTimer_ = 0.0;
  spielstrasseFastTimer_ = 0.0;
  highRpmTimer_ = 0.0;
  tailgateTimer_ = 0.0;
  curbTimer_ = 0.0;
  wasStalled_ = false;
  recoveredAfterStallPending_ = false;
  stallRecoveredTimer_ = 0.0;
  lastZoneLimit_ = 0;
  wasWet_ = false;
  emergencySignalled_ = false;
  announcedTurn_ = UpcomingTurnKind::None;
  announcedRoundaboutExit_ = 0;
  announcedDirection_.clear();
  turnReminderResetDist_ = -1.0;
  shoulderCheckSeenForTurn_ = false;
  indicatorWarnedForTurn_ = false;
  mirrorWarnedForTurn_ = false;

  script_.clear();
  script_.lang = config_.lang;
  script_.seed = config_.seed;
}

void InstructorDirector::setLanguage(std::string lang) {
  config_.lang = std::move(lang);
  script_.lang = config_.lang;
}

void InstructorDirector::setSeed(uint64_t seed) {
  config_.seed = seed;
  rngState_ = seed == 0 ? 0x243F6A8885A308D3ULL : seed;
  script_.seed = seed;
}

uint64_t InstructorDirector::nextRand() { return splitMix64Next(rngState_); }

double InstructorDirector::navigationAdvanceDistanceM(double speedMps, bool onMotorway, double speedLimitKmh) {
  const double speedKmh = std::max(0.0, std::abs(speedMps) * 3.6);
  const double effectiveKmh = std::max(speedKmh, speedLimitKmh > 0.0 ? speedLimitKmh * 0.65 : 0.0);
  if (onMotorway || effectiveKmh > 100.0) {
    return std::clamp(360.0 + (std::max(speedKmh, 100.0) - 100.0) * 3.5, 360.0, 500.0);
  }
  if (effectiveKmh > 55.0) {
    return std::clamp(250.0 + (effectiveKmh - 55.0) * 2.8, 250.0, 380.0);
  }
  return std::clamp(35.0 + std::abs(speedMps) * 8.5, 70.0, 140.0);
}

InstructorRole InstructorDirector::speakerFor(InstructorTopic topic) const {
  if (config_.mode != InstructorMode::Exam) return InstructorRole::Fahrlehrer;
  switch (topic) {
    case InstructorTopic::PreDriveTitleCard:
    case InstructorTopic::PreDriveWelcome:
    case InstructorTopic::PreDriveWalkaroundTires:
    case InstructorTopic::PreDriveWalkaroundLights:
    case InstructorTopic::PreDriveDashboardCheck:
    case InstructorTopic::PreDriveGoldenRule:
    case InstructorTopic::PreDriveTechTires:
    case InstructorTopic::PreDriveTechBrakes:
    case InstructorTopic::PreDriveTechSafetyKit:
    case InstructorTopic::PreDriveTechLights:
    case InstructorTopic::NavContinueStraight:
    case InstructorTopic::NavTurnRightPermitted:
    case InstructorTopic::NavTurnLeftPermitted:
    case InstructorTopic::NavTurnRightLights:
    case InstructorTopic::NavTurnLeftLights:
    case InstructorTopic::NavPriorityBendRight:
    case InstructorTopic::NavPriorityBendLeft:
    case InstructorTopic::NavRoundaboutExit:
    case InstructorTopic::NavFollowSign:
    case InstructorTopic::NavTempo30Zone:
    case InstructorTopic::NavSpielstrasse7Kmh:
    case InstructorTopic::NavPullOverStop:
    case InstructorTopic::TrapMessehalle:
    case InstructorTopic::TrapBrueckenhofTram:
    case InstructorTopic::TrapThreeSecondGreen:
    case InstructorTopic::ManeuverParallelPark:
    case InstructorTopic::ManeuverReverseCorner:
    case InstructorTopic::ManeuverThreePointTurn:
    case InstructorTopic::ManeuverEmergencyStopPrep:
    case InstructorTopic::ManeuverEmergencyStopNow:
    case InstructorTopic::ExamPassed:
    case InstructorTopic::ExamPassedTuvCenter:
    case InstructorTopic::ExamFailed:
      return InstructorRole::Pruefer;
    default:
      return InstructorRole::Fahrlehrer;
  }
}

UtterancePriority InstructorDirector::priorityFor(InstructorTopic topic) {
  switch (topic) {
    case InstructorTopic::ExamPassed:
    case InstructorTopic::ExamPassedTuvCenter:
    case InstructorTopic::ExamFailed:
      return UtterancePriority::ExamVerdict;

    case InstructorTopic::UrgentBrakeIntervention:
    case InstructorTopic::UrgentSteerIntervention:
    case InstructorTopic::ManeuverEmergencyStopNow:
    case InstructorTopic::CoachPedestrianCrosswalk:
    case InstructorTopic::CoachTramPriority:
    case InstructorTopic::CoachRedLightStop:
    case InstructorTopic::CoachStopSignFullStop:
    case InstructorTopic::CoachCyclistRightTurn:
    case InstructorTopic::TrapLeftTurnDontFollow:
      return UtterancePriority::Urgent;

    case InstructorTopic::ManeuverParallelPark:
    case InstructorTopic::ManeuverReverseCorner:
    case InstructorTopic::ManeuverThreePointTurn:
    case InstructorTopic::ManeuverEmergencyStopPrep:
    case InstructorTopic::ManeuverAutobahnMerge:
    case InstructorTopic::PreDriveWalkaroundTires:
    case InstructorTopic::PreDriveWalkaroundLights:
    case InstructorTopic::PreDriveDashboardCheck:
    case InstructorTopic::PreDriveTechTires:
    case InstructorTopic::PreDriveTechBrakes:
    case InstructorTopic::PreDriveTechSafetyKit:
    case InstructorTopic::PreDriveTechLights:
      return UtterancePriority::Maneuver;

    case InstructorTopic::NavContinueStraight:
    case InstructorTopic::NavTurnRightPermitted:
    case InstructorTopic::NavTurnLeftPermitted:
    case InstructorTopic::NavTurnRightLights:
    case InstructorTopic::NavTurnLeftLights:
    case InstructorTopic::NavPriorityBendRight:
    case InstructorTopic::NavPriorityBendLeft:
    case InstructorTopic::NavRoundaboutExit:
    case InstructorTopic::NavFollowSign:
    case InstructorTopic::NavTempo30Zone:
    case InstructorTopic::NavSpielstrasse7Kmh:
    case InstructorTopic::NavPullOverStop:
    case InstructorTopic::TrapMessehalle:
    case InstructorTopic::TrapBrueckenhofTram:
    case InstructorTopic::TrapThreeSecondGreen:
    case InstructorTopic::TrapBaunatalHiddenSign:
    case InstructorTopic::PreDriveGoldenRule:
    case InstructorTopic::PreDrivePullOut:
      return UtterancePriority::Navigation;

    case InstructorTopic::CoachMirrorShoulder:
    case InstructorTopic::CoachMissingBlinker:
    case InstructorTopic::CoachSpeeding:
    case InstructorTopic::CoachTooSlow:
    case InstructorTopic::CoachSpielstrasseOver7:
    case InstructorTopic::CoachStallRecovery:
    case InstructorTopic::CoachUpshiftHighRpm:
    case InstructorTopic::CoachWetIcyHeadway:
    case InstructorTopic::CoachTailgating:
    case InstructorTopic::CoachCurbProximity:
    case InstructorTopic::CoachAutobahnCruise130:
    case InstructorTopic::PreDriveSeatMirrors:
      return UtterancePriority::Coaching;

    case InstructorTopic::PraiseCleanMerge:
    case InstructorTopic::PraiseShoulderCheck:
    case InstructorTopic::PraiseSmoothBraking:
    case InstructorTopic::PraiseParallelPark:
    case InstructorTopic::PraiseCalmStallRecovery:
    case InstructorTopic::PraiseLeftTurnIndependent:
      return UtterancePriority::Praise;

    case InstructorTopic::PreDriveTitleCard:
    case InstructorTopic::PreDriveWelcome:
    case InstructorTopic::ShowcaseCrashComment:
    case InstructorTopic::ShowcaseMudComment:
      return UtterancePriority::Ambient;
  }
  return UtterancePriority::Navigation;
}

CameraShot InstructorDirector::cameraShotFor(InstructorTopic topic) {
  switch (topic) {
    case InstructorTopic::PreDriveTitleCard:
    case InstructorTopic::PreDriveWelcome:
    case InstructorTopic::PreDriveWalkaroundTires:
    case InstructorTopic::PreDriveWalkaroundLights:
    case InstructorTopic::PreDriveSeatMirrors:
    case InstructorTopic::PreDriveDashboardCheck:
    case InstructorTopic::PreDriveTechTires:
    case InstructorTopic::PreDriveTechBrakes:
    case InstructorTopic::PreDriveTechSafetyKit:
    case InstructorTopic::PreDriveTechLights:
    case InstructorTopic::ExamPassed:
    case InstructorTopic::ExamPassedTuvCenter:
    case InstructorTopic::ExamFailed:
      return CameraShot::ExamDebrief;

    case InstructorTopic::PreDrivePullOut:
    case InstructorTopic::CoachMirrorShoulder:
    case InstructorTopic::CoachCyclistRightTurn:
    case InstructorTopic::PraiseShoulderCheck:
      return CameraShot::MirrorCloseup;

    case InstructorTopic::NavTurnRightPermitted:
    case InstructorTopic::NavTurnLeftPermitted:
    case InstructorTopic::NavTurnRightLights:
    case InstructorTopic::NavTurnLeftLights:
    case InstructorTopic::NavPriorityBendRight:
    case InstructorTopic::NavPriorityBendLeft:
    case InstructorTopic::NavRoundaboutExit:
    case InstructorTopic::TrapMessehalle:
    case InstructorTopic::TrapBrueckenhofTram:
    case InstructorTopic::TrapThreeSecondGreen:
    case InstructorTopic::TrapBaunatalHiddenSign:
    case InstructorTopic::TrapLeftTurnDontFollow:
    case InstructorTopic::CoachPedestrianCrosswalk:
    case InstructorTopic::CoachTramPriority:
    case InstructorTopic::CoachRedLightStop:
    case InstructorTopic::CoachStopSignFullStop:
      return CameraShot::JunctionWide;

    case InstructorTopic::ManeuverParallelPark:
    case InstructorTopic::ManeuverReverseCorner:
    case InstructorTopic::ManeuverThreePointTurn:
    case InstructorTopic::CoachCurbProximity:
    case InstructorTopic::PraiseParallelPark:
    case InstructorTopic::NavPullOverStop:
      return CameraShot::CurbParkLow;

    case InstructorTopic::ManeuverAutobahnMerge:
    case InstructorTopic::CoachAutobahnCruise130:
    case InstructorTopic::PraiseCleanMerge:
    case InstructorTopic::CoachTailgating:
    case InstructorTopic::CoachWetIcyHeadway:
    case InstructorTopic::ShowcaseCrashComment:
    case InstructorTopic::ShowcaseMudComment:
      return CameraShot::ExteriorChase;

    case InstructorTopic::CoachStallRecovery:
    case InstructorTopic::PraiseCalmStallRecovery:
    case InstructorTopic::PraiseSmoothBraking:
    case InstructorTopic::PraiseLeftTurnIndependent:
    case InstructorTopic::NavSpielstrasse7Kmh:
    case InstructorTopic::CoachSpielstrasseOver7:
    case InstructorTopic::ManeuverEmergencyStopPrep:
    case InstructorTopic::ManeuverEmergencyStopNow:
    case InstructorTopic::UrgentBrakeIntervention:
    case InstructorTopic::UrgentSteerIntervention:
      return CameraShot::OverShoulderInstructor;

    default:
      return CameraShot::CockpitDriver;
  }
}

CameraCueMode InstructorDirector::cameraCueModeFor(InstructorTopic topic) {
  switch (topic) {
    case InstructorTopic::PreDriveTitleCard:
      return CameraCueMode::TitleCard;
    case InstructorTopic::PreDriveWelcome:
      return CameraCueMode::HelixDescent;
    case InstructorTopic::PreDriveWalkaroundTires:
    case InstructorTopic::PreDriveWalkaroundLights:
    case InstructorTopic::ManeuverParallelPark:
    case InstructorTopic::PraiseParallelPark:
    case InstructorTopic::ShowcaseCrashComment:
    case InstructorTopic::ShowcaseMudComment:
      return CameraCueMode::Orbit;
    case InstructorTopic::PreDriveSeatMirrors:
    case InstructorTopic::CoachMirrorShoulder:
    case InstructorTopic::PraiseShoulderCheck:
      return CameraCueMode::MirrorFocus;
    case InstructorTopic::PreDrivePullOut:
    case InstructorTopic::ManeuverAutobahnMerge:
      return CameraCueMode::SchulterblickLeft;
    case InstructorTopic::CoachCyclistRightTurn:
      return CameraCueMode::SchulterblickRight;
    case InstructorTopic::NavSpielstrasse7Kmh:
    case InstructorTopic::CoachPedestrianCrosswalk:
      return CameraCueMode::PedestrianPOV;
    case InstructorTopic::PreDriveGoldenRule:
    case InstructorTopic::PreDriveTechTires:
    case InstructorTopic::PreDriveTechBrakes:
    case InstructorTopic::PreDriveTechSafetyKit:
    case InstructorTopic::PreDriveTechLights:
    case InstructorTopic::TrapLeftTurnDontFollow:
    case InstructorTopic::PraiseLeftTurnIndependent:
    case InstructorTopic::ManeuverEmergencyStopPrep:
    case InstructorTopic::ManeuverEmergencyStopNow:
    case InstructorTopic::ExamPassed:
    case InstructorTopic::ExamPassedTuvCenter:
    case InstructorTopic::ExamFailed:
      return CameraCueMode::CabinExaminer;
    case InstructorTopic::CoachStallRecovery:
    case InstructorTopic::PraiseCalmStallRecovery:
    case InstructorTopic::PraiseSmoothBraking:
    case InstructorTopic::CoachSpielstrasseOver7:
    case InstructorTopic::TrapBaunatalHiddenSign:
    case InstructorTopic::UrgentBrakeIntervention:
    case InstructorTopic::UrgentSteerIntervention:
      return CameraCueMode::CabinInstructor;
    case InstructorTopic::TrapMessehalle:
    case InstructorTopic::TrapBrueckenhofTram:
    case InstructorTopic::CoachAutobahnCruise130:
    case InstructorTopic::PraiseCleanMerge:
    case InstructorTopic::NavRoundaboutExit:
      return CameraCueMode::Chase3rdPerson;
    default:
      return CameraCueMode::CabinStudent;
  }
}

std::string InstructorDirector::pickVariantKey(InstructorTopic topic, InstructorTone tone) {
  const std::vector<const char*> pool = variantPoolFor(topic, tone);
  if (pool.empty()) return "inst.nav.straight.0";
  if (pool.size() == 1) return pool[0];

  const uint32_t slot = (static_cast<uint32_t>(topic) << 3) | static_cast<uint32_t>(tone);
  auto& recent = recentVariants_[slot];
  const size_t maxAvoid = std::min(kAntiRepeatWindow, pool.size() - 1);
  while (recent.size() > maxAvoid) recent.pop_front();

  std::vector<size_t> candidates;
  candidates.reserve(pool.size());
  for (size_t i = 0; i < pool.size(); i++) {
    if (std::find(recent.begin(), recent.end(), i) == recent.end()) candidates.push_back(i);
  }
  if (candidates.empty()) {
    for (size_t i = 0; i < pool.size(); i++) candidates.push_back(i);
  }

  const size_t chosen = candidates[static_cast<size_t>(nextRand() % candidates.size())];
  recent.push_back(chosen);
  while (recent.size() > maxAvoid) recent.pop_front();
  return pool[chosen];
}

double InstructorDirector::cooldownForTopic(InstructorTopic topic) const {
  switch (priorityFor(topic)) {
    case UtterancePriority::ExamVerdict: return 0.0;
    case UtterancePriority::Urgent: return 4.5;
    case UtterancePriority::Maneuver: return 8.0;
    case UtterancePriority::Navigation: return 7.0;
    case UtterancePriority::Coaching: return config_.mode == InstructorMode::FreeCoach ? 18.0 : 12.0;
    case UtterancePriority::Praise: return config_.mode == InstructorMode::Exam ? 20.0 : 12.0;
    case UtterancePriority::Ambient: return 20.0;
  }
  return 10.0;
}

double InstructorDirector::categoryCooldownFor(UtterancePriority priority) const {
  switch (priority) {
    case UtterancePriority::ExamVerdict: return 0.0;
    case UtterancePriority::Urgent: return 2.5;
    case UtterancePriority::Maneuver: return 4.0;
    case UtterancePriority::Navigation: return 3.0;
    case UtterancePriority::Coaching: return config_.mode == InstructorMode::FreeCoach ? 10.0 : 6.0;
    case UtterancePriority::Praise: return 8.0;
    case UtterancePriority::Ambient: return 12.0;
  }
  return 5.0;
}

bool InstructorDirector::onCooldown(InstructorTopic topic, UtterancePriority priority, double nowSec) const {
  const auto it = topicCooldownUntil_.find(static_cast<uint16_t>(topic));
  if (it != topicCooldownUntil_.end() && nowSec < it->second) return true;
  const size_t catIdx = static_cast<size_t>(priority);
  if (catIdx < categoryCooldownUntil_.size() && nowSec < categoryCooldownUntil_[catIdx]) return true;
  return false;
}

void InstructorDirector::markCooldown(InstructorTopic topic, UtterancePriority priority, double nowSec) {
  topicCooldownUntil_[static_cast<uint16_t>(topic)] = nowSec + cooldownForTopic(topic);
  const size_t catIdx = static_cast<size_t>(priority);
  if (catIdx < categoryCooldownUntil_.size()) {
    categoryCooldownUntil_[catIdx] = nowSec + categoryCooldownFor(priority);
  }
}

InstructorUtterance InstructorDirector::buildUtterance(InstructorTopic topic, const InstructorContext& ctx, const TrParams& params,
                                                       std::optional<InstructorRole> roleOverride,
                                                       std::optional<CameraShot> shotOverride,
                                                       std::optional<CameraCueMode> cueModeOverride) {
  const InstructorRole role = roleOverride.value_or(speakerFor(topic));
  const InstructorTone tone = config_.tone;
  const VoiceProfile vp = voiceProfileFor(role, tone);
  const std::string key = pickVariantKey(topic, tone);
  const std::string text = tr(key, config_.lang, params);

  InstructorUtterance u;
  u.timeSec = ctx.timeSec;
  u.worldX = ctx.worldX;
  u.worldZ = ctx.worldZ;
  u.role = role;
  u.tone = tone;
  u.priority = priorityFor(topic);
  u.topic = topic;
  u.cameraShot = shotOverride.value_or(cameraShotFor(topic));
  u.cameraCue = cueModeOverride.value_or(cameraCueModeFor(topic));
  u.key = key;
  u.text = text;
  u.speaker = (topic == InstructorTopic::PreDriveTitleCard) ? std::string("DriveSim") : localizedRoleName(role, config_.lang);
  u.voiceRateMod = vp.voiceRateMod;
  u.voicePitchMod = vp.voicePitchMod;
  u.estimatedDurationSec = ExamMovieScript::estimateSpeechSeconds(text, vp.voiceRateMod);
  u.preempted = false;
  return u;
}

std::optional<InstructorUtterance> InstructorDirector::enqueueOrEmit(InstructorUtterance candidate, double nowSec) {
  const bool channelBusy = nowSec < activeUntilSec_;
  const double gap = (candidate.priority >= UtterancePriority::Urgent) ? 0.0 : config_.minInterUtteranceGapSec;
  const bool readyToSpeak = nowSec >= (activeUntilSec_ + gap);

  const bool canPreempt =
      channelBusy && active_.has_value() &&
      ((candidate.priority >= UtterancePriority::Urgent && candidate.priority > active_->priority) ||
       candidate.priority == UtterancePriority::ExamVerdict);

  if (readyToSpeak || canPreempt) {
    candidate.preempted = canPreempt;
    candidate.timeSec = nowSec;
    active_ = candidate;
    activeUntilSec_ = nowSec + candidate.estimatedDurationSec;
    markCooldown(candidate.topic, candidate.priority, nowSec);
    if (config_.recordMovie) script_.recordUtterance(candidate);
    return candidate;
  }

  for (auto& existing : queue_) {
    if (existing.utterance.topic == candidate.topic) {
      existing.utterance = std::move(candidate);
      return std::nullopt;
    }
  }
  queue_.push_back(PendingUtterance{.utterance = std::move(candidate), .seq = nextSeq_++});
  if (queue_.size() > 8) {
    auto worst = std::min_element(queue_.begin(), queue_.end(), [](const PendingUtterance& a, const PendingUtterance& b) {
      if (a.utterance.priority != b.utterance.priority) return a.utterance.priority < b.utterance.priority;
      return a.seq < b.seq;
    });
    if (worst != queue_.end()) queue_.erase(worst);
  }
  return std::nullopt;
}

std::optional<InstructorUtterance> InstructorDirector::popBestQueued(double nowSec) {
  if (queue_.empty()) return std::nullopt;
  queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                              [nowSec](const PendingUtterance& p) { return (nowSec - p.utterance.timeSec) > 12.0; }),
               queue_.end());
  if (queue_.empty()) return std::nullopt;

  auto best = std::max_element(queue_.begin(), queue_.end(), [](const PendingUtterance& a, const PendingUtterance& b) {
    if (a.utterance.priority != b.utterance.priority) return a.utterance.priority < b.utterance.priority;
    return a.seq > b.seq;
  });
  const double gap = (best->utterance.priority >= UtterancePriority::Urgent) ? 0.0 : config_.minInterUtteranceGapSec;
  if (nowSec < activeUntilSec_ + gap) return std::nullopt;

  InstructorUtterance u = std::move(best->utterance);
  queue_.erase(best);
  u.timeSec = nowSec;
  u.preempted = false;
  active_ = u;
  activeUntilSec_ = nowSec + u.estimatedDurationSec;
  markCooldown(u.topic, u.priority, nowSec);
  if (config_.recordMovie) script_.recordUtterance(u);
  return u;
}

std::optional<InstructorUtterance> InstructorDirector::triggerTopic(InstructorTopic topic, const InstructorContext& ctx,
                                                                    const TrParams& params,
                                                                    std::optional<InstructorRole> roleOverride,
                                                                    std::optional<CameraShot> shotOverride,
                                                                    bool bypassCooldown,
                                                                    std::optional<CameraCueMode> cueModeOverride) {
  const UtterancePriority prio = priorityFor(topic);
  if (!bypassCooldown && onCooldown(topic, prio, ctx.timeSec)) return std::nullopt;
  InstructorUtterance u = buildUtterance(topic, ctx, params, roleOverride, shotOverride, cueModeOverride);
  return enqueueOrEmit(std::move(u), ctx.timeSec);
}

std::optional<InstructorUtterance> InstructorDirector::triggerPreDriveStep(int step, const InstructorContext& ctx) {
  switch (step) {
    case 0:
      return triggerTopic(InstructorTopic::PreDriveWelcome, ctx, {}, std::nullopt, CameraShot::ExamDebrief, true,
                          CameraCueMode::HelixDescent);
    case 1:
      return triggerTopic(InstructorTopic::PreDriveWalkaroundTires, ctx, {}, std::nullopt, CameraShot::ExamDebrief, true,
                          CameraCueMode::Orbit);
    case 2:
      return triggerTopic(InstructorTopic::PreDriveWalkaroundLights, ctx, {}, std::nullopt, CameraShot::ExamDebrief, true,
                          CameraCueMode::Orbit);
    case 3:
      return triggerTopic(InstructorTopic::PreDriveSeatMirrors, ctx, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup, true,
                          CameraCueMode::MirrorFocus);
    case 4:
      return triggerTopic(InstructorTopic::PreDriveDashboardCheck, ctx, {}, std::nullopt, CameraShot::CockpitDriver, true,
                          CameraCueMode::CabinStudent);
    case 5:
      return triggerTopic(InstructorTopic::PreDriveGoldenRule, ctx, {}, std::nullopt, CameraShot::CockpitDriver, true,
                          CameraCueMode::CabinExaminer);
    case 6:
      return triggerTopic(InstructorTopic::PreDrivePullOut, ctx, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup, true,
                          CameraCueMode::SchulterblickLeft);
    default:
      return std::nullopt;
  }
}

std::optional<InstructorUtterance> InstructorDirector::triggerExamVerdict(bool passed, const InstructorContext& ctx) {
  const InstructorTopic topic = passed ? InstructorTopic::ExamPassed : InstructorTopic::ExamFailed;
  return triggerTopic(topic, ctx, {}, std::nullopt, CameraShot::ExamDebrief, true, CameraCueMode::CabinExaminer);
}

std::optional<InstructorUtterance> InstructorDirector::update(const InstructorContext& ctx, double dt) {
  const double stepDt = std::max(0.0, dt);
  const double now = ctx.timeSec;
  lastTimeSec_ = now;
  const double speedKmh = std::abs(ctx.speedMps) * 3.6;

  struct Candidate {
    InstructorTopic topic;
    TrParams params;
    std::optional<InstructorRole> role;
    std::optional<CameraShot> shot;
    std::optional<CameraCueMode> cue;
  };
  std::vector<Candidate> candidates;

  // 1. Critical dual-control interventions (highest urgent safety priority)
  if (ctx.instructorBrakeIntervention) {
    candidates.push_back({InstructorTopic::UrgentBrakeIntervention, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinInstructor});
  }
  if (ctx.instructorSteerIntervention) {
    candidates.push_back({InstructorTopic::UrgentSteerIntervention, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinInstructor});
  }

  // 2. Emergency-stop drill/exam signal edge
  if (ctx.emergencyBrakeSignal && !emergencySignalled_) {
    candidates.push_back({InstructorTopic::ManeuverEmergencyStopNow, {}, std::nullopt, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinExaminer});
  }
  emergencySignalled_ = ctx.emergencyBrakeSignal;

  // 3. Urgent live road hazards & exam traps (pedestrian, cyclist right turn, left-turn lead-car trap, tram, red light, STOP)
  if (ctx.pedestrianAtCrosswalk && speedKmh > 6.0) {
    candidates.push_back({InstructorTopic::CoachPedestrianCrosswalk, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::PedestrianPOV});
  }
  if (ctx.cyclistOnRightLane && speedKmh > 3.0) {
    candidates.push_back({InstructorTopic::CoachCyclistRightTurn, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup,
                          CameraCueMode::SchulterblickRight});
  }
  if (ctx.leadCarLeftTurnTrap && speedKmh > 2.0) {
    candidates.push_back({InstructorTopic::TrapLeftTurnDontFollow, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::CabinExaminer});
  }
  if (ctx.tramApproaching && speedKmh > 5.0) {
    candidates.push_back({InstructorTopic::CoachTramPriority, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::Chase3rdPerson});
  }
  if (ctx.upcomingRedLight && ctx.distToTurnM >= 0.0 && ctx.distToTurnM <= 65.0 && speedKmh > 8.0) {
    candidates.push_back({InstructorTopic::CoachRedLightStop, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::CabinStudent});
  }
  if (ctx.upcomingStopSign && ctx.distToTurnM >= 0.0 && ctx.distToTurnM <= 45.0 && speedKmh > 6.0) {
    candidates.push_back({InstructorTopic::CoachStopSignFullStop, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::CabinStudent});
  }

  // 4. Proactive exam-trap awareness (3-second green light, obscured Baunatal sign)
  if (ctx.threeSecondGreenAhead) {
    candidates.push_back({InstructorTopic::TrapThreeSecondGreen, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinStudent});
  }
  if (ctx.hiddenSignTrapAhead) {
    candidates.push_back({InstructorTopic::TrapBaunatalHiddenSign, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
                          CameraCueMode::CabinInstructor});
  }

  // 5. Natural human navigation lookahead (speed-scaled advance distance)
  if (ctx.upcomingTurn == UpcomingTurnKind::None ||
      (ctx.distToTurnM >= 0.0 && turnReminderResetDist_ >= 0.0 && ctx.distToTurnM > turnReminderResetDist_ + 40.0)) {
    announcedTurn_ = UpcomingTurnKind::None;
    announcedRoundaboutExit_ = 0;
    announcedDirection_.clear();
    shoulderCheckSeenForTurn_ = false;
    indicatorWarnedForTurn_ = false;
    mirrorWarnedForTurn_ = false;
  }
  turnReminderResetDist_ = ctx.distToTurnM;

  if (std::abs(ctx.lookYawRad) >= 0.35) shoulderCheckSeenForTurn_ = true;

  if (ctx.upcomingTurn != UpcomingTurnKind::None && ctx.distToTurnM >= 0.0) {
    const double advanceDist = navigationAdvanceDistanceM(ctx.speedMps, ctx.onMotorway, ctx.speedLimitKmh);
    const bool newTurn = (ctx.upcomingTurn != announcedTurn_) ||
                         (ctx.upcomingTurn == UpcomingTurnKind::Roundabout && ctx.roundaboutExit != announcedRoundaboutExit_) ||
                         (ctx.upcomingTurn == UpcomingTurnKind::FollowSign && ctx.directionTarget != announcedDirection_);

    if (newTurn && ctx.distToTurnM <= advanceDist) {
      announcedTurn_ = ctx.upcomingTurn;
      announcedRoundaboutExit_ = ctx.roundaboutExit;
      announcedDirection_ = ctx.directionTarget;

      switch (ctx.upcomingTurn) {
        case UpcomingTurnKind::Straight:
          candidates.push_back({InstructorTopic::NavContinueStraight, {}, std::nullopt, CameraShot::CockpitDriver, CameraCueMode::CabinStudent});
          break;
        case UpcomingTurnKind::Right:
          if (ctx.upcomingHasNoEntryTrap || !ctx.upcomingHasTrafficLights) {
            candidates.push_back({InstructorTopic::NavTurnRightPermitted, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinExaminer});
          } else {
            candidates.push_back({InstructorTopic::NavTurnRightLights, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinStudent});
          }
          break;
        case UpcomingTurnKind::Left:
          if (ctx.upcomingHasNoEntryTrap || !ctx.upcomingHasTrafficLights) {
            candidates.push_back({InstructorTopic::NavTurnLeftPermitted, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinExaminer});
          } else {
            candidates.push_back({InstructorTopic::NavTurnLeftLights, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinStudent});
          }
          break;
        case UpcomingTurnKind::PriorityBendRight:
          candidates.push_back({InstructorTopic::NavPriorityBendRight, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinStudent});
          break;
        case UpcomingTurnKind::PriorityBendLeft:
          candidates.push_back({InstructorTopic::NavPriorityBendLeft, {}, std::nullopt, CameraShot::JunctionWide, CameraCueMode::CabinStudent});
          break;
        case UpcomingTurnKind::Roundabout:
          candidates.push_back({InstructorTopic::NavRoundaboutExit, {{"n", std::max(1, ctx.roundaboutExit)}}, std::nullopt,
                                CameraShot::JunctionWide, CameraCueMode::Chase3rdPerson});
          break;
        case UpcomingTurnKind::AutobahnMerge:
          candidates.push_back({InstructorTopic::ManeuverAutobahnMerge, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
                                CameraCueMode::SchulterblickLeft});
          break;
        case UpcomingTurnKind::FollowSign:
          candidates.push_back({InstructorTopic::NavFollowSign,
                                {{"place", ctx.directionTarget.empty() ? std::string("Kassel") : ctx.directionTarget}},
                                std::nullopt, CameraShot::CockpitDriver, CameraCueMode::CabinStudent});
          break;
        case UpcomingTurnKind::PullOver:
          candidates.push_back({InstructorTopic::NavPullOverStop, {}, std::nullopt, CameraShot::CurbParkLow, CameraCueMode::CabinExaminer});
          break;
        case UpcomingTurnKind::None:
          break;
      }
    }

    const int expectedInd = (ctx.upcomingTurn == UpcomingTurnKind::Right || ctx.upcomingTurn == UpcomingTurnKind::PriorityBendRight) ? 1
                          : (ctx.upcomingTurn == UpcomingTurnKind::Left || ctx.upcomingTurn == UpcomingTurnKind::PriorityBendLeft) ? -1
                                                                                                                                   : 0;
    if (expectedInd != 0 && speedKmh > 5.0 && ctx.distToTurnM >= 4.0 && ctx.distToTurnM <= 32.0) {
      if (ctx.indicator != expectedInd && !indicatorWarnedForTurn_) {
        indicatorWarnedForTurn_ = true;
        candidates.push_back({InstructorTopic::CoachMissingBlinker, {}, InstructorRole::Fahrlehrer, CameraShot::CockpitDriver,
                              CameraCueMode::CabinInstructor});
      } else if (!shoulderCheckSeenForTurn_ && !mirrorWarnedForTurn_ && ctx.distToTurnM <= 22.0) {
        mirrorWarnedForTurn_ = true;
        candidates.push_back({InstructorTopic::CoachMirrorShoulder, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup,
                              expectedInd > 0 ? CameraCueMode::SchulterblickRight : CameraCueMode::SchulterblickLeft});
      }
    }
  }

  // 6. Proactive Tempo-30 & Spielstrasse (Verkehrsberuhigter Bereich <= 7 km/h) warnings
  if ((ctx.zoneLimitKmh == 30 && lastZoneLimit_ != 30) || (ctx.zoneLimitKmh == 30 && ctx.upcomingRightBeforeLeft)) {
    candidates.push_back({InstructorTopic::NavTempo30Zone, {}, std::nullopt, CameraShot::CockpitDriver, CameraCueMode::CabinStudent});
  }
  if (ctx.zoneLimitKmh == 7 && lastZoneLimit_ != 7) {
    candidates.push_back({InstructorTopic::NavSpielstrasse7Kmh, {}, std::nullopt, CameraShot::OverShoulderInstructor,
                          CameraCueMode::PedestrianPOV});
  }
  lastZoneLimit_ = ctx.zoneLimitKmh;

  // Enforce strict <= 7 km/h walking pace inside Verkehrsberuhigter Bereich
  if (ctx.zoneLimitKmh == 7 && speedKmh > 7.5) {
    spielstrasseFastTimer_ += stepDt;
    if (spielstrasseFastTimer_ >= 1.2) {
      spielstrasseFastTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachSpielstrasseOver7, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                            CameraCueMode::CabinInstructor});
    }
  } else {
    spielstrasseFastTimer_ = 0.0;
  }

  // 7. Engine stall recovery coaching & calm-recovery praise
  if (ctx.engineStalled && !wasStalled_) {
    recoveredAfterStallPending_ = true;
    stallRecoveredTimer_ = 0.0;
    candidates.push_back({InstructorTopic::CoachStallRecovery, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinInstructor});
  }
  wasStalled_ = ctx.engineStalled;
  if (recoveredAfterStallPending_ && !ctx.engineStalled && ctx.engineRunning && speedKmh > 12.0) {
    stallRecoveredTimer_ += stepDt;
    if (stallRecoveredTimer_ >= 1.5) {
      recoveredAfterStallPending_ = false;
      stallRecoveredTimer_ = 0.0;
      candidates.push_back({InstructorTopic::PraiseCalmStallRecovery, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                            CameraCueMode::CabinInstructor});
    }
  }

  // 8. Speeding vs crawling coaching (outside 7 km/h Spielstrasse, which has its own dedicated warning)
  if (ctx.zoneLimitKmh != 7 && ctx.speedLimitKmh > 0.0 && speedKmh > ctx.speedLimitKmh + 5.5) {
    speedingTimer_ += stepDt;
    if (speedingTimer_ >= 1.5) {
      speedingTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachSpeeding, {{"limit", std::round(ctx.speedLimitKmh)}}, InstructorRole::Fahrlehrer,
                            CameraShot::CockpitDriver, CameraCueMode::CabinInstructor});
    }
  } else {
    speedingTimer_ = 0.0;
  }

  const bool freeRoadAhead = !ctx.upcomingRedLight && !ctx.upcomingStopSign && !ctx.pedestrianAtCrosswalk && !ctx.tramApproaching &&
                             !ctx.roadWetOrIcy && ctx.leadCarGapSec > 3.5 && (ctx.distToTurnM < 0.0 || ctx.distToTurnM > 50.0);
  if (ctx.zoneLimitKmh != 7 && ctx.speedLimitKmh >= 30.0 && freeRoadAhead && speedKmh >= 5.0 && speedKmh < ctx.speedLimitKmh * 0.62) {
    slowTimer_ += stepDt;
    if (slowTimer_ >= 4.0) {
      slowTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachTooSlow, {{"limit", std::round(ctx.speedLimitKmh)}}, InstructorRole::Fahrlehrer,
                            CameraShot::CockpitDriver, CameraCueMode::CabinInstructor});
    }
  } else {
    slowTimer_ = 0.0;
  }

  // 9. High RPM / late upshift coaching
  if (ctx.manualTransmission && ctx.engineRunning && ctx.gear >= 1 && ctx.gear < ctx.maxGear && ctx.rpm >= 3300.0 && speedKmh > 15.0) {
    highRpmTimer_ += stepDt;
    if (highRpmTimer_ >= 2.0) {
      highRpmTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachUpshiftHighRpm, {}, InstructorRole::Fahrlehrer, CameraShot::CockpitDriver,
                            CameraCueMode::CabinInstructor});
    }
  } else {
    highRpmTimer_ = 0.0;
  }

  // 10. Wet / icy road headway coaching
  if (ctx.roadWetOrIcy && !wasWet_ && speedKmh > 10.0) {
    candidates.push_back({InstructorTopic::CoachWetIcyHeadway, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
                          CameraCueMode::Chase3rdPerson});
  }
  wasWet_ = ctx.roadWetOrIcy;

  // 11. Tailgating & curb proximity coaching
  if (speedKmh > 25.0 && ctx.leadCarGapSec > 0.0 && ctx.leadCarGapSec < 1.1) {
    tailgateTimer_ += stepDt;
    if (tailgateTimer_ >= 1.5) {
      tailgateTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachTailgating, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
                            CameraCueMode::Chase3rdPerson});
    }
  } else {
    tailgateTimer_ = 0.0;
  }

  if (speedKmh > 3.0 && ctx.curbDistanceM >= 0.0 && ctx.curbDistanceM < 0.16) {
    curbTimer_ += stepDt;
    if (curbTimer_ >= 0.8) {
      curbTimer_ = 0.0;
      candidates.push_back({InstructorTopic::CoachCurbProximity, {}, InstructorRole::Fahrlehrer, CameraShot::CurbParkLow,
                            CameraCueMode::Orbit});
    }
  } else {
    curbTimer_ = 0.0;
  }

  // 12. Genuine positive reinforcement / praise
  if (ctx.cleanMergeCompleted) {
    candidates.push_back({InstructorTopic::PraiseCleanMerge, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
                          CameraCueMode::Chase3rdPerson});
  }
  if (ctx.cleanParallelParkCompleted) {
    candidates.push_back({InstructorTopic::PraiseParallelPark, {}, InstructorRole::Fahrlehrer, CameraShot::CurbParkLow, CameraCueMode::Orbit});
  }
  if (ctx.cleanSmoothStopCompleted) {
    candidates.push_back({InstructorTopic::PraiseSmoothBraking, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinInstructor});
  }
  if (ctx.shoulderCheckObserved) {
    candidates.push_back({InstructorTopic::PraiseShoulderCheck, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup,
                          CameraCueMode::MirrorFocus});
  }
  if (ctx.cleanIndependentLeftTurn) {
    candidates.push_back({InstructorTopic::PraiseLeftTurnIndependent, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
                          CameraCueMode::CabinExaminer});
  }

  std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    return priorityFor(a.topic) > priorityFor(b.topic);
  });

  std::optional<InstructorUtterance> emitted;
  for (const Candidate& c : candidates) {
    const UtterancePriority prio = priorityFor(c.topic);
    if (onCooldown(c.topic, prio, now)) continue;
    InstructorUtterance u = buildUtterance(c.topic, ctx, c.params, c.role, c.shot, c.cue);
    std::optional<InstructorUtterance> res = enqueueOrEmit(std::move(u), now);
    if (res && !emitted) emitted = std::move(res);
  }

  if (emitted) return emitted;
  return popBestQueued(now);
}

// ============================================================================
// Official DriveSim 3.0.0 "Die Pruefung / The Exam" Short-Film Preset
// (TUV Hessen Kassel — Raiffeisenstrasse 20 / Knorrstrasse 36 loop)
// ============================================================================

ExamMovieScript makeKasselExamFilmDirectorPreset(const std::string& lang, InstructorTone tone, uint64_t seed) {
  InstructorConfig cfg;
  cfg.mode = InstructorMode::Exam;
  cfg.tone = tone;
  cfg.lang = lang;
  cfg.seed = seed;
  cfg.minInterUtteranceGapSec = 0.6;
  cfg.recordMovie = true;

  InstructorDirector director(cfg);
  director.movieScript().title = tr("inst.film.title", lang);
  director.movieScript().width = 1920;
  director.movieScript().height = 1080;
  director.movieScript().fps = 30.0;

  auto beat = [&](double t, double x, double z, InstructorTopic topic, CameraCueMode cueMode, const std::string& beatId,
                  const std::string& locationTag, const std::string& visualShowcase = "", int standingCast = 0,
                  bool algoOverlay = false, const TrParams& params = {}, std::optional<InstructorRole> role = std::nullopt,
                  std::optional<CameraShot> shot = std::nullopt, double helixR = 0.0, double helixH = 0.0, double helixTurns = 0.0) {
    InstructorContext ctx;
    const double minT = director.activeUntilSec() > 0.0 ? (director.activeUntilSec() + cfg.minInterUtteranceGapSec + 0.15) : 0.0;
    ctx.timeSec = std::max(t, minT);
    ctx.worldX = x;
    ctx.worldZ = z;
    if (director.triggerTopic(topic, ctx, params, role, shot, /*bypassCooldown=*/true, cueMode)) {
      MovieCue& mc = director.movieScript().cues.back();
      mc.beatId = beatId;
      mc.locationTag = locationTag;
      mc.visualShowcase = visualShowcase;
      mc.standingCastCount = standingCast;
      mc.algoOverlayActive = algoOverlay;
      mc.helixRadiusM = helixR;
      mc.helixStartHeightM = helixH;
      mc.helixTurns = helixTurns;
    }
  };

  // --- ACT I: Opening Title Card, Spiral Crane Descent & 3 Standing Characters at TUV Hessen Kassel ---
  beat(0.0, 5450.0, -4482.0, InstructorTopic::PreDriveTitleCard, CameraCueMode::TitleCard, "opening_title",
       "TUV Hessen Kassel (Raiffeisenstrasse 20 / Knorrstrasse 36)", "title_card", 3, false, {}, InstructorRole::Pruefer,
       CameraShot::ExamDebrief);
  beat(4.0, 5450.0, -4482.0, InstructorTopic::PreDriveWelcome, CameraCueMode::HelixDescent, "tuv_helix_descent",
       "TUV Hessen Kassel (Raiffeisenstrasse 20 / Knorrstrasse 36)", "standing_trio", 3, false, {}, InstructorRole::Pruefer,
       CameraShot::ExamDebrief, /*helixR=*/28.0, /*helixH=*/38.0, /*helixTurns=*/1.35);

  // --- ACT II: Full Pre-Drive Inspection (Abfahrtskontrolle) ---
  beat(13.0, 5450.0, -4482.0, InstructorTopic::PreDriveWalkaroundTires, CameraCueMode::Orbit, "abfahrtskontrolle_tires",
       "TUV Hessen Kassel (Raiffeisenstrasse 20)", "walkaround_tires", 3, false, {}, InstructorRole::Pruefer, CameraShot::ExamDebrief);
  beat(21.0, 5450.0, -4482.0, InstructorTopic::PreDriveWalkaroundLights, CameraCueMode::Orbit, "abfahrtskontrolle_lights",
       "TUV Hessen Kassel (Raiffeisenstrasse 20)", "passat_b55_lights", 2, false, {}, InstructorRole::Pruefer, CameraShot::ExamDebrief);
  beat(29.0, 5450.0, -4482.0, InstructorTopic::PreDriveSeatMirrors, CameraCueMode::MirrorFocus, "cabin_mirrors_belt",
       "TUV Hessen Kassel (Raiffeisenstrasse 20)", "mirror_adjustment", 0, false, {}, InstructorRole::Fahrlehrer,
       CameraShot::MirrorCloseup);
  beat(36.0, 5450.0, -4482.0, InstructorTopic::PreDriveDashboardCheck, CameraCueMode::CabinStudent, "cabin_dashboard_check",
       "TUV Hessen Kassel (Raiffeisenstrasse 20)", "dashboard_lights", 0, false, {}, InstructorRole::Pruefer, CameraShot::CockpitDriver);
  beat(44.0, 5450.0, -4482.0, InstructorTopic::PreDriveGoldenRule, CameraCueMode::CabinExaminer, "examiner_golden_rule",
       "TUV Hessen Kassel (Knorrstrasse 36)", "examiner_mirror_eye_check", 0, false, {}, InstructorRole::Pruefer,
       CameraShot::OverShoulderInstructor);
  beat(52.0, 5345.0, -4376.0, InstructorTopic::PreDrivePullOut, CameraCueMode::SchulterblickLeft, "departure_pull_out",
       "Knorrstrasse 36, Kassel-Niederzwehren", "departure_shoulder_check", 0, false, {}, InstructorRole::Fahrlehrer,
       CameraShot::MirrorCloseup);

  // --- ACT III: Departure + Visualized Engine & Algorithm Showcase (JBeam Crash, Voxel Mud, AlgoOverlay) ---
  beat(60.0, 5620.0, -4310.0, InstructorTopic::ShowcaseCrashComment, CameraCueMode::Orbit, "showcase_jbeam_crash",
       "Knorrstrasse -> Damaschkestrasse corridor", "jbeam_crash", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase);
  beat(68.0, 5910.0, -4190.0, InstructorTopic::ShowcaseMudComment, CameraCueMode::Chase3rdPerson, "showcase_voxel_mud",
       "Damaschkestrasse roadside", "voxel_mud", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase);
  beat(76.0, 6180.0, -4110.0, InstructorTopic::NavContinueStraight, CameraCueMode::AlgoOverlay, "showcase_algo_overlay",
       "Approach to Messehalle Kassel", "algo_overlay", 0, true, {}, InstructorRole::Pruefer, CameraShot::JunctionWide);

  // --- ACT IV: Real Kassel Exam Traps (Messehalle, 3-Second Green Light, Left-Turn Trap, Brueckenhof Tram, Cyclist) ---
  beat(84.0, 6418.7, -4043.4, InstructorTopic::TrapMessehalle, CameraCueMode::Chase3rdPerson, "trap_messehalle",
       "Messehalle Kassel (Damaschkestrasse / Ludwig-Mond-Strasse)", "messehalle_intersection", 0, true, {}, InstructorRole::Pruefer,
       CameraShot::JunctionWide);
  beat(93.0, 5828.0, -4692.0, InstructorTopic::TrapThreeSecondGreen, CameraCueMode::CabinStudent, "trap_3sec_green",
       "Damaschkestrasse / Ludwig-Mond-Strasse 3-Sekunden-Ampel", "three_second_green", 0, false, {}, InstructorRole::Pruefer,
       CameraShot::JunctionWide);
  beat(103.0, 5161.0, -5492.0, InstructorTopic::TrapLeftTurnDontFollow, CameraCueMode::CabinExaminer, "trap_left_turn_lead_car",
       "Ludwig-Mond-Strasse left turn across oncoming traffic", "left_turn_lead_car_trap", 0, false, {}, InstructorRole::Fahrlehrer,
       CameraShot::JunctionWide);
  beat(113.0, 5140.0, -5470.0, InstructorTopic::PraiseLeftTurnIndependent, CameraCueMode::CabinExaminer, "praise_left_turn_independent",
       "Ludwig-Mond-Strasse", "independent_oncoming_check", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor);
  beat(122.0, 3036.4, -3167.9, InstructorTopic::TrapBrueckenhofTram, CameraCueMode::Chase3rdPerson, "trap_brueckenhof_tram",
       "Brueckenhof (Brueckenhofstrasse / Oberzwehren, KVG tram tracks)", "tram_crossing", 0, false, {}, InstructorRole::Pruefer,
       CameraShot::JunctionWide);
  beat(132.0, 3242.0, -2923.0, InstructorTopic::CoachCyclistRightTurn, CameraCueMode::SchulterblickRight, "trap_cyclist_shoulder_check",
       "Brueckenhofstrasse bike-lane right turn", "cyclist_yield", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup);

  // --- ACT V: Autobahn A 49 Merge, 120-130 km/h Cruise & Exit ---
  beat(142.0, 2780.0, -1980.0, InstructorTopic::NavFollowSign, CameraCueMode::CabinStudent, "nav_autobahn_a49_sign",
       "A 49 Kassel-Auestadion -> Baunatal", "autobahn_sign", 0, false, {{"place", "Baunatal (A 49)"}}, InstructorRole::Pruefer,
       CameraShot::CockpitDriver);
  beat(150.0, 2514.0, -1598.0, InstructorTopic::ManeuverAutobahnMerge, CameraCueMode::SchulterblickLeft, "maneuver_autobahn_a49_merge",
       "A 49 Beschleunigungsstreifen", "autobahn_merge", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase);
  beat(160.0, 1950.0, -1120.0, InstructorTopic::CoachAutobahnCruise130, CameraCueMode::Chase3rdPerson, "maneuver_autobahn_a49_cruise",
       "A 49 (120-130 km/h cruise & exit)", "autobahn_cruise_130", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase);

  // --- ACT VI: Baunatal Stadtmitte Hidden-Sign Trap, Spielstrasse <= 7 km/h (PedestrianPOV) & Vollbremsung ---
  beat(170.0, 690.4, -17.5, InstructorTopic::TrapBaunatalHiddenSign, CameraCueMode::CabinInstructor, "trap_baunatal_hidden_sign",
       "Baunatal Stadtmitte obscured entry sign", "hidden_sign_trap", 0, false, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide);
  beat(179.0, 720.0, 35.0, InstructorTopic::NavTurnRightPermitted, CameraCueMode::CabinExaminer, "nav_baunatal_where_permitted",
       "Baunatal Stadtmitte", "where_permitted_turn", 0, false, {}, InstructorRole::Pruefer, CameraShot::JunctionWide);
  beat(188.0, 801.0, 198.0, InstructorTopic::NavSpielstrasse7Kmh, CameraCueMode::PedestrianPOV, "maneuver_spielstrasse_7kmh",
       "Baunatal residential courtyard (Verkehrsberuhigter Bereich, <= 7 km/h)", "spielstrasse_7kmh", 0, false, {},
       InstructorRole::Pruefer, CameraShot::OverShoulderInstructor);
  beat(198.0, 955.9, -360.8, InstructorTopic::ManeuverEmergencyStopPrep, CameraCueMode::CabinExaminer, "maneuver_vollbremsung_prep",
       "Baunatal side street (30 km/h emergency stop)", "abs_emergency_stop_prep", 0, false, {}, InstructorRole::Pruefer,
       CameraShot::OverShoulderInstructor);
  beat(207.0, 980.0, -410.0, InstructorTopic::ManeuverEmergencyStopNow, CameraCueMode::CabinInstructor, "maneuver_vollbremsung_now",
       "Baunatal side street (ABS full stop)", "abs_emergency_stop", 0, false, {}, InstructorRole::Pruefer,
       CameraShot::OverShoulderInstructor);

  // --- ACT VII: Return & Exam Passed Finale at TUV Hessen Kassel ---
  beat(215.0, 5450.0, -4482.0, InstructorTopic::ExamPassedTuvCenter, CameraCueMode::CabinExaminer, "verdict_tuv_passed",
       "TUV Hessen Kassel (Raiffeisenstrasse 20)", "exam_passed_debrief", 3, false, {}, InstructorRole::Pruefer, CameraShot::ExamDebrief);

  return director.movieScript();
}

// ============================================================================
// Built-in Baunatal -> Kassel Exam Short Film Preset
// ============================================================================

ExamMovieScript makeBaunatalExamDirectorPreset(const std::string& lang, InstructorTone tone, uint64_t seed) {
  InstructorConfig cfg;
  cfg.mode = InstructorMode::Exam;
  cfg.tone = tone;
  cfg.lang = lang;
  cfg.seed = seed;
  cfg.minInterUtteranceGapSec = 0.6;
  cfg.recordMovie = true;

  InstructorDirector director(cfg);
  director.movieScript().title = "DriveSim Practical Exam — Baunatal to Kassel";
  director.movieScript().width = 1920;
  director.movieScript().height = 1080;
  director.movieScript().fps = 30.0;

  auto beat = [&](double t, double x, double z, InstructorTopic topic, const TrParams& params = {},
                  std::optional<InstructorRole> role = std::nullopt, std::optional<CameraShot> shot = std::nullopt,
                  std::optional<CameraCueMode> cueMode = std::nullopt) {
    InstructorContext ctx;
    const double minT = director.activeUntilSec() > 0.0 ? (director.activeUntilSec() + cfg.minInterUtteranceGapSec + 0.15) : 0.0;
    ctx.timeSec = std::max(t, minT);
    ctx.worldX = x;
    ctx.worldZ = z;
    director.triggerTopic(topic, ctx, params, role, shot, /*bypassCooldown=*/true, cueMode);
  };

  // Act I — Departure & Abfahrtskontrolle at Theodor-Heuss-Allee 7, Baunatal (801, 198)
  beat(0.0, 801.0, 198.0, InstructorTopic::PreDriveWelcome, {}, InstructorRole::Fahrlehrer, CameraShot::ExamDebrief,
       CameraCueMode::HelixDescent);
  beat(6.5, 801.0, 198.0, InstructorTopic::PreDriveSeatMirrors, {}, InstructorRole::Fahrlehrer, CameraShot::ExamDebrief,
       CameraCueMode::MirrorFocus);
  beat(13.0, 801.0, 198.0, InstructorTopic::PreDriveTechTires, {}, InstructorRole::Pruefer, CameraShot::ExamDebrief, CameraCueMode::Orbit);
  beat(20.5, 801.0, 198.0, InstructorTopic::PreDriveGoldenRule, {}, InstructorRole::Pruefer, CameraShot::CockpitDriver,
       CameraCueMode::CabinExaminer);
  beat(27.5, 805.0, 185.0, InstructorTopic::PreDrivePullOut, {}, InstructorRole::Fahrlehrer, CameraShot::MirrorCloseup,
       CameraCueMode::SchulterblickLeft);

  // Act II — Baunatal Stadtmitte / ZOB (690.4, -17.5) & Rathaus / Marktplatz (955.9, -360.8)
  beat(35.0, 740.0, 75.0, InstructorTopic::NavTempo30Zone, {}, InstructorRole::Pruefer, CameraShot::CockpitDriver,
       CameraCueMode::CabinStudent);
  beat(42.5, 690.4, -17.5, InstructorTopic::CoachPedestrianCrosswalk, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
       CameraCueMode::PedestrianPOV);
  beat(49.5, 710.0, -55.0, InstructorTopic::PraiseSmoothBraking, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
       CameraCueMode::CabinInstructor);
  beat(56.5, 880.0, -240.0, InstructorTopic::NavTurnRightPermitted, {}, InstructorRole::Pruefer, CameraShot::JunctionWide,
       CameraCueMode::CabinExaminer);
  beat(64.5, 955.9, -360.8, InstructorTopic::CoachStallRecovery, {}, InstructorRole::Fahrlehrer, CameraShot::OverShoulderInstructor,
       CameraCueMode::CabinInstructor);
  beat(73.5, 975.0, -420.0, InstructorTopic::PraiseCalmStallRecovery, {}, InstructorRole::Fahrlehrer, CameraShot::CockpitDriver,
       CameraCueMode::CabinInstructor);

  // Act III — Altenbauna Roundabout (1046, -793) & Reverse Parallel Parking Grundfahraufgabe
  beat(81.5, 1046.0, -793.0, InstructorTopic::NavRoundaboutExit, {{"n", 2}}, InstructorRole::Pruefer, CameraShot::JunctionWide,
       CameraCueMode::Chase3rdPerson);
  beat(90.5, 1120.0, -910.0, InstructorTopic::ManeuverParallelPark, {}, InstructorRole::Pruefer, CameraShot::CurbParkLow,
       CameraCueMode::Orbit);
  beat(98.5, 1122.0, -914.0, InstructorTopic::CoachCurbProximity, {}, InstructorRole::Fahrlehrer, CameraShot::CurbParkLow,
       CameraCueMode::Orbit);
  beat(106.0, 1124.0, -918.0, InstructorTopic::PraiseParallelPark, {}, InstructorRole::Fahrlehrer, CameraShot::CurbParkLow,
       CameraCueMode::Orbit);

  // Act IV — A 49 Autobahn Merge (2514, -1598) -> Kassel-Niederzwehren (4568, -3746)
  beat(114.0, 1890.0, -1280.0, InstructorTopic::NavFollowSign, {{"place", "Kassel (A 49)"}}, InstructorRole::Pruefer,
       CameraShot::CockpitDriver, CameraCueMode::CabinStudent);
  beat(122.0, 2514.0, -1598.0, InstructorTopic::ManeuverAutobahnMerge, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
       CameraCueMode::SchulterblickLeft);
  beat(131.5, 2980.0, -2050.0, InstructorTopic::PraiseCleanMerge, {}, InstructorRole::Fahrlehrer, CameraShot::ExteriorChase,
       CameraCueMode::Chase3rdPerson);
  beat(140.0, 4568.0, -3746.0, InstructorTopic::NavTurnLeftLights, {}, InstructorRole::Pruefer, CameraShot::JunctionWide,
       CameraCueMode::CabinStudent);
  beat(148.0, 4720.0, -3960.0, InstructorTopic::CoachTramPriority, {}, InstructorRole::Fahrlehrer, CameraShot::JunctionWide,
       CameraCueMode::Chase3rdPerson);

  // Act V — Emergency Stop & Exam Passed Finale at Kassel-Suedstadt / Friedrichsplatz (5702, -5903)
  beat(156.5, 5420.0, -5210.0, InstructorTopic::ManeuverEmergencyStopPrep, {}, InstructorRole::Pruefer, CameraShot::OverShoulderInstructor,
       CameraCueMode::CabinExaminer);
  beat(165.0, 5495.0, -5340.0, InstructorTopic::ManeuverEmergencyStopNow, {}, InstructorRole::Pruefer, CameraShot::OverShoulderInstructor,
       CameraCueMode::CabinInstructor);
  beat(172.0, 5702.0, -5903.0, InstructorTopic::ExamPassed, {}, InstructorRole::Pruefer, CameraShot::ExamDebrief,
       CameraCueMode::CabinExaminer);

  return director.movieScript();
}

}  // namespace fs
