#pragma once

#include "DspTypes.h"

// =============================================================================
// GainSmoother — lissage de gain en dB par filtre un-pôle attack/release.
//
// Spécification : DSP_SPEC.md §5.
//   si targetDb > currentDb : currentDb += attackCoef *(targetDb-currentDb)
//   sinon                   : currentDb += releaseCoef*(targetDb-currentDb)
//
// Travaille EN dB (domaine perceptif), commun aux deux moteurs (Rider, Automix).
// La conversion dB -> facteur linéaire anti-zipper (juce::SmoothedValue) se fait
// PLUS TARD, au niveau moteur/plugin (DSP_SPEC.md §5) ; ici on reste C++ pur.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// hors prepare(). processSample()/reset() ne font que du calcul.
// =============================================================================

namespace mixme::dsp {

class GainSmoother
{
public:
    GainSmoother() = default;
    ~GainSmoother() = default;

    /// Time constants par défaut conformes à DSP_SPEC.md §5 / CLAUDE.md §5 :
    /// attack ~30 ms (montée du fader), release ~250 ms (descente).
    struct Params
    {
        float sampleRate { 44100.0f };
        float attackMs   { 30.0f  };
        float releaseMs  { 250.0f };
    };

    // ── Préparation (hors audio thread) ──────────────────────────────────────

    /// Prépare via une struct Params (calcule les coefficients et reset à 0 dB).
    void prepare(const Params& params) noexcept;

    /// Surcharge pratique (DSP_SPEC.md) : prépare avec un sampleRate ; conserve
    /// les time constants courantes. Reset à 0 dB.
    void prepare(double sampleRate) noexcept;

    /// (Re)calcule les coefficients attack/release. Appelable hors audio thread
    /// quand attack/release changent. Ne touche pas au gain courant.
    void setTimes(float attackMs, float releaseMs) noexcept;

    // ── Audio thread (RT-safe) ───────────────────────────────────────────────

    /// Reset du gain courant à `initialDb` (0 dB par défaut). RT-safe.
    void reset(float initialDb = 0.0f) noexcept;

    /// Reçoit un gain cible (dB), met à jour et retourne le gain lissé (dB).
    /// Appeler par échantillon (sample-accurate) ou une fois par bloc.
    [[nodiscard]] float processSample(float targetDb) noexcept;

    // ── Accès lecture ────────────────────────────────────────────────────────

    /// Gain courant lissé en dB. Nom canonique DSP_SPEC.
    [[nodiscard]] float getCurrentDb() const noexcept { return m_currentDb; }

    /// Alias historique de getCurrentDb() (utilisé par RiderEngine/AutomixEngine).
    [[nodiscard]] float getCurrentGainDb() const noexcept { return m_currentDb; }

    /// Gain courant en facteur linéaire d'AMPLITUDE (dB -> /20).
    [[nodiscard]] float getCurrentGainLinear() const noexcept
    {
        return dbToLin(m_currentDb);
    }

private:
    float m_sampleRate  { 44100.0f };
    float m_attackMs    { 30.0f  };
    float m_releaseMs   { 250.0f };

    float m_attackCoef  { 1.0f };
    float m_releaseCoef { 1.0f };
    float m_currentDb   { 0.0f };  ///< gain lissé courant (dB)
};

} // namespace mixme::dsp
