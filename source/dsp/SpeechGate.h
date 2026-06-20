#pragma once

#include "DspTypes.h"

// =============================================================================
// SpeechGate — détection « voix vs bruit / spill / respirations » (DSP_SPEC §2).
//
// But : ne laisser le RiderEngine RIDER que quand il y a réellement de la voix,
// et ignorer le noise floor, le spill et les respirations courtes (sinon le
// fader remonte le bruit de fond entre les phrases — DSP_SPEC §2, §3).
//
// Principe (v1, sans ML — DSP_SPEC §2) :
//   1. Estimation du NOISE FLOOR par suivi LENT du minimum du niveau (le bruit
//      de fond est le plancher quasi-stationnaire ; on le piste vite vers le bas
//      et très lentement vers le haut pour ne pas le « tirer » avec la voix).
//   2. Seuil ADAPTATIF relatif à ce plancher : threshold = noiseFloorDb + sensitivity.
//      sensitivity ∈ [-12..+12] dB (CLAUDE.md §5), défaut 0. Plus la sensibilité
//      est basse, plus la gate ouvre facilement (seuil proche du plancher).
//   3. HYSTÉRÉSIS : seuil d'OUVERTURE = threshold + kHysteresisDb ; seuil de
//      FERMETURE = threshold. Deux seuils distincts -> pas de chattering autour
//      d'un seuil unique (DSP_SPEC §2).
//   4. Anti-respiration : il faut rester au-dessus du seuil d'ouverture pendant
//      au moins `holdMs` (durée minimale d'activité) avant de déclarer « voix ».
//      Un burst court (< holdMs) — typiquement une respiration — reste Idle.
//
// Entrée : le niveau en dB déjà calculé par le LevelDetector du RiderEngine — la
// gate NE recalcule PAS de niveau (pas de buffer, pas d'allocation). Elle ne fait
// que de la logique d'état sur ce levelDb.
//
// Sortie : `isVoice` (bool) + `confidence` ∈ [0..1] pour permettre au RiderEngine
// d'adoucir les transitions (cross-fade entre gain riding et gain idle).
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// hors prepare(). process()/reset() ne font que du calcul scalaire.
// =============================================================================

namespace mixme::dsp {

class SpeechGate
{
public:
    SpeechGate() = default;
    ~SpeechGate() = default;

    struct Params
    {
        float sampleRate    { 44100.0f };
        float sensitivityDb { 0.0f     };  ///< -12..+12 dB (CLAUDE.md §5), défaut 0
        float holdMs        { 80.0f    };  ///< durée min d'activité continue (anti-respiration)
        float noiseTrackMs  { 2000.0f  };  ///< time constant du suivi du noise floor (très lent)
    };

    struct Result
    {
        bool  isVoice    { false };
        float confidence { 0.0f  };  ///< 0..1, pour adoucir les transitions
    };

    // ── Préparation (hors audio thread) ──────────────────────────────────────

    /// Prépare via une struct Params : calcule les coefficients/échantillons et
    /// reset l'état complet. Aucune allocation (état scalaire). À appeler avant
    /// tout process().
    void prepare(const Params& params) noexcept;

    /// Surcharge pratique (DSP_SPEC) : prépare avec un sampleRate ; conserve les
    /// réglages courants (sensitivity, holdMs, noiseTrackMs). Reset l'état.
    void prepare(double sampleRate) noexcept;

    // ── Setters (hors audio thread / début de bloc) ──────────────────────────

    /// Sensibilité de détection (-12..+12 dB). Plus bas = ouvre plus facilement.
    void setSensitivityDb(float sensitivityDb) noexcept { m_sensitivityDb = sensitivityDb; }

    /// Durée minimale d'activité avant de déclarer « voix » (anti-respiration).
    /// Recalcule le nombre d'échantillons à partir du sampleRate courant.
    void setHoldMs(float holdMs) noexcept;

    // ── Audio thread (RT-safe) ───────────────────────────────────────────────

    /// Reset complet de l'état (noise floor, état voix, compteur de hold).
    void reset() noexcept;

    /// Met à jour l'état de la gate à partir du niveau (dB) fourni par le
    /// LevelDetector et retourne { isVoice, confidence }.
    [[nodiscard]] Result process(float levelDb) noexcept;

    // ── Accès lecture ────────────────────────────────────────────────────────

    [[nodiscard]] bool  isVoice() const noexcept      { return m_isVoice; }
    [[nodiscard]] float confidence() const noexcept   { return m_confidence; }
    [[nodiscard]] float getNoiseFloorDb() const noexcept { return m_noiseFloorDb; }

private:
    // ── Constantes DSP ────────────────────────────────────────────────────────

    /// Largeur de l'hystérésis entre seuil d'ouverture et de fermeture. 3 dB est
    /// un compromis classique de gate vocale : assez large pour ne pas claquer
    /// sur les micro-variations de niveau d'une voix tenue, assez étroit pour ne
    /// pas « coller » la gate ouverte longtemps après la fin d'un mot (DSP_SPEC §2,
    /// « hystérésis pour éviter le chattering »).
    static constexpr float kHysteresisDb = 3.0f;

    /// Le suivi du noise floor vers le HAUT est volontairement beaucoup plus lent
    /// que vers le bas, pour que la voix (qui passe au-dessus du plancher) ne
    /// « tire » pas l'estimation du plancher avec elle. Facteur 1/100 -> remontée
    /// ~100x plus lente que la descente. C'est l'asymétrie « suivi lent du
    /// minimum » de DSP_SPEC §2.
    static constexpr float kNoiseRiseRatio = 0.01f;

    /// Valeur initiale du noise floor estimé (dB). -60 dBFS est un plancher
    /// plausible de bruit de salle/préampli ; il converge ensuite vers le vrai
    /// plancher du signal dès les premiers échantillons (descente rapide).
    static constexpr float kInitialNoiseFloorDb = -60.0f;

    /// Plage de niveau (dB) au-dessus du seuil de fermeture sur laquelle on mappe
    /// la confidence 0..1. 12 dB : un niveau 12 dB au-dessus du seuil est
    /// considéré comme « pleine confiance voix ». Évite une division par ~0.
    static constexpr float kConfidenceRangeDb = 12.0f;

    // ── État / réglages ───────────────────────────────────────────────────────
    float m_sensitivityDb  { 0.0f   };
    float m_sampleRate     { 44100.0f };
    float m_noiseTrackMs   { 2000.0f };
    float m_holdMs         { 80.0f   };

    float m_noiseTrackCoef { 0.0f    };  ///< coef de descente vers le minimum
    float m_noiseFloorDb   { kInitialNoiseFloorDb };

    bool  m_isVoice        { false   };
    float m_confidence     { 0.0f    };
    int   m_holdSamples    { 0       };  ///< échantillons requis au-dessus du seuil
    int   m_holdCounter    { 0       };  ///< compteur courant de franchissement
};

} // namespace mixme::dsp
