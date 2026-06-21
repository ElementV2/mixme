// =============================================================================
// AntiClickTests.cpp -- Tests du batch P1 « anti-clic » du ConsoleEngine.
//
// Objet : prouver que les transitions qui faisaient AUTREFOIS un saut sec
// (clic/pop) -- mute, saut de fader, bascule eqOn -- sont desormais ETALEES par
// une rampe par echantillon (lissage LINEAIRE en domaine ampl.), et que le
// REGIME ETABLI reste exact (non-regression).
//
// Methode anti-clic : on capture la sortie d'une voie en continu autour d'un
// toggle effectue PENDANT la lecture, et on borne le |delta echantillon-a-
// echantillon| de la sortie. Un saut sec (0<->1) sur un sinus continu produirait
// un delta ~ amplitude du signal (= clic). La rampe le borne tres en dessous.
//
// Reference : source/dsp/ConsoleEngine.{h,cpp} (P1.1/P1.2/P1.3).
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/ConsoleEngine.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <memory>
#include <algorithm>
#include <functional>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

namespace {

constexpr float kPi = 3.14159265358979f;

// Sinus continu (phase continue sur l'index global), amplitude lineaire.
static float sineAt(float amp, int globalIdx, float freqHz, float sr)
{
    return amp * std::sin(2.0f * kPi * freqHz * static_cast<float>(globalIdx) / sr);
}

// Capture la sortie in-place d'une voie sur `nBlk` blocs, en appliquant `mutate`
// AU DEBUT du bloc `toggleBlk` (simule un geste utilisateur pendant la lecture).
// Retourne le flux de sortie concatene de la voie 0.
struct CaptureResult { std::vector<float> out; int toggleSample; };

static CaptureResult captureToggle(ConsoleEngine& eng, int nCh, int bs, int nBlk,
                                   int toggleBlk, float amp, float freqHz, float sr,
                                   const std::function<void()>& mutate)
{
    std::vector<std::vector<float>> work(static_cast<size_t>(nCh),
                                         std::vector<float>(static_cast<size_t>(bs), 0.0f));
    std::vector<float*> ptrs(static_cast<size_t>(nCh));
    CaptureResult res;
    res.out.reserve(static_cast<size_t>(bs * nBlk));
    res.toggleSample = toggleBlk * bs;

    int g = 0;
    for (int b = 0; b < nBlk; ++b)
    {
        if (b == toggleBlk) mutate();
        for (int c = 0; c < nCh; ++c)
        {
            ptrs[static_cast<size_t>(c)] = work[static_cast<size_t>(c)].data();
            for (int s = 0; s < bs; ++s)
                work[static_cast<size_t>(c)][static_cast<size_t>(s)] =
                    sineAt(amp, g + s, freqHz + 10.0f * c, sr);
        }
        eng.processBlock(ptrs.data(), nCh, bs, nullptr, nullptr);
        for (int s = 0; s < bs; ++s)
            res.out.push_back(work[0][static_cast<size_t>(s)]);
        g += bs;
    }
    return res;
}

// Plus grand saut echantillon-a-echantillon sur tout le flux.
static float maxAbsDelta(const std::vector<float>& v)
{
    float m = 0.0f;
    for (size_t i = 1; i < v.size(); ++i)
        m = std::max(m, std::abs(v[i] - v[i - 1]));
    return m;
}

static std::unique_ptr<ConsoleEngine> prep(int nCh, float sr, int bs)
{
    auto eng = std::make_unique<ConsoleEngine>();
    eng->prepare(static_cast<double>(sr), bs, nCh);
    eng->setTimes(2.0f, 5.0f);
    return eng;
}

} // namespace

// =============================================================================
// P1.2 -- MUTE pendant la lecture : pas de saut sec, mais une rampe.
// Une voie Man (gain automix 0 dB) joue un sinus continu. A mi-parcours on mute.
// Sans lissage : la sortie passe de ~sin a 0 en 1 echantillon -> delta ~= la
// valeur courante du sinus (jusqu'a l'amplitude). Avec rampe : le delta reste
// borne par (amplitude * coef) + variation naturelle du sinus.
// =============================================================================
TEST_CASE("AntiClic: mute pendant la lecture est rampe (pas de clic)",
          "[anticlick][mute]")
{
    const int bs = 64, nBlk = 200, sr = 48000;
    auto eng = prep(1, sr, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, ConsoleEngine::kNoGroup);

    const float amp = 0.5f;
    const float freq = 1000.0f;

    // Delta naturel du sinus seul (reference) sur un bloc.
    float natDelta = 0.0f;
    for (int i = 1; i < bs; ++i)
        natDelta = std::max(natDelta,
            std::abs(sineAt(amp, i, freq, sr) - sineAt(amp, i - 1, freq, sr)));

    auto res = captureToggle(*eng, 1, bs, nBlk, nBlk / 2, amp, freq, sr,
                             [&]{ eng->setMute(0, true); });

    const float md = maxAbsDelta(res.out);
    INFO("delta naturel sinus = " << natDelta << ", delta max sortie = " << md);
    // Le saut sec aurait donne un delta ~ amplitude (0.5). La rampe le borne :
    // le facteur de canal varie de coef ~ 0.003/echantillon -> contribution du
    // saut << amplitude. On exige md < 2x le delta naturel du sinus (tres serre :
    // un clic le ferait exploser a ~0.5).
    REQUIRE(md < 2.0f * natDelta);

    // La voie finit bien MUETTE (regime etabli : sortie exactement 0).
    const float tailRms = [&]{
        double e = 0.0; int n = 0;
        for (size_t i = res.out.size() - static_cast<size_t>(bs); i < res.out.size(); ++i)
        { e += static_cast<double>(res.out[i]) * res.out[i]; ++n; }
        return std::sqrt(static_cast<float>(e / std::max(1, n)));
    }();
    REQUIRE(tailRms == 0.0f);   // settle exact -> silence au bit pres
}

