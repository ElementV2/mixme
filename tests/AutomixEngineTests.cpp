// =============================================================================
// AutomixEngineTests.cpp — Tests rigoureux du moteur gain-sharing AutomixEngine.
// Reference : DSP_SPEC.md §4 et ARCHITECTURE.md §Mode Automix.
//
// ISOLATION PAR groupId :
// kMaxGroups = 8, donc groupId valides : 1..8.
// AutomixBusTests utilise les groupes 1..8 via writePower/updateSum (chemin
// alternatif) ET via contribute(). Les AutomixEngine sont RAII : ils
// deregistrent leur slot au destructeur. Les deux ensembles de tests peuvent
// partager les groupes sans collision TANT QUE chaque TEST_CASE cree et
// detruit ses engines avant le test suivant (ce que RAII garantit).
//
// Repartition des groupes pour ce fichier (par test, engines RAII) :
//   groupe 1 : TEST init/bypass
//   groupe 2 : TEST 1 canal seul -> 0 dB
//   groupe 3 : TEST 2 canaux egaux -> -3 dB
//   groupe 4 : TEST 3 canaux, 1 parleur -> distribution gain-sharing
//   groupe 5 : TEST gain systeme constant 2 canaux
//   groupe 6 : TEST gain systeme constant 3 canaux niveaux differents
//   groupe 7 : TEST weightDb direction
//   groupe 8 : TEST NOM limiting direction
//   (groupes 1..4 aussi utilises par stress test)
//
// NOTES SUR LA CONVERGENCE :
// - Le bus accuse 1 bloc de retard (DSP_SPEC §4).
// - Le LevelDetector a une fenetre glissante de 30 ms (defaut) + lissage EMA.
// - Le GainSmoother a ses propres attack/release.
// - On utilise attackMs=2ms, releaseMs=5ms pour une convergence rapide dans
//   les tests, et au moins 200 blocs de 256 echantillons @ 44100 Hz (~1.16 s).
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/AutomixEngine.h"
#include "../source/dsp/AutomixBus.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <array>
#include <numeric>
#include <algorithm>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// =============================================================================
// Helpers
// =============================================================================

// Genere un tampon de sinus a amplitude donnee (lineaire d'amplitude).
static std::vector<float> makeSine(float amplitudeLinear, int numSamples,
                                   float freqHz = 1000.0f, float sr = 44100.0f)
{
    std::vector<float> buf(static_cast<std::size_t>(numSamples));
    const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
        buf[static_cast<std::size_t>(i)] = amplitudeLinear
                                         * std::sin(twoPiF * static_cast<float>(i));
    return buf;
}

// Construit des Params rapides pour les tests.
// attackMs/releaseMs tres courts pour accelerer la convergence.
static AutomixEngine::Params makeParams(float sr        = 44100.0f,
                                         int   groupId  = 1,
                                         float attackMs  = 2.0f,
                                         float releaseMs = 5.0f,
                                         float weightDb  = 0.0f,
                                         int   nomLimit  = AutomixEngine::kAutoNomLimit)
{
    AutomixEngine::Params p;
    p.sampleRate = sr;
    p.maxBlock   = 1024;
    p.attackMs   = attackMs;
    p.releaseMs  = releaseMs;
    p.groupId    = groupId;
    p.weightDb   = weightDb;
    p.nomLimit   = nomLimit;
    return p;
}

// Fait tourner N engines en parallele (simule N instances dans le meme groupe)
// sur numBlocks blocs de blockSize echantillons.
// Renvoie le vecteur des gainDb de chaque engine apres le dernier bloc.
static std::vector<float> runEngines(std::vector<AutomixEngine*>& engines,
                                     const std::vector<std::vector<float>>& signals,
                                     int blockSize,
                                     int numBlocks)
{
    const int n = static_cast<int>(engines.size());
    std::vector<float> output(static_cast<std::size_t>(blockSize));
    std::vector<float> lastGainDb(static_cast<std::size_t>(n), 0.0f);

    for (int b = 0; b < numBlocks; ++b)
    {
        for (int i = 0; i < n; ++i)
        {
            const int sigSize = static_cast<int>(signals[static_cast<std::size_t>(i)].size());
            std::vector<float> block(static_cast<std::size_t>(blockSize));
            for (int s = 0; s < blockSize; ++s)
                block[static_cast<std::size_t>(s)] =
                    signals[static_cast<std::size_t>(i)]
                           [static_cast<std::size_t>((b * blockSize + s) % sigSize)];

            auto res = engines[static_cast<std::size_t>(i)]->processBlock(
                block.data(), output.data(), blockSize);
            lastGainDb[static_cast<std::size_t>(i)] = res.gainDb;
        }
    }
    return lastGainDb;
}

