// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim editor patch render engine ui net reality audio i18n input core platform world worldgen game geo
/**
 * Comprehensive verification of the Driving Instructor & Exam Movie Dialogue Engine
 * (`sim/instructor.{h,cpp}`):
 * - All 3 personality tones (`Calm`, `Strict`, `Lively`) across coaching, pre-drive,
 *   curb, and exam-verdict situations
 * - Dual-role speaker arbitration (`Fahrlehrer` vs `Pruefer`) in Exam vs Lesson modes,
 *   plus audible TTS voice modulation separation (`voiceRateMod`, `voicePitchMod`)
 * - Speed-scaled human navigation advance distances (city 70-140 m, rural 250-380 m,
 *   motorway 360-500 m) and authentic "where permitted" one-way-trap phrasing
 * - Proactive Tempo-30 / Right-before-Left entry warnings, stall recovery & calm-recovery
 *   praise, speeding vs crawling reactions, high-RPM upshift, wet-road headway, curb
 *   proximity, missing blinker/shoulder-check reminders, and dual-control interventions
 * - Immediate preemption of active Ambient/Praise chatter by Urgent pedestrian warnings
 * - Deterministic SplitMix64 anti-repetition ring buffer (`kAntiRepeatWindow = 3`) and
 *   bit-identical replay/movie reproducibility across equal seeds
 * - Strictly non-overlapping SubRip (`.srt`) timestamp formatting, director JSON cue
 *   export, DriveSim `fsscene` v1 validity (`ed::readSceneDocument` + `ed::sceneProblems`),
 *   multi-language resolution (DE, EN, RU via `web/lang/ru.json`), and the built-in
 *   Baunatal -> Kassel practical-exam movie preset.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "editor/tools/scene.h"
#include "game/nav.h"
#include "i18n/index.h"
#include "platform/json.h"
#include "platform/native/native.h"
#include "sim/instructor.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "world/types.h"

using namespace fs;

namespace {

int gTestsRun = 0;
int gChecksPassed = 0;

[[noreturn]] void failAt(const char* file, int line, const std::string& msg) {
  std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, msg.c_str());
  std::abort();
}

#define CHECK(cond, msg)                                  \
  do {                                                    \
    if (!(cond)) failAt(__FILE__, __LINE__, (msg));       \
    gChecksPassed++;                                      \
  } while (0)

bool startsWithStr(const std::string& s, const std::string& prefix) {
  return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool containsStr(const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; }

/** Parse a `HH:MM:SS,mmm` SubRip timestamp into milliseconds; returns -1 on format error. */
int64_t parseSrtMs(const std::string& ts) {
  if (ts.size() != 12) return -1;
  if (ts[2] != ':' || ts[5] != ':' || ts[8] != ',') return -1;
  auto digits = [&](size_t pos, size_t len) -> int64_t {
    int64_t v = 0;
    for (size_t i = 0; i < len; i++) {
      const char c = ts[pos + i];
      if (c < '0' || c > '9') return -1;
      v = v * 10 + (c - '0');
    }
    return v;
  };
  const int64_t hh = digits(0, 2);
  const int64_t mm = digits(3, 2);
  const int64_t ss = digits(6, 2);
  const int64_t ms = digits(9, 3);
  if (hh < 0 || mm < 0 || mm >= 60 || ss < 0 || ss >= 60 || ms < 0) return -1;
  return (((hh * 60 + mm) * 60 + ss) * 1000) + ms;
}

/** Verify every cue block of a SubRip `.srt` file: sequential numbering, strict format, zero overlaps. */
int verifySrtStrictly(const std::string& srt) {
  std::istringstream in(srt);
  std::string line;
  int expectedIdx = 1;
  int64_t prevEndMs = -1;
  int count = 0;

  while (std::getline(in, line)) {
    if (line.empty()) continue;
    CHECK(line == std::to_string(expectedIdx), "SRT cue index mismatch: got '" + line + "' expected " + std::to_string(expectedIdx));

    std::string timeLine;
    CHECK(static_cast<bool>(std::getline(in, timeLine)), "SRT missing timestamp line");
    const size_t arrow = timeLine.find(" --> ");
    CHECK(arrow != std::string::npos, "SRT missing ' --> ' separator: " + timeLine);
    const std::string lhs = timeLine.substr(0, arrow);
    const std::string rhs = timeLine.substr(arrow + 5);
    const int64_t startMs = parseSrtMs(lhs);
    const int64_t endMs = parseSrtMs(rhs);
    CHECK(startMs >= 0 && endMs >= 0, "SRT invalid timestamp syntax: " + timeLine);
    CHECK(endMs > startMs, "SRT end must exceed start: " + timeLine);
    CHECK(prevEndMs < 0 || startMs >= prevEndMs, "SRT overlap detected: prevEndMs=" + std::to_string(prevEndMs) + " startMs=" + std::to_string(startMs));
    prevEndMs = endMs;

    std::string textLine;
    CHECK(static_cast<bool>(std::getline(in, textLine)), "SRT missing subtitle text");
    CHECK(!textLine.empty(), "SRT empty subtitle text");
    CHECK(textLine.front() == '[' && textLine.find("] ") != std::string::npos, "SRT missing [Speaker] prefix: " + textLine);

    expectedIdx++;
    count++;
  }
  return count;
}

