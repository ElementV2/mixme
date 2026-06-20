#include "GainSmoother.h"

namespace mixme::dsp {

void GainSmoother::prepare(const Params& params) noexcept
{
    m_sampleRate = params.sampleRate;
    m_attackMs   = params.attackMs;
    m_releaseMs  = params.releaseMs;
    setTimes(m_attackMs, m_releaseMs);
    reset();
}

void GainSmoother::prepare(double sampleRate) noexcept
{
    m_sampleRate = static_cast<float>(sampleRate);
    setTimes(m_attackMs, m_releaseMs);
    reset();
}

void GainSmoother::setTimes(float attackMs, float releaseMs) noexcept
{
    m_attackMs   = attackMs;
    m_releaseMs  = releaseMs;
    // Coefficients un-pôle distincts attack/release (DSP_SPEC.md §5).
    m_attackCoef  = onePoleCoef(m_attackMs,  m_sampleRate);
    m_releaseCoef = onePoleCoef(m_releaseMs, m_sampleRate);
}

void GainSmoother::reset(float initialDb) noexcept
{
    m_currentDb = initialDb;
}

float GainSmoother::processSample(float targetDb) noexcept
{
    // Filtre un-pôle, coefficient distinct montée/descente (DSP_SPEC.md §5).
    if (targetDb > m_currentDb)
        m_currentDb += m_attackCoef  * (targetDb - m_currentDb);
    else
        m_currentDb += m_releaseCoef * (targetDb - m_currentDb);

    return m_currentDb;
}

} // namespace mixme::dsp