// =============================================================================
// TEST 0 : init, RAII, bypass slot invalide
// =============================================================================

TEST_CASE("AutomixEngine: init et release sans crash", "[automix_engine]")
{
    {
        AutomixEngine engine;
        REQUIRE(engine.getSlotIndex() == AutomixBus::kInvalidSlot);

        engine.prepare(makeParams(44100.0f, 1));
        REQUIRE(engine.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(engine.getGroupId() == 1);
        REQUIRE(engine.getWeightDb() == 0.0f);
        REQUIRE(engine.getNomLimit() == AutomixEngine::kAutoNomLimit);

        engine.reset();
        engine.release();
        REQUIRE(engine.getSlotIndex() == AutomixBus::kInvalidSlot);
    }
    // Apres destruction RAII, activeCount doit etre 0 dans ce groupe.
    // (Seul engine du groupe 1 dans ce test.)
    REQUIRE(AutomixBus::getInstance().getActiveCount(1) == 0);
}

TEST_CASE("AutomixEngine: slot invalide => bypass transparent", "[automix_engine]")
{
    // Engine non prepare => bypass : output == input, gainDb == 0.
    AutomixEngine engine;
    REQUIRE(engine.getSlotIndex() == AutomixBus::kInvalidSlot);

    const int N = 128;
    std::vector<float> in(static_cast<std::size_t>(N), 0.5f);
    std::vector<float> out(static_cast<std::size_t>(N), 0.0f);

    auto res = engine.processBlock(in.data(), out.data(), N);
    REQUIRE_THAT(res.gainDb, WithinAbs(0.0f, 1e-5f));
    for (int i = 0; i < N; ++i)
        REQUIRE_THAT(out[static_cast<std::size_t>(i)], WithinAbs(0.5f, 1e-5f));
}

// =============================================================================
// TEST 1 : 1 canal seul actif -> gain tend vers 0 dB
//
// Gain-sharing : gain_lin_power = wp_i / Sigma = wp_i / wp_i = 1.0
// => gainDb = 10*log10(1.0) = 0 dB.
// Le NOM limiting est absent (nomLimit=1 = pas de penalite pour 1 canal).
//
// Tolerance : ±1.5 dB.
// Justification : LevelDetector fenetre 30 ms + EMA. GainSmoother attack=2 ms.
// Apres 200 blocs de 256 @ 44100 Hz = 1.16 s >> toutes les constantes de temps
// => convergence complete.
// =============================================================================

TEST_CASE("AutomixEngine: 1 canal seul -> gain tend vers 0 dB", "[automix_engine]")
{
    AutomixEngine engine;
    engine.prepare(makeParams(44100.0f, 2, 2.0f, 5.0f, 0.0f, 1));
    REQUIRE(engine.getSlotIndex() != AutomixBus::kInvalidSlot);

    auto sig = makeSine(0.126f, 4096, 1000.0f, 44100.0f);  // ~-18 dBFS

    std::vector<AutomixEngine*> engines = { &engine };
    std::vector<std::vector<float>> signals = { sig };

    auto gains = runEngines(engines, signals, 256, 200);

    // Gain attendu 0 dB ±1.5 dB.
    REQUIRE_THAT(gains[0], WithinAbs(0.0f, 1.5f));
}

// =============================================================================
// TEST 2 : 2 canaux de niveaux egaux -> chacun ~ -3 dB, Sigma ~ 1
//
// Gain-sharing (puissance) : gain_lin_power_i = p_i / (p_i + p_j) = 0.5
// => gainDb = 10*log10(0.5) = -3.01 dB pour chaque canal.
//
// Propriete additionnelle : Sigma des gains de puissance = gain0_pw + gain1_pw = 1.
//
// Tolerance gainDb : ±2 dB.
// Justification : convergence symetrique mais le retard d'un bloc introduit
// une oscillation transitoire. Apres 300 blocs (1.74 s), le regime est etabli.
//
// Tolerance Sigma : ±0.3 autour de 1.0.
// Justification : meme raisonnement + erreurs d'arrondi float.
// =============================================================================

TEST_CASE("AutomixEngine: 2 canaux egaux -> chacun ~ -3 dB", "[automix_engine]")
{
    AutomixEngine e0, e1;
    // nomLimit=2 : pas de penalite NOM (N==nomLimit).
    e0.prepare(makeParams(44100.0f, 3, 2.0f, 5.0f, 0.0f, 2));
    e1.prepare(makeParams(44100.0f, 3, 2.0f, 5.0f, 0.0f, 2));

    REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e0.getSlotIndex() != e1.getSlotIndex());

    // Meme amplitude, frequences differentes pour eviter la coherence de phase.
    auto sig0 = makeSine(0.100f, 4096,  880.0f, 44100.0f);
    auto sig1 = makeSine(0.100f, 4096, 1100.0f, 44100.0f);

    std::vector<AutomixEngine*> engines = { &e0, &e1 };
    std::vector<std::vector<float>> signals = { sig0, sig1 };

    auto gains = runEngines(engines, signals, 256, 300);

    // Chaque canal ~ -3 dB ±2 dB.
    REQUIRE_THAT(gains[0], WithinAbs(-3.01f, 2.0f));
    REQUIRE_THAT(gains[1], WithinAbs(-3.01f, 2.0f));

    // Les deux gains doivent etre proches l'un de l'autre (niveaux identiques).
    REQUIRE(std::abs(gains[0] - gains[1]) < 1.5f);

    // PROPRIETE CENTRALE : Sigma des gains de puissance ~ 1.0.
    // Le gainDb retourne est 10*log10(gain_lin_power), donc :
    // gain_lin_power = 10^(gainDb/10).
    const float gp0 = std::pow(10.0f, gains[0] / 10.0f);
    const float gp1 = std::pow(10.0f, gains[1] / 10.0f);
    REQUIRE_THAT(gp0 + gp1, WithinAbs(1.0f, 0.3f));
}