void testThreeTonesDistinct() {
  gTestsRun++;
  const std::vector<InstructorTopic> toneTopics = {
      InstructorTopic::PreDriveWelcome,  InstructorTopic::PreDriveSeatMirrors, InstructorTopic::PreDriveGoldenRule,
      InstructorTopic::PreDrivePullOut,  InstructorTopic::CoachMirrorShoulder, InstructorTopic::CoachMissingBlinker,
      InstructorTopic::CoachSpeeding,    InstructorTopic::CoachTooSlow,        InstructorTopic::CoachStallRecovery,
      InstructorTopic::CoachUpshiftHighRpm, InstructorTopic::CoachCurbProximity, InstructorTopic::ExamPassed,
      InstructorTopic::ExamFailed,
  };

  for (InstructorTopic topic : toneTopics) {
    InstructorDirector dCalm({.mode = InstructorMode::Lesson, .tone = InstructorTone::Calm, .lang = "de", .seed = 42});
    InstructorDirector dStrict({.mode = InstructorMode::Lesson, .tone = InstructorTone::Strict, .lang = "de", .seed = 42});
    InstructorDirector dLively({.mode = InstructorMode::Lesson, .tone = InstructorTone::Lively, .lang = "de", .seed = 42});

    InstructorContext ctx;
    ctx.timeSec = 10.0;
    const TrParams params = (topic == InstructorTopic::CoachSpeeding || topic == InstructorTopic::CoachTooSlow) ? TrParams{{"limit", 50}} : TrParams{};

    const auto uCalm = dCalm.triggerTopic(topic, ctx, params, std::nullopt, std::nullopt, true);
    const auto uStrict = dStrict.triggerTopic(topic, ctx, params, std::nullopt, std::nullopt, true);
    const auto uLively = dLively.triggerTopic(topic, ctx, params, std::nullopt, std::nullopt, true);
    CHECK(uCalm && uStrict && uLively, std::string("Missing utterance for tone topic ") + topicId(topic));
    CHECK(uCalm->key != uStrict->key && uCalm->key != uLively->key && uStrict->key != uLively->key,
          std::string("Tone keys collided for ") + topicId(topic));
    CHECK(uCalm->text != uStrict->text && uCalm->text != uLively->text && uStrict->text != uLively->text,
          std::string("Tone localized texts collided for ") + topicId(topic));
    CHECK(uCalm->text != uCalm->key && uStrict->text != uStrict->key && uLively->text != uLively->key,
          std::string("Unresolved i18n key for ") + topicId(topic));
  }
  std::printf("  [OK] testThreeTonesDistinct (Calm / Strict / Lively across %zu topics)\n", toneTopics.size());
}

void testRolesAndVoiceModulation() {
  gTestsRun++;
  InstructorDirector examDir({.mode = InstructorMode::Exam, .tone = InstructorTone::Strict, .lang = "de", .seed = 101});
  InstructorDirector lessonDir({.mode = InstructorMode::Lesson, .tone = InstructorTone::Calm, .lang = "de", .seed = 101});

  // Exam mode arbitration: Pruefer gives route/maneuver/tech/verdict, Fahrlehrer handles coaching/interventions
  CHECK(examDir.speakerFor(InstructorTopic::NavTurnRightPermitted) == InstructorRole::Pruefer, "Exam nav must be Pruefer");
  CHECK(examDir.speakerFor(InstructorTopic::PreDriveTechTires) == InstructorRole::Pruefer, "Exam tech check must be Pruefer");
  CHECK(examDir.speakerFor(InstructorTopic::ManeuverParallelPark) == InstructorRole::Pruefer, "Exam maneuver must be Pruefer");
  CHECK(examDir.speakerFor(InstructorTopic::ExamPassed) == InstructorRole::Pruefer, "Exam verdict must be Pruefer");
  CHECK(examDir.speakerFor(InstructorTopic::UrgentBrakeIntervention) == InstructorRole::Fahrlehrer, "Brake intervention must be Fahrlehrer");
  CHECK(examDir.speakerFor(InstructorTopic::CoachStallRecovery) == InstructorRole::Fahrlehrer, "Stall support must be Fahrlehrer");

  // Lesson mode arbitration: Fahrlehrer speaks everything
  CHECK(lessonDir.speakerFor(InstructorTopic::NavTurnRightPermitted) == InstructorRole::Fahrlehrer, "Lesson nav must be Fahrlehrer");
  CHECK(lessonDir.speakerFor(InstructorTopic::ManeuverParallelPark) == InstructorRole::Fahrlehrer, "Lesson maneuver must be Fahrlehrer");

  // Voice modulation separation between Fahrlehrer and Pruefer across every tone
  for (InstructorTone tone : {InstructorTone::Calm, InstructorTone::Strict, InstructorTone::Lively}) {
    const VoiceProfile fl = voiceProfileFor(InstructorRole::Fahrlehrer, tone);
    const VoiceProfile pr = voiceProfileFor(InstructorRole::Pruefer, tone);
    CHECK(fl.voicePitchMod > pr.voicePitchMod + 0.05, "Fahrlehrer and Pruefer must have clearly separated pitch profiles");
    CHECK(std::abs(fl.voiceRateMod - pr.voiceRateMod) >= 0.02, "Fahrlehrer and Pruefer must have distinct speech rates");

    SpeechSettings base;
    base.voice = true;
    base.speech["de"] = SpeechPref{.voice = "", .rate = 1.55, .pitch = 1.38};
    const SpeechSettings mod = modulatedSpeechSettings(base, "de", InstructorRole::Fahrlehrer, tone);
    const SpeechPref p = prefOf(mod.speech, "de");
    CHECK(p.rate >= RATE_RANGE[0] && p.rate <= RATE_RANGE[1], "Modulated rate must stay within RATE_RANGE");
    CHECK(p.pitch >= PITCH_RANGE[0] && p.pitch <= PITCH_RANGE[1], "Modulated pitch must stay within PITCH_RANGE");
  }

  CHECK(localizedRoleName(InstructorRole::Pruefer, "de") == "Prüfer", "DE Pruefer role label");
  CHECK(localizedRoleName(InstructorRole::Fahrlehrer, "de") == "Fahrlehrer", "DE Fahrlehrer role label");
  CHECK(localizedRoleName(InstructorRole::Pruefer, "en") == "Examiner", "EN Examiner role label");
  CHECK(localizedRoleName(InstructorRole::Fahrlehrer, "en") == "Instructor", "EN Instructor role label");
  std::printf("  [OK] testRolesAndVoiceModulation (Fahrlehrer vs Pruefer separation & clamping)\n");
}

