// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Driving Instructor & Practical Exam Movie Dialogue Engine (`sim/instructor.h`).
 *
 * Implements a human, context-aware driving instructor (`Fahrlehrer`) and official
 * practical examiner (`Pruefer` — TUV/DEKRA style) dialogue system modelled after
 * real-world German driving lessons and practical driving exams, together with a
 * deterministic exam-film timeline and multi-camera subtitle/director exporter
 * (`ExamMovieScript`) for DriveSim's offline movie pipeline (`fs_movie` + `ffmpeg`).
 *
 * Design principles:
 * - **Dual-Role Persona & Voice Separation**: `InstructorRole::Fahrlehrer` (front
 *   passenger seat, dual pedals, warm/lively coaching and emergency interventions)
 *   and `InstructorRole::Pruefer` (rear seat, laconic route/manoeuvre commands,
 *   technical pre-drive checks, and final exam verdict) each carry distinct TTS
 *   rate and pitch modulation envelopes (`VoiceProfile`), so both speakers sound
 *   unmistakably distinct through `audio/speech.h` (`Speech`).
 * - **Three Authentic Tones (`InstructorTone`)**:
 *   - `Calm`: reassuring, patient 5-star Fahrschule instructor.
 *   - `Strict`: brisk, formal TUV/DEKRA practical examiner discipline.
 *   - `Lively`: witty, memorable real-world driving-instructor sayings straight out
 *     of real driving-school reviews.
 * - **Natural Human Navigation & Real Kassel/Baunatal Exam Traps**:
 *   - Announces turns at realistic speed-scaled human advance distances
 *     (`70-140 m` in town, `250-380 m` on rural roads, `360-500 m` on motorways).
 *   - Supports authentic exam phrasing (*"If I say nothing, keep straight"*,
 *     *"Turn right at the next opportunity — where it is permitted!"*) plus real
 *     TUV Hessen Kassel / Baunatal exam challenges: full walk-around
 *     `Abfahrtskontrolle` (tyre pressure/tread >= 1.6 mm, lights, mirrors, dash),
 *     Messehalle Kassel (`Damaschkestrasse / Ludwig-Mond-Strasse`), Brueckenhof
 *     tram intersection (`Brueckenhofstrasse / Oberzwehren`), famous 3-second
 *     green light (`3-Sekunden-Ampel`), Baunatal Stadtmitte obscured-sign entry,
 *     left-turn-behind-lead-car oncoming trap, right-turn cyclist `Schulterblick`,
 *     residential courtyard (`Verkehrsberuhigter Bereich` <= 7 km/h), Autobahn
 *     A 49 merge & 120-130 km/h cruise, and `Vollbremsung` emergency stop.
 * - **Deterministic Seeded Anti-Repetition & Priority Arbitration**:
 *   - Uses a portable SplitMix64 PRNG seeded by `uint64_t seed` and a per-topic
 *     anti-repetition ring buffer (`kAntiRepeatWindow = 3`) so lessons and exam
 *     movies never sound robotic while staying 100% bit-reproducible across runs.
 *   - Priority queue + category cooldowns ensure `Urgent` and `ExamVerdict` cues
 *     immediately preempt lower-priority `Ambient` or `Praise` chatter.
 * - **Multi-Camera Exam Film & Subtitle Pipeline (`ExamMovieScript`)**:
 *   - Supports both high-level `CameraShot` framing and full cinematic
 *     `CameraCueMode` perspectives (`TitleCard`, `HelixDescent`, `CabinStudent`,
 *     `CabinInstructor`, `CabinExaminer`, `SchulterblickLeft`, `SchulterblickRight`,
 *     `MirrorFocus`, `Chase3rdPerson`, `Orbit`, `PedestrianPOV`, `AlgoOverlay`).
 *   - Exports non-overlapping SubRip (`.srt`) subtitles, structured JSON director
 *     cue sheets, and DriveSim `fsscene` v1 camera scripts (including a smooth
 *     multi-keyframe spiral `ed::CamPath` for `HelixDescent`), plus ready-to-render
 *     presets `makeKasselExamFilmDirectorPreset()` and
 *     `makeBaunatalExamDirectorPreset()`.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "audio/speech.h"
#include "i18n/index.h"

