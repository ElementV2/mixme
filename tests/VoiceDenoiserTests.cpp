// =============================================================================
// VoiceDenoiserTests.cpp — tests du denoiser spectral STFT (RX-grade) et de la
// FFT headless (source/dsp/Fft.h, source/dsp/VoiceDenoiser).
//
// Couverture :
//   • FFT : forward/inverse = identité ; spectres connus (DC, impulsion).
//   • Reconstruction WOLA : denoiser OFF -> sortie = entrée RETARDÉE de la latence
//     (mesure de la latence par réponse impulsionnelle) -> valide la fenêtre sinus
//     50 % overlap et l'indexation ring.
//   • Réduction : profil appris -> le bruit seul est fortement atténué, un signal
//     fort est préservé.
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/Fft.h"
#include "../source/dsp/VoiceDenoiser.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

namespace {
constexpr float kSr = 48000.0f;

float rmsDb(const std::vector<float>& v, int from, int to)
{
    double acc = 0.0; int n = 0;
    for (int i = from; i < to && i < (int)v.size(); ++i)
    { acc += (double)v[(size_t)i] * v[(size_t)i]; ++n; }
    return 10.0f * std::log10((float)(n ? acc / n : 0.0) + 1e-30f);
}

// Générateur de bruit déterministe (LCG) dans [-amp, amp].
struct Lcg {
    uint32_t s;
    explicit Lcg(uint32_t seed) : s(seed) {}
    float next(float amp) { s = s * 1664525u + 1013904223u; return amp * ((float)(s >> 8) / 8388608.0f - 1.0f); }
};
} // namespace

// =============================================================================
TEST_CASE("Fft: inverse(forward(x)) = x", "[fft]")
{
    Fft fft; fft.prepare(8);   // N = 256
    const int N = fft.size();
    std::vector<float> re(N), im(N, 0.0f), re0(N);
    Lcg rng(12345);
    for (int i = 0; i < N; ++i) { re[(size_t)i] = rng.next(1.0f); re0[(size_t)i] = re[(size_t)i]; }

    fft.transform(re.data(), im.data(), false);
    fft.transform(re.data(), im.data(), true);
    for (int i = 0; i < N; ++i)
        REQUIRE_THAT(re[(size_t)i], WithinAbs(re0[(size_t)i], 1e-4f));
}

TEST_CASE("Fft: spectres connus (DC, impulsion)", "[fft]")
{
    Fft fft; fft.prepare(6);   // N = 64
    const int N = fft.size();

    // DC = 1 partout -> bin 0 = N, autres ≈ 0.
    std::vector<float> re(N, 1.0f), im(N, 0.0f);
    fft.transform(re.data(), im.data(), false);
    REQUIRE_THAT(re[0], WithinAbs((float)N, 1e-3f));
    for (int k = 1; k < N; ++k)
        REQUIRE_THAT(std::sqrt(re[(size_t)k]*re[(size_t)k] + im[(size_t)k]*im[(size_t)k]),
                     WithinAbs(0.0f, 1e-3f));

    // Impulsion à n=0 -> spectre plat (magnitude 1 partout).
    std::fill(re.begin(), re.end(), 0.0f); std::fill(im.begin(), im.end(), 0.0f);
    re[0] = 1.0f;
    fft.transform(re.data(), im.data(), false);
    for (int k = 0; k < N; ++k)
        REQUIRE_THAT(std::sqrt(re[(size_t)k]*re[(size_t)k] + im[(size_t)k]*im[(size_t)k]),
                     WithinAbs(1.0f, 1e-3f));
}

// =============================================================================
TEST_CASE("VoiceDenoiser: reconstruction parfaite (OFF = entrée retardée)", "[spectral]")
{
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setOn(false);   // identité (à la latence près)

    const int N = 8000;
    const int impAt = 3000;
    std::vector<float> in(N, 0.0f), out(N, 0.0f);
    in[(size_t)impAt] = 1.0f;
    for (int i = 0; i < N; ++i) out[(size_t)i] = d.processSample(in[(size_t)i]);

    // Latence = position du pic de sortie − position de l'impulsion d'entrée.
    int peak = 0; float pv = 0.0f;
    for (int i = 0; i < N; ++i)
        if (std::abs(out[(size_t)i]) > pv) { pv = std::abs(out[(size_t)i]); peak = i; }
    const int latency = peak - impAt;
    INFO("latence mesurée = " << latency);
    CHECK(latency == VoiceDenoiser::kLatencySamples);

    // Reconstruction : sortie[n] == entrée[n − latence] sur une zone stable.
    VoiceDenoiser d2; d2.prepare(kSr); d2.setOn(false);
    std::vector<float> sig(N), o2(N);
    for (int i = 0; i < N; ++i) sig[(size_t)i] = 0.5f * std::sin(0.02f * i) + 0.3f * std::sin(0.071f * i);
    for (int i = 0; i < N; ++i) o2[(size_t)i] = d2.processSample(sig[(size_t)i]);

    for (int n = latency + 500; n < N - 100; ++n)
        REQUIRE_THAT(o2[(size_t)n], WithinAbs(sig[(size_t)(n - latency)], 2e-3f));
}

