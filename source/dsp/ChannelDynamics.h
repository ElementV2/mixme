#pragma once

#include "DspTypes.h"

// =============================================================================
// ChannelDynamics — processeur de dynamique par voie : GATE (expandeur vers le
// bas) en SÉRIE avec un COMPRESSEUR feed-forward. Headless (C++ pur, sans JUCE),
// RT-safe, conçu pour être embarqué dans chaque Channel de ConsoleEngine.
//
// ── Références « vrai DSP » ───────────────────────────────────────────────────
// Architecture feed-forward en DOMAINE LOG (dB), d'après la conception de
// référence de Giannoulis, Massberg & Reiss, « Digital Dynamic Range Compressor
// Design — A Tutorial and Analysis » (JAES 2012) :
//   1. niveau instantané du sidechain en dB : xDb = 20·log10(|x|)
//   2. GAIN COMPUTER statique (courbe entrée→sortie) -> gain cible en dB (≤ 0)
//   3. lissage attack/release du GAIN (détecteur « decoupled », branche atk/rel)
//   4. application : y = x · 10^(gainDb/20)   (+ makeup pour le compresseur)
//
//   GATE = expandeur vers le bas (downward expander) : sous le seuil, le gain
//   descend selon la pente (ratio) jusqu'à une atténuation max (range). HOLD +
//   HYSTÉRÉSIS pour éviter le chattering (classique des gates broadcast).
//   COMPRESSEUR = soft-knee, ratio, attack/release, makeup gain.
//
// ── Chaîne ────────────────────────────────────────────────────────────────────
//   x → GATE → COMP → y.  Chaque étage se BYPASSE proprement quand il est OFF
//   (gain unité, sortie bit-identique) : un ChannelDynamics tout éteint est
//   transparent (non-régression garantie).
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// hors prepare(). processSample()/reset() ne font que du calcul scalaire. Les
// coefficients (exp) ne sont recalculés que sur CHANGEMENT d'un paramètre de
// temps (détection interne), jamais par échantillon.
// =============================================================================

namespace mixme::dsp {

class ChannelDynamics
{
public:
    ChannelDynamics() = default;
    ~ChannelDynamics() = default;

    ChannelDynamics(const ChannelDynamics&)            = delete;
    ChannelDynamics& operator=(const ChannelDynamics&) = delete;

    // ── Bornes / défauts documentés ──────────────────────────────────────────

    /// Atténuation maximale d'un gate (range/depth), en dB. Au-delà l'effet de
    /// « porte ouverte/fermée » est indiscernable d'une coupure totale.
    static constexpr float kMaxRangeDb = 80.0f;

    // ── Préparation / cycle de vie (HORS audio thread) ───────────────────────

    /// Fixe le sampleRate, (re)calcule tous les coefficients de temps à partir
    /// des réglages courants et reset l'état. Aucune allocation. À appeler avant
    /// tout processSample().
    void prepare(double sampleRate) noexcept;

    /// Reset complet de l'état (enveloppes de gain, compteur de hold). RT-safe.
    void reset() noexcept;

    // ── Setters GATE (RT-safe : stores scalaires + recalcul de coef si change) ─
    // Un setter qui ne change rien est un no-op (pas de recalcul exp).

    /// Active/désactive le gate. off -> étage bypassé (gain unité).
    void setGateOn(bool on) noexcept { m_gateOn = on; }

    /// Règle le gate.
    /// @param thresholdDb seuil d'ouverture (dBFS, amplitude). Sous le seuil →
    ///        atténuation. Hystérésis : fermeture à thresholdDb − hysteresisDb.
    /// @param rangeDb     atténuation max sous le seuil (≥ 0), bornée kMaxRangeDb.
    /// @param ratio       pente d'expansion (> 1). Plus grand = plus « gate »,
    ///        proche de 1 = expansion douce. Borné [1, 100].
    /// @param attackMs    temps d'OUVERTURE (montée du gain vers 0 dB).
    /// @param holdMs      maintien ouvert après passage sous le seuil (anti-coupe).
    /// @param releaseMs   temps de FERMETURE (descente vers −range).
    /// @param hysteresisDb largeur d'hystérésis (≥ 0) entre seuils ouv./ferm.
    void setGate(float thresholdDb, float rangeDb, float ratio,
                 float attackMs, float holdMs, float releaseMs,
                 float hysteresisDb) noexcept;

    // ── Setters COMPRESSEUR ───────────────────────────────────────────────────

    /// Active/désactive le compresseur. off -> étage bypassé (gain unité).
    void setCompOn(bool on) noexcept { m_compOn = on; }

