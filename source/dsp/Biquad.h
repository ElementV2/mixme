#pragma once

#include "DspTypes.h"

#include <algorithm>
#include <cmath>

// =============================================================================
// Biquad.h — biquad du 2e ordre (RBJ Audio EQ Cookbook), headless, sans JUCE.
//
// Forme : Transposed Direct Form II (TDF-II) — bon compromis numérique en float
// et état minimal (2 floats z1, z2 par filtre). Coefficients normalisés (a0 = 1).
//
//   y[n] = b0*x[n] + z1
//   z1   = b1*x[n] - a1*y[n] + z2
//   z2   = b2*x[n] - a2*y[n]
//
// Les coefficients sont calculés UNIQUEMENT sur changement (setters), JAMAIS par
// échantillon : processSample() ne fait que des MAC (RT-safe). Le calcul des
// coeffs utilise sin/cos/sqrt (bornés, RT-acceptables) mais n'est invoqué que
// quand un paramètre change — voir ConsoleEngine (détection de changement +
// recalcul groupé en début de bloc si dirty).
//
// Stabilité : les fréquences sont clampées à ]0, Nyquist[ et Q > 0 par l'appelant
// (ConsoleEngine) avant chaque calcul de coeffs, ce qui évite NaN / instabilité.
//
// Formules RBJ (cookbook) implémentées : highpass, lowpass, lowShelf, peakingEQ,
// highShelf.
//   w0    = 2*pi*f0/fs ; cosw0 = cos(w0) ; sinw0 = sin(w0)
//   alpha = sinw0 / (2*Q)               (HPF / peaking)
//   A     = 10^(gainDb/40)              (shelves & peaking : amplitude « racine »)
//   pour les shelves : 2*sqrt(A)*alpha avec alpha = sinw0/2 * sqrt((A+1/A)*(1/S-1)+2)
//   (ici S=1 -> alpha = sinw0/2 * sqrt(2) pour les shelves Q≈0.707).
// =============================================================================

namespace mixme::dsp {

class Biquad
{
public:
    Biquad() = default;

    /// Remet l'état (z1, z2) à zéro. Ne touche pas aux coefficients. RT-safe.
    void reset() noexcept
    {
        m_z1 = 0.0f;
        m_z2 = 0.0f;
    }

    /// Coefficients neutres = bypass parfait (b0=1, le reste 0). RT-safe.
    /// Utilisé comme état initial : un Biquad fraîchement préparé est transparent.
    void setBypass() noexcept
    {
        m_b0 = 1.0f;
        m_b1 = 0.0f;
        m_b2 = 0.0f;
        m_a1 = 0.0f;
        m_a2 = 0.0f;
    }

    /// Filtre passe-haut 12 dB/oct (RBJ highpass). freq/Q déjà clampés par l'appelant.
    void setHighpass(float freqHz, float q, float sampleRate) noexcept
    {
        const double w0    = computeW0(freqHz, sampleRate);
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * static_cast<double>(q));

        const double b0 = (1.0 + cosw0) * 0.5;
        const double b1 = -(1.0 + cosw0);
        const double b2 = (1.0 + cosw0) * 0.5;
        const double a0 = 1.0 + alpha;
        const double a1 = -2.0 * cosw0;
        const double a2 = 1.0 - alpha;

        normalise(b0, b1, b2, a0, a1, a2);
    }

    /// Filtre passe-bas 12 dB/oct (RBJ lowpass). freq/Q déjà clampés par l'appelant.
    /// Symétrique du highpass : seul le numérateur change (b0=b2=(1-cosw0)/2).
    void setLowpass(float freqHz, float q, float sampleRate) noexcept
    {
        const double w0    = computeW0(freqHz, sampleRate);
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * static_cast<double>(q));

        const double b0 = (1.0 - cosw0) * 0.5;
        const double b1 =  1.0 - cosw0;
        const double b2 = (1.0 - cosw0) * 0.5;
        const double a0 = 1.0 + alpha;
        const double a1 = -2.0 * cosw0;
        const double a2 = 1.0 - alpha;