namespace fs {

struct RuleContext;
struct PlayerSnapshot;
struct NavHint;

/**
 * Who is speaking inside the training/exam vehicle.
 * - `Fahrlehrer`: driving instructor beside the driver (coaching, encouragement,
 *   dual-control interventions).
 * - `Pruefer`: official practical driving examiner in the rear seat (route
 *   commands, Grundfahraufgaben, technical checks, and pass/fail verdict).
 */
enum class InstructorRole : uint8_t {
  Fahrlehrer = 0,
  Pruefer = 1,
};

/**
 * Personality and verbal style of the instructor or examiner.
 * - `Calm`: warm, patient, reassuring coaching tone.
 * - `Strict`: brisk, formal, laconic official-examiner tone.
 * - `Lively`: colloquial, witty, real-world driving-instructor tone.
 */
enum class InstructorTone : uint8_t {
  Calm = 0,
  Strict = 1,
  Lively = 2,
};

/**
 * Session mode controlling speaker arbitration between `Fahrlehrer` and `Pruefer`.
 * - `Lesson`: driving lesson — `Fahrlehrer` handles route, coaching, and manoeuvres.
 * - `Exam`: practical driving test — `Pruefer` gives route/manoeuvre commands,
 *   technical checks, and the final verdict, while `Fahrlehrer` handles safety
 *   interventions and subtle composure support.
 * - `FreeCoach`: relaxed free-drive companion with lighter coaching frequency.
 */
enum class InstructorMode : uint8_t {
  Lesson = 0,
  Exam = 1,
  FreeCoach = 2,
};

/**
 * Arbitration priority of a spoken utterance. Higher values preempt active or
 * queued lower-priority lines immediately.
 */
enum class UtterancePriority : uint8_t {
  Ambient = 0,
  Praise = 1,
  Coaching = 2,
  Navigation = 3,
  Maneuver = 4,
  Urgent = 5,
  ExamVerdict = 6,
};

/**
 * Complete catalogue of real-world driving-school, practical-exam, and short-film
 * dialogue situations supported by `InstructorDirector`.
 */
enum class InstructorTopic : uint16_t {
  // 1. Opening Title & Pre-drive Inspection (Abfahrtskontrolle)
  PreDriveTitleCard = 0,
  PreDriveWelcome,
  PreDriveWalkaroundTires,
  PreDriveWalkaroundLights,
  PreDriveSeatMirrors,
  PreDriveDashboardCheck,
  PreDriveGoldenRule,
  PreDriveTechTires,
  PreDriveTechBrakes,
  PreDriveTechSafetyKit,
  PreDriveTechLights,
  PreDrivePullOut,

  // 2. Natural Human Navigation (never robotic sat-nav)
  NavContinueStraight,
  NavTurnRightPermitted,
  NavTurnLeftPermitted,
  NavTurnRightLights,
  NavTurnLeftLights,
  NavPriorityBendRight,
  NavPriorityBendLeft,
  NavRoundaboutExit,
  NavFollowSign,
  NavTempo30Zone,
  NavSpielstrasse7Kmh,
  NavPullOverStop,

  // 3. Real Kassel/Baunatal Exam Traps & Engine Showcase Beats
  TrapMessehalle,
  TrapBrueckenhofTram,
  TrapThreeSecondGreen,
  TrapBaunatalHiddenSign,
  TrapLeftTurnDontFollow,
  ShowcaseCrashComment,
  ShowcaseMudComment,

  // 4. Live Coaching & Realistic Reactions
  CoachMirrorShoulder,
  CoachMissingBlinker,
  CoachCyclistRightTurn,
  CoachSpeeding,
  CoachTooSlow,
  CoachSpielstrasseOver7,
  CoachStallRecovery,
  CoachUpshiftHighRpm,
  CoachWetIcyHeadway,
  CoachPedestrianCrosswalk,
  CoachTramPriority,
  CoachStopSignFullStop,
  CoachRedLightStop,
  CoachTailgating,
  CoachCurbProximity,
  CoachAutobahnCruise130,

  // 5. Practical Exam Manoeuvres (Grundfahraufgaben)
  ManeuverParallelPark,
  ManeuverReverseCorner,
  ManeuverThreePointTurn,
  ManeuverEmergencyStopPrep,
  ManeuverEmergencyStopNow,
  ManeuverAutobahnMerge,

  // 6. Genuine Positive Reinforcement / Praise
  PraiseCleanMerge,
  PraiseShoulderCheck,
  PraiseSmoothBraking,
  PraiseParallelPark,
  PraiseCalmStallRecovery,
  PraiseLeftTurnIndependent,