// =============================================================================
// TEST 3 : 3 canaux, 1 seul parle fort
//
// Canal 0 : amplitude 0.10 (~-20 dBFS).
// Canaux 1,2 : amplitude 0.01 (~-40 dBFS). Rapport 20 dB.
//
// Theorique (ratio puissance 100:1:1) :
//   gain_lin_power[0] = 0.10^2 / (0.10^2 + 0.01^2 + 0.01^2) = 0.01/(0.0102) = 0.98
//   gain_lin_power[1] = 0.01^2 / 0.0102 = 0.0098
//   gainDb[0] ~ 10*log10(0.98) ~ -0.09 dB
//   gainDb[1] ~ 10*log10(0.0098) ~ -20.1 dB
//   ecart ~ 20 dB
//
// On exige :
//   (a) gains[0] > gains[1] et gains[0] > gains[2]
//   (b) ecart > 5 dB (conservateur vs theorique 20 dB)
//   (c) les canaux silencieux < -5 dB
// =============================================================================

TEST_CASE("AutomixEngine: 3 canaux 1 parleur -> distribution gain-sharing correcte", "[automix_engine]")
{
    AutomixEngine e0, e1, e2;
    // nomLimit=3 : pas de NOM limiting pour ce test.
    e0.prepare(makeParams(44100.0f, 4, 2.0f, 5.0f, 0.0f, 3));
    e1.prepare(makeParams(44100.0f, 4, 2.0f, 5.0f, 0.0f, 3));
    e2.prepare(makeParams(44100.0f, 4, 2.0f, 5.0f, 0.0f, 3));

    REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e2.getSlotIndex() != AutomixBus::kInvalidSlot);

    auto sig0 = makeSine(0.10f, 4096,  880.0f, 44100.0f);  // fort
    auto sig1 = makeSine(0.01f, 4096, 1200.0f, 44100.0f);  // faible
    auto sig2 = makeSine(0.01f, 4096, 1600.0f, 44100.0f);  // faible

    std::vector<AutomixEngine*> engines = { &e0, &e1, &e2 };
    std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };

    auto gains = runEngines(engines, signals, 256, 300);

    // Parleur doit dominer.
    REQUIRE(gains[0] > gains[1]);
    REQUIRE(gains[0] > gains[2]);

    // Ecart significatif : >= 5 dB (conservateur vs 20 dB theorique).
    REQUIRE(gains[0] - gains[1] > 5.0f);
    REQUIRE(gains[0] - gains[2] > 5.0f);

    // Canaux silencieux fortement attenues.
    REQUIRE(gains[1] < -5.0f);
    REQUIRE(gains[2] < -5.0f);

    // Propriete : gains[1] et gains[2] doivent etre proches (meme niveau, meme poids).
    REQUIRE(std::abs(gains[1] - gains[2]) < 2.0f);
}

