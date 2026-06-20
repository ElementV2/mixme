// =============================================================================
// StressLongRunTests.cpp — tests de STABILITÉ longue durée. Cible le bug
// « au bout de quelques minutes, plus de son ». On fait tourner le traitement
// sur plusieurs minutes d'audio et on vérifie que la sortie reste FINIE et NON
// silencieuse (pas de dérive vers le silence / NaN / Inf).
//
// Tagués [stress] : exécuter explicitement (`dsp_tests "[stress]"`), pas dans la
// passe rapide.
// =============================================================================

#include <catch2/catch_test_macros.hpp>

#include "../source/dsp/VoiceDenoiser.h"
#include "../source/dsp/ConsoleEngine.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <cstdint>

using namespace mixme::dsp;

namespace {
constexpr float kSr = 48000.0f;

struct Lcg { uint32_t s; explicit Lcg(uint32_t seed):s(seed){}
    float n(float a){ s=s*1664525u+1013904223u; return a*((float)(s>>8)/8388608.0f-1.0f);} };

bool finiteVec(const std::vector<float>& v)
{ for (float x : v) if (!std::isfinite(x)) return false; return true; }

float rms(const std::vector<float>& v)
{ double a=0; for(float x:v) a+=(double)x*x; return std::sqrt((float)(a/(double)v.size())); }

// Signal « parole » : alternance burst voisé (sinus modulé) / silence bruité.
float voiceLike(int i, Lcg& rng)
{
    const int period = (int)(0.8f * kSr);      // 0.8 s
    const int ph = i % period;
    const bool voiced = ph < (int)(0.5f * kSr); // 0.5 s voix, 0.3 s pause
    const float noise = rng.n(0.01f);          // bruit de fond -40 dB
    if (!voiced) return noise;
    const float t = (float)i;
    const float env = 0.5f * (1.0f - std::cos(2.0f * 3.14159f * (float)ph / (0.5f * kSr)));
    return env * (0.4f * std::sin(2.0f*3.14159f*180.0f*t/kSr)
                + 0.2f * std::sin(2.0f*3.14159f*900.0f*t/kSr)) + noise;
}
} // namespace

// =============================================================================
TEST_CASE("Stress: VoiceDenoiser ~5 min ne s'éteint pas / reste fini", "[stress]")
{
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setParams(0.0f, 18.0f, 0.5f);
    d.setOn(true);

    const int total = (int)(5.0f * 60.0f * kSr);   // 5 minutes
    const int block = 4096;
    Lcg rng(99);

    std::vector<float> buf(block);
    int i = 0;
    float lastVoicedRms = 0.0f;
    int lastVoicedAt = 0;

    while (i < total)
    {
        for (int k = 0; k < block; ++k) buf[(size_t)k] = voiceLike(i + k, rng);
        for (int k = 0; k < block; ++k) buf[(size_t)k] = d.processSample(buf[(size_t)k]);

        REQUIRE(finiteVec(buf));   // jamais de NaN/Inf, à aucun moment

        // Mémorise le RMS des blocs « voisés » (énergie présente en entrée).
        // Au début de chaque période de 0.8 s, le bloc est dans la voix.
        const int ph = i % (int)(0.8f * kSr);
        if (ph < (int)(0.3f * kSr))
        {
            lastVoicedRms = rms(buf);
            lastVoicedAt = i;
        }
        i += block;
    }

    INFO("dernier RMS voisé @" << (lastVoicedAt / (int)kSr) << "s = " << lastVoicedRms);
    // La voix doit RESTER audible après 5 min (le denoise ne doit pas tout tuer).
    REQUIRE(lastVoicedRms > 0.02f);
}

