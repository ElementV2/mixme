#pragma once

// =============================================================================
// ParameterIDs.h — identifiants APVTS centralisés (ARCHITECTURE.md §Couche plugin).
//
// NE JAMAIS utiliser de string littérale de paramètre ailleurs dans le code :
// tout accès à un paramètre (layout, getRawParameterValue, getParameter, UI
// attachments) passe par une de ces constantes. Toute modification d'un ID
// invalide les presets/sessions sauvegardés -> traiter comme breaking change
// (CLAUDE.md §1.3 : codes/uid stables entre versions).
//
// kParamVersion est le "version hint" passé à juce::ParameterID. Il permet à
// l'hôte VST3 de gérer la compatibilité quand le set de paramètres évolue
// (paramètres ajoutés/réordonnés). NE PAS le décrémenter ; l'incrémenter quand
// on ajoute des paramètres dans une nouvelle version du plugin.
// =============================================================================

namespace mixme::params {

// Version hint des paramètres (VST3). 1 = version initiale du jeu de paramètres.
inline constexpr int kParamVersion = 1;

// ── IDs globaux ─────────────────────────────────────────────────────────────
inline constexpr const char* kMode    = "mode";    // 0=Rider, 1=Automix
inline constexpr const char* kBypass  = "bypass";  // on/off (bypass propre VST3)

// ── IDs mode Rider ──────────────────────────────────────────────────────────
inline constexpr const char* kTarget      = "target";       // niveau cible (dBFS)
inline constexpr const char* kRiderGain   = "riderGain";    // gain appliqué (AUTOMATISABLE)
inline constexpr const char* kSensitivity = "sensitivity";  // seuil voix
inline constexpr const char* kAttackMs    = "attackMs";
inline constexpr const char* kReleaseMs   = "releaseMs";
inline constexpr const char* kRangeMin    = "rangeMin";
inline constexpr const char* kRangeMax    = "rangeMax";
inline constexpr const char* kIdleDb      = "idleDb";
inline constexpr const char* kMusicSens   = "musicSens";  // 0..100 %

// ── IDs mode Automix ────────────────────────────────────────────────────────
inline constexpr const char* kGroupId     = "groupId";      // 1..8
inline constexpr const char* kWeightDb    = "weightDb";     // -15..+15 dB
inline constexpr const char* kNomLimit    = "nomLimit";     // 1..kMaxChannels
inline constexpr const char* kChannelMode = "channelMode";  // 0=Auto, 1=Man, 2=Mute (gain-sharing)
inline constexpr const char* kOverride    = "override";     // priorité présentateur (gain-sharing)

} // namespace mixme::params