    /// Règle le compresseur (feed-forward, soft knee).
    /// @param thresholdDb seuil (dBFS, amplitude). Au-dessus → compression.
    /// @param ratio       taux de compression (≥ 1). ∞ ≈ limiteur (borné 100).
    /// @param attackMs    temps d'attaque du lissage de gain.
    /// @param releaseMs   temps de release du lissage de gain.
    /// @param kneeDb      largeur du genou doux (≥ 0). 0 = genou dur.
    /// @param makeupDb    gain de compensation appliqué en sortie (dB).
    void setComp(float thresholdDb, float ratio, float attackMs, float releaseMs,
                 float kneeDb, float makeupDb) noexcept;

    // ── Audio thread (RT-safe) ────────────────────────────────────────────────

    /// Traite un échantillon MONO (gate puis comp). Retourne l'échantillon traité.
    /// Bypass interne exact si gate ET comp éteints.
    [[nodiscard]] float processSample(float x) noexcept;

    /// Traite une paire STÉRÉO (in/out par référence) avec détection LIÉE : un seul
    /// gain calculé sur max(|L|,|R|) appliqué aux deux -> pas de pompage L/R.
    void processStereoSample(float& l, float& r) noexcept;

    // ── Lecture (mètres UI) ───────────────────────────────────────────────────

    /// Réduction de gain courante du GATE, en dB POSITIF (0 = ouvert, +N = fermé
    /// de N dB). Pour un vu-mètre de gate.
    [[nodiscard]] float getGateReductionDb() const noexcept { return -m_gateGainDb; }

    /// Réduction de gain courante du COMPRESSEUR, en dB POSITIF (0 = pas de
    /// compression, +N = N dB de réduction). Pour un vu-mètre de gain reduction.
    [[nodiscard]] float getCompReductionDb() const noexcept { return -m_compGainDb; }

private:
    // Recalcule les coefficients un-pôle de temps (gate atk/rel, comp atk/rel) et
    // le nombre d'échantillons de hold. Appelé sur changement réel ou en prepare.
    void recomputeGateCoeffs() noexcept;
    void recomputeCompCoeffs() noexcept;

    // Gain total (gate+comp+makeup, dB) pour un niveau sidechain xDb. Met à jour
    // l'état lissé. Partagé par processSample (mono) et processStereoSample.
    [[nodiscard]] float computeTotalGainDb(float xDb) noexcept;

    // ── Constantes ────────────────────────────────────────────────────────────

    /// Niveau (dB) renvoyé pour un échantillon nul : 20·log10(eps amplitude).
    /// kEpsilon (1e-30) -> ~−600 dB : très en dessous de tout signal utile.
    static constexpr float kSilenceDb = -600.0f;

    float m_sampleRate { 44100.0f };

    // ── GATE ──────────────────────────────────────────────────────────────────
    bool  m_gateOn        { false };
    float m_gateThreshDb  { -45.0f };
    float m_gateRangeDb   {  60.0f };
    float m_gateRatio     {   3.0f };
    float m_gateAttackMs  {   1.0f };
    float m_gateHoldMs    {  50.0f };
    float m_gateReleaseMs { 100.0f };
    float m_gateHystDb    {   3.0f };

    float m_gateAtkCoef { 1.0f };   ///< coef un-pôle d'ouverture
    float m_gateRelCoef { 1.0f };   ///< coef un-pôle de fermeture
    int   m_gateHoldSamp { 0 };     ///< échantillons de hold

    bool  m_gateIsOpen     { false };   ///< état d'hystérésis (ouvert/fermé)
    int   m_gateHoldCount  { 0 };       ///< compteur de hold courant
    float m_gateGainDb     { 0.0f };    ///< gain gate lissé courant (dB, ≤ 0)

    // Détection de changement des temps (évite recalcul exp inutile).
    float m_gateLastAtkMs { -1.0f };
    float m_gateLastRelMs { -1.0f };
    float m_gateLastHoldMs { -1.0f };

    // ── COMPRESSEUR ───────────────────────────────────────────────────────────
    bool  m_compOn        { false };
    float m_compThreshDb  { -18.0f };
    float m_compRatio     {   3.0f };
    float m_compAttackMs  {  10.0f };
    float m_compReleaseMs { 120.0f };
    float m_compKneeDb    {   6.0f };
    float m_compMakeupDb  {   0.0f };

    float m_compAtkCoef { 1.0f };
    float m_compRelCoef { 1.0f };

    float m_compGainDb  { 0.0f };   ///< réduction comp lissée courante (dB, ≤ 0)

    float m_compLastAtkMs { -1.0f };
    float m_compLastRelMs { -1.0f };
};

} // namespace mixme::dsp