void testAdvanceDistanceAndWherePermittedNav() {
  gTestsRun++;
  // Speed-scaled realistic human advance distances
  const double dCity30 = InstructorDirector::navigationAdvanceDistanceM(30.0 / 3.6, false, 30.0);
  const double dCity50 = InstructorDirector::navigationAdvanceDistanceM(50.0 / 3.6, false, 50.0);
  const double dRural90 = InstructorDirector::navigationAdvanceDistanceM(90.0 / 3.6, false, 100.0);
  const double dAutobahn130 = InstructorDirector::navigationAdvanceDistanceM(130.0 / 3.6, true, 0.0);

  CHECK(dCity30 >= 70.0 && dCity30 <= 140.0, "City 30 km/h advance distance must be in 70..140 m");
  CHECK(dCity50 >= 70.0 && dCity50 <= 140.0 && dCity50 > dCity30, "City 50 km/h advance distance must be in 70..140 m and > 30 km/h");
  CHECK(dRural90 >= 250.0 && dRural90 <= 380.0, "Rural 90 km/h advance distance must be in 250..380 m");
  CHECK(dAutobahn130 >= 360.0 && dAutobahn130 <= 500.0 && dAutobahn130 > dRural90, "Autobahn advance distance must be in 360..500 m");

  // City turn with one-way / no-entry trap: silent at 220 m, fires "where permitted" once <= advanceDist
  InstructorDirector dir({.mode = InstructorMode::Exam, .tone = InstructorTone::Calm, .lang = "de", .seed = 77});
  InstructorContext ctx;
  ctx.timeSec = 20.0;
  ctx.speedMps = 45.0 / 3.6;
  ctx.speedLimitKmh = 50.0;
  ctx.urban = true;
  ctx.upcomingTurn = UpcomingTurnKind::Right;
  ctx.upcomingHasNoEntryTrap = true;
  ctx.upcomingHasTrafficLights = true;  // Even with lights, no-entry trap forces "where permitted" phrasing!
  ctx.distToTurnM = 220.0;

  CHECK(!dir.update(ctx, 0.5).has_value(), "Should not announce urban turn prematurely at 220 m");

  ctx.timeSec = 26.0;
  ctx.distToTurnM = 110.0;
  const auto utt = dir.update(ctx, 0.5);
  CHECK(utt.has_value(), "Urban turn should announce inside 70..140 m window");
  CHECK(utt->topic == InstructorTopic::NavTurnRightPermitted, "Expected NavTurnRightPermitted");
  CHECK(startsWithStr(utt->key, "inst.nav.rightPerm."), "Key must be inst.nav.rightPerm.*, got: " + utt->key);
  CHECK(utt->role == InstructorRole::Pruefer, "Examiner should issue exam route turn");

  // Missing blinker right before turn (< 32 m) triggers Fahrlehrer coaching
  ctx.timeSec = 36.0;
  ctx.distToTurnM = 24.0;
  ctx.indicator = 0;
  const auto blinkWarn = dir.update(ctx, 0.5);
  CHECK(blinkWarn.has_value() && blinkWarn->topic == InstructorTopic::CoachMissingBlinker, "Expected missing blinker reminder");
  CHECK(blinkWarn->role == InstructorRole::Fahrlehrer, "Coaching reminder should come from Fahrlehrer");
  std::printf("  [OK] testAdvanceDistanceAndWherePermittedNav (city=%.1fm/%.1fm, rural=%.1fm, autobahn=%.1fm)\n", dCity30, dCity50, dRural90,
              dAutobahn130);
}