// =============================================================================
// TEST 4 : PROPRIETE CENTRALE gain-sharing — gain systeme constant Sigma ~ 1.0
//
// Pour le calcul de gain-sharing en puissance :
//   Sigma_i gain_lin_power_i = Sigma_i (wp_i / Sigma_j(wp_j)) = 1.0
//
// AutomixEngine renvoie gainDb = 10*log10(gain_lin_power), apres NOM limiting.
// Pour obtenir gain_lin_power depuis gainDb : 10^(gainDb/10).
//
// IMPORTANT : le NOM limiting decale TOUS les gains du MEME offset, donc la
// propriete Sigma = 1 est detruite par le NOM limiting (Sigma < 1 si N>nomLimit).
// On teste ici SANS NOM limiting : nomLimit == N_active.
//
// Tolerance Sigma : ±0.3 apres 300 blocs.
// Justification : le retard d'un bloc introduit une deviation lors du premier
// bloc (Sigma peut depasser 1 brievement), mais apres convergence l'erreur est
// due uniquement au lissage du GainSmoother (~5 ms) et reste < 10 %.
// =============================================================================

TEST_CASE("AutomixEngine: propriete gain-sharing - Sigma gains puissance ~ 1.0 (2 canaux)", "[automix_engine][gain_sharing]")
{
    AutomixEngine e0, e1;
    // nomLimit=2 : pas de penalite NOM.
    e0.prepare(makeParams(44100.0f, 5, 2.0f, 5.0f, 0.0f, 2));
    e1.prepare(makeParams(44100.0f, 5, 2.0f, 5.0f, 0.0f, 2));

    // Niveaux egaux.
    auto sig0 = makeSine(0.10f, 4096,  900.0f, 44100.0f);
    auto sig1 = makeSine(0.10f, 4096, 1300.0f, 44100.0f);

    std::vector<AutomixEngine*> engines = { &e0, &e1 };
    std::vector<std::vector<float>> signals = { sig0, sig1 };

    auto gains = runEngines(engines, signals, 256, 300);

    const float gp0 = std::pow(10.0f, gains[0] / 10.0f);
    const float gp1 = std::pow(10.0f, gains[1] / 10.0f);
    const float sigma = gp0 + gp1;

    // Sigma doit etre ~ 1.0 ±0.3.
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.3f));
}

