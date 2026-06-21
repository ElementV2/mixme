#include "ChannelDynamics.h"

#include <algorithm>
#include <cmath>

namespace mixme::dsp {

// ── Préparation ──────────────────────────────────────────────────────────────

void ChannelDynamics::prepare(double sampleRate) noexcept
{
    m_sampleRate = (sampleRate > 0.0) ? static_cast<float>(sampleRate) : 44100.0f;

    // Forcer le recalcul des coefficients (les « last » sont neutralisés).
    m_gateLastAtkMs = m_gateLastRelMs = m_gateLastHoldMs = -1.0f;
    m_compLastAtkMs = m_compLastRelMs = -1.0f;
    recomputeGateCoeffs();
    recomputeCompCoeffs();

    reset();
}

void ChannelDynamics::reset() noexcept
{
    m_gateIsOpen    = false;
    m_gateHoldCount = 0;
    m_gateGainDb    = m_gateOn ? -m_gateRangeDb : 0.0f;  // démarre fermé si gate actif
    m_compGainDb    = 0.0f;
}

// ── Setters ──────────────────────────────────────────────────────────────────

void ChannelDynamics::setGate(float thresholdDb, float rangeDb, float ratio,
                              float attackMs, float holdMs, float releaseMs,
                              float hysteresisDb) noexcept
{
    m_gateThreshDb = thresholdDb;
    m_gateRangeDb  = std::clamp(rangeDb, 0.0f, kMaxRangeDb);
    m_gateRatio    = std::clamp(ratio, 1.0f, 100.0f);
    m_gateHystDb   = (hysteresisDb < 0.0f) ? 0.0f : hysteresisDb;

    // Temps : recalcul des coefficients seulement si l'un d'eux change.
    if (attackMs != m_gateLastAtkMs || releaseMs != m_gateLastRelMs
        || holdMs != m_gateLastHoldMs)
    {
        m_gateAttackMs  = attackMs;
        m_gateReleaseMs = releaseMs;
        m_gateHoldMs    = holdMs;
        recomputeGateCoeffs();
    }
}

void ChannelDynamics::setComp(float thresholdDb, float ratio, float attackMs,
                              float releaseMs, float kneeDb, float makeupDb) noexcept
{
    m_compThreshDb = thresholdDb;
    m_compRatio    = std::clamp(ratio, 1.0f, 100.0f);
    m_compKneeDb   = (kneeDb < 0.0f) ? 0.0f : kneeDb;
    m_compMakeupDb = makeupDb;

    if (attackMs != m_compLastAtkMs || releaseMs != m_compLastRelMs)
    {
        m_compAttackMs  = attackMs;
        m_compReleaseMs = releaseMs;
        recomputeCompCoeffs();
    }
}

void ChannelDynamics::recomputeGateCoeffs() noexcept
{
    m_gateAtkCoef = onePoleCoef(m_gateAttackMs,  m_sampleRate);
    m_gateRelCoef = onePoleCoef(m_gateReleaseMs, m_sampleRate);

    const float hold = (m_gateHoldMs < 0.0f) ? 0.0f : m_gateHoldMs;
    m_gateHoldSamp = static_cast<int>(hold * 0.001f * m_sampleRate + 0.5f);

    m_gateLastAtkMs  = m_gateAttackMs;
    m_gateLastRelMs  = m_gateReleaseMs;
    m_gateLastHoldMs = m_gateHoldMs;
}

void ChannelDynamics::recomputeCompCoeffs() noexcept
{
    m_compAtkCoef = onePoleCoef(m_compAttackMs,  m_sampleRate);
    m_compRelCoef = onePoleCoef(m_compReleaseMs, m_sampleRate);

    m_compLastAtkMs = m_compAttackMs;
    m_compLastRelMs = m_compReleaseMs;
}

// ── Traitement ───────────────────────────────────────────────────────────────

float ChannelDynamics::processSample(float x) noexcept
{
    // Bypass total exact si les deux étages sont éteints.
    if (!m_gateOn && !m_compOn)
        return x;

    // Niveau instantané du sidechain (= le signal lui-même) en dB d'AMPLITUDE.
    const float ax = std::abs(x);
    // 20·log10(ax) == (20/log2(10))·log2(ax) : équivalence exacte (P2.2),
    // log2 plus rapide que log10. Cas ax<=0 -> kSilenceDb inchangé.
    const float xDb = (ax > 0.0f) ? k20_over_log2_10 * std::log2(ax) : kSilenceDb;
    return x * dbToLin(computeTotalGainDb(xDb));
}

void ChannelDynamics::processStereoSample(float& l, float& r) noexcept
{
    // Détection STÉRÉO LIÉE : un seul gain (gate+comp) calculé sur le niveau
    // COMMUN max(|L|,|R|) et appliqué IDENTIQUEMENT à L et R -> pas de pompage
    // gauche/droite, image stéréo préservée.
    if (!m_gateOn && !m_compOn)
        return;

    const float m = std::max(std::abs(l), std::abs(r));
    // 20·log10(m) == (20/log2(10))·log2(m) : équivalence exacte (P2.2).
    const float xDb = (m > 0.0f) ? k20_over_log2_10 * std::log2(m) : kSilenceDb;
    const float g = dbToLin(computeTotalGainDb(xDb));
    l *= g;
    r *= g;
}

// Gain total (gate + comp + makeup) en dB pour un niveau de sidechain xDb (dB).
// Met à jour l'état lissé du gate et du comp. Partagé par processSample (mono)
// et processStereoSample (stéréo lié).
float ChannelDynamics::computeTotalGainDb(float xDb) noexcept
{
    // ── GATE (expandeur vers le bas, avec hold + hystérésis) ─────────────────
    if (m_gateOn)
    {
        // Seuils d'ouverture (haut) et de fermeture (bas) -> anti-chattering.
        const float openTh  = m_gateThreshDb;
        const float closeTh = m_gateThreshDb - m_gateHystDb;

        float gateTargetDb;
        if (xDb >= openTh)
        {
            // Au-dessus du seuil d'ouverture : grand ouvert + (re)arme le hold.
            m_gateIsOpen    = true;
            m_gateHoldCount = m_gateHoldSamp;
            gateTargetDb    = 0.0f;
        }
        else if (m_gateIsOpen && xDb >= closeTh)
        {
            // Dans la bande d'hystérésis et déjà ouvert : reste ouvert.
            gateTargetDb = 0.0f;
        }
        else if (m_gateHoldCount > 0)
        {
            // Sous le seuil mais hold encore actif : maintien ouvert.
            --m_gateHoldCount;
            gateTargetDb = 0.0f;
        }
        else
        {
            // Fermé : expansion vers le bas selon la pente, bornée à −range.
            m_gateIsOpen = false;
            const float belowDb = xDb - m_gateThreshDb;            // < 0
            const float expandDb = belowDb * (m_gateRatio - 1.0f); // < 0
            gateTargetDb = std::max(expandDb, -m_gateRangeDb);
        }

        // Lissage : ouverture (gain qui monte) = attack, fermeture = release.
        const float coef = (gateTargetDb > m_gateGainDb) ? m_gateAtkCoef
                                                         : m_gateRelCoef;
        m_gateGainDb += coef * (gateTargetDb - m_gateGainDb);
    }
    else
    {
        // Gate éteint : relâche doucement vers 0 dB (pas de saut).
        m_gateGainDb += m_gateRelCoef * (0.0f - m_gateGainDb);
    }

    // ── COMPRESSEUR (feed-forward, soft knee) ────────────────────────────────
    if (m_compOn)
    {
        const float over = xDb - m_compThreshDb;   // dépassement du seuil (dB)
        const float slope = (1.0f / m_compRatio) - 1.0f;  // ≤ 0

        float compTargetDb;  // réduction cible (≤ 0)
        if (m_compKneeDb > 0.0f)
        {
            const float halfKnee = 0.5f * m_compKneeDb;
            if (over <= -halfKnee)
                compTargetDb = 0.0f;
            else if (over >= halfKnee)
                compTargetDb = slope * over;
            else
            {
                // Genou doux quadratique (continuité C¹ aux bords du genou).
                const float t = over + halfKnee;            // [0, knee]
                compTargetDb = slope * (t * t) / (2.0f * m_compKneeDb);
            }
        }
        else
        {
            compTargetDb = (over > 0.0f) ? slope * over : 0.0f;
        }

        // Lissage decoupled : plus de réduction (gain plus négatif) = attack,
        // récupération (gain qui remonte) = release.
        const float coef = (compTargetDb < m_compGainDb) ? m_compAtkCoef
                                                        : m_compRelCoef;
        m_compGainDb += coef * (compTargetDb - m_compGainDb);
    }
    else
    {
        m_compGainDb += m_compRelCoef * (0.0f - m_compGainDb);
    }

    // ── gate + comp + makeup (makeup seulement si comp actif) ────────────────
    const float makeup = m_compOn ? m_compMakeupDb : 0.0f;
    return m_gateGainDb + m_compGainDb + makeup;
}

} // namespace mixme::dsp