// =============================================================================
TEST_CASE("Stress: VoiceDenoiser ~5 min MUSIQUE (notes changeantes) preservee", "[stress]")
{
    // Cas de l'utilisateur : MUSIQUE (contenu soutenu mais qui ÉVOLUE — notes qui
    // changent, dynamique). L'estimateur présence-aware (MCRA-lite) doit PRÉSERVER
    // la musique (≠ pur min-statistics qui la tuait). NB : un sinus parfaitement
    // CONSTANT à vie sera lui légitimement attenué (c'est un denoiser de voix).
    VoiceDenoiser d;
    d.prepare(kSr);
    d.setParams(0.0f, 18.0f, 0.5f);
    d.setOn(true);

    const int total = (int)(5.0f * 60.0f * kSr);
    const int block = 4096;
    Lcg rng(42);
    std::vector<float> buf(block);
    // Notes d'une gamme (Hz), changent toutes les ~1.2 s.
    const float notes[6] = { 110.0f, 138.6f, 164.8f, 220.0f, 277.2f, 329.6f };

    int i = 0;
    double inAcc = 0.0, outAcc = 0.0; long cnt = 0;
    while (i < total)
    {
        for (int k = 0; k < block; ++k)
        {
            const int n = i + k;
            const float t = (float)n;
            const int note = (n / (int)(1.2f * kSr)) % 6;
            const float f0 = notes[note];
            const float trem = 0.7f + 0.3f * std::sin(2*3.14159f*5.0f*t/kSr); // dynamique
            float s = 0.3f * std::sin(2*3.14159f*f0*t/kSr)
                    + 0.2f * std::sin(2*3.14159f*2.0f*f0*t/kSr)
                    + 0.12f* std::sin(2*3.14159f*3.0f*f0*t/kSr)
                    + rng.n(0.03f);
            buf[(size_t)k] = 0.5f * trem * s;
        }
        for (int k = 0; k < block; ++k)
        {
            const float in = buf[(size_t)k];
            const float out = d.processSample(in);
            buf[(size_t)k] = out;
            if (i > (int)(5.0f*kSr)) { inAcc += (double)in*in; outAcc += (double)out*out; ++cnt; }
        }
        REQUIRE(finiteVec(buf));
        i += block;
    }
    const float inR  = std::sqrt((float)(inAcc/(double)cnt));
    const float outR = std::sqrt((float)(outAcc/(double)cnt));
    const float lossDb = 20.0f * std::log10((outR + 1e-12f) / (inR + 1e-12f));
    INFO("musique perte moyenne = " << lossDb << " dB (in=" << inR << " out=" << outR << ")");
    // La musique evolutive doit RESTER largement audible (< ~8 dB de perte).
    REQUIRE(lossDb > -8.0f);
}

TEST_CASE("Stress: VoiceDenoiser entrées pathologiques (silence/DC/clip) -> fini", "[stress]")
{
    for (float val : { 0.0f, 0.5f, -1.0f, 1.0f })   // silence, DC, clip-/clip+
    {
        VoiceDenoiser d; d.prepare(kSr);
        d.setParams(10.0f, 48.0f, 1.0f);   // réglages extrêmes
        d.setOn(true);
        bool ok = true;
        for (int i = 0; i < (int)(60.0f * kSr); ++i)   // 1 min
        {
            const float y = d.processSample(val);
            if (!std::isfinite(y)) { ok = false; break; }
        }
        REQUIRE(ok);
    }
}

// =============================================================================
TEST_CASE("Stress: ConsoleEngine ~5 min (denoise+gate+comp+automix) reste vivant", "[stress]")
{
    auto eng = std::make_unique<ConsoleEngine>();
    eng->prepare(kSr, 4096, 2);
    eng->setDenoiseEnabled(true);
    for (int c = 0; c < 2; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);
        eng->setVoiceOn(c, true);
        eng->setVoiceParams(c, 0.0f, 18.0f, 0.5f);
        eng->setGateOn(c, true);
        eng->setGate(c, -50.0f, 60.0f, 3.0f, 1.0f, 80.0f, 150.0f, 3.0f);
        eng->setCompOn(c, true);
        eng->setComp(c, -24.0f, 3.0f, 10.0f, 120.0f, 6.0f, 0.0f);
    }

    const int total = (int)(5.0f * 60.0f * kSr);
    const int block = 4096;
    Lcg rng0(1), rng1(2);
    std::vector<float> b0(block), b1(block);
    float* data[2] = { b0.data(), b1.data() };

    int i = 0;
    float lastVoicedRms = 0.0f;
    while (i < total)
    {
        for (int k = 0; k < block; ++k) { b0[(size_t)k] = voiceLike(i + k, rng0); b1[(size_t)k] = voiceLike(i + k, rng1); }
        eng->processBlock(data, 2, block, nullptr, nullptr);
        REQUIRE(finiteVec(b0));
        REQUIRE(finiteVec(b1));
        const int ph = i % (int)(0.8f * kSr);
        if (ph < (int)(0.3f * kSr)) lastVoicedRms = rms(b0);
        i += block;
    }
    INFO("dernier RMS voisé = " << lastVoicedRms);
    REQUIRE(lastVoicedRms > 0.01f);
}