  // 7. Critical Intervention & Exam Verdict
  UrgentBrakeIntervention,
  UrgentSteerIntervention,
  ExamPassed,
  ExamPassedTuvCenter,
  ExamFailed,
};

/**
 * Coarse semantic camera framing category preserved alongside the finer-grained
 * `CameraCueMode` multi-camera director enum.
 */
enum class CameraShot : uint8_t {
  CockpitDriver = 0,
  OverShoulderInstructor = 1,
  MirrorCloseup = 2,
  ExteriorChase = 3,
  JunctionWide = 4,
  CurbParkLow = 5,
  ExamDebrief = 6,
};

/**
 * Detailed multi-camera director perspective for the DriveSim 3.0.0 "Die Pruefung"
 * exam short film:
 * - `TitleCard`: Opening DriveSim logo + film title overlay.
 * - `HelixDescent`: Smooth spiral-fragment crane descent from above TUV Hessen
 *   Kassel (`Raiffeisenstrasse 20 / Knorrstrasse 36`) down to the exam car and
 *   its 3 standing characters (Fahrschueler, Fahrlehrer, TUV-Pruefer).
 * - `CabinStudent`: 1st-person student driver POV.
 * - `CabinInstructor`: Front-right passenger / dual-pedals instructor POV.
 * - `CabinExaminer`: Rear-right TUV examiner POV over both front shoulders,
 *   including watching the student's eyes in the interior mirror.
 * - `SchulterblickLeft` / `SchulterblickRight`: Explicit shoulder-check camera
 *   turn (e.g. checking right bike lane for cyclists before turning right).
 * - `MirrorFocus`: Close-up on interior / left / right wing mirrors.
 * - `Chase3rdPerson`: Classic dynamic rear chase camera.
 * - `Orbit`: Smooth orbital camera around the car (walk-around inspection &
 *   parking / engine showcase beats).
 * - `PedestrianPOV`: Street-level pedestrian perspective watching the exam car
 *   (e.g. `<= 7 km/h` Verkehrsberuhigter Bereich & zebra crosswalk).
 * - `AlgoOverlay`: Visualized simulation algorithms overlay (A* routing graph,
 *   NPC traffic trajectories, junction priority zones, mirror/driver FOV rays).
 */
enum class CameraCueMode : uint8_t {
  TitleCard = 0,
  HelixDescent = 1,
  CabinStudent = 2,
  CabinInstructor = 3,
  CabinExaminer = 4,
  SchulterblickLeft = 5,
  SchulterblickRight = 6,
  MirrorFocus = 7,
  Chase3rdPerson = 8,
  Orbit = 9,
  PedestrianPOV = 10,
  AlgoOverlay = 11,
};

/**
 * Upcoming route/junction intent supplied to `InstructorDirector::update()`.
 */
enum class UpcomingTurnKind : uint8_t {
  None = 0,
  Straight,
  Right,
  Left,
  PriorityBendRight,
  PriorityBendLeft,
  Roundabout,
  AutobahnMerge,
  FollowSign,
  PullOver,
};

/**
 * Per-speaker TTS voice modulation profile applied on top of the user's base
 * `SpeechSettings` so `Fahrlehrer` and `Pruefer` are clearly distinguishable.
 */
struct VoiceProfile {
  /** Multiplier applied to `SpeechPref::rate` (result clamped to `RATE_RANGE`). */
  double voiceRateMod = 1.0;
  /** Multiplier applied to `SpeechPref::pitch` (result clamped to `PITCH_RANGE`). */
  double voicePitchMod = 1.0;
};

/**
 * Return the canonical TTS voice modulation envelope for `(role, tone)`.
 * Guarantees audibly separated pitch/rate curves between `Fahrlehrer` and `Pruefer`.
 */
VoiceProfile voiceProfileFor(InstructorRole role, InstructorTone tone);

/**
 * Return a copy of `base` with `(role, tone)` rate/pitch modulation applied to
 * `lang`, clamped safely within `RATE_RANGE` and `PITCH_RANGE`.
 */
SpeechSettings modulatedSpeechSettings(const SpeechSettings& base, const std::string& lang, InstructorRole role, InstructorTone tone);

/** Stable ASCII identifier strings for serialization, JSON export, and debugging. */
const char* roleId(InstructorRole role);
const char* toneId(InstructorTone tone);
const char* modeId(InstructorMode mode);
const char* priorityId(UtterancePriority priority);
const char* topicId(InstructorTopic topic);
const char* cameraShotId(CameraShot shot);
const char* cameraCueModeId(CameraCueMode cueMode);

/** Localized speaker display name ("Fahrlehrer" / "Pruefer", "Instructor" / "Examiner", ...). */
std::string localizedRoleName(InstructorRole role, std::string_view lang);

/**
 * One resolved utterance emitted by `InstructorDirector`, ready for HUD display,
 * TTS playback (`speakUtterance`), and movie timeline recording.
 */
struct InstructorUtterance {
  double timeSec = 0.0;
  double estimatedDurationSec = 2.5;
  double worldX = 0.0;
  double worldZ = 0.0;
  InstructorRole role = InstructorRole::Fahrlehrer;
  InstructorTone tone = InstructorTone::Calm;
  UtterancePriority priority = UtterancePriority::Navigation;
  InstructorTopic topic = InstructorTopic::NavContinueStraight;
  CameraShot cameraShot = CameraShot::CockpitDriver;
  CameraCueMode cameraCue = CameraCueMode::CabinStudent;
  /** Chosen i18n dictionary key (e.g. "inst.nav.rightPerm.0"). */
  std::string key;
  /** Resolved localized text in the director's active language. */
  std::string text;
  /** Localized speaker display label (e.g. "Pruefer", "Fahrlehrer"). */
  std::string speaker;
  /** Relative TTS speech rate multiplier for this speaker/tone. */
  double voiceRateMod = 1.0;
  /** Relative TTS pitch multiplier for this speaker/tone. */
  double voicePitchMod = 1.0;
  /** True when this utterance preempted an ongoing lower-priority speech window. */
  bool preempted = false;
};

/**
 * Speak an emitted `InstructorUtterance` through `Speech` with speaker-specific
 * rate/pitch modulation. `Urgent` and `ExamVerdict` cues interrupt immediately
 * (`queue = false`); lower priorities queue smoothly (`queue = true`).
 */
bool speakUtterance(Speech& speaker, const InstructorUtterance& utterance, const SpeechSettings& baseSettings, const std::string& lang);

/**
 * Complete situational snapshot fed into `InstructorDirector::update()` on each
 * simulation tick (or scripted storyboard beat).
 */
struct InstructorContext {
  /** Monotonic simulation / movie clock in seconds. */
  double timeSec = 0.0;
  /** Vehicle world position (metres, DriveSim +X east / +Z south frame). */
  double worldX = 0.0;
  double worldZ = 0.0;
  /** Vehicle heading yaw (radians). */
  double yaw = 0.0;

