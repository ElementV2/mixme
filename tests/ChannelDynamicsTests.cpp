// =============================================================================
// ChannelDynamicsTests.cpp — tests du gate + compresseur par voie
// (source/dsp/ChannelDynamics).
//
// Stratégie : on alimente le processeur avec un signal CONSTANT (DC) d'amplitude
// connue. |x| est alors constant -> xDb constant -> la courbe statique donne une
// cible constante, et le lissage un-pôle converge vers la valeur EXACTE de la
// courbe. On mesure le gain en régime établi (moyenne des derniers échantillons)
// et on le compare à la valeur théorique. C'est la façon propre de tester un
// gain-computer log-domain sans l'ondulation d'un sinus.
//
// Référence DSP : Giannoulis, Massberg & Reiss, « Digital Dynamic Range
// Compressor Design » (JAES 2012).
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/ChannelDynamics.h"
#include "../source/dsp/ConsoleEngine.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <algorithm>
#include <limits>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

namespace {

constexpr float kSr = 44100.0f;

// Traite N échantillons d'un DC d'amplitude `in` et renvoie la moyenne des
// `tail` derniers échantillons de SORTIE (régime établi).
float steadyOut(ChannelDynamics& d, float in, int n = 20000, int tail = 2000)
{
    double acc = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const float y = d.processSample(in);
        if (i >= n - tail) acc += static_cast<double>(y);
    }
    return static_cast<float>(acc / static_cast<double>(tail));
}

// Gain en dB (sortie/entrée) en régime établi pour un DC d'amplitude `in`.
float steadyGainDb(ChannelDynamics& d, float in)
{
    const float y = steadyOut(d, in, 20000, 2000);
    return 20.0f * std::log10(std::abs(y) / std::abs(in));
}

} // namespace

// =============================================================================
TEST_CASE("ChannelDynamics: bypass exact quand gate ET comp éteints", "[dynamics]")
{
    ChannelDynamics d;
    d.prepare(kSr);
    // Par défaut gate/comp off -> sortie bit-identique à l'entrée.
    for (float v : { -0.9f, -0.3f, 0.0f, 0.25f, 0.7f, 1.0f })
        REQUIRE(d.processSample(v) == v);
}

// =============================================================================
TEST_CASE("ChannelDynamics: compresseur — gain statique conforme à la courbe", "[dynamics][comp]")
{
    ChannelDynamics d;
    d.prepare(kSr);

    // Entrée -20 dBFS (DC 0.1). Seuil -30, ratio 4, genou dur, makeup 0.
    // over = -20 - (-30) = +10 dB ; réduction = 10*(1/4 - 1) = -7.5 dB.
    const float in = 0.1f;                 // 20*log10(0.1) = -20 dBFS
    d.setCompOn(true);
    d.setComp(/*thr*/-30.0f, /*ratio*/4.0f, /*atk*/1.0f, /*rel*/5.0f,
              /*knee*/0.0f, /*makeup*/0.0f);

    const float gainDb = steadyGainDb(d, in);
    REQUIRE_THAT(gainDb, WithinAbs(-7.5f, 0.5f));
    REQUIRE_THAT(d.getCompReductionDb(), WithinAbs(7.5f, 0.5f));
}

// =============================================================================
TEST_CASE("ChannelDynamics: compresseur — pas de réduction sous le seuil", "[dynamics][comp]")
{
    ChannelDynamics d;
    d.prepare(kSr);

    const float in = 0.1f;   // -20 dBFS
    d.setCompOn(true);
    d.setComp(-10.0f, 4.0f, 1.0f, 5.0f, 0.0f, 0.0f);  // seuil -10 > -20

    REQUIRE_THAT(steadyGainDb(d, in), WithinAbs(0.0f, 0.2f));
    REQUIRE_THAT(d.getCompReductionDb(), WithinAbs(0.0f, 0.2f));
}