// =============================================================================
TEST_CASE("VoiceDenoiser: voice — bruit AUTO-estimé fortement atténué", "[spectral]")
{
    // Pas de Learn : l'estimateur de bruit (minimum statistics) converge tout seul.
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setParams(/*thr*/0.0f, /*reduction*/24.0f, /*smoothing*/0.5f);
    d.setOn(true);

    const int warm = 90000;   // ~1.9 s : remplit la fenêtre de minimum (2×subLen)
    const int N    = 40000;
    Lcg rng(777);
    for (int i = 0; i < warm; ++i) d.processSample(rng.next(0.02f));
    REQUIRE(d.hasProfile());

    std::vector<float> nin(N), nout(N);
    for (int i = 0; i < N; ++i) { nin[(size_t)i] = rng.next(0.02f); nout[(size_t)i] = d.processSample(nin[(size_t)i]); }
    const float noiseRed = rmsDb(nin, N/2, N) - rmsDb(nout, N/2, N);
    INFO("réduction bruit = " << noiseRed << " dB");
    REQUIRE(noiseRed > 8.0f);
    REQUIRE(d.getReductionDb() > 0.0f);
}

TEST_CASE("VoiceDenoiser: voice — signal fort préservé (au-dessus du bruit)", "[spectral]")
{
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setParams(0.0f, 24.0f, 0.5f);
    d.setOn(true);

    // Chauffe l'estimateur sur du bruit seul (plancher bas par bin).
    const int warm = 90000;
    Lcg rng(123);
    for (int i = 0; i < warm; ++i) d.processSample(rng.next(0.02f));

    // Puis une tonale FORTE (bien au-dessus du bruit) : mesurée juste après l'attaque
    // (avant que le minimum glissant ne « rattrape » la tonale ~1.4 s plus tard).
    const int M = 16000;
    std::vector<float> tin(M), tout(M);
    for (int i = 0; i < M; ++i)
    {
        tin[(size_t)i] = 0.5f * std::sin(0.05f * (warm + i)) + rng.next(0.02f);
        tout[(size_t)i] = d.processSample(tin[(size_t)i]);
    }
    // Fenêtre de mesure proche de l'attaque (2000..10000), retard de latence inclus.
    const float toneRed = rmsDb(tin, 2000, 10000) - rmsDb(tout, 2000 + 1024, 10000 + 1024);
    INFO("réduction tonale = " << toneRed << " dB");
    REQUIRE(toneRed < 3.0f);
}

// =============================================================================
TEST_CASE("VoiceDenoiser: stereo link — reconstruction L/R (off = retard)", "[spectral][stereo]")
{
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setLinked(true);
    d.setOn(false);   // identité stéréo

    const int N = 6000;
    std::vector<float> inL(N), inR(N), outL(N), outR(N);
    for (int i = 0; i < N; ++i)
    {
        inL[(size_t)i] = 0.4f * std::sin(0.02f * i);
        inR[(size_t)i] = 0.3f * std::sin(0.05f * i + 0.7f);
        float l = inL[(size_t)i], r = inR[(size_t)i];
        d.processSampleStereo(l, r);
        outL[(size_t)i] = l; outR[(size_t)i] = r;
    }
    const int L = VoiceDenoiser::kLatencySamples;
    for (int n = L + 500; n < N - 100; ++n)
    {
        REQUIRE_THAT(outL[(size_t)n], WithinAbs(inL[(size_t)(n - L)], 2e-3f));
        REQUIRE_THAT(outR[(size_t)n], WithinAbs(inR[(size_t)(n - L)], 2e-3f));
    }
}

TEST_CASE("VoiceDenoiser: stereo link — masque de gain COMMUN L/R (anti-pompage)", "[spectral][stereo]")
{
    // Propriété clé : L et R recoivent EXACTEMENT le meme gain par frequence. Si
    // R = 0.5*L en entree, alors R = 0.5*L en sortie a chaque echantillon (le gain
    // partage preserve le rapport inter-canal -> aucune decorrelation/pompage).
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setParams(0.0f, 24.0f, 0.5f);
    d.setOn(true);
    d.setLinked(true);

    const int N = 50000;
    Lcg rng(2024);
    std::vector<float> outL(N), outR(N);
    for (int i = 0; i < N; ++i)
    {
        const float sig = 0.2f * std::sin(0.04f * i) + rng.next(0.02f);
        float l = sig, r = 0.5f * sig;     // R = 0.5 * L exactement
        d.processSampleStereo(l, r);
        outL[(size_t)i] = l; outR[(size_t)i] = r;
    }
    for (int n = 2000; n < N; ++n)
        REQUIRE_THAT(outR[(size_t)n], WithinAbs(0.5f * outL[(size_t)n], 1e-4f));
}