  /** Signed forward speed in m/s (negative while reversing). */
  double speedMps = 0.0;
  /** Active speed limit in km/h (0 = unlimited Autobahn, < 0 = unknown). */
  double speedLimitKmh = 50.0;
  /** Engine speed in RPM (used for high-RPM upshift coaching). */
  double rpm = 1800.0;
  /** Current transmission gear (-1 = R, 0 = N, 1..maxGear = forward). */
  int gear = 1;
  /** Highest forward gear of the active vehicle. */
  int maxGear = 5;
  /** True for manual transmission (enables shift & stall coaching). */
  bool manualTransmission = true;
  bool engineRunning = true;
  bool engineStalled = false;
  bool seatbeltFastened = true;
  bool handbrakeOn = false;
  bool lowBeamOn = false;
  /** Active turn indicator: -1 = left, 0 = off, +1 = right. */
  int indicator = 0;
  /** Driver head/camera yaw relative to vehicle forward (rad, + = left). */
  double lookYawRad = 0.0;
  /** Brake pedal position in [0, 1]. */
  double brakePedal = 0.0;

  /** Road classification & active zone metadata. */
  bool urban = true;
  bool onMotorway = false;
  /** Active zone limit (30 = Tempo-30-Zone, 7 = Verkehrsberuhigter Bereich / Spielstrasse, 0 = none). */
  int zoneLimitKmh = 0;
  std::string roadName;
  /** Destination / route sign text (e.g. "Kassel", "A 49"). */
  std::string directionTarget;