// =============================================================================
TEST_CASE("ChannelDynamics: makeup gain ajoute le gain attendu", "[dynamics][comp]")
{
    const float in = 0.1f;  // -20 dBFS, seuil -30, ratio 4 -> -7.5 dB

    ChannelDynamics a; a.prepare(kSr);
    a.setCompOn(true); a.setComp(-30.0f, 4.0f, 1.0f, 5.0f, 0.0f, 0.0f);
    const float g0 = steadyGainDb(a, in);

    ChannelDynamics b; b.prepare(kSr);
    b.setCompOn(true); b.setComp(-30.0f, 4.0f, 1.0f, 5.0f, 0.0f, /*makeup*/6.0f);
    const float g6 = steadyGainDb(b, in);

    REQUIRE_THAT(g6 - g0, WithinAbs(6.0f, 0.3f));
}

// =============================================================================
TEST_CASE("ChannelDynamics: gate ouvert sur signal fort (transparent)", "[dynamics][gate]")
{
    ChannelDynamics d;
    d.prepare(kSr);

    const float in = 0.5f;  // ~-6 dBFS, bien au-dessus du seuil
    d.setGateOn(true);
    d.setGate(/*thr*/-40.0f, /*range*/60.0f, /*ratio*/3.0f,
              /*atk*/1.0f, /*hold*/20.0f, /*rel*/50.0f, /*hyst*/3.0f);

    REQUIRE_THAT(steadyGainDb(d, in), WithinAbs(0.0f, 0.2f));
    REQUIRE_THAT(d.getGateReductionDb(), WithinAbs(0.0f, 0.2f));
}

// =============================================================================
TEST_CASE("ChannelDynamics: gate ferme sur silence (atténue ~range)", "[dynamics][gate]")
{
    ChannelDynamics d;
    d.prepare(kSr);

    d.setGateOn(true);
    d.setGate(-40.0f, /*range*/60.0f, 3.0f, 1.0f, /*hold*/10.0f, /*rel*/20.0f, 3.0f);

    // Signal nul -> xDb = -600 -> cible = -range = -60 dB. Après hold + release,
    // le gate atteint le plancher d'atténuation.
    float y = 0.0f;
    for (int i = 0; i < 40000; ++i) y = d.processSample(0.0f);

    REQUIRE(y == 0.0f);  // 0 * gain = 0
    REQUIRE_THAT(d.getGateReductionDb(), WithinAbs(60.0f, 1.0f));
}

// =============================================================================
TEST_CASE("ChannelDynamics: gate hold maintient ouvert brièvement", "[dynamics][gate]")
{
    ChannelDynamics d;
    d.prepare(kSr);

    // Hold long (200 ms). On ouvre avec un fort signal, puis on passe à un signal
    // faible : juste après, le hold doit encore maintenir le gain proche de 0 dB.
    d.setGateOn(true);
    d.setGate(-40.0f, 60.0f, 3.0f, /*atk*/1.0f, /*hold*/200.0f, /*rel*/300.0f, 3.0f);

    for (int i = 0; i < 8000; ++i) d.processSample(0.5f);   // ouvre + arme le hold
    const float openRed = d.getGateReductionDb();
    REQUIRE_THAT(openRed, WithinAbs(0.0f, 0.5f));

    // ~50 ms (2205 éch.) de signal faible : encore dans le hold (200 ms).
    for (int i = 0; i < 2205; ++i) d.processSample(0.0005f);  // ~-66 dBFS
    REQUIRE(d.getGateReductionDb() < 6.0f);  // toujours quasi ouvert
}