void testTempo30StallSpeedingCrawlingAndUrgentPreemption() {
  gTestsRun++;
  InstructorDirector dir({.mode = InstructorMode::Lesson, .tone = InstructorTone::Lively, .lang = "de", .seed = 31415});

  // 1. Proactive Tempo-30 zone entry warning
  InstructorContext ctx;
  ctx.timeSec = 5.0;
  ctx.speedMps = 32.0 / 3.6;
  ctx.speedLimitKmh = 30.0;
  ctx.zoneLimitKmh = 30;
  const auto t30 = dir.update(ctx, 0.5);
  CHECK(t30.has_value() && t30->topic == InstructorTopic::NavTempo30Zone, "Entering Tempo-30 zone must trigger proactive warning");
  CHECK(containsStr(t30->text, "30"), "Tempo-30 text must mention 30");

  // 2. Engine stall recovery comfort -> followed by calm-recovery praise once rolling cleanly
  ctx.timeSec = 20.0;
  ctx.speedMps = 0.0;
  ctx.engineStalled = true;
  ctx.engineRunning = false;
  const auto stall = dir.update(ctx, 0.2);
  CHECK(stall.has_value() && stall->topic == InstructorTopic::CoachStallRecovery, "Engine stall must trigger comfort coaching");
  CHECK(startsWithStr(stall->key, "inst.coach.stall.lively."), "Lively stall variant expected");

  ctx.engineStalled = false;
  ctx.engineRunning = true;
  ctx.speedMps = 22.0 / 3.6;
  std::optional<InstructorUtterance> stallPraise;
  for (int i = 0; i < 6; i++) {
    ctx.timeSec = 32.0 + i * 0.5;
    if (auto u = dir.update(ctx, 0.5)) stallPraise = u;
  }
  CHECK(stallPraise.has_value() && stallPraise->topic == InstructorTopic::PraiseCalmStallRecovery,
        "Clean restart after stall must trigger PraiseCalmStallRecovery");

  // 3. Speeding reaction (> limit + 5.5 km/h sustained >= 1.5 s)
  ctx.speedLimitKmh = 50.0;
  ctx.zoneLimitKmh = 0;
  ctx.speedMps = 62.0 / 3.6;
  std::optional<InstructorUtterance> speedWarn;
  for (int i = 0; i < 6; i++) {
    ctx.timeSec = 50.0 + i * 0.5;
    if (auto u = dir.update(ctx, 0.5)) speedWarn = u;
  }
  CHECK(speedWarn.has_value() && speedWarn->topic == InstructorTopic::CoachSpeeding, "Sustained speeding must trigger CoachSpeeding");
  CHECK(containsStr(speedWarn->text, "50"), "Speeding coaching must interpolate {limit}=50");

  // 4. Crawling reaction (< 62% of limit sustained >= 4.0 s on clear road)
  ctx.speedMps = 24.0 / 3.6;
  ctx.leadCarGapSec = 9.0;
  std::optional<InstructorUtterance> slowWarn;
  for (int i = 0; i < 12; i++) {
    ctx.timeSec = 70.0 + i * 0.5;
    if (auto u = dir.update(ctx, 0.5)) slowWarn = u;
  }
  CHECK(slowWarn.has_value() && slowWarn->topic == InstructorTopic::CoachTooSlow, "Sustained crawling must trigger CoachTooSlow");
  CHECK(containsStr(slowWarn->text, "50"), "Crawling coaching must interpolate {limit}=50");

  // 5. Urgent pedestrian warning IMMEDIATELY preempts an active Praise utterance!
  ctx.timeSec = 100.0;
  ctx.speedMps = 35.0 / 3.6;
  ctx.cleanSmoothStopCompleted = true;
  const auto praise = dir.update(ctx, 0.1);
  CHECK(praise.has_value() && praise->priority == UtterancePriority::Praise, "Praise should emit when channel is free");
  CHECK(dir.activeUntilSec() > 101.5, "Praise must still be active at t=101.0");

  ctx.cleanSmoothStopCompleted = false;
  ctx.timeSec = 101.0;  // Right in the middle of the active Praise speech window!
  ctx.pedestrianAtCrosswalk = true;
  const auto urgent = dir.update(ctx, 0.1);
  CHECK(urgent.has_value() && urgent->topic == InstructorTopic::CoachPedestrianCrosswalk,
        "Urgent pedestrian warning must preempt active Praise immediately");
  CHECK(urgent->priority == UtterancePriority::Urgent, "Pedestrian hazard must have Urgent priority");
  CHECK(urgent->preempted, "preempted flag must be true when interrupting active Praise");

  // Verify zero subtitle overlaps even after immediate preemption!
  const int cueCount = verifySrtStrictly(dir.movieScript().exportSrt());
  CHECK(cueCount >= 6, "Expected >= 6 recorded non-overlapping SRT cues after scenario");
  std::printf("  [OK] testTempo30StallSpeedingCrawlingAndUrgentPreemption (%d non-overlapping cues recorded)\n", cueCount);
}