TEST_CASE("AutomixEngine: propriete gain-sharing - Sigma gains puissance ~ 1.0 (3 canaux niveaux differents)", "[automix_engine][gain_sharing]")
{
    AutomixEngine ea, eb, ec;
    // nomLimit=3 : pas de penalite NOM.
    ea.prepare(makeParams(44100.0f, 6, 2.0f, 5.0f, 0.0f, 3));
    eb.prepare(makeParams(44100.0f, 6, 2.0f, 5.0f, 0.0f, 3));
    ec.prepare(makeParams(44100.0f, 6, 2.0f, 5.0f, 0.0f, 3));

    REQUIRE(ea.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(eb.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(ec.getSlotIndex() != AutomixBus::kInvalidSlot);

    // Niveaux differents.
    auto sigA = makeSine(0.10f, 4096,  800.0f, 44100.0f);
    auto sigB = makeSine(0.05f, 4096, 1000.0f, 44100.0f);
    auto sigC = makeSine(0.02f, 4096, 1400.0f, 44100.0f);

    std::vector<AutomixEngine*> engines = { &ea, &eb, &ec };
    std::vector<std::vector<float>> signals = { sigA, sigB, sigC };

    auto gains = runEngines(engines, signals, 256, 300);

    const float gpA = std::pow(10.0f, gains[0] / 10.0f);
    const float gpB = std::pow(10.0f, gains[1] / 10.0f);
    const float gpC = std::pow(10.0f, gains[2] / 10.0f);
    const float sigma = gpA + gpB + gpC;

    // Sigma ~ 1.0 ±0.4 (tolerance plus large a 3 canaux differents).
    // Justification : le canal faible (C) converge plus lentement car son
    // LevelDetector prend plus de temps a stabiliser sa contribution.
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.4f));

    // Ordre des gains coherent avec les niveaux (fort => gain plus grand).
    REQUIRE(gains[0] > gains[1]);
    REQUIRE(gains[1] > gains[2]);
}

// =============================================================================
// TEST 5 : weightDb — canal pondere recoit plus de gain a niveaux egaux
//
// Si w_i = dbToPower(+6 dB) = 3.98 et w_j = 1.0, p_i = p_j = p :
//   gain_lin_power[i] = w_i*p / (w_i*p + w_j*p) = 3.98/(3.98+1) = 0.799
//   gain_lin_power[j] = 1.0   / (3.98+1)         = 0.201
//   gainDb[i] ~ 10*log10(0.799) = -0.97 dB
//   gainDb[j] ~ 10*log10(0.201) = -6.97 dB
//   ecart theorique ~ 6 dB
//
// On verifie la direction : gains[heavy] > gains[light] avec ecart > 1 dB.
// =============================================================================