// =============================================================================
TEST_CASE("ChannelDynamics: stereo link — gain commun L/R (anti-pompage)", "[dynamics][stereo]")
{
    // Détection liée sur max(|L|,|R|), un seul gain gate+comp applique aux deux.
    // Si R = 0.5*L en entree -> R = 0.5*L en sortie (rapport inter-canal conserve).
    ChannelDynamics d;
    d.prepare(kSr);
    d.setGateOn(true);
    d.setGate(-40.0f, 60.0f, 3.0f, 1.0f, 50.0f, 120.0f, 3.0f);
    d.setCompOn(true);
    d.setComp(-24.0f, 4.0f, 5.0f, 80.0f, 6.0f, 3.0f);

    for (int i = 0; i < 40000; ++i)
    {
        const float s = 0.3f * std::sin(0.03f * static_cast<float>(i));
        float l = s, r = 0.5f * s;
        d.processStereoSample(l, r);
        if (i > 2000)
            REQUIRE_THAT(r, WithinAbs(0.5f * l, 1e-5f));
    }
}

// =============================================================================
TEST_CASE("ConsoleEngine: gate/comp/denoise off -> non-régression (bypass)", "[dynamics][engine]")
{
    // Vérifie que l'intégration n'altère PAS le signal quand tout est éteint
    // (défauts off). On compare deux moteurs : un vierge, un avec setters off.
    ConsoleEngine eng;
    eng.prepare(kSr, 256, 1);
    eng.setMode(0, ConsoleEngine::ChannelMode::Man);   // pas d'automix (gain unité)
    eng.setGroup(0, ConsoleEngine::kNoGroup);

    // Setters appelés mais étages OFF -> doivent rester transparents.
    // (Voice de-noise globalement désactivé par défaut -> 0 latence, bypass.)
    eng.setGateOn(0, false);
    eng.setCompOn(0, false);

    std::vector<float> buf(256);
    for (int i = 0; i < 256; ++i)
        buf[static_cast<size_t>(i)] = 0.3f * std::sin(0.05f * static_cast<float>(i));
    const std::vector<float> ref = buf;

    float* data[1] = { buf.data() };
    eng.processBlock(data, 1, 256, nullptr, nullptr);

    // Man + hors groupe -> gain automix unité ; fader 0 dB ; étages off.
    // La sortie doit égaler l'entrée au bit près.
    for (int i = 0; i < 256; ++i)
        REQUIRE_THAT(buf[static_cast<size_t>(i)],
                     WithinAbs(ref[static_cast<size_t>(i)], 1e-6f));
}

// =============================================================================
TEST_CASE("ConsoleEngine: filet anti-NaN -> jamais de NaN en sortie + auto-guérison",
          "[dynamics][engine][safety]")
{
    ConsoleEngine eng;
    eng.prepare(48000.0f, 256, 1);
    eng.setMode(0, ConsoleEngine::ChannelMode::Man);
    eng.setGroup(0, ConsoleEngine::kNoGroup);
    eng.setEqOn(0, true);
    eng.setEqLF(0, 200.0f, 9.0f, 1.0f, false);   // biquad actif (état sensible)

    std::vector<float> buf(256);
    float* data[1] = { buf.data() };
    auto fillSine = [&](float amp){
        for (int i = 0; i < 256; ++i)
            buf[static_cast<size_t>(i)] = amp * std::sin(0.06f * static_cast<float>(i));
    };
    auto allFinite = [&](){
        for (float x : buf) if (!std::isfinite(x)) return false; return true;
    };

    // Bloc 1 : on INJECTE une valeur non-finie (Inf) -> peut polluer l'état du
    // biquad. La sortie ne doit JAMAIS contenir de NaN/Inf (filet de sécurité).
    fillSine(0.3f);
    buf[100] = std::numeric_limits<float>::infinity();
    eng.processBlock(data, 1, 256, nullptr, nullptr);
    REQUIRE(allFinite());

    // Blocs suivants : signal normal -> la voie doit se RÉINITIALISER et reproduire
    // du son (le NaN ne reste pas bloqué).
    for (int b = 0; b < 5; ++b)
    {
        fillSine(0.3f);
        eng.processBlock(data, 1, 256, nullptr, nullptr);
        REQUIRE(allFinite());
    }
    // Dernier bloc : énergie présente (le son est revenu).
    double e = 0.0; for (float x : buf) e += static_cast<double>(x) * x;
    REQUIRE(e > 1e-3);
}

