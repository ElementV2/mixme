#include "SpeechGate.h"

#include <algorithm>

namespace mixme::dsp {

void SpeechGate::prepare(const Params& params) noexcept
{
    m_sampleRate    = params.sampleRate;
    m_sensitivityDb = params.sensitivityDb;
    m_noiseTrackMs  = params.noiseTrackMs;
    m_holdMs        = params.holdMs;

    // Coefficient un-pôle (DspTypes) pour la descente du noise floor vers le
    // minimum courant. La remontée utilise ce coef * kNoiseRiseRatio.
    m_noiseTrackCoef = onePoleCoef(m_noiseTrackMs, m_sampleRate);

    // Nb d'échantillons d'activité continue requis (anti-respiration).
    m_holdSamples = static_cast<int>(m_holdMs * 0.001f * m_sampleRate);
    if (m_holdSamples < 0)
        m_holdSamples = 0;

    reset();
}

void SpeechGate::prepare(double sampleRate) noexcept
{
    Params p;
    p.sampleRate    = static_cast<float>(sampleRate);
    p.sensitivityDb = m_sensitivityDb;
    p.holdMs        = m_holdMs;
    p.noiseTrackMs  = m_noiseTrackMs;
    prepare(p);
}

void SpeechGate::setHoldMs(float holdMs) noexcept
{
    m_holdMs = holdMs;
    m_holdSamples = static_cast<int>(m_holdMs * 0.001f * m_sampleRate);
    if (m_holdSamples < 0)
        m_holdSamples = 0;
}

void SpeechGate::reset() noexcept
{
    m_noiseFloorDb = kInitialNoiseFloorDb;
    m_isVoice      = false;
    m_confidence   = 0.0f;
    m_holdCounter  = 0;
}

SpeechGate::Result SpeechGate::process(float levelDb) noexcept
{
    // ── 1. Suivi LENT du minimum -> estimation du noise floor (DSP_SPEC §2) ──
    // Descente rapide vers le niveau courant quand il est sous le plancher
    // estimé ; remontée très lente sinon (la voix ne « tire » pas le plancher).
    if (levelDb < m_noiseFloorDb)
        m_noiseFloorDb += m_noiseTrackCoef * (levelDb - m_noiseFloorDb);
    else
        m_noiseFloorDb += (m_noiseTrackCoef * kNoiseRiseRatio) * (levelDb - m_noiseFloorDb);

    // ── 2. Seuils adaptatifs avec hystérésis ─────────────────────────────────
    const float closeThreshold = m_noiseFloorDb + m_sensitivityDb;
    const float openThreshold  = closeThreshold + kHysteresisDb;

    // ── 3. Machine d'état avec durée minimale d'activité (anti-respiration) ──
    if (!m_isVoice)
    {
        // Porte fermée : ouvre seulement si on dépasse le seuil d'OUVERTURE de
        // façon CONTINUE pendant holdMs (un burst plus court reste Idle).
        if (levelDb > openThreshold)
        {
            if (m_holdCounter < m_holdSamples)
                ++m_holdCounter;

            if (m_holdCounter >= m_holdSamples)
                m_isVoice = true;
        }
        else
        {
            m_holdCounter = 0;
        }
    }
    else
    {
        // Porte ouverte : ferme dès qu'on repasse sous le seuil de FERMETURE.
        // (Fermeture immédiate : c'est la fin du mot ; le release du gain est
        // géré en aval par le GainSmoother du RiderEngine.)
        if (levelDb <= closeThreshold)
        {
            m_isVoice     = false;
            m_holdCounter = 0;
        }
    }

    // ── 4. Confidence : mappe (level - closeThreshold) sur [0..1] ─────────────
    // Sert au RiderEngine à cross-fader doucement entre gain idle et gain riding.
    const float over = levelDb - closeThreshold;
    m_confidence = std::clamp(over / kConfidenceRangeDb, 0.0f, 1.0f);
    if (!m_isVoice)
        m_confidence = 0.0f;

    return { m_isVoice, m_confidence };
}

} // namespace mixme::dsp
