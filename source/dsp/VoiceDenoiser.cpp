#include "VoiceDenoiser.h"

#include <algorithm>
#include <cmath>

namespace mixme::dsp {

namespace { constexpr float kPi = 3.14159265358979323846f; }

// ── Préparation ──────────────────────────────────────────────────────────────

void VoiceDenoiser::prepare(double sampleRate) noexcept
{
    m_sampleRate = (sampleRate > 0.0) ? static_cast<float>(sampleRate) : 44100.0f;

    m_fft.prepare(kOrder);

    // (Ré)alloue les buffers sur le tas (HORS audio thread). Idempotent.
    m_win.assign     (static_cast<size_t>(kN),    0.0f);
    m_inFifo.assign  (static_cast<size_t>(kN),    0.0f);
    m_outFifo.assign (static_cast<size_t>(kN),    0.0f);
    m_re.assign      (static_cast<size_t>(kN),    0.0f);
    m_im.assign      (static_cast<size_t>(kN),    0.0f);
    m_gain.assign    (static_cast<size_t>(kN),    1.0f);
    m_inFifoR.assign (static_cast<size_t>(kN),    0.0f);
    m_outFifoR.assign(static_cast<size_t>(kN),    0.0f);
    m_reR.assign     (static_cast<size_t>(kN),    0.0f);
    m_imR.assign     (static_cast<size_t>(kN),    0.0f);
    m_noisePow.assign(static_cast<size_t>(kBins), 0.0f);
    m_psmooth.assign (static_cast<size_t>(kBins), 0.0f);
    m_minCur.assign  (static_cast<size_t>(kBins), 0.0f);
    m_minStore.assign(static_cast<size_t>(kBins), 0.0f);
    m_gPrev.assign   (static_cast<size_t>(kBins), 1.0f);
    m_postPrev.assign(static_cast<size_t>(kBins), 1.0f);
    m_gApplied.assign(static_cast<size_t>(kBins), 1.0f);

    // Fenêtre SINUS (sqrt-Hann) : analyse ET synthèse -> Σ w² = 1 au recouvrement 50 %.
    for (int n = 0; n < kN; ++n)
        m_win[static_cast<size_t>(n)] =
            std::sin(kPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(kN));

    recomputeDerived();
    reset();
}

void VoiceDenoiser::reset() noexcept
{
    std::fill(m_inFifo.begin(),  m_inFifo.end(),  0.0f);
    std::fill(m_outFifo.begin(), m_outFifo.end(), 0.0f);
    std::fill(m_re.begin(),      m_re.end(),      0.0f);
    std::fill(m_im.begin(),      m_im.end(),      0.0f);
    std::fill(m_gain.begin(),    m_gain.end(),    1.0f);
    std::fill(m_inFifoR.begin(),  m_inFifoR.end(),  0.0f);
    std::fill(m_outFifoR.begin(), m_outFifoR.end(), 0.0f);
    std::fill(m_reR.begin(),      m_reR.end(),      0.0f);
    std::fill(m_imR.begin(),      m_imR.end(),      0.0f);
    m_pos = 0;
    m_hopCount = 0;

    std::fill(m_gPrev.begin(),    m_gPrev.end(),    1.0f);
    std::fill(m_postPrev.begin(), m_postPrev.end(), 1.0f);
    std::fill(m_gApplied.begin(), m_gApplied.end(), 1.0f);

    // Estimateur de bruit : repart « non chauffé » (les premières trames le seedent).
    std::fill(m_noisePow.begin(), m_noisePow.end(), 0.0f);
    std::fill(m_psmooth.begin(),  m_psmooth.end(),  0.0f);
    std::fill(m_minCur.begin(),   m_minCur.end(),   1.0e30f);
    std::fill(m_minStore.begin(), m_minStore.end(), 1.0e30f);
    m_subCount   = 0;
    m_framesSeen = 0;

    m_avgReductionDb = 0.0f;

    // Crossfade on/off snappé à l'état courant (pas de rampe au démarrage).
    m_wetMix = m_on ? 1.0f : 0.0f;
}

void VoiceDenoiser::recomputeDerived() noexcept
{
    m_overScale = std::pow(10.0f, m_thresholdDb * 0.1f);
    m_gainFloor = std::pow(10.0f, -m_reductionDb * (1.0f / 20.0f));
    const float s = std::clamp(m_smoothing, 0.0f, 1.0f);
    m_alpha = 0.90f + 0.095f * s;
    m_freqSmooth = (s > 0.25f);
    // Lissage TEMPOREL du gain APPLIQUÉ par bin (P1.4) : g = β·gApplied_prev +
    // (1−β)·g. β croît avec `smoothing`. À smoothing bas (β petit) l'attaque
    // reste vive ; à smoothing haut (β→0.6) le gain par bin varie lentement d'une
    // trame à l'autre -> moins de scintillement/musical noise. Borné < 1 pour
    // garantir la convergence (jamais figé) ; n'altère PAS la reconstruction WOLA
    // (le gain reste dans [gainFloor, 1], la fenêtre de synthèse est inchangée).
    m_gainBeta = 0.6f * s;
}

void VoiceDenoiser::setParams(float thresholdDb, float reductionDb,
                                 float smoothing) noexcept
{
    if (thresholdDb != m_thresholdDb || reductionDb != m_reductionDb
        || smoothing != m_smoothing)
    {
        m_thresholdDb = thresholdDb;
        m_reductionDb = std::clamp(reductionDb, 0.0f, kMaxReductionDb);
        m_smoothing   = smoothing;
        recomputeDerived();
    }
}

// ── Traitement par échantillon (ring + trame tous les kHop) ──────────────────

float VoiceDenoiser::processSample(float x) noexcept
{
    const float y = m_outFifo[static_cast<size_t>(m_pos)];
    m_outFifo[static_cast<size_t>(m_pos)] = 0.0f;
    m_inFifo[static_cast<size_t>(m_pos)] = x;

    m_pos = (m_pos + 1) & (kN - 1);

    if (++m_hopCount >= kHop)
    {
        m_hopCount = 0;
        processFrame();
    }
    return y;
}

void VoiceDenoiser::processSampleStereo(float& l, float& r) noexcept
{
    const size_t p = static_cast<size_t>(m_pos);
    const float yl = m_outFifo[p];
    const float yr = m_outFifoR[p];
    m_outFifo[p]  = 0.0f;
    m_outFifoR[p] = 0.0f;
    m_inFifo[p]  = l;
    m_inFifoR[p] = r;

    m_pos = (m_pos + 1) & (kN - 1);

    if (++m_hopCount >= kHop)
    {
        m_hopCount = 0;
        processFrame();
    }
    l = yl;
    r = yr;
}

void VoiceDenoiser::processFrame() noexcept
{
    const int mask = kN - 1;
    const bool stereo = m_linked;

    for (int i = 0; i < kN; ++i)
    {
        const size_t idx = static_cast<size_t>((m_pos + i) & mask);
        const float w = m_win[static_cast<size_t>(i)];
        m_re[static_cast<size_t>(i)] = w * m_inFifo[idx];
        m_im[static_cast<size_t>(i)] = 0.0f;
        if (stereo)
        {
            m_reR[static_cast<size_t>(i)] = w * m_inFifoR[idx];
            m_imR[static_cast<size_t>(i)] = 0.0f;
        }
    }

    // Crossfade on/off (P1.3) : cible 1 (on) / 0 (off), rampé par trame. On
    // continue de traiter tant que wetMix n'est pas retombé à 0 -> extinction
    // PROGRESSIVE du masque (pas de saut d'enveloppe). Une fois à 0 et off, on
    // saute le chemin FFT (identité exacte = entrée retardée).
    const float wetTarget = m_on ? 1.0f : 0.0f;
    m_wetMix += kEngageStep * (wetTarget - m_wetMix);
    if (m_wetMix < 1.0e-4f && !m_on) m_wetMix = 0.0f;     // settle exact -> bypass
    const bool processSpectral = (m_on || m_wetMix > 0.0f);

    if (processSpectral)
    {
        const float wet = m_wetMix;
        m_fft.transform(m_re.data(), m_im.data(), false);
        if (stereo)
            m_fft.transform(m_reR.data(), m_imR.data(), false);

        ++m_framesSeen;
        const bool advanceSub = (++m_subCount >= m_subLen);

        // Mètre de réduction (AFFICHAGE UI à ~30 Hz uniquement) : on accumule le
        // GAIN LINÉAIRE par bin et on prend UN SEUL log en fin de trame (P2.3),
        // au lieu d'un std::log10 par bin (513×/trame). La différence (log de la
        // moyenne vs moyenne des log) est sans incidence sur une valeur d'affichage
        // et n'altère NI le gain appliqué au signal NI la WOLA.
        double gainAccum = 0.0;
        int    redCount  = 0;

        for (int k = 0; k < kBins; ++k)
        {
            const size_t ki = static_cast<size_t>(k);
            const float pr = m_re[ki], pi = m_im[ki];
            // Énergie COMBINÉE L (+R en stéréo lié) -> UN seul masque de gain
            // partagé par les deux canaux (image stéréo préservée).
            float powX = pr * pr + pi * pi;
            if (stereo)
            {
                const float prR = m_reR[ki], piR = m_imR[ki];
                powX += prR * prR + piR * piR;
            }

            // ── Estimation du bruit MCRA-lite (présence-aware) ───────────────
            // Périodogramme lissé + minimum suivi (plancher de référence). Si la
            // puissance courante est BIEN au-dessus du plancher -> signal PRÉSENT
            // -> on GÈLE l'estimation (on ne mange pas le contenu soutenu). Sinon
            // l'estimation adapte (montée lente, descente rapide). Seed = 0 -> un
            // contenu présent dès le départ N'EST PAS instantanément tué.
            float& ps = m_psmooth[ki];
            ps = (m_framesSeen == 1) ? powX : (kPsmoothEta * ps + (1.0f - kPsmoothEta) * powX);

            float& mc = m_minCur[ki];
            mc = std::min(mc, ps);
            if (advanceSub)
            {
                m_minStore[ki] = mc;
                mc = ps;   // redémarre le sous-fenêtre courant
            }
            const float sMin = std::max(std::min(mc, m_minStore[ki]), kEpsilon);
            const bool present = (ps > kPresenceRatio * sMin);

            float& np = m_noisePow[ki];
            if (!present)
            {
                const float coef = (ps < np) ? kNoiseDown : kNoiseUp;
                np += coef * (ps - np);
            }
            // else : signal présent -> estimation de bruit gelée.

            const float noiseEff = std::max(np * m_overScale, kEpsilon);
            const float gammaPost = powX / noiseEff;                 // a posteriori SNR

            // a priori SNR (decision-directed Ephraim-Malah).
            const float ddPrev = m_gPrev[ki] * m_gPrev[ki] * m_postPrev[ki];
            float xi = m_alpha * ddPrev + (1.0f - m_alpha) * std::max(gammaPost - 1.0f, 0.0f);
            xi = std::max(xi, 1.0e-4f);

            float g = xi / (1.0f + xi);            // gain de Wiener
            g = std::max(g, m_gainFloor);          // plancher spectral (Berouti)

            m_gPrev[ki]    = g;
            m_postPrev[ki] = gammaPost;
            m_gain[ki]     = g;

            gainAccum += static_cast<double>(std::max(g, 1.0e-6f));
            ++redCount;
        }

        if (advanceSub)
            m_subCount = 0;

        // Lissage fréquentiel léger du gain (3 points) -> atténue le musical noise.
        if (m_freqSmooth)
        {
            float prev = m_gain[0];
            for (int k = 1; k < kBins - 1; ++k)
            {
                const size_t ki = static_cast<size_t>(k);
                const float sm = 0.25f * prev + 0.5f * m_gain[ki] + 0.25f * m_gain[ki + 1];
                prev = m_gain[ki];
                m_gain[ki] = sm;
            }
        }

        // Lissage TEMPOREL du gain APPLIQUÉ par bin (P1.4) : one-pole inter-trames
        // g = β·gApplied_prev + (1−β)·g. Réduit le scintillement/musical noise
        // résiduel à smoothing bas, sans toucher à la reconstruction WOLA (le gain
        // reste borné et la fenêtre de synthèse est inchangée).
        if (m_gainBeta > 0.0f)
        {
            for (int k = 0; k < kBins; ++k)
            {
                const size_t ki = static_cast<size_t>(k);
                const float g = m_gainBeta * m_gApplied[ki] + (1.0f - m_gainBeta) * m_gain[ki];
                m_gain[ki]     = g;
                m_gApplied[ki] = g;
            }
        }
        else
        {
            for (int k = 0; k < kBins; ++k)
                m_gApplied[static_cast<size_t>(k)] = m_gain[static_cast<size_t>(k)];
        }

        // Crossfade vers l'identité (P1.3) : gain_eff = wet·g + (1−wet)·1.
        // wet==1 -> masque plein ; wet→0 (extinction) -> gain→1 (identité).
        if (wet < 1.0f)
        {
            for (int k = 0; k < kBins; ++k)
            {
                const size_t ki = static_cast<size_t>(k);
                m_gain[ki] = wet * m_gain[ki] + (1.0f - wet);
            }
        }

        // Symétrise le gain (spectre hermitien) et applique au L (et au R en lié).
        for (int k = 1; k < kBins - 1; ++k)
            m_gain[static_cast<size_t>(kN - k)] = m_gain[static_cast<size_t>(k)];

        for (int i = 0; i < kN; ++i)
        {
            const float g = m_gain[static_cast<size_t>(i)];
            m_re[static_cast<size_t>(i)] *= g;
            m_im[static_cast<size_t>(i)] *= g;
            if (stereo)
            {
                m_reR[static_cast<size_t>(i)] *= g;
                m_imR[static_cast<size_t>(i)] *= g;
            }
        }

        // Réduction moyenne (dB positifs) = -20·log10(gain moyen). UN SEUL log par
        // trame (P2.3). gainAccum >= redCount·1e-6 -> le log reste fini.
        if (redCount > 0)
        {
            const double meanGain = gainAccum / static_cast<double>(redCount);
            m_avgReductionDb = static_cast<float>(-20.0 * std::log10(meanGain));
        }
        else
        {
            m_avgReductionDb = 0.0f;
        }

        m_fft.transform(m_re.data(), m_im.data(), true);   // L -> domaine temporel
        if (stereo)
            m_fft.transform(m_reR.data(), m_imR.data(), true);
    }
    else
    {
        m_avgReductionDb = 0.0f;
        // off ET crossfade éteint (wetMix==0) : m_re/m_reR contiennent déjà le
        // frame fenêtré en analyse -> identité exacte (entrée retardée).
    }

    // Fenêtre de SYNTHÈSE + overlap-add (L et R en lié).
    for (int i = 0; i < kN; ++i)
    {
        const size_t idx = static_cast<size_t>((m_pos + i) & mask);
        const float w = m_win[static_cast<size_t>(i)];
        m_outFifo[idx] += w * m_re[static_cast<size_t>(i)];
        if (stereo)
            m_outFifoR[idx] += w * m_reR[static_cast<size_t>(i)];
    }
}

} // namespace mixme::dsp