// =============================================================================
TEST_CASE("ConsoleEngine: master = gain de sortie global (baisse le son + mètre)", "[engine][master]")
{
    // Le fader master BAISSE la sortie réelle (par-canal + bus master). Le mètre de
    // VOIE reste PRÉ-master (stable). Le mètre MASTER est POST-master (suit le fader)
    // et vivant même sans bus master routé (masterL/R == nullptr).
    ConsoleEngine eng;
    eng.prepare(48000.0f, 256, 1);
    eng.setMode(0, ConsoleEngine::ChannelMode::Man);
    eng.setGroup(0, ConsoleEngine::kNoGroup);

    struct R { float outRms; float chanMeterDb; float masterDb; };
    // Le facteur master est désormais LISSÉ par échantillon (anti-clic P1.1) : un
    // changement de masterDb/mute s'étale sur ~12 ms. On laisse donc le lisseur
    // CONVERGER (quelques blocs) avant de mesurer -> on vérifie le gain master en
    // RÉGIME ÉTABLI (l'attendu -12 dB ≈ ×0.251 reste exact une fois convergé).
    auto run = [&](float masterDb, bool mute) -> R {
        eng.setMasterDb(masterDb);
        eng.setMasterMute(mute);
        std::vector<float> buf(256);
        float* d[1] = { buf.data() };
        for (int b = 0; b < 20; ++b)   // convergence du lisseur master (~12 ms << 20 blocs)
        {
            for (int i = 0; i < 256; ++i) buf[static_cast<size_t>(i)] = 0.5f * std::sin(0.05f * i);
            eng.processBlock(d, 1, 256, nullptr, nullptr);   // PAS de bus master
        }
        double e = 0.0; for (float x : buf) e += static_cast<double>(x) * x;
        return { std::sqrt(static_cast<float>(e / 256.0)),
                 eng.getChannelLevelDb(0), eng.getMasterLevelDb() };
    };

    const R a = run(0.0f,   false);
    const R b = run(-12.0f, false);
    const R c = run(0.0f,   true);

    // La SORTIE réelle par canal baisse avec le master (-12 dB ≈ ×0.251 ; mute → 0).
    REQUIRE(a.outRms > 0.2f);
    REQUIRE_THAT(b.outRms / a.outRms, WithinAbs(0.251f, 0.03f));
    REQUIRE(c.outRms < 1e-4f);

    // Le MÈTRE DE VOIE est PRÉ-master : stable quel que soit le master.
    REQUIRE_THAT(a.chanMeterDb, WithinAbs(b.chanMeterDb, 0.3f));
    REQUIRE_THAT(a.chanMeterDb, WithinAbs(c.chanMeterDb, 0.3f));

    // Le MÈTRE MASTER suit le fader/mute (et est vivant sans bus master routé).
    REQUIRE(a.masterDb > -60.0f);
    REQUIRE_THAT(a.masterDb - b.masterDb, WithinAbs(12.0f, 1.0f));
    REQUIRE(c.masterDb < -60.0f);
}

// =============================================================================
TEST_CASE("ConsoleEngine: gate ferme une voie alimentée en silence", "[dynamics][engine]")
{
    ConsoleEngine eng;
    eng.prepare(kSr, 256, 1);
    eng.setMode(0, ConsoleEngine::ChannelMode::Man);
    eng.setGroup(0, ConsoleEngine::kNoGroup);
    eng.setGateOn(0, true);
    eng.setGate(0, -40.0f, 60.0f, 3.0f, 1.0f, 5.0f, 20.0f, 3.0f);

    std::vector<float> buf(256, 0.0f);
    float* data[1] = { buf.data() };
    for (int b = 0; b < 200; ++b)
    {
        std::fill(buf.begin(), buf.end(), 0.0f);
        eng.processBlock(data, 1, 256, nullptr, nullptr);
    }
    REQUIRE(eng.getGateReductionDb(0) > 40.0f);  // fortement fermé
}