  /** Upcoming route manoeuvre lookahead. */
  UpcomingTurnKind upcomingTurn = UpcomingTurnKind::None;
  /** Distance in metres to the upcoming turn/junction (< 0 = none). */
  double distToTurnM = -1.0;
  /** True when the nearest side street before the turn is one-way/no-entry (triggers "where permitted"). */
  bool upcomingHasNoEntryTrap = false;
  bool upcomingHasTrafficLights = false;
  bool upcomingRightBeforeLeft = false;
  bool upcomingStopSign = false;
  bool upcomingRedLight = false;
  /** Roundabout exit index (1, 2, 3, ...). */
  int roundaboutExit = 0;

  /** Environmental, exam-trap, and live traffic hazards. */
  bool roadWetOrIcy = false;
  bool pedestrianAtCrosswalk = false;
  bool tramApproaching = false;
  /** Cyclist approaching along right bike lane during right turn (triggers SchulterblickRight yield). */
  bool cyclistOnRightLane = false;
  /** Lead car darts left across oncoming traffic (triggers don't-blindly-follow trap warning). */
  bool leadCarLeftTurnTrap = false;
  /** Short 3-second green traffic light ahead (triggers 3-Sekunden-Ampel readiness warning). */
  bool threeSecondGreenAhead = false;
  /** Obscured / poorly visible street entry sign ahead (Baunatal Stadtmitte trap). */
  bool hiddenSignTrapAhead = false;
  /** Time headway to lead vehicle in seconds (large value when clear). */
  double leadCarGapSec = 9.0;
  /** Lateral clearance to right kerb in metres (large value when clear). */
  double curbDistanceM = 1.5;
  /** Emergency-stop signal fired by exam drill judge. */
  bool emergencyBrakeSignal = false;

  /** Edge-triggered positive performance markers for genuine praise. */
  bool cleanMergeCompleted = false;
  bool cleanParallelParkCompleted = false;
  bool cleanSmoothStopCompleted = false;
  bool shoulderCheckObserved = false;
  /** Student stopped, resisted following the darting lead car, checked oncoming traffic, and turned cleanly. */
  bool cleanIndependentLeftTurn = false;

  /** Edge-triggered critical dual-control safety interventions. */
  bool instructorBrakeIntervention = false;
  bool instructorSteerIntervention = false;
};

/**
 * Convenience adapter populating an `InstructorContext` from DriveSim's live
 * `RuleContext`, `PlayerSnapshot`, and optional `NavHint` without requiring
 * edits to `sim/rules.h` or `game/nav.h`.
 */
void fillInstructorContext(InstructorContext& out, const RuleContext& rc, const PlayerSnapshot& player, const NavHint* nav = nullptr);

/**
 * One timed subtitle, camera perspective, and visual-showcase beat inside an
 * `ExamMovieScript`.
 */
struct MovieCue {
  double startSec = 0.0;
  double endSec = 0.0;
  double worldX = 0.0;
  double worldZ = 0.0;
  std::string speaker;
  InstructorRole role = InstructorRole::Fahrlehrer;
  InstructorTone tone = InstructorTone::Calm;
  UtterancePriority priority = UtterancePriority::Navigation;
  InstructorTopic topic = InstructorTopic::NavContinueStraight;
  std::string key;
  std::string text;
  CameraShot cameraShot = CameraShot::CockpitDriver;
  CameraCueMode cameraCue = CameraCueMode::CabinStudent;
  /** Stable storyboard beat identifier (e.g. "tuv_helix_descent", "trap_messehalle"). */
  std::string beatId;
  /** Real-world landmark / intersection descriptor for director sheets. */
  std::string locationTag;
  /** Optional engine visual showcase tag ("title_card", "standing_trio", "jbeam_crash", "voxel_mud", "algo_overlay", ...). */
  std::string visualShowcase;
  /** Number of standing characters outside the car for this beat (3 at opening TUV Hessen scene). */
  int standingCastCount = 0;
  /** True when the visualized algorithms overlay (A*, traffic paths, priority zones, FOV rays) is active. */
  bool algoOverlayActive = false;
  /** Spiral crane parameters for `CameraCueMode::HelixDescent` (0 when unused). */
  double helixRadiusM = 0.0;
  double helixStartHeightM = 0.0;
  double helixTurns = 0.0;
  double voiceRateMod = 1.0;
  double voicePitchMod = 1.0;
};

/**
 * Deterministic timeline recorder and film exporter for DriveSim practical-exam
 * short movies.
 *
 * Guarantees strictly non-overlapping subtitle intervals (`startSec < endSec`
 * and `cue[i].startSec >= cue[i-1].endSec`) and exports:
 * - SubRip `.srt` subtitles (`exportSrt()`),
 * - Structured JSON director cue sheet (`exportDirectorJson()`) with full
 *   `CameraCueMode`, landmark tags, showcase triggers, standing cast counts,
 *   helix descent parameters, voice modulation, i18n keys, and localized text,
 * - DriveSim `fsscene` v1 JSON document (`exportFsSceneJson()`) playable
 *   directly by `tools/dev/fs_movie.cpp`, automatically generating a smooth
 *   16-keyframe spiral `CamPath` for any `CameraCueMode::HelixDescent` beat.
 */
class ExamMovieScript {
 public:
  std::string title = "DriveSim Practical Exam";
  std::string lang = "de";
  uint64_t seed = 0;
  int width = 1920;
  int height = 1080;
  double fps = 30.0;
  std::vector<MovieCue> cues;