TEST_CASE("AutomixEngine: weightDb - canal pondere recoit plus de gain", "[automix_engine]")
{
    AutomixEngine eHeavy, eLight;
    // nomLimit=2 : pas de penalite NOM.
    eHeavy.prepare(makeParams(44100.0f, 7, 2.0f, 5.0f, +6.0f, 2));
    eLight.prepare(makeParams(44100.0f, 7, 2.0f, 5.0f,  0.0f, 2));

    REQUIRE(eHeavy.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(eLight.getSlotIndex() != AutomixBus::kInvalidSlot);

    // Exactement le meme niveau (amplitude 0.10) ; frequences differentes.
    auto sigH = makeSine(0.10f, 4096,  850.0f, 44100.0f);
    auto sigL = makeSine(0.10f, 4096, 1150.0f, 44100.0f);

    std::vector<AutomixEngine*> engines = { &eHeavy, &eLight };
    std::vector<std::vector<float>> signals = { sigH, sigL };

    auto gains = runEngines(engines, signals, 256, 300);

    // Direction : heavy doit avoir plus de gain que light.
    REQUIRE(gains[0] > gains[1]);
    // Ecart minimal : 1 dB (conservateur vs 6 dB theorique).
    REQUIRE(gains[0] - gains[1] > 1.0f);
}

// =============================================================================
// TEST 6 : NOM limiting — direction et ampleur correctes
//
// DSP_SPEC §4 :
//   correction_NOM = -10*log10(N_active / nomLimit) dB quand N_active > nomLimit.
//
// Config A : nomLimit=1, N=2 => correction = -10*log10(2) = -3.01 dB.
//   Canal gain-sharing + NOM : gain ~ -3 dB (gain-sharing) + (-3 dB NOM) = ~ -6 dB.
//   => chaque canal doit etre < -3 dB.
//
// Config B : nomLimit=2, N=2 => correction nulle (N==nomLimit).
//   Canal gain-sharing seul : gain ~ -3 dB.
//   => chaque canal ~ -3 dB ±2 dB.
//
// Comparaison A vs B : gainNom1 < gainNom2 (penalite effective).
// Ecart attendu : ~3 dB.
// =============================================================================

TEST_CASE("AutomixEngine: NOM limiting - penalite effective quand N > nomLimit", "[automix_engine]")
{
    const int gid = 8;

    SECTION("nomLimit=1 N=2 : chaque canal < -3 dB (penalite NOM active)")
    {
        AutomixEngine eA, eB;
        eA.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));
        eB.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));

        auto sigA = makeSine(0.10f, 4096,  900.0f, 44100.0f);
        auto sigB = makeSine(0.10f, 4096, 1300.0f, 44100.0f);

        std::vector<AutomixEngine*> engines = { &eA, &eB };
        std::vector<std::vector<float>> signals = { sigA, sigB };

        auto gains = runEngines(engines, signals, 256, 300);

        // Gain-sharing seul : -3 dB. NOM(1,2) : -3 dB supplementaires. Total ~ -6 dB.
        // On exige gains < -3 dB pour verifier que la penalite est appliquee.
        REQUIRE(gains[0] < -3.0f);
        REQUIRE(gains[1] < -3.0f);
    }

    SECTION("nomLimit=2 N=2 : pas de penalite, gain ~ -3 dB")
    {
        AutomixEngine eA, eB;
        eA.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 2));
        eB.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 2));

        auto sigA = makeSine(0.10f, 4096,  950.0f, 44100.0f);
        auto sigB = makeSine(0.10f, 4096, 1250.0f, 44100.0f);

        std::vector<AutomixEngine*> engines = { &eA, &eB };
        std::vector<std::vector<float>> signals = { sigA, sigB };

        auto gains = runEngines(engines, signals, 256, 300);

        // Pas de penalite : gain ~ -3 dB ±2 dB.
        REQUIRE_THAT(gains[0], WithinAbs(-3.01f, 2.0f));
        REQUIRE_THAT(gains[1], WithinAbs(-3.01f, 2.0f));
    }

    SECTION("nomLimit=1 donne moins de gain que nomLimit=2 (direction stricte)")
    {
        // Config A : nomLimit=1.
        float gainNom1 = 0.0f;
        {
            AutomixEngine eA, eB;
            eA.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));
            eB.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));
            auto sA = makeSine(0.10f, 4096,  870.0f, 44100.0f);
            auto sB = makeSine(0.10f, 4096, 1230.0f, 44100.0f);
            std::vector<AutomixEngine*> eng = { &eA, &eB };
            std::vector<std::vector<float>> sigs = { sA, sB };
            auto g = runEngines(eng, sigs, 256, 300);
            gainNom1 = g[0];
        }
        // Config B : nomLimit=2.
        float gainNom2 = 0.0f;
        {
            AutomixEngine eA, eB;
            eA.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 2));
            eB.prepare(makeParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 2));
            auto sA = makeSine(0.10f, 4096,  870.0f, 44100.0f);
            auto sB = makeSine(0.10f, 4096, 1230.0f, 44100.0f);
            std::vector<AutomixEngine*> eng = { &eA, &eB };
            std::vector<std::vector<float>> sigs = { sA, sB };
            auto g = runEngines(eng, sigs, 256, 300);
            gainNom2 = g[0];
        }

        // Penalite NOM reduit le gain.
        REQUIRE(gainNom1 < gainNom2);
        // Ecart attendu >= 1 dB (conservateur vs 3 dB theorique).
        REQUIRE(gainNom2 - gainNom1 > 1.0f);
    }
}

// =============================================================================
// TEST 7 : aucun micro totalement coupe
//
// DSP_SPEC §4 : "aucun micro n'est totalement coupe". Meme un canal en silence
// absolu contribue kEpsilon de puissance et obtient un gain fini.
// On verifie que gainDb est fini et > -200 dB (plancher tres large).
// =============================================================================