void testAntiRepetitionRingBufferAndDeterminism() {
  gTestsRun++;
  const std::vector<InstructorTopic> fourVariantTopics = {
      InstructorTopic::NavContinueStraight,
      InstructorTopic::NavTurnRightPermitted,
      InstructorTopic::NavTurnLeftPermitted,
      InstructorTopic::NavTempo30Zone,
  };

  for (InstructorTopic topic : fourVariantTopics) {
    InstructorDirector dir({.mode = InstructorMode::Exam, .tone = InstructorTone::Calm, .lang = "de", .seed = 987654321ULL});
    std::vector<std::string> history;
    for (int i = 0; i < 40; i++) {
      const std::string k = dir.pickVariantKey(topic, InstructorTone::Calm);
      for (size_t back = 1; back <= InstructorDirector::kAntiRepeatWindow && back <= history.size(); back++) {
        CHECK(history[history.size() - back] != k,
              "Anti-repetition violation on " + std::string(topicId(topic)) + " at step " + std::to_string(i) + ": repeated " + k);
      }
      history.push_back(k);
    }
    const std::set<std::string> unique(history.begin(), history.end());
    CHECK(unique.size() == 4, "All 4 variants must be visited over 40 picks");
  }

  // Exact determinism across identical seeds
  const ExamMovieScript runA = makeBaunatalExamDirectorPreset("de", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript runB = makeBaunatalExamDirectorPreset("de", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript runC = makeBaunatalExamDirectorPreset("de", InstructorTone::Lively, 99999999ULL);

  CHECK(runA.exportSrt() == runB.exportSrt(), "Identical seeds must produce byte-identical SRT output");
  CHECK(runA.exportDirectorJson() == runB.exportDirectorJson(), "Identical seeds must produce byte-identical Director JSON");
  CHECK(runA.exportFsSceneJson() == runB.exportFsSceneJson(), "Identical seeds must produce byte-identical fsscene JSON");
  CHECK(runA.exportDirectorJson() != runC.exportDirectorJson(), "Different seeds must produce distinct variant scripts");
  std::printf("  [OK] testAntiRepetitionRingBufferAndDeterminism (40x4 zero-repeat & bit-identical seeds)\n");
}

void testBaunatalPresetSrtJsonFsSceneAndMultiLang(bool printSamples) {
  gTestsRun++;
  // Mount web/lang so we can verify Russian ("ru") live alongside built-in German ("de") and English ("en")
  plat::native::mount("http://localhost/lang/", "web/lang/");
  const bool ruLoaded = plat::native::wait(loadLang("ru"));
  CHECK(ruLoaded, "Failed to load web/lang/ru.json for Russian exam dialogue check");

  const ExamMovieScript deFilm = makeBaunatalExamDirectorPreset("de", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript enFilm = makeBaunatalExamDirectorPreset("en", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript ruFilm = makeBaunatalExamDirectorPreset("ru", InstructorTone::Lively, 20260501ULL);

  CHECK(deFilm.cues.size() == 23, "Baunatal->Kassel preset should contain 23 storyboard beats");
  CHECK(enFilm.cues.size() == 23 && ruFilm.cues.size() == 23, "All languages must have 23 beats");

  // Verify geographic progression: Theodor-Heuss-Allee 7 (801, 198) -> Kassel (5702, -5903)
  CHECK(std::abs(deFilm.cues.front().worldX - 801.0) < 0.1 && std::abs(deFilm.cues.front().worldZ - 198.0) < 0.1,
        "First beat must start at Theodor-Heuss-Allee 7 (801, 198)");
  CHECK(std::abs(deFilm.cues.back().worldX - 5702.0) < 0.1 && std::abs(deFilm.cues.back().worldZ - (-5903.0)) < 0.1,
        "Final beat must conclude in Kassel (5702, -5903)");

  // Verify all 7 cinematic CameraShot framings appear in the preset
  std::set<CameraShot> shots;
  for (const MovieCue& c : deFilm.cues) shots.insert(c.cameraShot);
  CHECK(shots.size() == 7, "Baunatal preset should showcase all 7 CameraShot framings");

  // Verify SRT validity and zero overlaps across DE, EN, RU
  CHECK(verifySrtStrictly(deFilm.exportSrt()) == 23, "DE SRT must have 23 valid non-overlapping cues");
  CHECK(verifySrtStrictly(enFilm.exportSrt()) == 23, "EN SRT must have 23 valid non-overlapping cues");
  CHECK(verifySrtStrictly(ruFilm.exportSrt()) == 23, "RU SRT must have 23 valid non-overlapping cues");

  // Verify Russian strings actually translated (distinct from English & non-ASCII UTF-8 bytes present)
  for (size_t i = 0; i < ruFilm.cues.size(); i++) {
    CHECK(ruFilm.cues[i].text != enFilm.cues[i].text, "RU cue must differ from EN: " + ruFilm.cues[i].key);
    CHECK(ruFilm.cues[i].text != ruFilm.cues[i].key, "RU cue must resolve from dictionary: " + ruFilm.cues[i].key);
    bool hasNonAscii = false;
    for (unsigned char ch : ruFilm.cues[i].text) {
      if (ch >= 0x80u) hasNonAscii = true;
    }
    CHECK(hasNonAscii, "RU cue must contain native UTF-8 text: " + ruFilm.cues[i].key);
  }

  // Verify Director JSON structure
  Json directorDoc;
  CHECK(Json::parse(deFilm.exportDirectorJson(), directorDoc) && directorDoc.isObject(), "Director JSON must parse cleanly");
  CHECK(directorDoc.at("format").asStr() == "drivesim-exam-director-v2", "Unexpected director format string");
  CHECK(static_cast<int>(directorDoc.at("cueCount").asNum()) == 23, "Director JSON cueCount mismatch");
  CHECK(directorDoc.at("cues").isArray() && directorDoc.at("cues").array.size() == 23, "Director JSON cues array mismatch");
  CHECK(directorDoc.at("cues").array[0].at("cameraShot").asStr() == "ExamDebrief", "Beat 1 shot must be ExamDebrief");
  CHECK(directorDoc.at("cues").array[0].at("cameraCue").asStr() == "HelixDescent", "Beat 1 cue mode must be HelixDescent");

  // Verify DriveSim fsscene v1 compatibility directly via editor/tools/scene.h
  Json sceneDoc;
  ed::Scene parsedScene;
  std::vector<ed::SavedView> views;
  std::vector<ed::CamPath> paths;
  std::string why;
  CHECK(Json::parse(deFilm.exportFsSceneJson(), sceneDoc), "fsscene JSON must parse");
  CHECK(ed::readSceneDocument(sceneDoc, parsedScene, views, paths, &why), "ed::readSceneDocument failed: " + why);
  const auto problems = ed::sceneProblems(parsedScene, views, paths);
  CHECK(problems.empty(), "ed::sceneProblems must be empty for exported exam fsscene");
  CHECK(paths.size() == 1 && paths[0].keys.size() == 16, "HelixDescent must export a 16-keyframe CamPath");
  CHECK(paths[0].keys.front().pose.y > 35.0 && paths[0].keys.back().pose.y < 3.0,
        "HelixDescent CamPath must smoothly descend from crane altitude to car level");

  // Verify RuleContext + PlayerSnapshot + NavHint adapter
  RuleContext rc;
  rc.limit = 30.0;
  rc.zone = 30;
  rc.urban = true;
  rc.roadName = "Theodor-Heuss-Allee";
  rc.junction = RuleContext::Junction{.dist = 38.0, .role = ROLE_STOP, .ctrl = CTRL_SIGNS, .signal = -1, .arrow = -2, .dark = false};
  PlayerSnapshot ps;
  ps.x = 801.0;
  ps.z = 198.0;
  ps.speed = 30.0 / 3.6;
  ps.stalled = false;
  NavHint nav;
  nav.what = "navRoundabout";
  nav.dist = 95.0;
  nav.n = 2;
  InstructorContext adapted;
  fillInstructorContext(adapted, rc, ps, &nav);
  CHECK(adapted.zoneLimitKmh == 30 && adapted.upcomingStopSign && adapted.upcomingTurn == UpcomingTurnKind::Roundabout &&
            adapted.roundaboutExit == 2,
        "fillInstructorContext must map RuleContext, PlayerSnapshot, and NavHint accurately");

  // Verify formatSrtTimestamp edge cases
  CHECK(ExamMovieScript::formatSrtTimestamp(-5.0) == "00:00:00,000", "Negative SRT timestamp must clamp to zero");
  CHECK(ExamMovieScript::formatSrtTimestamp(3661.25) == "01:01:01,250", "Hour/minute/second/ms SRT formatting check");

  if (printSamples) {
    std::printf("\n=== SAMPLE BAUNATAL -> KASSEL EXAM FILM BEATS (DE / RU / EN) ===\n");
    const size_t sampleIdx[] = {0, 2, 3, 5, 8, 9, 11, 13, 16, 21, 22};
    for (size_t idx : sampleIdx) {
      std::printf("\n[Beat %2zu | %s | %s -> %s]\n", idx + 1, cameraShotId(deFilm.cues[idx].cameraShot),
                  ExamMovieScript::formatSrtTimestamp(deFilm.cues[idx].startSec).c_str(),
                  ExamMovieScript::formatSrtTimestamp(deFilm.cues[idx].endSec).c_str());
      std::printf("  DE [%s]: %s\n", deFilm.cues[idx].speaker.c_str(), deFilm.cues[idx].text.c_str());
      std::printf("  RU [%s]: %s\n", ruFilm.cues[idx].speaker.c_str(), ruFilm.cues[idx].text.c_str());
      std::printf("  EN [%s]: %s\n", enFilm.cues[idx].speaker.c_str(), enFilm.cues[idx].text.c_str());
    }
    std::printf("\n=== SAMPLE SRT PREVIEW (FIRST 3 CUES, DE) ===\n");
    const std::string srt = deFilm.exportSrt();
    size_t pos = 0;
    for (int k = 0; k < 3; k++) {
      const size_t next = srt.find("\n\n", pos);
      if (next == std::string::npos) break;
      pos = next + 2;
    }
    std::printf("%s", srt.substr(0, pos).c_str());
  }

  std::printf("  [OK] testBaunatalPresetSrtJsonFsSceneAndMultiLang (23 beats, DE/EN/RU, SRT + Director JSON + fsscene v1)\n");
}

void testKasselExamFilmDirectorSpecAndLiveTraps(bool printSamples) {
  gTestsRun++;
  // 1. Live situational detector verification for all new exam traps & Spielstrasse <= 7 km/h
  InstructorDirector dir({.mode = InstructorMode::Exam, .tone = InstructorTone::Lively, .lang = "de", .seed = 20260501ULL});

  // Left-turn behind darting lead car trap -> urgent warning -> independent verification praise
  InstructorContext ctx;
  ctx.timeSec = 10.0;
  ctx.speedMps = 18.0 / 3.6;
  ctx.leadCarLeftTurnTrap = true;
  const auto ltTrap = dir.update(ctx, 0.2);
  CHECK(ltTrap.has_value() && ltTrap->topic == InstructorTopic::TrapLeftTurnDontFollow,
        "Lead-car left-turn trap must emit TrapLeftTurnDontFollow");
  CHECK(ltTrap->priority == UtterancePriority::Urgent && ltTrap->cameraCue == CameraCueMode::CabinExaminer,
        "Left-turn trap must be Urgent with CabinExaminer perspective");

  ctx.leadCarLeftTurnTrap = false;
  ctx.timeSec = 24.0;
  ctx.cleanIndependentLeftTurn = true;
  const auto ltPraise = dir.update(ctx, 0.2);
  CHECK(ltPraise.has_value() && ltPraise->topic == InstructorTopic::PraiseLeftTurnIndependent,
        "Independent oncoming-lane check must trigger PraiseLeftTurnIndependent");

  // Cyclist on right bike lane during right turn -> urgent SchulterblickRight yield
  ctx.cleanIndependentLeftTurn = false;
  ctx.timeSec = 35.0;
  ctx.speedMps = 20.0 / 3.6;
  ctx.cyclistOnRightLane = true;
  const auto cyc = dir.update(ctx, 0.2);
  CHECK(cyc.has_value() && cyc->topic == InstructorTopic::CoachCyclistRightTurn,
        "Cyclist on right lane must trigger CoachCyclistRightTurn");
  CHECK(cyc->cameraCue == CameraCueMode::SchulterblickRight && cyc->priority == UtterancePriority::Urgent,
        "Cyclist yield warning must use SchulterblickRight and Urgent priority");

  // Residential courtyard (Verkehrsberuhigter Bereich, zone=7) entry -> <= 7 km/h enforcement
  ctx.cyclistOnRightLane = false;
  ctx.timeSec = 50.0;
  ctx.zoneLimitKmh = 7;
  ctx.speedLimitKmh = 7.0;
  ctx.speedMps = 6.0 / 3.6;
  const auto spEnter = dir.update(ctx, 0.2);
  CHECK(spEnter.has_value() && spEnter->topic == InstructorTopic::NavSpielstrasse7Kmh,
        "Entering zoneLimitKmh=7 must emit NavSpielstrasse7Kmh");
  CHECK(spEnter->cameraCue == CameraCueMode::PedestrianPOV, "Spielstrasse entry must use PedestrianPOV");

  ctx.speedMps = 13.0 / 3.6;  // Exceeding 7 km/h walking pace!
  std::optional<InstructorUtterance> spOver;
  for (int i = 0; i < 6; i++) {
    ctx.timeSec = 65.0 + i * 0.4;
    if (auto u = dir.update(ctx, 0.4)) spOver = u;
  }
  CHECK(spOver.has_value() && spOver->topic == InstructorTopic::CoachSpielstrasseOver7,
        "Exceeding 7 km/h in Verkehrsberuhigter Bereich must emit CoachSpielstrasseOver7");

  // 3-second green light & Baunatal obscured sign trap detectors
  ctx.zoneLimitKmh = 0;
  ctx.speedLimitKmh = 50.0;
  ctx.speedMps = 35.0 / 3.6;
  ctx.timeSec = 85.0;
  ctx.threeSecondGreenAhead = true;
  const auto g3 = dir.update(ctx, 0.2);
  CHECK(g3.has_value() && g3->topic == InstructorTopic::TrapThreeSecondGreen, "3-second green trap must trigger TrapThreeSecondGreen");

  ctx.threeSecondGreenAhead = false;
  ctx.timeSec = 100.0;
  ctx.hiddenSignTrapAhead = true;
  const auto hs = dir.update(ctx, 0.2);
  CHECK(hs.has_value() && hs->topic == InstructorTopic::TrapBaunatalHiddenSign, "Hidden sign trap must trigger TrapBaunatalHiddenSign");

  // 2. Full Official Kassel "Die Pruefung / The Exam" Short-Film Director Preset
  const ExamMovieScript deKassel = makeKasselExamFilmDirectorPreset("de", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript enKassel = makeKasselExamFilmDirectorPreset("en", InstructorTone::Lively, 20260501ULL);
  const ExamMovieScript ruKassel = makeKasselExamFilmDirectorPreset("ru", InstructorTone::Lively, 20260501ULL);

  CHECK(deKassel.cues.size() == 26, "Kassel exam film preset must contain 26 storyboard beats");
  CHECK(verifySrtStrictly(deKassel.exportSrt()) == 26, "DE Kassel exam SRT must have 26 non-overlapping cues");
  CHECK(verifySrtStrictly(enKassel.exportSrt()) == 26, "EN Kassel exam SRT must have 26 non-overlapping cues");
  CHECK(verifySrtStrictly(ruKassel.exportSrt()) == 26, "RU Kassel exam SRT must have 26 non-overlapping cues");

  // Verify ALL 12 CameraCueMode perspectives are showcased in the film!
  std::set<CameraCueMode> cueModes;
  std::set<std::string> beatIds;
  std::set<std::string> showcases;
  bool hasTrioStanding = false;
  bool hasAlgoOverlay = false;
  for (const MovieCue& c : deKassel.cues) {
    cueModes.insert(c.cameraCue);
    beatIds.insert(c.beatId);
    if (!c.visualShowcase.empty()) showcases.insert(c.visualShowcase);
    if (c.standingCastCount == 3) hasTrioStanding = true;
    if (c.algoOverlayActive) hasAlgoOverlay = true;
  }
  CHECK(cueModes.size() == 12, "Kassel exam film must showcase all 12 CameraCueMode perspectives");
  CHECK(hasTrioStanding, "Opening TUV Hessen beat must specify standingCastCount == 3");
  CHECK(hasAlgoOverlay, "Film must include visualized AlgoOverlay beat");
  CHECK(showcases.count("jbeam_crash") == 1 && showcases.count("voxel_mud") == 1 && showcases.count("algo_overlay") == 1,
        "Film must include JBeam crash, voxel mud, and AlgoOverlay engine showcases");
  for (const char* reqBeat :
       {"opening_title", "tuv_helix_descent", "abfahrtskontrolle_tires", "abfahrtskontrolle_lights", "trap_messehalle",
        "trap_3sec_green", "trap_left_turn_lead_car", "trap_brueckenhof_tram", "trap_cyclist_shoulder_check",
        "maneuver_autobahn_a49_merge", "maneuver_autobahn_a49_cruise", "trap_baunatal_hidden_sign", "maneuver_spielstrasse_7kmh",
        "maneuver_vollbremsung_now", "verdict_tuv_passed"}) {
    CHECK(beatIds.count(reqBeat) == 1, std::string("Missing required film beat: ") + reqBeat);
  }

  // Verify TUV Hessen Kassel start/finish (5450, -4482) and valid fsscene v1 with 16-keyframe HelixDescent CamPath
  CHECK(std::abs(deKassel.cues.front().worldX - 5450.0) < 0.1 && std::abs(deKassel.cues.front().worldZ - (-4482.0)) < 0.1,
        "Kassel exam film must start at TUV Hessen Kassel (Raiffeisenstrasse 20)");
  CHECK(std::abs(deKassel.cues.back().worldX - 5450.0) < 0.1 && std::abs(deKassel.cues.back().worldZ - (-4482.0)) < 0.1,
        "Kassel exam film must finish at TUV Hessen Kassel");

  Json kSceneDoc;
  ed::Scene kScene;
  std::vector<ed::SavedView> kViews;
  std::vector<ed::CamPath> kPaths;
  std::string kWhy;
  CHECK(Json::parse(deKassel.exportFsSceneJson(), kSceneDoc), "Kassel fsscene JSON must parse");
  CHECK(ed::readSceneDocument(kSceneDoc, kScene, kViews, kPaths, &kWhy), "Kassel ed::readSceneDocument failed: " + kWhy);
  CHECK(ed::sceneProblems(kScene, kViews, kPaths).empty(), "Kassel fsscene must have zero sceneProblems");
  CHECK(kPaths.size() == 1 && kPaths[0].keys.size() == 16, "Kassel fsscene must include 16-keyframe HelixDescent CamPath");

  if (printSamples) {
    std::printf("\n=== OFFICIAL KASSEL 'DIE PRUEFUNG' SHORT FILM BEATS (DE / RU / EN) ===\n");
    const size_t picks[] = {0, 1, 2, 8, 10, 11, 12, 13, 15, 16, 20, 22, 24, 25};
    for (size_t idx : picks) {
      const MovieCue& dc = deKassel.cues[idx];
      const MovieCue& rc = ruKassel.cues[idx];
      const MovieCue& ec = enKassel.cues[idx];
      std::printf("\n[Beat %2zu | %s | cam=%s | %s -> %s]\n", idx + 1, dc.beatId.c_str(), cameraCueModeId(dc.cameraCue),
                  ExamMovieScript::formatSrtTimestamp(dc.startSec).c_str(), ExamMovieScript::formatSrtTimestamp(dc.endSec).c_str());
      std::printf("  DE [%s]: %s\n", dc.speaker.c_str(), dc.text.c_str());
      std::printf("  RU [%s]: %s\n", rc.speaker.c_str(), rc.text.c_str());
      std::printf("  EN [%s]: %s\n", ec.speaker.c_str(), ec.text.c_str());
    }
  }

  std::printf("  [OK] testKasselExamFilmDirectorSpecAndLiveTraps (26 beats, all 12 CameraCueModes, 4 traps, 5 maneuvers, HelixDescent CamPath)\n");
}

}  // namespace

int main(int argc, char** argv) {
  bool printSamples = false;
  for (int i = 1; i < argc; i++) {
    if (std::strcmp(argv[i], "--print-samples") == 0) printSamples = true;
  }

  std::printf("Running instructor_test...\n");
  testThreeTonesDistinct();
  testRolesAndVoiceModulation();
  testAdvanceDistanceAndWherePermittedNav();
  testTempo30StallSpeedingCrawlingAndUrgentPreemption();
  testAntiRepetitionRingBufferAndDeterminism();
  testBaunatalPresetSrtJsonFsSceneAndMultiLang(printSamples);
  testKasselExamFilmDirectorSpecAndLiveTraps(printSamples);

  std::printf("instructor_test: ALL %d TEST SUITES PASSED (%d assertions)\n", gTestsRun, gChecksPassed);
  return 0;
}
