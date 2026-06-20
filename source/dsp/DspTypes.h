#pragma once

#include <cmath>
#include <algorithm>
#include <cstdint>

// =============================================================================
// DspTypes.h — alias, constantes et helpers dB <-> linéaire du DSP core MixMe.
//
// Seule référence pour les conversions dB de tout le DSP core. La distinction
// AMPLITUDE (/20) vs PUISSANCE (/10) est explicite dans les noms : c'est le
// piège n°1 listé dans DSP_SPEC.md §6. Ne JAMAIS deviner — choisir le helper
// dont le nom correspond à la grandeur manipulée.
//
//   amplitude :  linToDb(x)   = 20*log10(x)     dbToLin(db)   = 10^(db/20)
//   puissance :  powerToDb(p) = 10*log10(p)     dbToPower(db) = 10^(db/10)
//
// Ce header est du C++ pur (pas de JUCE), pour que la cible `dsp_tests` ne
// dépende pas de JUCE.
// =============================================================================

namespace mixme::dsp {

// ── Constantes ───────────────────────────────────────────────────────────────

/// Plancher numérique ajouté avant tout log10 pour éviter log(0) -> -inf/NaN
/// (DSP_SPEC.md §1 et §6 : « epsilon partout où on prend un log »).
/// 1e-30 en PUISSANCE linéaire correspond à 10*log10(1e-30) = -300 dB, et en
/// AMPLITUDE à 20*log10(1e-30) = -600 dB : largement sous tout signal utile,
/// donc le biais introduit sur des niveaux réels est négligeable, tout en
/// garantissant un résultat fini et déterministe sur du silence absolu.
inline constexpr float kEpsilon = 1e-30f;

/// Nombre max de groupes Automix (groupId 1..8) — utilisé plus tard par
/// AutomixBus (DSP_SPEC.md §4). Fixé à la compilation : zéro allocation runtime.
inline constexpr int kMaxGroups = 8;

/// Nombre max de canaux (instances) par groupe Automix. 64 couvre largement un
/// plateau de broadcast. Fixé à la compilation (DSP_SPEC.md §4).
inline constexpr int kMaxChannels = 64;

// ── Conversions dB : AMPLITUDE (/20) ─────────────────────────────────────────

/// dB d'amplitude -> facteur linéaire d'amplitude. dbToLin(db) = 10^(db/20).
/// À utiliser pour appliquer un gain (gainDb -> facteur multiplicatif).
[[nodiscard]] inline float dbToLin(float dB) noexcept
{
    return std::pow(10.0f, dB * (1.0f / 20.0f));
}

/// Facteur linéaire d'amplitude -> dB. linToDb(x) = 20*log10(x).
/// kEpsilon ajouté pour rester fini sur x == 0.
[[nodiscard]] inline float linToDb(float linear) noexcept
{
    return 20.0f * std::log10(linear + kEpsilon);
}

// ── Conversions dB : PUISSANCE (/10) ─────────────────────────────────────────

/// dB de puissance -> puissance linéaire. dbToPower(db) = 10^(db/10).
/// À utiliser pour les calculs Automix (somme de puissances pondérées).
[[nodiscard]] inline float dbToPower(float dB) noexcept
{
    return std::pow(10.0f, dB * (1.0f / 10.0f));
}

/// Puissance linéaire -> dB. powerToDb(p) = 10*log10(p).
/// C'est la conversion à utiliser en sortie d'un détecteur d'enveloppe de
/// puissance (mean(x^2)). kEpsilon ajouté pour rester fini sur p == 0.
[[nodiscard]] inline float powerToDb(float power) noexcept
{
    return 10.0f * std::log10(power + kEpsilon);
}

// ── Alias rétro-compatibles ──────────────────────────────────────────────────
// Noms historiques utilisés par les autres unités du DSP core (RiderEngine,
// AutomixEngine, SpeechGate). Conservés pour ne pas casser ces modules ; les
// nouveaux noms ci-dessus (DSP_SPEC.md) sont à préférer dans le code neuf.

[[nodiscard]] inline float dbToLinAmplitude(float dB) noexcept   { return dbToLin(dB); }
[[nodiscard]] inline float linAmplitudeToDb(float linear) noexcept { return linToDb(linear); }
[[nodiscard]] inline float dbToLinPower(float dB) noexcept       { return dbToPower(dB); }
[[nodiscard]] inline float linPowerToDb(float power) noexcept    { return powerToDb(power); }

// ── Coefficient un-pôle ──────────────────────────────────────────────────────

/// Coefficient d'un filtre exponentiel à un pôle pour une time constant en ms :
///   onePoleCoef(timeMs, sr) = 1 - exp(-1 / (timeMs * 0.001 * sr))
/// (DSP_SPEC.md §1 et §5). Le coefficient est tel que l'état atteint ~63 % d'un
/// step après `timeMs` (définition de la constante de temps).
///
/// Cas limites gérés : timeMs <= 0 (réponse instantanée souhaitée) ou
/// sampleRate <= 0 (non préparé) -> coef = 1.0 (suit immédiatement la cible),
/// ce qui évite une division par ~0 et un comportement indéfini.
[[nodiscard]] inline float onePoleCoef(float timeMs, float sampleRate) noexcept
{
    if (timeMs <= 0.0f || sampleRate <= 0.0f)
        return 1.0f;
    return 1.0f - std::exp(-1.0f / (timeMs * 0.001f * sampleRate));
}

/// Alias historique de onePoleCoef (utilisé par SpeechGate). Préférer onePoleCoef.
[[nodiscard]] inline float smoothingCoeff(float timeMs, float sampleRate) noexcept
{
    return onePoleCoef(timeMs, sampleRate);
}

} // namespace mixme::dsp