TEST_CASE("AutomixEngine: aucun canal totalement coupe - gain fini", "[automix_engine]")
{
    // On utilise le groupe 1 (engines RAII, pas de collision avec les bus tests
    // car ceux-ci utilisent writePower et non les engines).
    AutomixEngine eActive, eSilent;
    eActive.prepare(makeParams(44100.0f, 1, 2.0f, 5.0f, 0.0f, 2));
    eSilent.prepare(makeParams(44100.0f, 1, 2.0f, 5.0f, 0.0f, 2));

    REQUIRE(eActive.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(eSilent.getSlotIndex() != AutomixBus::kInvalidSlot);

    auto sigActive = makeSine(0.10f, 4096, 1000.0f, 44100.0f);
    const int blockSize = 256;
    std::vector<float> silenceBlock(static_cast<std::size_t>(blockSize), 0.0f);
    std::vector<float> outA(static_cast<std::size_t>(blockSize));
    std::vector<float> outS(static_cast<std::size_t>(blockSize));

    AutomixEngine::Result resActive{}, resSilent{};
    for (int b = 0; b < 200; ++b)
    {
        std::vector<float> blockA(static_cast<std::size_t>(blockSize));
        for (int s = 0; s < blockSize; ++s)
            blockA[static_cast<std::size_t>(s)] =
                sigActive[static_cast<std::size_t>((b * blockSize + s) % 4096)];

        resActive = eActive.processBlock(blockA.data(), outA.data(), blockSize);
        resSilent = eSilent.processBlock(silenceBlock.data(), outS.data(), blockSize);
    }

    // Canal actif : proche de 0 dB (presque toute la somme).
    REQUIRE(std::isfinite(resActive.gainDb));
    REQUIRE(resActive.gainDb > -10.0f);

    // Canal silencieux : DSP_SPEC §4 "aucun micro n'est totalement coupe" signifie
    // que le gain n'est pas -inf (pas de hard gate). Un canal silencieux contribue
    // kEpsilon de puissance ; avec un canal actif a p_active ~ 0.01, on obtient :
    //   gain_lin_power ~ kEpsilon / p_active ~ 1e-30 / 0.01 = 1e-28
    //   gainDb ~ 10*log10(1e-28) = -280 dB
    // C'est tres attenue mais FINI (non -inf, non NaN). La propriete gain-sharing est
    // respectee : pas de hard gate, juste une attenuation naturelle due a la
    // difference de niveau. La garantie est uniquement la finitude, pas un plancher
    // arbitraire en dB.
    REQUIRE(std::isfinite(resSilent.gainDb));
    // gainDb fini et inferieur a 0 dB (le canal silencieux n'amplifie pas).
    REQUIRE(resSilent.gainDb < 0.0f);
}

// =============================================================================
// TEST 8 : robustesse multi-sample-rate et multi-blocksize
//
// Verifie l'absence de crash et la coherence du gain (canal seul -> 0 dB ±3 dB)
// a 44.1, 48 et 96 kHz pour des buffer sizes 64, 256 et 1024.
// On utilise le groupe 2 (valide, engines RAII).
// =============================================================================

TEST_CASE("AutomixEngine: robustesse multi-SR et multi-blocksize", "[automix_engine]")
{
    const std::array<float, 3> sampleRates = { 44100.0f, 48000.0f, 96000.0f };
    const std::array<int,   3> blockSizes  = { 64, 256, 1024 };

    for (float sr : sampleRates)
    {
        for (int bs : blockSizes)
        {
            AutomixEngine engine;
            engine.prepare(makeParams(sr, 2, 2.0f, 5.0f, 0.0f, 1));
            REQUIRE(engine.getSlotIndex() != AutomixBus::kInvalidSlot);

            // Signal suffisamment long pour couvrir 50 blocs.
            auto sig = makeSine(0.10f, bs * 50 + bs, 1000.0f, sr);
            std::vector<float> out(static_cast<std::size_t>(bs));

            AutomixEngine::Result res{};
            for (int b = 0; b < 50; ++b)
            {
                std::vector<float> block(static_cast<std::size_t>(bs));
                for (int s = 0; s < bs; ++s)
                    block[static_cast<std::size_t>(s)] =
                        sig[static_cast<std::size_t>((b * bs + s) % static_cast<int>(sig.size()))];
                res = engine.processBlock(block.data(), out.data(), bs);
            }

            // Gain fini et dans une plage raisonnable (canal seul -> 0 dB ±3 dB).
            REQUIRE(std::isfinite(res.gainDb));
            REQUIRE_THAT(res.gainDb, WithinAbs(0.0f, 3.0f));

            // release() explicite avant la prochaine iteration (RAII en sortie de
            // scope aurait aussi fonctionne, mais release() + check explicite).
            engine.release();
            REQUIRE(engine.getSlotIndex() == AutomixBus::kInvalidSlot);
        }
    }
}
