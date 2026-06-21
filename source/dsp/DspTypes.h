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

// ── Constantes de conversion dB <-> base-2 (P2.2 : exp2/log2 plus rapides) ───
//
// Les conversions ci-dessous utilisent exp2/log2 au lieu de pow(10,·)/log10(·)
// pour la performance (exp2/log2 sont généralement plus rapides que les bases
// arbitraires dans la libm), tout en restant MATHÉMATIQUEMENT EXACTES (ce ne
// sont PAS des approximations) grâce aux identités de changement de base :
//
//   10^y      = 2^(y·log2(10))           ->   exp2(y·log2(10))
//   log10(x)  = log2(x) / log2(10)
//
// avec log2(10) = 3.321928094887362347870319429... (≈ ln10/ln2). On pré-calcule
// les facteurs composés pour éviter une multiplication superflue par échantillon.
//
//   dbToLin   : 10^(dB/20) = exp2(dB · log2(10)/20)   ; log2(10)/20 = 0.166096...
//   dbToPower : 10^(dB/10) = exp2(dB · log2(10)/10)   ; log2(10)/10 = 0.332192...
//   linToDb   : 20·log10(x) = (20/log2(10)) · log2(x) ; 20/log2(10) = 6.020599...
//   powerToDb : 10·log10(p) = (10/log2(10)) · log2(p) ; 10/log2(10) = 3.010299...
//
inline constexpr float kLog2_10_over20 = 0.16609640474436813f; ///< log2(10)/20
inline constexpr float kLog2_10_over10 = 0.33219280948873623f; ///< log2(10)/10
inline constexpr float k20_over_log2_10 = 6.020599913279624f;  ///< 20/log2(10)
inline constexpr float k10_over_log2_10 = 3.010299956639812f;  ///< 10/log2(10)

// ── Conversions dB : AMPLITUDE (/20) ─────────────────────────────────────────

/// dB d'amplitude -> facteur linéaire d'amplitude. dbToLin(db) = 10^(db/20).
/// À utiliser pour appliquer un gain (gainDb -> facteur multiplicatif).
/// Implémenté via exp2 (exact, voir constantes ci-dessus).
[[nodiscard]] inline float dbToLin(float dB) noexcept
{
    return std::exp2(dB * kLog2_10_over20);
}

/// Facteur linéaire d'amplitude -> dB. linToDb(x) = 20*log10(x).
/// kEpsilon ajouté pour rester fini sur x == 0. Implémenté via log2 (exact).
[[nodiscard]] inline float linToDb(float linear) noexcept
{
    return k20_over_log2_10 * std::log2(linear + kEpsilon);
}

// ── Conversions dB : PUISSANCE (/10) ─────────────────────────────────────────

/// dB de puissance -> puissance linéaire. dbToPower(db) = 10^(db/10).
/// À utiliser pour les calculs Automix (somme de puissances pondérées).
/// Implémenté via exp2 (exact, voir constantes ci-dessus).
[[nodiscard]] inline float dbToPower(float dB) noexcept
{
    return std::exp2(dB * kLog2_10_over10);
}

/// Puissance linéaire -> dB. powerToDb(p) = 10*log10(p).
/// C'est la conversion à utiliser en sortie d'un détecteur d'enveloppe de
/// puissance (mean(x^2)). kEpsilon ajouté pour rester fini sur p == 0.
/// Implémenté via log2 (exact).
[[nodiscard]] inline float powerToDb(float power) noexcept
{
    return k10_over_log2_10 * std::log2(power + kEpsilon);
}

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

} // namespace mixme::dsp