  /** Remove all recorded cues while keeping title/resolution/language settings. */
  void clear() { cues.clear(); }

  /**
   * Append a cue to the timeline while enforcing strict monotonicity and zero
   * subtitle overlaps. If an `Urgent` or `ExamVerdict` cue overlaps an earlier
   * lower-priority cue, the earlier cue is trimmed cleanly right before the
   * urgent cue begins; otherwise the new cue shifts smoothly after `prev.endSec`.
   */
  void recordCue(MovieCue cue, double minGapSec = 0.12);

  /** Record an emitted `InstructorUtterance` directly as a `MovieCue`. */
  void recordUtterance(const InstructorUtterance& utterance, double minGapSec = 0.12);

  /** Total duration of the script in seconds (`0.0` when empty). */
  double durationSec() const;

  /**
   * Format a time offset in canonical SubRip `.srt` format: `HH:MM:SS,mmm`.
   * Negative inputs clamp cleanly to `00:00:00,000`.
   */
  static std::string formatSrtTimestamp(double seconds);

  /**
   * Estimate natural spoken duration in seconds for `text` at `voiceRateMod`,
   * counting UTF-8 codepoints so non-Latin scripts (Russian, Arabic, CJK, etc.)
   * receive realistic reading times.
   */
  static double estimateSpeechSeconds(std::string_view text, double voiceRateMod = 1.0);

  /**
   * Export deterministic SubRip (`.srt`) subtitle text with 1-based sequence
   * numbers, guaranteed non-overlapping windows, and `[Speaker]` prefixes.
   */
  std::string exportSrt() const;

  /**
   * Export a deterministic JSON director cue sheet containing film metadata,
   * multi-camera cue modes, showcase flags, world coordinates, TTS voice
   * parameters, i18n keys, and resolved text.
   */
  std::string exportDirectorJson() const;

  /**
   * Export a DriveSim `fsscene` v1 JSON document (`editor/tools/scene.h`) with
   * sequential camera steps (including a smooth 16-keyframe spiral `CamPath`
   * whenever a beat uses `CameraCueMode::HelixDescent`) and timed subtitle
   * `title` actions for direct rendering via `fs_movie`.
   */
  std::string exportFsSceneJson() const;
};

/**
 * Configuration for `InstructorDirector`.
 */
struct InstructorConfig {
  InstructorMode mode = InstructorMode::Exam;
  InstructorTone tone = InstructorTone::Calm;
  std::string lang = "de";
  /** Deterministic PRNG seed controlling variant selection across lessons & films. */
  uint64_t seed = 20260501ULL;
  /** Minimum silence gap between non-urgent lines (seconds). */
  double minInterUtteranceGapSec = 2.0;
  /** Enable automatic recording of every emitted line into `movieScript()`. */
  bool recordMovie = true;
};

/**
 * Context-aware situational driving instructor and exam dialogue state machine.
 */
class InstructorDirector {
 public:
  /** Number of recent variant indices avoided per `(topic, tone)` slot. */
  static constexpr size_t kAntiRepeatWindow = 3;

  explicit InstructorDirector(InstructorConfig config = {});

  /** Reset timers, cooldowns, queue, PRNG state, anti-repeat buffers, and script. */
  void reset(std::optional<uint64_t> newSeed = std::nullopt);

  const InstructorConfig& config() const { return config_; }
  void setMode(InstructorMode mode) { config_.mode = mode; }
  void setTone(InstructorTone tone) { config_.tone = tone; }
  void setLanguage(std::string lang);
  void setSeed(uint64_t seed);