// =============================================================================
// P1.1 -- SAUT DE FADER pendant la lecture : rampe, pas de saut sec.
// =============================================================================
TEST_CASE("AntiClic: saut de fader pendant la lecture est rampe",
          "[anticlick][fader]")
{
    const int bs = 64, nBlk = 200, sr = 48000;
    auto eng = prep(1, sr, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, ConsoleEngine::kNoGroup);
    eng->setFaderDb(0, 0.0f);

    const float amp = 0.4f, freq = 800.0f;
    float natDelta = 0.0f;
    for (int i = 1; i < bs; ++i)
        natDelta = std::max(natDelta,
            std::abs(sineAt(amp, i, freq, sr) - sineAt(amp, i - 1, freq, sr)));

    // Saut brutal de 0 dB -> -40 dB (facteur 1 -> 0.01) en cours de lecture.
    auto res = captureToggle(*eng, 1, bs, nBlk, nBlk / 2, amp, freq, sr,
                             [&]{ eng->setFaderDb(0, -40.0f); });

    const float md = maxAbsDelta(res.out);
    INFO("delta naturel = " << natDelta << ", delta max sortie = " << md);
    // Sans rampe : saut de ~0.4*sin -> 0.004*sin en 1 echantillon (delta ~0.4).
    REQUIRE(md < 2.0f * natDelta);
}

// =============================================================================
// P1.3 -- BASCULE eqOn pendant la lecture : crossfade dry<->wet, pas de clic.
// EQ avec un gros gain (HF +18 dB shelf) pour que le saut sec serait audible.
// =============================================================================
TEST_CASE("AntiClic: bascule eqOn pendant la lecture est crossfadee",
          "[anticlick][eq]")
{
    const int bs = 64, nBlk = 300, sr = 48000;
    auto eng = prep(1, sr, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, ConsoleEngine::kNoGroup);
    // EQ avec une grosse cloche a la frequence du signal : EQ on -> +18 dB.
    eng->setEqLMF(0, 1000.0f, 18.0f, 2.0f);
    eng->setEqOn(0, false);   // demarre OFF

    const float amp = 0.2f, freq = 1000.0f;
    float natDelta = 0.0f;
    for (int i = 1; i < bs; ++i)
        natDelta = std::max(natDelta,
            std::abs(sineAt(amp, i, freq, sr) - sineAt(amp, i - 1, freq, sr)));

    // On active l'EQ en cours de lecture : sans crossfade, le gain saute
    // brutalement (cloche +18 dB) -> discontinuite. Avec crossfade ~7 ms, lisse.
    auto res = captureToggle(*eng, 1, bs, nBlk, nBlk / 2, amp, freq, sr,
                             [&]{ eng->setEqOn(0, true); });

    const float md = maxAbsDelta(res.out);
    INFO("delta naturel (sec) = " << natDelta << ", delta max sortie = " << md);
    // L'EQ amplifie ~x8 a terme -> delta naturel final ~8x. On borne le delta de
    // transition bien en dessous d'un saut sec : on autorise jusqu'a 10x le delta
    // sec (le regime wet a un delta ~8x). Un saut SEC ajouterait en plus la
    // discontinuite de l'enveloppe -> >> 10x. Cette borne discrimine le clic.
    REQUIRE(md < 10.0f * natDelta);
}

// =============================================================================
// NON-REGRESSION -- En REGIME ETABLI (config statique posee avant lecture), la
// sortie est EXACTE : un canal Man fader -6 dB doit donner exactement -6 dB des
// le 1er bloc (amorcage anti-clic : snap a la cible, pas de rampe au demarrage).
// =============================================================================
TEST_CASE("AntiClic: regime etabli exact (config statique, pas de rampe au demarrage)",
          "[anticlick][regression]")
{
    const int bs = 256, sr = 48000;
    auto eng = prep(1, sr, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, ConsoleEngine::kNoGroup);
    eng->setFaderDb(0, -6.0f);   // pose AVANT le 1er processBlock
    eng->setPan(0, 0.0f);

    const float amp = 0.3f, freq = 750.0f;   // 4 cycles/bloc -> RMS exacte
    std::vector<float> buf(static_cast<size_t>(bs));
    float* d[1] = { buf.data() };

    // UN SEUL bloc : grace a l'amorcage (snap), le fader -6 dB est deja effectif.
    for (int i = 0; i < bs; ++i) buf[static_cast<size_t>(i)] = sineAt(amp, i, freq, sr);
    eng->processBlock(d, 1, bs, nullptr, nullptr);

    double e = 0.0; for (float x : buf) e += static_cast<double>(x) * x;
    const float outRms = std::sqrt(static_cast<float>(e / bs));
    const float inRms  = amp / std::sqrt(2.0f);
    const float expect = inRms * dbToLin(-6.0f);
    INFO("outRms = " << outRms << " attendu = " << expect << " (fader -6 dB, des le 1er bloc)");
    // Tolerance serree (0.5%) : pas de rampe au demarrage -> exact des le 1er bloc.
    REQUIRE_THAT(outRms, WithinAbs(expect, 0.005f * expect));
}
