#pragma once

#include <juce_core/juce_core.h>

// =============================================================================
// ConsoleParameterIDs.h — identifiants APVTS centralisés pour MixMe
// (PHASE 2, console multi-canal jusqu'à 64 voies dans UNE instance).
//
// NE JAMAIS utiliser de string littérale de paramètre ailleurs : tout accès à un
// paramètre (layout, getRawParameterValue, getParameter, UI attachments) passe
// par ces helpers/constantes. Toute modification d'un ID invalide les
// presets/sessions sauvegardés -> breaking change (CLAUDE.md §1.3 : codes/uid
// stables entre versions).
//
// Les paramètres PAR CANAL sont générés de façon DÉTERMINISTE via chParam(ch, …) :
// l'ID du canal `ch` (0..63) pour le suffixe `suffix` est "ch<ch>_<suffix>".
// L'ordre de génération du layout DOIT rester stable entre versions pour ne pas
// casser les sessions.
//
// kParamVersion = "version hint" passé à juce::ParameterID (compat VST3).
// =============================================================================

namespace mixme::console::params {

// Version hint des paramètres (VST3). 1 = version initiale du jeu de paramètres.
inline constexpr int kParamVersion = 1;

// ── Génération déterministe des IDs PAR CANAL ────────────────────────────────
// ch ∈ [0, 64). Construit "ch<ch>_<suffix>" (ex. "ch0_trim", "ch17_fader").
// Utilisé uniquement HORS audio thread (construction du layout, cache des
// pointeurs, UI attachments). JAMAIS appelé dans processBlock (alloc de String).
[[nodiscard]] inline juce::String chParam(int ch, const char* suffix)
{
    return "ch" + juce::String(ch) + "_" + suffix;
}

// ── Suffixes des paramètres PAR CANAL (stables) ──────────────────────────────
inline constexpr const char* kChTrim     = "trim";      // Float -24..+12 dB
inline constexpr const char* kChMode     = "mode";      // Choice {Auto,Man,Mute}
inline constexpr const char* kChGroup    = "group";     // Choice {None,A,B,C}
inline constexpr const char* kChWeight   = "weight";    // Float -15..+15 dB
inline constexpr const char* kChOverride = "override";  // Bool
inline constexpr const char* kChFader    = "fader";     // Float -60..+10 dB
inline constexpr const char* kChPan      = "pan";       // Float -1..+1
inline constexpr const char* kChMute     = "mute";      // Bool
inline constexpr const char* kChSolo     = "solo";      // Bool

// ── EQ PRO par canal (6 étages, PHASE 4b-3) ──────────────────────────────────
// Cascade HPF -> LF -> LMF -> HMF -> HF -> LPF (ConsoleEngine::ChannelEq, RBJ).
// Câblée sur les setters EXACTS du moteur :
//   setEqOn / setEqHpf(freq,slope) / setEqLF(freq,gain,q,shelf) /
//   setEqLMF / setEqHMF / setEqHF(freq,gain,q,shelf) / setEqLpf(freq,slope).
// Gains BORNÉS ±18 dB côté APVTS (le moteur clampe défensivement ±24). Fréquences
// en NormalisableRange avec skew logarithmique (course perceptive naturelle), Q en
// skew centré. Slopes = Choice {Off, 12 dB/oct, 24 dB/oct} : l'index 0/1/2 du Choice
// est passé tel quel au moteur (kSlopeOff/kSlope12dB/kSlope24dB).
//
// ATTENTION : les anciens IDs EQ (eqHpf, eqLowHz, eqLowGain, eqMidHz, eqMidGain,
// eqMidQ, eqHighHz, eqHighGain) ont été SUPPRIMÉS -> les presets EQ d'avant cette
// version ne sont plus restaurés (acceptable, pré-release). 19 params EQ/canal.
inline constexpr const char* kChEqOn       = "eqOn";       // Bool   déf false

inline constexpr const char* kChEqHpfFreq  = "eqHpfFreq";  // Float  20..500 Hz   (log)  déf 80
inline constexpr const char* kChEqHpfSlope = "eqHpfSlope"; // Choice {Off,12,24}  déf Off (0)

inline constexpr const char* kChEqLfFreq   = "eqLfFreq";   // Float  30..1000 Hz  (log)  déf 100
inline constexpr const char* kChEqLfGain   = "eqLfGain";   // Float  -18..+18 dB  déf 0
inline constexpr const char* kChEqLfQ      = "eqLfQ";      // Float  0.3..8       (skew) déf 0.7
inline constexpr const char* kChEqLfShelf  = "eqLfShelf";  // Bool   déf true (low-shelf)

inline constexpr const char* kChEqLmfFreq  = "eqLmfFreq";  // Float  100..4000 Hz (log)  déf 500
inline constexpr const char* kChEqLmfGain  = "eqLmfGain";  // Float  -18..+18 dB  déf 0
inline constexpr const char* kChEqLmfQ     = "eqLmfQ";     // Float  0.3..8       (skew) déf 1

inline constexpr const char* kChEqHmfFreq  = "eqHmfFreq";  // Float  500..12000 Hz (log) déf 2000
inline constexpr const char* kChEqHmfGain  = "eqHmfGain";  // Float  -18..+18 dB  déf 0
inline constexpr const char* kChEqHmfQ     = "eqHmfQ";     // Float  0.3..8       (skew) déf 1

inline constexpr const char* kChEqHfFreq   = "eqHfFreq";   // Float  1000..20000 Hz (log) déf 8000
inline constexpr const char* kChEqHfGain   = "eqHfGain";   // Float  -18..+18 dB  déf 0
inline constexpr const char* kChEqHfQ      = "eqHfQ";      // Float  0.3..8       (skew) déf 0.7
inline constexpr const char* kChEqHfShelf  = "eqHfShelf";  // Bool   déf true (high-shelf)

inline constexpr const char* kChEqLpfFreq  = "eqLpfFreq";  // Float  1000..20000 Hz (log) déf 18000
inline constexpr const char* kChEqLpfSlope = "eqLpfSlope"; // Choice {Off,12,24}  déf Off (0)

// ── GATE + COMPRESSEUR par canal (ChannelDynamics, PHASE 4c) ─────────────────
// Câblés sur ConsoleEngine::setGate/setComp. L'hystérésis du gate est fixée par
// le moteur (constante 3 dB, non exposée). 7 params gate + 7 params comp.
inline constexpr const char* kChGateOn      = "gateOn";      // Bool   déf false
inline constexpr const char* kChGateThresh  = "gateThresh";  // Float  -80..0 dB    déf -45
inline constexpr const char* kChGateRange   = "gateRange";   // Float  0..80 dB     déf 60
inline constexpr const char* kChGateRatio   = "gateRatio";   // Float  1..20        déf 3
inline constexpr const char* kChGateAttack  = "gateAttack";  // Float  0.1..50 ms   déf 1
inline constexpr const char* kChGateHold    = "gateHold";    // Float  0..500 ms    déf 50
inline constexpr const char* kChGateRelease = "gateRelease"; // Float  5..1000 ms   déf 120

inline constexpr const char* kChCompOn      = "compOn";      // Bool   déf false
inline constexpr const char* kChCompThresh  = "compThresh";  // Float  -60..0 dB    déf -18
inline constexpr const char* kChCompRatio   = "compRatio";   // Float  1..20        déf 3
inline constexpr const char* kChCompAttack  = "compAttack";  // Float  0.1..100 ms  déf 10
inline constexpr const char* kChCompRelease = "compRelease"; // Float  5..1000 ms   déf 120
inline constexpr const char* kChCompKnee    = "compKnee";    // Float  0..24 dB     déf 6
inline constexpr const char* kChCompMakeup  = "compMakeup";  // Float  0..24 dB     déf 0

// ── VOICE DE-NOISE par canal (VoiceDenoiser STFT, PHASE 4d) ───────────────
// Câblés sur ConsoleEngine::setVoiceOn/setVoiceParams. Estimation de bruit AUTO
// (minimum statistics) -> pas de « Learn ». Le moteur est activé/désactivé
// globalement par kDnEnable (impacte la latence, déclarée à l'hôte).
inline constexpr const char* kChDnOn         = "dnOn";         // Bool   déf false
inline constexpr const char* kChDnThreshold  = "dnThreshold";  // Float -20..+20 dB (sensibilité) déf 0
inline constexpr const char* kChDnReduction  = "dnReduction";  // Float 0..48 dB    déf 18
inline constexpr const char* kChDnSmoothing  = "dnSmoothing";  // Float 0..1        déf 0.5
inline constexpr const char* kChDnStereoLink = "dnStereoLink"; // Bool   déf false (appaire avec ch+1)

// ── IDs GLOBAUX (constexpr) ──────────────────────────────────────────────────
inline constexpr const char* kMasterGain = "masterGain"; // Float -60..+10 dB
inline constexpr const char* kMasterMute = "masterMute"; // Bool
inline constexpr const char* kAutomixOn  = "automixOn";  // Bool (master automix)
inline constexpr const char* kAttackMs   = "attackMs";   // Float 1..300 ms
inline constexpr const char* kReleaseMs  = "releaseMs";  // Float 50..2000 ms

// ── MODE DE SORTIE MIX / STEMS ───────────────────────────────────────────────
// true (déf) = MIX : le plugin somme lui-même et sort son MIX STÉRÉO AUTOMIXÉ sur
//   les canaux de sortie 1/2 (le reste en silence) -> routing trivial (1/2 -> master).
// false = STEMS : comportement par-voie en place (N entrées -> N sorties).
inline constexpr const char* kMixOut = "mixOut"; // Bool déf true (mode MIX)

// ── Masters de groupe (PHASE 4a) ─────────────────────────────────────────────
// Mute + Override globaux par groupe d'automix (g ∈ {0=A, 1=B, 2=C}). Poussés au
// moteur via setGroupMute(g,bool) / setGroupOverride(g,bool). Tous Bool, déf false.
inline constexpr const char* kGroupMuteA     = "groupMuteA";     // Bool
inline constexpr const char* kGroupMuteB     = "groupMuteB";     // Bool
inline constexpr const char* kGroupMuteC     = "groupMuteC";     // Bool
inline constexpr const char* kGroupOverrideA = "groupOverrideA"; // Bool
inline constexpr const char* kGroupOverrideB = "groupOverrideB"; // Bool
inline constexpr const char* kGroupOverrideC = "groupOverrideC"; // Bool

// ── Moteur voice de-noise global (PHASE 4d) ──────────────────────────────────
// false = denoise OFF (0 latence, bypass total) ; true = voice de-noise actif
// (latence VoiceDenoiser::kLatencySamples déclarée à l'hôte). Disableable ->
// conforme CLAUDE.md §1.2 (latence opt-in).
inline constexpr const char* kDnEnable = "dnEnable"; // Bool déf false

} // namespace mixme::console::params