  /**
   * Compute realistic human advance distance (metres) for a turn announcement
   * given vehicle speed (`speedMps`), motorway flag, and active speed limit:
   * - Urban (`<= 50 km/h`): `70..140 m`
   * - Rural (`51..100 km/h`): `250..380 m`
   * - Autobahn (`> 100 km/h` or `onMotorway`): `360..500 m`
   */
  static double navigationAdvanceDistanceM(double speedMps, bool onMotorway, double speedLimitKmh = 50.0);

  /** Choose the canonical speaker role for a topic under the current `InstructorMode`. */
  InstructorRole speakerFor(InstructorTopic topic) const;

  /** Choose the canonical priority level for a topic. */
  static UtterancePriority priorityFor(InstructorTopic topic);

  /** Choose the default coarse cinematic camera shot for a topic. */
  static CameraShot cameraShotFor(InstructorTopic topic);

  /** Choose the default multi-camera director perspective (`CameraCueMode`) for a topic. */
  static CameraCueMode cameraCueModeFor(InstructorTopic topic);

  /**
   * Deterministically pick a variant i18n key for `(topic, tone)` without
   * repeating any of the last `min(kAntiRepeatWindow, poolSize - 1)` picks.
   */
  std::string pickVariantKey(InstructorTopic topic, InstructorTone tone);

  /**
   * Explicitly enqueue or emit a specific dialogue topic (useful for pre-drive
   * checks, Grundfahraufgaben, exam verdict, or scripted movie beats).
   */
  std::optional<InstructorUtterance> triggerTopic(InstructorTopic topic, const InstructorContext& ctx, const TrParams& params = {},
                                                  std::optional<InstructorRole> roleOverride = std::nullopt,
                                                  std::optional<CameraShot> shotOverride = std::nullopt, bool bypassCooldown = false,
                                                  std::optional<CameraCueMode> cueModeOverride = std::nullopt);

  /** Emit the pre-drive sequence step (`step = 0..6`). */
  std::optional<InstructorUtterance> triggerPreDriveStep(int step, const InstructorContext& ctx);

  /** Emit an official practical-exam conclusion (`passed = true/false`). */
  std::optional<InstructorUtterance> triggerExamVerdict(bool passed, const InstructorContext& ctx);

  /**
   * Advance situational evaluation by `dt` seconds against `ctx`.
   * Inspects navigation lookahead, Tempo-30 & Spielstrasse (`<= 7 km/h`) zones,
   * speeding/crawling, engine stalls, high RPM, missing indicators/shoulder checks,
   * cyclist right-turn yields, left-turn lead-car traps, 3-second green lights,
   * obscured signs, live hazards, praise opportunities, and dual-control
   * interventions.
   */
  std::optional<InstructorUtterance> update(const InstructorContext& ctx, double dt);

  /** Number of pending utterances waiting in the priority queue. */
  size_t queuedCount() const { return queue_.size(); }

  /** Most recently emitted utterance, if any. */
  const std::optional<InstructorUtterance>& activeUtterance() const { return active_; }

  /** Timestamp (s) when the active utterance finishes speaking. */
  double activeUntilSec() const { return activeUntilSec_; }

  /** Recorded movie timeline of all utterances emitted since construction/reset. */
  const ExamMovieScript& movieScript() const { return script_; }
  ExamMovieScript& movieScript() { return script_; }

 private:
  struct PendingUtterance {
    InstructorUtterance utterance;
    uint64_t seq = 0;
  };

  InstructorConfig config_;
  uint64_t rngState_ = 0;
  uint64_t nextSeq_ = 1;
  double lastTimeSec_ = 0.0;
  double activeUntilSec_ = -1000.0;
  std::optional<InstructorUtterance> active_;
  std::vector<PendingUtterance> queue_;
  ExamMovieScript script_;

  std::unordered_map<uint16_t, double> topicCooldownUntil_;
  std::array<double, 7> categoryCooldownUntil_ = {-1000.0, -1000.0, -1000.0, -1000.0, -1000.0, -1000.0, -1000.0};
  std::unordered_map<uint32_t, std::deque<size_t>> recentVariants_;

