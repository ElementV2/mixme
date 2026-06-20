#include "LevelDetector.h"

#include <algorithm>
#include <cmath>

namespace mixme::dsp {

void LevelDetector::prepare(const Params& params)
{
    m_sampleRate = params.sampleRate;
    m_attackMs   = params.attackMs;
    m_releaseMs  = params.releaseMs;
    m_windowMs   = params.windowMs;

    setTimes(m_attackMs, m_releaseMs);
    allocateWindow(m_windowMs);   // (ré)allocation : prepare() uniquement
    reset();
}

void LevelDetector::prepare(double sampleRate)
{
    m_sampleRate = static_cast<float>(sampleRate);

    setTimes(m_attackMs, m_releaseMs);
    allocateWindow(m_windowMs);   // taille fenêtre dépend du sampleRate
    reset();
}

void LevelDetector::setTimes(float attackMs, float releaseMs) noexcept
{
    m_attackMs   = attackMs;
    m_releaseMs  = releaseMs;
    // Coefficients un-pôle distincts attack/release (DSP_SPEC.md §1).
    m_attackCoef  = onePoleCoef(m_attackMs,  m_sampleRate);
    m_releaseCoef = onePoleCoef(m_releaseMs, m_sampleRate);
}

void LevelDetector::setWindowMs(float windowMs) noexcept
{
    // Borne la fenêtre demandée à [≥1 échantillon, capacité allouée].
    m_windowMs = std::clamp(windowMs, 0.0f, kMaxWindowMs);

    const int capacity = static_cast<int>(m_window.size());
    int newSize = static_cast<int>(std::lround(m_windowMs * 0.001f * m_sampleRate));
    newSize = std::clamp(newSize, 1, std::max(1, capacity));

    m_windowSize = newSize;
    resetWindow();   // ne réalloue jamais (capacité fixée en prepare)
}

void LevelDetector::allocateWindow(float windowMs)
{
    // Capacité = fenêtre MAX bornée (kMaxWindowMs) -> setWindowMs() runtime ne
    // réallouera jamais. Allocation autorisée : appelé depuis prepare().
    int capacity = static_cast<int>(std::lround(kMaxWindowMs * 0.001f * m_sampleRate));
    capacity = std::max(capacity, 1);
    m_window.assign(static_cast<std::size_t>(capacity), 0.0f);

    // Fenêtre active demandée, bornée à la capacité.
    m_windowMs = std::clamp(windowMs, 0.0f, kMaxWindowMs);
    int size = static_cast<int>(std::lround(m_windowMs * 0.001f * m_sampleRate));
    m_windowSize = std::clamp(size, 1, capacity);
}

void LevelDetector::resetWindow() noexcept
{
    // Vide la fenêtre active sans réallouer. On efface toute la capacité pour
    // qu'aucune valeur résiduelle ne soit comptée si la fenêtre grandit ensuite.
    std::fill(m_window.begin(), m_window.end(), 0.0f);
    m_runningSum = 0.0;
    m_writeIndex = 0;
    m_filled     = 0;
}

void LevelDetector::reset() noexcept
{
    resetWindow();
    m_envelope = 0.0f;
    m_levelDb  = kSilenceDb;
}

float LevelDetector::processSample(float sample) noexcept
{
    const float power = sample * sample;

    // ── 1) Moyenne mobile de puissance (fenêtre glissante, running sum O(1)) ──
    // Retire le plus ancien (à l'emplacement qu'on va écraser) et ajoute le neuf.
    const float oldest = m_window[static_cast<std::size_t>(m_writeIndex)];
    m_window[static_cast<std::size_t>(m_writeIndex)] = power;
    m_runningSum += static_cast<double>(power) - static_cast<double>(oldest);

    if (++m_writeIndex >= m_windowSize)
        m_writeIndex = 0;

    // Pendant la montée en charge, on divise par le nombre d'échantillons déjà
    // vus (m_filled) pour une moyenne correcte même fenêtre non pleine.
    if (m_filled < m_windowSize)
        ++m_filled;

    const double meanPower = m_runningSum / static_cast<double>(m_filled);

    // ── 2) Lissage attack/release sur la puissance MOYENNÉE (déjà stable) ─────
    const float p = static_cast<float>(meanPower);
    if (p > m_envelope)
        m_envelope += m_attackCoef  * (p - m_envelope);
    else
        m_envelope += m_releaseCoef * (p - m_envelope);

    // ── 3) Puissance -> dB (/10), kEpsilon contre log(0). ────────────────────
    m_levelDb = powerToDb(m_envelope);
    return m_levelDb;
}

float LevelDetector::processBlock(const float* samples, int numSamples) noexcept
{
    // Garde RT-safe : évite tout déréférencement nul / lecture hors borne.
    if (samples == nullptr || numSamples <= 0)
        return m_levelDb;

    for (int i = 0; i < numSamples; ++i)
        (void) processSample(samples[i]);
    return m_levelDb;
}

} // namespace mixme::dsp
