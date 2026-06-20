#pragma once

#include <vector>
#include <cmath>

// =============================================================================
// Fft — FFT radix-2 itérative (Cooley-Tukey DIT), headless (C++ pur, sans JUCE),
// pour le VoiceDenoiser (STFT). Coefficients (twiddles) et table de bit-reversal
// PRÉ-CALCULÉS dans prepare() -> transform() ne fait que des MAC + permutation,
// donc RT-safe (aucune allocation, aucun sin/cos par échantillon).
//
//   X[k] = Σ_n x[n] · e^(-j·2π·k·n/N)            (forward)
//   x[n] = (1/N) Σ_k X[k] · e^(+j·2π·k·n/N)      (inverse, scale 1/N)
//
// Travaille IN-PLACE sur deux tableaux re[]/im[] de taille N = 2^order. Pour un
// signal réel on met im[]=0 avant un forward ; le spectre est hermitien.
// =============================================================================

namespace mixme::dsp {

class Fft
{
public:
    Fft() = default;

    /// Prépare une FFT de taille N = 2^order (ALLOUE tables ; HORS audio thread).
    void prepare(int order)
    {
        m_order = (order < 1) ? 1 : order;
        m_n     = 1 << m_order;

        // Table de bit-reversal.
        m_rev.assign(static_cast<std::size_t>(m_n), 0);
        for (int i = 0; i < m_n; ++i)
        {
            int x = i, r = 0;
            for (int b = 0; b < m_order; ++b) { r = (r << 1) | (x & 1); x >>= 1; }
            m_rev[static_cast<std::size_t>(i)] = r;
        }

        // Twiddles : cos/sin(2π j / N) pour j ∈ [0, N/2).
        const int half = m_n / 2;
        m_cos.assign(static_cast<std::size_t>(half), 0.0f);
        m_sin.assign(static_cast<std::size_t>(half), 0.0f);
        const double twoPiOverN = 2.0 * 3.14159265358979323846 / static_cast<double>(m_n);
        for (int j = 0; j < half; ++j)
        {
            m_cos[static_cast<std::size_t>(j)] = static_cast<float>(std::cos(twoPiOverN * j));
            m_sin[static_cast<std::size_t>(j)] = static_cast<float>(std::sin(twoPiOverN * j));
        }
    }

    [[nodiscard]] int size() const noexcept { return m_n; }

    /// FFT in-place. inverse=false : forward (DFT). inverse=true : IDFT (scale 1/N).
    /// re/im doivent pointer sur des tableaux de taille N. RT-safe.
    void transform(float* re, float* im, bool inverse) const noexcept
    {
        // Permutation bit-reversal.
        for (int i = 0; i < m_n; ++i)
        {
            const int j = m_rev[static_cast<std::size_t>(i)];
            if (j > i)
            {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }

        // Étages radix-2.
        for (int len = 2; len <= m_n; len <<= 1)
        {
            const int half = len >> 1;
            const int step = m_n / len;   // pas d'indexation dans la table de twiddles
            for (int i = 0; i < m_n; i += len)
            {
                int tw = 0;
                for (int k = 0; k < half; ++k, tw += step)
                {
                    const float wr = m_cos[static_cast<std::size_t>(tw)];
                    // Forward : e^(-jθ) -> (cos, -sin) ; inverse : (cos, +sin).
                    const float wi = inverse ?  m_sin[static_cast<std::size_t>(tw)]
                                             : -m_sin[static_cast<std::size_t>(tw)];

                    const int a = i + k;
                    const int b = i + k + half;
                    const float br = re[b], bi = im[b];
                    const float tr = wr * br - wi * bi;
                    const float ti = wr * bi + wi * br;
                    re[b] = re[a] - tr;  im[b] = im[a] - ti;
                    re[a] = re[a] + tr;  im[a] = im[a] + ti;
                }
            }
        }

        if (inverse)
        {
            const float inv = 1.0f / static_cast<float>(m_n);
            for (int i = 0; i < m_n; ++i) { re[i] *= inv; im[i] *= inv; }
        }
    }

private:
    int m_order { 0 };
    int m_n     { 0 };
    std::vector<int>   m_rev;
    std::vector<float> m_cos;
    std::vector<float> m_sin;
};

} // namespace mixme::dsp