  // Continuous situational state trackers
  double speedingTimer_ = 0.0;
  double slowTimer_ = 0.0;
  double spielstrasseFastTimer_ = 0.0;
  double highRpmTimer_ = 0.0;
  double tailgateTimer_ = 0.0;
  double curbTimer_ = 0.0;
  bool wasStalled_ = false;
  bool recoveredAfterStallPending_ = false;
  double stallRecoveredTimer_ = 0.0;
  int lastZoneLimit_ = 0;
  bool wasWet_ = false;
  bool emergencySignalled_ = false;
  UpcomingTurnKind announcedTurn_ = UpcomingTurnKind::None;
  int announcedRoundaboutExit_ = 0;
  std::string announcedDirection_;
  double turnReminderResetDist_ = -1.0;
  bool shoulderCheckSeenForTurn_ = false;
  bool indicatorWarnedForTurn_ = false;
  bool mirrorWarnedForTurn_ = false;

  uint64_t nextRand();
  double cooldownForTopic(InstructorTopic topic) const;
  double categoryCooldownFor(UtterancePriority priority) const;
  bool onCooldown(InstructorTopic topic, UtterancePriority priority, double nowSec) const;
  void markCooldown(InstructorTopic topic, UtterancePriority priority, double nowSec);
  InstructorUtterance buildUtterance(InstructorTopic topic, const InstructorContext& ctx, const TrParams& params,
                                     std::optional<InstructorRole> roleOverride, std::optional<CameraShot> shotOverride,
                                     std::optional<CameraCueMode> cueModeOverride);
  std::optional<InstructorUtterance> enqueueOrEmit(InstructorUtterance candidate, double nowSec);
  std::optional<InstructorUtterance> popBestQueued(double nowSec);
};

/**
 * Generate the official DriveSim 3.0.0 "Die Pruefung / The Exam" short-film
 * storyboard anchored at TUV Hessen Kassel (`Raiffeisenstrasse 20 / Knorrstrasse 36`):
 * - Opening Title Card + smooth `HelixDescent` spiral crane down to 3 standing
 *   characters (Fahrschueler, Fahrlehrer, TUV-Pruefer)
 * - Complete `Abfahrtskontrolle` (tyre pressure/tread >= 1.6 mm, all lights,
 *   seat/mirrors `MirrorFocus`, seatbelt & dashboard warning lights)
 * - Engine showcase beats (background JBeam soft-body crash, roadside voxel mud
 *   bog-down, live `AlgoOverlay` visualizing A* routing, traffic trajectories,
 *   priority zones, and driver/mirror sightlines)
 * - All 4 real Kassel / Baunatal exam traps:
 *   1. Messehalle Kassel (`Damaschkestrasse / Ludwig-Mond-Strasse`, 6418.7, -4043.4)
 *   2. Famous 3-second green traffic light (`3-Sekunden-Ampel`)
 *   3. Brueckenhof (`Brueckenhofstrasse / Oberzwehren`, KVG trams, 3036.4, -3167.9)
 *   4. Baunatal Stadtmitte obscured street-entry sign (690.4, -17.5)
 * - All 5 mandatory exam manoeuvres & edge-case traps:
 *   1. Left turn behind darting lead car (verify oncoming lane independently!)
 *   2. Right turn cyclist yield (`SchulterblickRight`)
 *   3. Residential courtyard (`Verkehrsberuhigter Bereich`, `<= 7 km/h`, `PedestrianPOV`)
 *   4. Autobahn A 49 acceleration-lane merge + 120-130 km/h cruise + exit
 *   5. `Vollbremsung` emergency stop from 30 km/h -> ABS stop
 * - Final pass verdict back at TUV Hessen Kassel (`Raiffeisenstrasse 20`).
 */
ExamMovieScript makeKasselExamFilmDirectorPreset(const std::string& lang = "de", InstructorTone tone = InstructorTone::Lively,
                                                 uint64_t seed = 20260501ULL);

/**
 * Generate the Baunatal -> Kassel practical-exam corridor preset starting from
 * Theodor-Heuss-Allee 7 (801, 198) -> Baunatal ZOB / Stadtmitte (690.4, -17.5)
 * -> Rathaus -> Altenbauna roundabout -> A 49 -> Kassel-Niederzwehren -> TUV Hessen
 * Kassel (`Raiffeisenstrasse 20`), fully populated with `CameraCueMode` perspectives.
 */
ExamMovieScript makeBaunatalExamDirectorPreset(const std::string& lang = "de", InstructorTone tone = InstructorTone::Lively,
                                               uint64_t seed = 20260501ULL);

}  // namespace fs