        normalise(b0, b1, b2, a0, a1, a2);
    }

    /// Low shelf (RBJ lowShelf). gainDb en dB d'amplitude. Q ~0.707 typique.
    void setLowShelf(float freqHz, float gainDb, float q, float sampleRate) noexcept
    {
        const double A     = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
        const double w0    = computeW0(freqHz, sampleRate);
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * static_cast<double>(q));
        const double twoSqrtAalpha = 2.0 * std::sqrt(A) * alpha;

        const double b0 =      A * ((A + 1.0) - (A - 1.0) * cosw0 + twoSqrtAalpha);
        const double b1 =  2.0 * A * ((A - 1.0) - (A + 1.0) * cosw0);
        const double b2 =      A * ((A + 1.0) - (A - 1.0) * cosw0 - twoSqrtAalpha);
        const double a0 =          (A + 1.0) + (A - 1.0) * cosw0 + twoSqrtAalpha;
        const double a1 = -2.0 *   ((A - 1.0) + (A + 1.0) * cosw0);
        const double a2 =          (A + 1.0) + (A - 1.0) * cosw0 - twoSqrtAalpha;

        normalise(b0, b1, b2, a0, a1, a2);
    }

    /// Peaking EQ / cloche (RBJ peakingEQ). gainDb en dB d'amplitude, Q libre.
    void setPeaking(float freqHz, float gainDb, float q, float sampleRate) noexcept
    {
        const double A     = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
        const double w0    = computeW0(freqHz, sampleRate);
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * static_cast<double>(q));

        const double b0 = 1.0 + alpha * A;
        const double b1 = -2.0 * cosw0;
        const double b2 = 1.0 - alpha * A;
        const double a0 = 1.0 + alpha / A;
        const double a1 = -2.0 * cosw0;
        const double a2 = 1.0 - alpha / A;

        normalise(b0, b1, b2, a0, a1, a2);
    }

    /// High shelf (RBJ highShelf). gainDb en dB d'amplitude. Q ~0.707 typique.
    void setHighShelf(float freqHz, float gainDb, float q, float sampleRate) noexcept
    {
        const double A     = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
        const double w0    = computeW0(freqHz, sampleRate);
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * static_cast<double>(q));
        const double twoSqrtAalpha = 2.0 * std::sqrt(A) * alpha;

        const double b0 =      A * ((A + 1.0) + (A - 1.0) * cosw0 + twoSqrtAalpha);
        const double b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0);
        const double b2 =      A * ((A + 1.0) + (A - 1.0) * cosw0 - twoSqrtAalpha);
        const double a0 =          (A + 1.0) - (A - 1.0) * cosw0 + twoSqrtAalpha;
        const double a1 =  2.0 *   ((A - 1.0) - (A + 1.0) * cosw0);
        const double a2 =          (A + 1.0) - (A - 1.0) * cosw0 - twoSqrtAalpha;

        normalise(b0, b1, b2, a0, a1, a2);
    }

    // ── Magnitude (usage UI uniquement — NON RT-safe, ne pas appeler dans processBlock) ──

    /// Calcule |H(e^jw)| en dB aux coefficients courants, à la fréquence freqHz
    /// pour un sampleRate donné. Évalue la fonction de transfert sur le cercle unité :
    ///   H(z) = (b0 + b1*z⁻¹ + b2*z⁻²) / (1 + a1*z⁻¹ + a2*z⁻²)
    ///   avec z = e^(j*w0), w0 = 2*pi*freqHz/sampleRate.
    /// Retourne 0.0 si les coefficients sont invalides (a0~0 → bypass déjà géré).
    /// Plage de retour : typiquement -60..+20 dB, non bornée.
    /// Utilise double pour la précision numérique sur les fréquences extrêmes.
    [[nodiscard]] double magnitudeDb(double freqHz, double sampleRate) const noexcept
    {
        const double fs = (sampleRate > 0.0) ? sampleRate : 48000.0;
        const double w  = 2.0 * kPi * freqHz / fs;

        // z = e^(jw) → z^-1 = cos(w) - j*sin(w)
        const double cosw = std::cos(w);
        const double sinw = std::sin(w);

        // Numérateur : b0 + b1*z^-1 + b2*z^-2
        //   = (b0 + b1*cosw + b2*cos2w) + j*(-b1*sinw - b2*sin2w)
        const double cos2w = std::cos(2.0 * w);
        const double sin2w = std::sin(2.0 * w);

        const double nr = static_cast<double>(m_b0) + static_cast<double>(m_b1) * cosw
                        + static_cast<double>(m_b2) * cos2w;
        const double ni = -static_cast<double>(m_b1) * sinw
                         - static_cast<double>(m_b2) * sin2w;

        // Dénominateur : 1 + a1*z^-1 + a2*z^-2
        const double dr = 1.0 + static_cast<double>(m_a1) * cosw
                        + static_cast<double>(m_a2) * cos2w;
        const double di = -static_cast<double>(m_a1) * sinw
                         - static_cast<double>(m_a2) * sin2w;

        // |H| = |N| / |D|
        const double numMag2 = nr * nr + ni * ni;
        const double denMag2 = dr * dr + di * di;

        if (denMag2 < 1e-30) return 0.0;

        const double mag = std::sqrt(numMag2 / denMag2);
        if (mag < 1e-10) return -200.0; // silencieux
        return 20.0 * std::log10(mag);
    }

    /// Filtre un échantillon (TDF-II). RT-safe : 3 mult + 4 mult-add, pas d'alloc.
    [[nodiscard]] float processSample(float x) noexcept
    {
        const float y = m_b0 * x + m_z1;
        m_z1 = m_b1 * x - m_a1 * y + m_z2;
        m_z2 = m_b2 * x - m_a2 * y;
        return y;
    }

private:
    static constexpr double kPi = 3.14159265358979323846;

    /// w0 = 2*pi*f0/fs. freqHz/sampleRate supposés déjà valides (clampés appelant).
    [[nodiscard]] static double computeW0(float freqHz, float sampleRate) noexcept
    {
        const double fs = (sampleRate > 0.0f) ? static_cast<double>(sampleRate) : 1.0;
        return 2.0 * kPi * static_cast<double>(freqHz) / fs;
    }

    /// Normalise par a0 et stocke en float. Garde-fou : a0 ~0 -> bypass (évite /0).
    void normalise(double b0, double b1, double b2,
                   double a0, double a1, double a2) noexcept
    {
        if (std::abs(a0) < 1e-20)
        {
            setBypass();
            return;
        }
        const double inv = 1.0 / a0;
        m_b0 = static_cast<float>(b0 * inv);
        m_b1 = static_cast<float>(b1 * inv);
        m_b2 = static_cast<float>(b2 * inv);
        m_a1 = static_cast<float>(a1 * inv);
        m_a2 = static_cast<float>(a2 * inv);
    }

    // Coefficients (a0 normalisé à 1, non stocké). Bypass par défaut.
    float m_b0 { 1.0f };
    float m_b1 { 0.0f };
    float m_b2 { 0.0f };
    float m_a1 { 0.0f };
    float m_a2 { 0.0f };

    // État (TDF-II). Pré-alloué (membres). reset() les remet à 0.
    float m_z1 { 0.0f };
    float m_z2 { 0.0f };
};

} // namespace mixme::dsp
