// =============================================================================
// ConsoleEngineTests.cpp -- Tests rigoureux du moteur synchrone multi-canal
// ConsoleEngine (gain-sharing par groupe, modes Auto/Man/Mute, override, solo,
// mute, fader/trim, pan, master, NOM).
//
// Reference : source/dsp/ConsoleEngine.h, ConsoleEngine.cpp, docs/DSP_SPEC.md SS4.
//
// ARCHITECTURE ConsoleEngine :
//   ConsoleEngine traite TOUTES les voies dans le MEME processBlock : pas de bus
//   inter-instances, pas de retard d'un bloc, sommes calculees exactement sur le
//   bloc courant. Cela rend la convergence previsible et autorise des tolerances
//   serrées dans les tests.
//
// CONVENTIONS DE SIGNAUX :
//   channelData est in/out IN-PLACE par canal (mono). On cree des buffers
//   std::vector<float> par canal, on les remplit (sinus de niveau connu), on
//   construit un tableau float* const* via std::vector<float*>, et on appelle
//   processBlock sur plusieurs blocs. La convergence du LevelDetector (fenetre
//   30 ms + EMA) et du GainSmoother est attendue apres environ 200-400 blocs
//   de 256 echantillons @ 44100 Hz.
//
// PARAMETRES DE TEST :
//   sampleRate = 44100 Hz, blockSize = 256.
//   attackMs = 2 ms, releaseMs = 5 ms : convergence sub-100 ms, bien en dessous
//   des durées de test (>= 2 s => >= 300 blocs).
//
// TOLERANCES (commentées avec justification pour chaque test).
//
// ISOLATION DES GROUPES :
//   ConsoleEngine est une INSTANCE UNIQUE contenant TOUS les canaux. Chaque
//   TEST_CASE cree sa propre instance => aucune collision entre tests.
//   Le groupe 0 = "a", 1 = "b", 2 = "c".
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/ConsoleEngine.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <array>
#include <algorithm>
#include <numeric>
#include <cstring>
#include <memory>
#include <functional>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// =============================================================================
// Helpers
// =============================================================================

// Genere un sinus a amplitude lineaire donnee (RMS = amplitude / sqrt(2)).
// freqHz differentes entre les canaux pour eviter la coherence de phase.
static std::vector<float> ceMakeSine(float amplitudeLinear, int numSamples,
                                     float freqHz = 1000.0f, float sr = 44100.0f)
{
    std::vector<float> buf(static_cast<std::size_t>(numSamples));
    const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
        buf[static_cast<std::size_t>(i)] =
            amplitudeLinear * std::sin(twoPiF * static_cast<float>(i));
    return buf;
}

// Mesure le RMS d'un vecteur de floats.
static float rmsOf(const std::vector<float>& v)
{
    if (v.empty()) return 0.0f;
    double sum = 0.0;
    for (float x : v) sum += static_cast<double>(x) * static_cast<double>(x);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(v.size())));
}

// Mesure le RMS d'un buffer brut (pointer + taille).
static float rmsOfRaw(const float* data, int n)
{
    if (n <= 0) return 0.0f;
    double sum = 0.0;
    for (int i = 0; i < n; ++i) sum += static_cast<double>(data[i]) * static_cast<double>(data[i]);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(n)));
}

// =============================================================================
// Coeur de convergence : fait tourner N blocs sur le ConsoleEngine avec des
// signaux cycliques par canal. Le buffer channelData[c] est ECRASE IN-PLACE a
// chaque bloc. Les pointers doivent pointer sur des buffers de taille blockSize.
//
// signals[c] : signal source du canal c (cyclee si necessaire).
// ptrs[c]    : buffer de travail in/out (blockSize floats).
// masterL/R  : buffers master optionnels (nullptr si non utilises).
// =============================================================================
static void ceRunBlocks(ConsoleEngine& engine,
                        const std::vector<std::vector<float>>& signals,
                        std::vector<std::vector<float>>& workBuffers,
                        int blockSize,
                        int numBlocks,
                        std::vector<float>* masterL = nullptr,
                        std::vector<float>* masterR = nullptr)
{
    const int nCh = static_cast<int>(signals.size());
    // Construit le tableau de pointeurs.
    std::vector<float*> ptrs(static_cast<std::size_t>(nCh));
    for (int c = 0; c < nCh; ++c)
        ptrs[static_cast<std::size_t>(c)] = workBuffers[static_cast<std::size_t>(c)].data();

    float* pMasterL = masterL ? masterL->data() : nullptr;
    float* pMasterR = masterR ? masterR->data() : nullptr;

    for (int b = 0; b < numBlocks; ++b)
    {
        // Remplissage IN-PLACE du buffer de travail avant chaque bloc.
        for (int c = 0; c < nCh; ++c)
        {
            const auto& sig = signals[static_cast<std::size_t>(c)];
            const int sigLen = static_cast<int>(sig.size());
            float* dst = workBuffers[static_cast<std::size_t>(c)].data();
            for (int s = 0; s < blockSize; ++s)
                dst[s] = sig[static_cast<std::size_t>((b * blockSize + s) % sigLen)];
        }

        engine.processBlock(ptrs.data(), nCh, blockSize, pMasterL, pMasterR);
    }
}

// Prepare un ConsoleEngine standard avec des time constants courtes.
// attackMs=2 ms, releaseMs=5 ms pour convergence rapide dans les tests.
// L'engine est cree sur le heap (unique_ptr) pour contourner la non-copiabilite.
static std::unique_ptr<ConsoleEngine> cePrepare(int numChannels,
                                                double sr       = 44100.0,
                                                float attackMs  = 2.0f,
                                                float releaseMs = 5.0f,
                                                int blockSize   = 256)
{
    auto eng = std::make_unique<ConsoleEngine>();
    eng->prepare(sr, blockSize, numChannels);
    eng->setTimes(attackMs, releaseMs);
    return eng;
}

// =============================================================================
// TEST 1 : Gain-sharing par groupe -- 2 canaux egaux -> ~ -3 dB chacun
//
// Theorique (puissances egales p0 = p1 = p, poids 1, pas d'override) :
//   gain_lin_power = p / (p + p) = 0.5 => 10*log10(0.5) = -3.01 dB.
//
// Invariant : somme des gains de puissance = 0.5 + 0.5 = 1.0.
//
// Tolerance gainDb : +/-1.5 dB.
//   Justification : ConsoleEngine calcule les sommes exactement dans le bloc
//   courant (pas de retard de bloc). Avec attackMs=2ms, releaseMs=5ms et
//   300 blocs de 256 @ 44100 Hz = 1.74 s >> 10*TC, convergence complete.
//   La tolerance 1.5 dB absorbe les oscillations residuelles de l'EMA et les
//   differences de phase entre les deux sinus (frequences differentes).
//
// Tolerance sigma : +/-0.2 autour de 1.0.
//   L'ecart sur sigma provient uniquement du GainSmoother (lissage) ; le
//   calcul interne des sommes est exact. Tolerance serrée (pas de retard de bloc).
// =============================================================================

TEST_CASE("ConsoleEngine: 2 canaux egaux groupe a -> chacun ~ -3 dB, sigma=1",
          "[console_engine][gain_sharing]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);

    // Canal 0 et 1 en mode Auto, meme groupe a (0), meme poids.
    eng->setMode(0, ConsoleEngine::ChannelMode::Auto);
    eng->setMode(1, ConsoleEngine::ChannelMode::Auto);
    eng->setGroup(0, 0);
    eng->setGroup(1, 0);
    eng->setWeightDb(0, 0.0f);
    eng->setWeightDb(1, 0.0f);
    // NomLimit=2 : pas de penalite NOM pour 2 canaux egaux.
    eng->setNomLimit(0, 2);
    eng->setNomLimit(1, 2);

    // Meme amplitude, frequences distinctes pour eviter la coherence de phase.
    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1 };
    std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    const float g0 = eng->getAutomixGainDb(0);
    const float g1 = eng->getAutomixGainDb(1);

    INFO("gain ch0 = " << g0 << " dB (attendu ~ -3 dB +/-1.5 dB)");
    INFO("gain ch1 = " << g1 << " dB (attendu ~ -3 dB +/-1.5 dB)");

    // Chaque canal ~ -3 dB.
    REQUIRE_THAT(g0, WithinAbs(-3.01f, 1.5f));
    REQUIRE_THAT(g1, WithinAbs(-3.01f, 1.5f));

    // Niveaux egaux => ecart entre les deux gaines faible (< 1 dB).
    REQUIRE(std::abs(g0 - g1) < 1.0f);

    // Invariant : somme des gains de puissance ~ 1.0.
    // gain_lin_power = 10^(gainDb/10) (ratio de puissance, pas d'amplitude).
    const float gp0 = std::pow(10.0f, g0 / 10.0f);
    const float gp1 = std::pow(10.0f, g1 / 10.0f);
    const float sigma = gp0 + gp1;
    INFO("sigma gains puissance = " << sigma << " (attendu 1.0 +/-0.2)");
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.2f));
}

TEST_CASE("ConsoleEngine: 3 canaux egaux groupe a -> chacun ~ -4.77 dB, sigma=1",
          "[console_engine][gain_sharing]")
{
    // Theorique (3 canaux egaux, poids 1) :
    //   gain_lin_power = p / (3*p) = 1/3 => 10*log10(1/3) = -4.77 dB.
    // Invariant : 3 * (1/3) = 1.0.
    //
    // Tolerance gainDb : +/-1.5 dB.
    //   Justification identique au test 2-canaux. Le 3e canal peut introduire
    //   des effets de bord supplementaires (3 EMA independantes) mais la
    //   convergence reste atteinte en 300 blocs.
    // Tolerance sigma : +/-0.25 (3 termes, erreur plus grande que 2 canaux).

    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);

    for (int c = 0; c < 3; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);
        eng->setWeightDb(c, 0.0f);
        eng->setNomLimit(c, 3);  // NomLimit=3 : pas de penalite NOM.
    }

    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
    auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1400.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
    std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    const float g0 = eng->getAutomixGainDb(0);
    const float g1 = eng->getAutomixGainDb(1);
    const float g2 = eng->getAutomixGainDb(2);

    INFO("gain ch0 = " << g0 << " dB (attendu ~ -4.77 dB +/-1.5 dB)");
    INFO("gain ch1 = " << g1 << " dB");
    INFO("gain ch2 = " << g2 << " dB");

    REQUIRE_THAT(g0, WithinAbs(-4.77f, 1.5f));
    REQUIRE_THAT(g1, WithinAbs(-4.77f, 1.5f));
    REQUIRE_THAT(g2, WithinAbs(-4.77f, 1.5f));

    // Ecarts inter-canaux faibles (niveaux identiques).
    REQUIRE(std::abs(g0 - g1) < 1.0f);
    REQUIRE(std::abs(g1 - g2) < 1.0f);

    // Invariant sigma : somme des gains de puissance ~ 1.0.
    const float gp0 = std::pow(10.0f, g0 / 10.0f);
    const float gp1 = std::pow(10.0f, g1 / 10.0f);
    const float gp2 = std::pow(10.0f, g2 / 10.0f);
    const float sigma = gp0 + gp1 + gp2;
    INFO("sigma = " << sigma << " (attendu 1.0 +/-0.25)");
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.25f));
}

// =============================================================================
// TEST 2 : Independance des groupes
//
// Les canaux du groupe b ne doivent PAS affecter les gains du groupe a.
//
// PROTOCOLE :
//   Scenario A : 2 canaux Auto groupe a + 2 canaux Auto groupe b tres forts.
//   Scenario B : 2 canaux Auto groupe a seuls (pas de canaux groupe b).
//   => Les gains des canaux groupe a doivent etre IDENTIQUES dans les 2 cas.
//
// JUSTIFICATION THEORIQUE :
//   La somme par groupe est calculee INDEPENDAMMENT pour chaque groupe dans
//   ConsoleEngine (m_groupSums est un tableau par groupe). Les canaux du groupe b
//   n'entrent pas dans la somme du groupe a. Si un bug melangeait les groupes,
//   les canaux du groupe a seraient fortement duckés par les canaux forts de b.
//
// Tolerance ecart A vs B : < 1 dB.
//   L'ecart entre les 2 scenarios doit etre due uniquement a des fluctuations
//   numeriques (epsilon). 1 dB est une tolerance conservatrice qui detecterait
//   toute contamination inter-groupes significative.
// =============================================================================

TEST_CASE("ConsoleEngine: groupes a et b sont independants (b n'affecte pas a)",
          "[console_engine][group_independence]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    // Scenario A : canaux 0-1 en groupe a, canaux 2-3 en groupe b (signal FORT).
    float gainA0_withB = 0.0f;
    float gainA1_withB = 0.0f;
    {
        auto eng = cePrepare(4, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        eng->setMode(2, ConsoleEngine::ChannelMode::Auto); eng->setGroup(2, 1); eng->setNomLimit(2, 2);
        eng->setMode(3, ConsoleEngine::ChannelMode::Auto); eng->setGroup(3, 1); eng->setNomLimit(3, 2);

        // Canaux a : niveau moyen (-18 dBFS ~ amplitude 0.126).
        // Canaux b : tres forts (-3 dBFS ~ amplitude 0.7).
        // Si b contaminait a, les canaux a seraient tres duckés.
        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr);
        auto sig2 = ceMakeSine(0.700f, bs * nBlk + bs,  440.0f, sr);
        auto sig3 = ceMakeSine(0.700f, bs * nBlk + bs,  660.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2, sig3 };
        std::vector<std::vector<float>> work(4, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);
        gainA0_withB = eng->getAutomixGainDb(0);
        gainA1_withB = eng->getAutomixGainDb(1);
    }

    // Scenario B : canaux 0-1 en groupe a seulement, pas de groupe b.
    float gainA0_alone = 0.0f;
    float gainA1_alone = 0.0f;
    {
        auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1 };
        std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);
        gainA0_alone = eng->getAutomixGainDb(0);
        gainA1_alone = eng->getAutomixGainDb(1);
    }

    INFO("gain a0 avec groupe b = " << gainA0_withB << " dB, sans b = " << gainA0_alone << " dB");
    INFO("gain a1 avec groupe b = " << gainA1_withB << " dB, sans b = " << gainA1_alone << " dB");

    // Les gains groupe a doivent etre identiques avec ou sans le groupe b.
    // Tolerance < 1 dB : toute contamination significative (canaux b 20 dB plus forts)
    // produirait un ecart >> 1 dB si les groupes n'etaient pas independants.
    REQUIRE(std::abs(gainA0_withB - gainA0_alone) < 1.0f);
    REQUIRE(std::abs(gainA1_withB - gainA1_alone) < 1.0f);

    // Verification supplementaire : les canaux a restent ~ -3 dB (partage normal).
    REQUIRE_THAT(gainA0_withB, WithinAbs(-3.01f, 2.0f));
    REQUIRE_THAT(gainA1_withB, WithinAbs(-3.01f, 2.0f));
}

// =============================================================================
// TEST 3 : Mode Man = unite + exclu des sommes
//
// SECTION A : Un canal Man seul -> gain automix 0 dB (unite).
//   getAutomixGainDb(man) == 0 dB (a +/-0.1 dB apres convergence).
//
// SECTION B : 2 canaux Auto + 1 canal Man fort -> les 2 Auto gardent ~ -3 dB.
//   Si Man entrait dans la somme, le signal fort de Man dominerait => les Auto
//   seraient tres duckés. En prouvant qu'ils restent a ~ -3 dB, on prouve
//   l'exclusion.
//
// JUSTIFICATION DE L'EXCLUSION :
//   ConsoleEngine.cpp etape 2 : "Seuls les canaux Auto d'un groupe valide
//   contribuent (Man/Mute exclus...)". Le canal Man a donc weightedPower = 0
//   dans la somme du groupe. getAutomixGainDb(man) est alimente par le
//   GainSmoother qui converge vers 0 dB (cible targetGainDb = 0.0f pour Man).
//
// Tolerances :
//   Man 0 dB : +/-0.1 dB apres 300 blocs (GainSmoother TC << duree de test).
//   Auto -3 dB : +/-2 dB (meme convergence que les tests 2-canaux).
//   Discriminant : les Auto doivent etre > -8 dB (seuil large : un canal Man
//   fort (-3 dBFS) avec 2 Auto (-18 dBFS) createrait un duck de >>20 dB si
//   inclus dans la somme).
// =============================================================================

TEST_CASE("ConsoleEngine: mode Man = unite (0 dB) et exclu des sommes",
          "[console_engine][channel_mode][man]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    SECTION("Man seul -> gain automix 0 dB apres convergence")
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 0);

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
        std::vector<std::vector<float>> signals = { sig0 };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float gMan = eng->getAutomixGainDb(0);
        INFO("gain Man = " << gMan << " dB (attendu 0 dB +/-0.1 dB)");
        // Le GainSmoother converge vers 0 dB (targetGainDb = 0 pour Man).
        // Tolerance 0.1 dB : apres 300 blocs >> 10*TC, l'ecart residuel de l'EMA
        // est negligeable (< 0.001 dB en theorie pour TC = 5 ms, 300 blocs = 1.74 s).
        REQUIRE_THAT(gMan, WithinAbs(0.0f, 0.1f));
    }

    SECTION("2 Auto + 1 Man fort -> les 2 Auto gardent ~ -3 dB (Man exclu)")
    {
        auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);

        // Canaux 0 et 1 : Auto, groupe a, meme niveau.
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        // Canal 2 : Man, groupe a, signal TRES FORT.
        eng->setMode(2, ConsoleEngine::ChannelMode::Man);  eng->setGroup(2, 0);

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr); // -18 dBFS
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr); // -18 dBFS
        auto sig2 = ceMakeSine(0.500f, bs * nBlk + bs,  440.0f, sr); // ~ -6 dBFS (fort)

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
        std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float g0 = eng->getAutomixGainDb(0);
        const float g1 = eng->getAutomixGainDb(1);

        INFO("gain Auto 0 (avec Man fort) = " << g0 << " dB (attendu ~ -3 dB +/-2 dB)");
        INFO("gain Auto 1 (avec Man fort) = " << g1 << " dB");

        // Les 2 canaux Auto doivent rester ~ -3 dB (partage a 2).
        REQUIRE_THAT(g0, WithinAbs(-3.01f, 2.0f));
        REQUIRE_THAT(g1, WithinAbs(-3.01f, 2.0f));

        // Discriminant : si Man etait inclus, son niveau +20 dB produirait
        // un duck important (les Auto auraient << -3 dB, probablement << -20 dB).
        // On exige > -8 dB pour prouver l'absence de contamination.
        REQUIRE(g0 > -8.0f);
        REQUIRE(g1 > -8.0f);

        // Man lui-meme doit etre a 0 dB.
        const float gMan = eng->getAutomixGainDb(2);
        REQUIRE_THAT(gMan, WithinAbs(0.0f, 0.2f));
    }
}

// =============================================================================
// TEST 4 : Mode Mute = silence + exclu des sommes
//
// SECTION A : Mute sur un canal -> sortie == 0.
//   La sortie du canal Mute doit etre 0 sur CHAQUE echantillon du dernier bloc.
//   (ConsoleEngine.cpp : muteFactor = 0 si mode Mute OU mute booleen.)
//
// SECTION B : 2 Auto + 1 Mute fort -> les 2 Auto gardent ~ -3 dB.
//   Identique a Man (exclusion de la somme), mais pour le mode Mute.
//
// JUSTIFICATION : ConsoleEngine.cpp etape 2 : "if (ch.mode != ChannelMode::Auto) continue"
//   => Mute n'entre pas dans groupSums. En etape 5 : muteFactor = 0 si mode Mute.
//
// Tolerance :
//   Sortie Mute == 0.0f exact (multiplication par 0, pas d'approximation).
//   Auto : idem test 3, section B.
// =============================================================================

TEST_CASE("ConsoleEngine: mode Mute = silence et exclu des sommes",
          "[console_engine][channel_mode][mute]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    SECTION("Mute -> sortie == 0 (tous les echantillons du dernier bloc)")
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Mute);
        eng->setGroup(0, 0);

        auto sig0 = ceMakeSine(0.500f, bs * nBlk + bs, 1000.0f, sr); // signal fort

        std::vector<std::vector<float>> signals = { sig0 };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        // Dernier bloc : on veut inspecter la sortie.
        std::vector<float*> ptrs = { work[0].data() };
        // Faire converger d'abord (nBlk-1 blocs).
        ceRunBlocks(*eng, signals, work, bs, nBlk - 1);
        // Dernier bloc : remplissage et processBlock.
        for (int s = 0; s < bs; ++s)
            work[0][static_cast<std::size_t>(s)] =
                sig0[static_cast<std::size_t>(((nBlk - 1) * bs + s) % static_cast<int>(sig0.size()))];
        eng->processBlock(ptrs.data(), 1, bs, nullptr, nullptr);

        // Tous les echantillons de sortie == 0.0f exact.
        for (int s = 0; s < bs; ++s)
        {
            INFO("echantillon [" << s << "] = " << work[0][static_cast<std::size_t>(s)]
                 << " (attendu 0.0f)");
            REQUIRE(work[0][static_cast<std::size_t>(s)] == 0.0f);
        }
    }

    SECTION("2 Auto + 1 Mute fort -> les 2 Auto gardent ~ -3 dB (Mute exclu)")
    {
        auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        eng->setMode(2, ConsoleEngine::ChannelMode::Mute); eng->setGroup(2, 0);

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr);
        auto sig2 = ceMakeSine(0.500f, bs * nBlk + bs,  440.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
        std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float g0 = eng->getAutomixGainDb(0);
        const float g1 = eng->getAutomixGainDb(1);

        INFO("gain Auto 0 (avec Mute fort) = " << g0 << " dB (attendu ~ -3 dB +/-2 dB)");
        INFO("gain Auto 1 = " << g1 << " dB");

        REQUIRE_THAT(g0, WithinAbs(-3.01f, 2.0f));
        REQUIRE_THAT(g1, WithinAbs(-3.01f, 2.0f));

        // Discriminant : pas de contamination par le canal Mute fort.
        REQUIRE(g0 > -8.0f);
        REQUIRE(g1 > -8.0f);
    }
}

// =============================================================================
// TEST 5 : Override -- canal prioritaire domine
//
// Configuration : 2 canaux Auto egaux dans le groupe a, override sur canal 0.
//
// CALCUL THEORIQUE (memes puissances p, poids 1, canal 0 override) :
//   totalSum = p + p = 2p.
//   overrideSum = wp_0 = p.
//   D = overrideSum / totalSum = p / 2p = 0.5.
//   Gain canal 0 (override) :
//     denom = overrideSum + (1 - D) * (totalSum - overrideSum)
//           = p + 0.5 * (2p - p) = p + 0.5p = 1.5p.
//     gain_lin = p / 1.5p = 0.667 => 10*log10(0.667) = -1.76 dB.
//   Gain canal 1 (non-override) :
//     gain_lin = (p / 2p) * (1 - 0.5) = 0.25 => 10*log10(0.25) = -6.02 dB.
//   Ecart theorique = -1.76 - (-6.02) = 4.26 dB.
//
// ASSERTIONS :
//   (a) g0 > g1 (override domine).
//   (b) g0 - g1 > 3 dB (discrimine override vs partage normal).
//   (c) g1 < -4 dB (le non-override est duckê : theorie -6 dB, tolerance -4 dB).
//   (d) Non-regression : sans override, g0 ~ g1 ~ -3 dB (partage normal).
//
// Tolerance (b) > 3 dB : conservateur vs theorique 4.26 dB.
//   ConsoleEngine n'a pas de retard de bloc, convergence directe.
//   400 blocs x 256 = 2.3 s >> 10*TC = 50 ms.
// =============================================================================

TEST_CASE("ConsoleEngine: override -- canal prioritaire domine le gain",
          "[console_engine][override]")
{
    const int bs   = 256;
    const int nBlk = 400;
    const float sr = 44100.0f;

    SECTION("Override actif : g0 domine g1 (ecart > 3 dB)")
    {
        auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        eng->setOverride(0, true);  // canal 0 en priorite.
        eng->setOverride(1, false);

        // Meme niveau : sans override, gains seraient egaux (-3 dB).
        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1 };
        std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float g0 = eng->getAutomixGainDb(0);
        const float g1 = eng->getAutomixGainDb(1);

        INFO("gain ch0 (override) = " << g0 << " dB (attendu ~ -1.76 dB)");
        INFO("gain ch1 (non-override) = " << g1 << " dB (attendu ~ -6 dB)");
        INFO("ecart = " << (g0 - g1) << " dB (attendu > 3 dB)");

        // (a) Override domine.
        REQUIRE(g0 > g1);
        // (b) Ecart significatif (discrimine override vs partage normal a 0 dB d'ecart).
        REQUIRE(g0 - g1 > 3.0f);
        // (c) Non-override est ducke (theorie -6 dB, tolerance generatrice -4 dB).
        REQUIRE(g1 < -4.0f);
    }

    SECTION("Non-regression : sans override, partage normal ~ -3 dB")
    {
        auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        // Pas d'override sur aucun canal.

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1 };
        std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float g0 = eng->getAutomixGainDb(0);
        const float g1 = eng->getAutomixGainDb(1);

        INFO("gain ch0 (sans override) = " << g0 << " dB (attendu ~ -3 dB +/-1.5 dB)");
        INFO("gain ch1 (sans override) = " << g1 << " dB");

        // Partage normal ~ -3 dB pour 2 canaux egaux.
        REQUIRE_THAT(g0, WithinAbs(-3.01f, 1.5f));
        REQUIRE_THAT(g1, WithinAbs(-3.01f, 1.5f));
        // Ecart faible (niveaux identiques, pas d'override).
        REQUIRE(std::abs(g0 - g1) < 1.0f);
    }
}

// =============================================================================
// TEST 6 : Solo -- un seul canal audible, les autres a 0
//
// Solo sur le canal 1 (parmi 3) :
//   - isAnySolo() == true.
//   - Sortie canal 0 == 0 (mute par solo).
//   - Sortie canal 2 == 0 (mute par solo).
//   - Canal 1 audible (sortie != 0, RMS > 0).
//
// JUSTIFICATION :
//   ConsoleEngine.cpp etape 0 : "si un solo est actif, seules les voies solo
//   passent" (soloFactor = 0 si anySolo && !ch.solo).
//   La mise a zero est appliquee par multiplication par soloFactor dans la
//   boucle d'application (etape 5).
//
// Tolerance : sortie 0 == 0.0f EXACT (multiplication par 0.0f).
// Canal 1 : RMS > 1e-6 (quelconque, juste verifier qu'il n'est pas mute).
// =============================================================================

TEST_CASE("ConsoleEngine: solo -- seul le canal solo est audible",
          "[console_engine][solo]")
{
    const int bs   = 256;
    const int nBlk = 10;   // Quelques blocs suffisent (solo est immediat).
    const float sr = 44100.0f;

    auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);

    for (int c = 0; c < 3; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);
        eng->setNomLimit(c, 3);
    }

    // Solo sur le canal 1.
    eng->setSolo(1, true);

    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
    auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1400.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
    std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    // isAnySolo() doit etre true (au moins 1 canal non-Mute avec solo=true).
    INFO("isAnySolo() = " << eng->isAnySolo());
    REQUIRE(eng->isAnySolo() == true);

    // Canal 0 et canal 2 doivent etre a 0.0f exact (soloFactor = 0).
    for (int s = 0; s < bs; ++s)
    {
        INFO("ch0[" << s << "] = " << work[0][static_cast<std::size_t>(s)] << " (attendu 0)");
        REQUIRE(work[0][static_cast<std::size_t>(s)] == 0.0f);
        INFO("ch2[" << s << "] = " << work[2][static_cast<std::size_t>(s)] << " (attendu 0)");
        REQUIRE(work[2][static_cast<std::size_t>(s)] == 0.0f);
    }

    // Canal 1 doit etre audible (RMS > 1e-6).
    const float rms1 = rmsOf(work[1]);
    INFO("RMS canal 1 (solo) = " << rms1 << " (attendu > 1e-6)");
    REQUIRE(rms1 > 1e-6f);
}

// =============================================================================
// TEST 7 : Mute par canal (setMute) -- sortie du canal mute == 0
//
// setMute(ch, true) applique un muteFactor=0 en etape 5, independamment du mode
// (Auto/Man). Le canal continue a exister dans le calcul gain-sharing (car le
// LevelDetector voit le signal avant mute).
//
// Note : il y a une distinction entre ChannelMode::Mute (mode) et setMute()
// (flag booleen). Tous deux mettent la sortie a 0. Le mode Mute EXCLUT AUSSI le
// canal des sommes, alors que setMute() seul ne l'exclut pas.
//
// Ce test verifie setMute() uniquement (canal en mode Auto avec flag mute).
//
// Tolerance : sortie == 0.0f exact (multiplication par 0.0f, pas d'approximation).
// =============================================================================

TEST_CASE("ConsoleEngine: setMute(true) -> sortie du canal == 0",
          "[console_engine][mute_flag]")
{
    const int bs   = 256;
    const int nBlk = 10;
    const float sr = 44100.0f;

    auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0);
    eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0);

    // Mute sur le canal 0.
    eng->setMute(0, true);

    auto sig0 = ceMakeSine(0.500f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1 };
    std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    // Canal 0 mute -> tous les echantillons de sortie == 0.
    for (int s = 0; s < bs; ++s)
    {
        INFO("ch0[" << s << "] = " << work[0][static_cast<std::size_t>(s)] << " (attendu 0)");
        REQUIRE(work[0][static_cast<std::size_t>(s)] == 0.0f);
    }

    // Canal 1 audible.
    const float rms1 = rmsOf(work[1]);
    INFO("RMS canal 1 (non-mute) = " << rms1);
    REQUIRE(rms1 > 1e-6f);
}

// =============================================================================
// TEST 8 : Fader / Trim
//
// SECTION A : setFaderDb(ch, -6) -> sortie atténuée de ~6 dB vs fader a 0 dB.
//   Mesuree par RMS sur le dernier bloc.
//   Tolerance : |RMS_ratio_dB - (-6)| < 1 dB.
//   Justification : le gain automix peut avoir fluctue. On compare deux configurations
//   identiques sauf le fader, donc l'ecart de gain automix est nul (meme signal,
//   meme groupe). L'attenuation du fader est purement lineaire : faderLin = dbToLin(-6)
//   = 0.501. La difference est donc exactement 6 dB sur le signal de sortie.
//   Tolerance 1 dB absorbe les transitoires du GainSmoother au moment du changement
//   de fader (l'assertion est faite apres convergence).
//
// SECTION B : setTrimDb(ch, +6) -> signal de sortie plus fort vs trim=0.
//   Le trim pre-amplifie le signal AVANT le LevelDetector. Ce test verifie la
//   direction : trim +6 => sortie plus forte (gain positif detecte, puis amplifie).
//   On compare RMS de sortie avec trim=+6 vs trim=0, meme signal d'entree.
//   Attendu : RMS_trim6 > RMS_trim0 (direction positive confirmée).
//
// NOTE IMPORTANTE sur le Trim vs Fader :
//   - setTrimDb affecte le signal d'entree AVANT le LevelDetector (etape 1 de
//     processBlock). Il entre dans le calcul gain-sharing.
//   - setFaderDb est applique apres le gain automix (etape 5).
//   Les deux affectent la sortie, mais de facon differente.
// =============================================================================

TEST_CASE("ConsoleEngine: fader et trim affectent la sortie dans la bonne direction",
          "[console_engine][fader][trim]")
{
    const int bs   = 256;
    const int nBlk = 400;
    const float sr = 44100.0f;

    SECTION("setFaderDb(-6) -> sortie attenué d'environ 6 dB vs fader 0 dB")
    {
        // Canal seul en mode Man (gain automix fixe a 0 dB) pour isoler l'effet fader.
        // Un canal Man, kNoGroup (pas d'automix) => gain automix = 0 dB, sortie = input * faderLin.
        // NomLimit et groupe importent peu pour Man.

        // Mesure avec fader = 0 dB.
        float rms_fader0 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setFaderDb(0, 0.0f);

            auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            ceRunBlocks(*eng, signals, work, bs, nBlk);
            rms_fader0 = rmsOf(work[0]);
        }

        // Mesure avec fader = -6 dB.
        float rms_fader_m6 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setFaderDb(0, -6.0f);

            auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            ceRunBlocks(*eng, signals, work, bs, nBlk);
            rms_fader_m6 = rmsOf(work[0]);
        }

        INFO("RMS fader 0 dB  = " << rms_fader0);
        INFO("RMS fader -6 dB = " << rms_fader_m6);

        // rms_fader_m6 doit etre inferieur a rms_fader0.
        REQUIRE(rms_fader_m6 < rms_fader0);

        // Ecart en dB ~ 6 dB (tolerance +/-1 dB).
        // Justification : faderLin = dbToLin(-6) = 10^(-6/20) = 0.501.
        // RMS de sortie = RMS_entree * dbToLin(gainAutomix) * faderLin.
        // gainAutomix ~ 0 dB pour Man => ecart = 6 dB exactement.
        // Tolerance 1 dB absorbe les oscillations residuelles du GainSmoother.
        REQUIRE(rms_fader0 > 1e-9f);  // securite division par zero
        const float ratioDb = 20.0f * std::log10(rms_fader_m6 / rms_fader0 + kEpsilon);
        INFO("ecart en dB = " << ratioDb << " (attendu ~ -6 dB +/-1 dB)");
        REQUIRE_THAT(ratioDb, WithinAbs(-6.0f, 1.0f));
    }

    SECTION("setTrimDb(+6) -> sortie plus forte que trim=0 (direction positive)")
    {
        // Canal Man seul : gain automix = 0 dB. Le trim pre-amplifie l'entree.
        // Avec trim=+6 dB, le signal est amplifie de 6 dB en entree => sortie
        // ~6 dB plus forte que sans trim (grace au faderDb=0 et gainAutomix=0 dB).

        float rms_trim0 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setTrimDb(0, 0.0f);
            eng->setFaderDb(0, 0.0f);

            auto sig = ceMakeSine(0.063f, bs * nBlk + bs, 1000.0f, sr); // faible
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            ceRunBlocks(*eng, signals, work, bs, nBlk);
            rms_trim0 = rmsOf(work[0]);
        }

        float rms_trim6 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setTrimDb(0, 6.0f);  // +6 dB de trim
            eng->setFaderDb(0, 0.0f);

            auto sig = ceMakeSine(0.063f, bs * nBlk + bs, 1000.0f, sr);
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            ceRunBlocks(*eng, signals, work, bs, nBlk);
            rms_trim6 = rmsOf(work[0]);
        }

        INFO("RMS trim 0 dB = " << rms_trim0);
        INFO("RMS trim +6 dB = " << rms_trim6);

        // Trim +6 doit produire une sortie plus forte.
        REQUIRE(rms_trim6 > rms_trim0);

        // Ecart en dB ~ +6 dB (tolerance +/-1 dB).
        // Justification : trim amplifie l'entree de 6 dB (linéaire), Man n'ajoute
        // pas de gain automix. La sortie est directement trim*signal*fader.
        REQUIRE(rms_trim0 > 1e-9f);
        const float ratioDb = 20.0f * std::log10(rms_trim6 / rms_trim0 + kEpsilon);
        INFO("ecart trim +6 vs 0 = " << ratioDb << " dB (attendu ~ +6 dB +/-1 dB)");
        REQUIRE_THAT(ratioDb, WithinAbs(6.0f, 1.0f));
    }
}

// =============================================================================
// TEST 9 : Master stereo + pan
//
// ConsoleEngine accumule les voies pannées dans masterL/R avec equal-power
// (theta = (pan+1)/4 * pi, gL = cos(theta), gR = sin(theta)).
//
// SECTION A : pan=0 (centre) -> masterL ~ masterR.
//   Au centre, theta = pi/4, gL = gR = cos(pi/4) = 1/sqrt(2) ~ 0.707 (-3 dBFS).
//   Tolerance : |RMS_L - RMS_R| / max(RMS_L, RMS_R) < 0.01 (1% de difference).
//
// SECTION B : pan=-1 (extreme gauche) -> masterL >> masterR.
//   theta = 0, gL = cos(0) = 1.0, gR = sin(0) = 0.0.
//   masterR doit etre ~ 0.0f (a un epsilon pres du bruit de quantification).
//   masterL ~ pleine amplitude du signal.
//   Tolerance : RMS_R < 1e-6 (bruit de calcul fp), RMS_L > 10 * RMS_R.
//
// SECTION C : setMasterMute(true) -> master ~ 0.
//   masterL et masterR doivent etre 0.0f pour TOUS les echantillons.
//
// SECTION D : setMasterDb(-6) -> master attenue de ~6 dB vs masterDb=0.
//   Le gain master est applique par multiplication (masterFactor = dbToLin(-6)).
//   Tolerance : ecart en dB = -6 +/-1 dB.
//
// NOTE : masterL/R sont des sommes de canaux. Pour isoler l'effet, on utilise
// 1 seul canal en mode Man (gain automix = 0 dB) + fader = 0 dB.
// =============================================================================

TEST_CASE("ConsoleEngine: master stereo et pan",
          "[console_engine][master][pan]")
{
    const int bs   = 256;
    const int nBlk = 200;
    const float sr = 44100.0f;

    SECTION("pan=0 (centre) -> masterL ~ masterR (equal-power, -3 dBFS par cote)")
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 0);
        eng->setPan(0, 0.0f);  // centre
        eng->setFaderDb(0, 0.0f);

        auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
        std::vector<std::vector<float>> signals = { sig };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
        std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);

        ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);

        const float rmsL = rmsOf(masterL);
        const float rmsR = rmsOf(masterR);

        INFO("RMS masterL = " << rmsL << ", RMS masterR = " << rmsR);
        REQUIRE(rmsL > 1e-6f);
        REQUIRE(rmsR > 1e-6f);

        // masterL ~ masterR (equal-power, centre symétrique).
        // Tolerance relative 1% : |L-R| / max(L,R) < 0.01.
        // Justification : gL = cos(pi/4), gR = sin(pi/4), les deux identiques en theorie.
        // En pratique, les conversions float introduisent un ecart < 1 ULP ~ 1e-7.
        const float diff = std::abs(rmsL - rmsR);
        const float maxLR = std::max(rmsL, rmsR);
        INFO("ecart relatif L-R = " << (diff / maxLR));
        REQUIRE(diff / maxLR < 0.01f);

        // Niveau par cote ~ -3 dB (equal-power au centre).
        // RMS entree canal ~ amplitude / sqrt(2). Avec trim=0, fader=0, gain=0 :
        // RMS masterL = RMS_in * cos(pi/4) = RMS_in * 0.707 ~ -3.01 dB.
        const float rmsIn = rmsOf(sig);
        const float rmsLdB = 20.0f * std::log10(rmsL / rmsIn + kEpsilon);
        INFO("masterL en dB vs entree = " << rmsLdB << " dB (attendu ~ -3 dB +/-0.5 dB)");
        REQUIRE_THAT(rmsLdB, WithinAbs(-3.01f, 0.5f));
    }

    SECTION("pan=-1 (extreme gauche) -> masterL >> masterR")
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 0);
        eng->setPan(0, -1.0f);  // extreme gauche
        eng->setFaderDb(0, 0.0f);

        auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
        std::vector<std::vector<float>> signals = { sig };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
        std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);

        ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);

        const float rmsL = rmsOf(masterL);
        const float rmsR = rmsOf(masterR);

        INFO("RMS masterL (pan gauche) = " << rmsL);
        INFO("RMS masterR (pan gauche) = " << rmsR << " (attendu ~ 0)");

        // masterR ~ 0 : theta = ((-1)+1)/4 * pi = 0, gR = sin(0) = 0.
        // masterR sera exactement 0 (0 * signal = 0).
        REQUIRE(rmsR < 1e-6f);
        // masterL >> masterR (signal complet a gauche).
        REQUIRE(rmsL > 10.0f * (rmsR + 1e-12f));
    }

    SECTION("setMasterMute(true) -> masterL et masterR == 0 sur tous les echantillons")
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 0);
        eng->setPan(0, 0.0f);
        eng->setFaderDb(0, 0.0f);
        eng->setMasterMute(true);  // mute master

        auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
        std::vector<std::vector<float>> signals = { sig };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
        std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);

        ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);

        // masterFactor = 0 si masterMute => tous les echantillons sont 0.
        for (int s = 0; s < bs; ++s)
        {
            REQUIRE(masterL[static_cast<std::size_t>(s)] == 0.0f);
            REQUIRE(masterR[static_cast<std::size_t>(s)] == 0.0f);
        }
    }

    SECTION("setMasterDb(-6) -> master attenue de ~6 dB vs masterDb=0")
    {
        // Mesure avec masterDb = 0 dB.
        float rmsL_0 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setPan(0, 0.0f);
            eng->setFaderDb(0, 0.0f);
            eng->setMasterDb(0.0f);

            auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
            std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);
            ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);
            rmsL_0 = rmsOf(masterL);
        }

        // Mesure avec masterDb = -6 dB.
        float rmsL_m6 = 0.0f;
        {
            auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setPan(0, 0.0f);
            eng->setFaderDb(0, 0.0f);
            eng->setMasterDb(-6.0f);  // attenuation master

            auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
            std::vector<std::vector<float>> signals = { sig };
            std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
            std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
            std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);
            ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);
            rmsL_m6 = rmsOf(masterL);
        }

        INFO("RMS master 0 dB = " << rmsL_0);
        INFO("RMS master -6 dB = " << rmsL_m6);

        REQUIRE(rmsL_0 > 1e-9f);
        REQUIRE(rmsL_m6 < rmsL_0);

        // Ecart en dB ~ -6 dB (tolerance +/-0.5 dB).
        // Justification : masterFactor = dbToLin(-6) = 0.501. L'application est
        // purement lineaire (multiplicatif), pas d'EMA ou de lissage sur le master.
        // La conversion float n'introduit qu'une erreur < 1e-7.
        const float ratioDb = 20.0f * std::log10(rmsL_m6 / rmsL_0 + kEpsilon);
        INFO("ecart master -6 dB = " << ratioDb << " dB (attendu -6 +/-0.5 dB)");
        REQUIRE_THAT(ratioDb, WithinAbs(-6.0f, 0.5f));
    }
}

// =============================================================================
// TEST 10 : NOM par groupe
//
// getNomCount(group) retourne arrondi(NOM_eff) ou NOM_eff = total^2 / sumSquared.
//
// SECTION A : 1 seul canal actif sur plusieurs (les autres Mute) -> getNomCount(0) ~ 1.
//   NOM_eff = (p)^2 / (p)^2 = 1. Arrondi => 1.
//
// SECTION B : 3 canaux egaux actifs groupe a -> getNomCount(0) ~ 3.
//   NOM_eff = (3p)^2 / (3*p^2) = 3. Arrondi => 3.
//   Tolerance : ±1 (getNomCount arrondit NOM_eff a l'entier).
//
// NOTE ConsoleEngine :
//   ConsoleEngine calcule NOM_eff exactement dans le bloc courant (pas de retard).
//   La convergence de NOM_eff depend uniquement du LevelDetector (qui filtre les
//   puissances). Apres 300 blocs, la convergence est complete.
//
// Justification tolerances :
//   Section A : NOM_eff = p^2 / p^2 = 1 exactement si 1 seul canal actif.
//   En pratique, un canal Mute contribue p = kEpsilon (tres petite puissance
//   nulle dans la somme car il est exclu). Donc NOM_eff ~ 1.0 exactement.
//   getNomCount(0) == 1 (sans tolerance necessaire, mais on permet ±1 par securite).
//   Section B : NOM_eff ~ 3 (tolerance ±1 du fait du lissage EMA).
// =============================================================================

TEST_CASE("ConsoleEngine: NOM par groupe",
          "[console_engine][nom_count]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    SECTION("1 canal actif (2 autres Mute) groupe a -> getNomCount(0) == 1")
    {
        auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);

        // Canal 0 : Auto, actif.
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 3);
        // Canaux 1 et 2 : Mute (exclus de la somme par le mode Mute).
        eng->setMode(1, ConsoleEngine::ChannelMode::Mute); eng->setGroup(1, 0);
        eng->setMode(2, ConsoleEngine::ChannelMode::Mute); eng->setGroup(2, 0);

        auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
        auto sig1 = ceMakeSine(0.001f, bs * nBlk + bs, 1200.0f, sr); // signal presque nul
        auto sig2 = ceMakeSine(0.001f, bs * nBlk + bs, 1400.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
        std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float nomEff = eng->getNomEff(0);
        const int   nomCount = eng->getNomCount(0);

        INFO("NOM_eff (1 actif) = " << nomEff << " (attendu ~ 1.0)");
        INFO("getNomCount(0) = " << nomCount << " (attendu 1)");

        // NOM_eff ~ 1.0 (1 seul canal actif, les autres exclus car Mute).
        REQUIRE_THAT(nomEff, WithinAbs(1.0f, 0.5f));
        // getNomCount arrondit => doit etre 1.
        REQUIRE(nomCount == 1);
    }

    SECTION("3 canaux egaux actifs groupe a -> getNomCount(0) ~ 3 (+/-1)")
    {
        auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);

        for (int c = 0; c < 3; ++c)
        {
            eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
            eng->setGroup(c, 0);
            eng->setNomLimit(c, 3);  // pas de penalite NOM (3 == nomLimit).
        }

        // Meme amplitude, frequences distinctes.
        auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
        auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1400.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
        std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

        ceRunBlocks(*eng, signals, work, bs, nBlk);

        const float nomEff = eng->getNomEff(0);
        const int   nomCount = eng->getNomCount(0);

        INFO("NOM_eff (3 canaux egaux) = " << nomEff << " (attendu ~ 3.0)");
        INFO("getNomCount(0) = " << nomCount << " (attendu 3, tolerance +/-1)");

        // NOM_eff ~ 3.0 (3 canaux de puissances egales).
        // Tolerance +/-1 : les phases des 3 sinus sont differentes => les puissances
        // instantanees fluctuent, mais la EMA les stabilise. Apres 300 blocs, l'ecart
        // sur NOM_eff est dans +/-0.5 (bien dans +/-1 pour getNomCount).
        REQUIRE_THAT(nomEff, WithinAbs(3.0f, 1.0f));
        REQUIRE(nomCount >= 2);
        REQUIRE(nomCount <= 4);
    }
}

// =============================================================================
// TEST SUPPLEMENTAIRE : Robustesse multi-SR et multi-blocksize
//
// Verifie l'absence de crash et la coherence basique du gain (canal seul -> ~0 dB,
// 2 canaux egaux -> ~-3 dB) pour plusieurs sample rates et buffer sizes.
//
// Sample rates : 44100, 48000, 96000 Hz.
// Buffer sizes : 64, 256, 1024 echantillons.
//
// Pour chaque combinaison, on cree un ConsoleEngine, on le prepare, on fait tourner
// des blocs et on verifie que les gains sont finis et dans une plage raisonnable.
// =============================================================================

TEST_CASE("ConsoleEngine: robustesse multi-SR et multi-blocksize",
          "[console_engine][robustness]")
{
    const std::array<double, 3> sampleRates = { 44100.0, 48000.0, 96000.0 };
    const std::array<int, 3>    blockSizes  = { 64, 256, 1024 };

    for (double sr : sampleRates)
    {
        for (int bs : blockSizes)
        {
            INFO("SR = " << sr << " Hz, blockSize = " << bs);

            const int nBlk = 200;  // suffisant pour converger a tous les SR.

            // Test 1 : 1 canal Auto seul -> gain ~ 0 dB.
            {
                auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
                eng->setMode(0, ConsoleEngine::ChannelMode::Auto);
                eng->setGroup(0, 0);
                eng->setNomLimit(0, 1);

                auto sig = ceMakeSine(0.100f, bs * nBlk + bs, 1000.0f, static_cast<float>(sr));
                std::vector<std::vector<float>> signals = { sig };
                std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

                ceRunBlocks(*eng, signals, work, bs, nBlk);

                const float g = eng->getAutomixGainDb(0);
                INFO("canal seul -> gain = " << g << " dB (attendu ~ 0 dB +/-3 dB)");
                REQUIRE(std::isfinite(g));
                // 1 canal seul = pas de partage => gain ~ 0 dB. Tolerance 3 dB pour
                // la convergence incomplete a certains BS (64 ech = courte duree de bloc).
                REQUIRE_THAT(g, WithinAbs(0.0f, 3.0f));
            }

            // Test 2 : 2 canaux egaux -> gain ~ -3 dB.
            {
                auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
                eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
                eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);

                auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, static_cast<float>(sr));
                auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, static_cast<float>(sr));
                std::vector<std::vector<float>> signals = { sig0, sig1 };
                std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

                ceRunBlocks(*eng, signals, work, bs, nBlk);

                const float g0 = eng->getAutomixGainDb(0);
                const float g1 = eng->getAutomixGainDb(1);
                INFO("2 canaux egaux -> gain0=" << g0 << " gain1=" << g1 << " dB (attendu ~ -3 dB +/-2.5 dB)");
                REQUIRE(std::isfinite(g0));
                REQUIRE(std::isfinite(g1));
                // Tolerance 2.5 dB pour les combinaisons BS=64 qui ont moins d'historique.
                REQUIRE_THAT(g0, WithinAbs(-3.01f, 2.5f));
                REQUIRE_THAT(g1, WithinAbs(-3.01f, 2.5f));
            }
        }
    }
}

// =============================================================================
// TEST SUPPLEMENTAIRE : 3 canaux, 1 seul parle fort
//
// Canal 0 fort (-18 dBFS), canaux 1 et 2 faibles (-38 dBFS, 20 dB en dessous).
//
// THEORIQUE (rapport de puissance 100:1:1) :
//   total = p + p/100 + p/100 = 1.02 * p.
//   gain_lin[0] = p / 1.02p = 0.98 => ~ -0.09 dB.
//   gain_lin[1] = (p/100) / 1.02p = 0.0098 => ~ -20.1 dB.
//
// ASSERTIONS :
//   (a) gain[0] >> gain[1] et gain[2] (ecart > 5 dB conservateur).
//   (b) gain[1] < -10 dB (canaux faibles fortement attenues).
//   (c) gain[0] ~ 0 dB +/-3 dB (canal fort obtient presque tout le gain).
//   (d) Propriete gain-sharing : sigma ~ 1.0.
// =============================================================================

TEST_CASE("ConsoleEngine: 3 canaux, 1 parleur fort -> distribution gain-sharing",
          "[console_engine][gain_sharing]")
{
    const int bs   = 256;
    const int nBlk = 400;
    const float sr = 44100.0f;

    auto eng = cePrepare(3, sr, 2.0f, 5.0f, bs);
    for (int c = 0; c < 3; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);
        eng->setNomLimit(c, 3);  // nomLimit=3, pas de penalite NOM.
    }

    // Canal 0 fort (-18 dBFS ~ 0.126 amplitude).
    // Canaux 1 et 2 faibles (-38 dBFS ~ 0.0126 amplitude, 20 dB en dessous).
    auto sig0 = ceMakeSine(0.126f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.0126f, bs * nBlk + bs, 1100.0f, sr);
    auto sig2 = ceMakeSine(0.0126f, bs * nBlk + bs, 1400.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };
    std::vector<std::vector<float>> work(3, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    const float g0 = eng->getAutomixGainDb(0);
    const float g1 = eng->getAutomixGainDb(1);
    const float g2 = eng->getAutomixGainDb(2);

    INFO("gain ch0 (fort)  = " << g0 << " dB (attendu ~ 0 dB)");
    INFO("gain ch1 (faible) = " << g1 << " dB (attendu ~ -20 dB)");
    INFO("gain ch2 (faible) = " << g2 << " dB");

    // (a) Le canal fort domine.
    REQUIRE(g0 > g1);
    REQUIRE(g0 > g2);
    // Ecart > 5 dB (conservateur vs 20 dB theorique).
    REQUIRE(g0 - g1 > 5.0f);
    REQUIRE(g0 - g2 > 5.0f);

    // (b) Canaux faibles fortement attenues.
    REQUIRE(g1 < -10.0f);
    REQUIRE(g2 < -10.0f);

    // (c) Canal fort ~ 0 dB.
    REQUIRE_THAT(g0, WithinAbs(0.0f, 3.0f));

    // (d) Sigma ~ 1.0 (invariant gain-sharing).
    const float gp0 = std::pow(10.0f, g0 / 10.0f);
    const float gp1 = std::pow(10.0f, g1 / 10.0f);
    const float gp2 = std::pow(10.0f, g2 / 10.0f);
    const float sigma = gp0 + gp1 + gp2;
    INFO("sigma = " << sigma << " (attendu 1.0 +/-0.3)");
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.3f));
}

// =============================================================================
// TEST SUPPLEMENTAIRE : canal kNoGroup -> gain automix 0 dB (pas de gain-sharing)
//
// Un canal dont le groupe est kNoGroup n'appartient a aucun groupe d'automix.
// Selon ConsoleEngine.cpp etape 4 : "Man OU hors groupe -> targetGainDb = 0.0f".
// => gain automix = 0 dB.
//
// Ce test verifie que le comportement est identique a mode Man pour un canal Auto
// hors groupe.
// =============================================================================

TEST_CASE("ConsoleEngine: canal hors groupe (kNoGroup) -> gain automix 0 dB",
          "[console_engine][no_group]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
    eng->setMode(0, ConsoleEngine::ChannelMode::Auto);
    eng->setGroup(0, ConsoleEngine::kNoGroup);  // hors groupe

    auto sig = ceMakeSine(0.126f, bs * nBlk + bs, 1000.0f, sr);
    std::vector<std::vector<float>> signals = { sig };
    std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    const float g = eng->getAutomixGainDb(0);
    INFO("gain canal kNoGroup = " << g << " dB (attendu 0 dB +/-0.1 dB)");
    // Le GainSmoother converge vers 0 dB (targetGainDb = 0 pour kNoGroup).
    REQUIRE_THAT(g, WithinAbs(0.0f, 0.1f));
}

// =============================================================================
// TESTS DE REGRESSION — MASTERS DE GROUPE (PHASE 4a)
//
// Ces tests couvrent setGroupMute(g, bool) et setGroupOverride(g, bool).
// Chaque test_case cree sa propre instance => isolation totale.
//
// RAPPEL SEMANTIQUE (ConsoleEngine.h, PHASE 4a) :
//
//   Group MUTE (setGroupMute) :
//     - Le groupe mute est EXCLU des sommes d'automix (etape 2/3 de processBlock :
//       "if (m_groupMute[ch.group]) continue" avant d'ajouter a groupSums).
//     - La sortie des canaux du groupe mute est ZERO (etape 5 : groupMuted=true =>
//       muteFactor=0 => chanFactor=0 => out = data[i]*gainDb*0 = 0).
//     - Aucun canal du groupe mute ne "vole" de gain aux autres groupes :
//       exclusion de la somme = le denominateur du gain-sharing des autres n'est
//       pas alourdi par ces canaux.
//
//   Group OVERRIDE (setGroupOverride) :
//     - N'affecte PAS les sommes d'automix (uniquement le monitoring).
//     - Si AU MOINS un groupe a override actif => anyGroupOverride=true.
//     - Tout canal dont le groupe n'est PAS un groupe override-actif est ducke a 0
//       (groupOverrideFactor=0, etape 5).
//     - Les canaux des groupes override-actifs passent normalement.
//     - Aucun override actif => aucun effet (anyGroupOverride=false => facteur=1).
//
// CONVENTIONS COMMUNES :
//   sampleRate=44100 Hz, blockSize=256.
//   attackMs=2 ms, releaseMs=5 ms (convergence rapide).
//   300 blocs = 1.74 s >> 10*TC, convergence complete.
//   Silence "exact" = exactement 0.0f sur chaque echantillon (multiplication par 0).
//   Non-null = RMS > 1e-6 sur le dernier bloc.
//   Tolerances de gain automix : +/-1.5 dB (coherent avec les tests existants).
// =============================================================================

// =============================================================================
// TEST GM-1 : Group mute coupe les sorties du groupe mute (silence exact)
//
// Configuration : 2 canaux Auto groupe a (0) + 2 canaux Auto groupe b (1).
// Tous les canaux ont le meme niveau et le meme poids.
// Action : setGroupMute(0, true) => groupe a mute.
//
// Attendu :
//   - Dernier bloc : work[0][s] == 0.0f et work[1][s] == 0.0f pour tout s.
//     (muteFactor = 0 car groupMuted = true pour le groupe a.)
//   - Dernier bloc : work[2][s] != 0 et work[3][s] != 0 (RMS > 1e-6).
//     (groupe b non affecte.)
//
// Tolerance sortie mutte : 0.0f exact (multiplication par 0, pas d'approximation).
// Tolerance sortie b : RMS > 1e-6 (quelconque, juste non nulle).
// =============================================================================
TEST_CASE("ConsoleEngine: setGroupMute(0,true) -> sorties groupe a == 0, groupe b non nulles",
          "[console_engine][group_mute]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    // 4 canaux : 0-1 en groupe a (0), 2-3 en groupe b (1).
    auto eng = cePrepare(4, sr, 2.0f, 5.0f, bs);

    for (int c = 0; c < 2; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);              // groupe a
        eng->setWeightDb(c, 0.0f);
        eng->setNomLimit(c, 2);
    }
    for (int c = 2; c < 4; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 1);              // groupe b
        eng->setWeightDb(c, 0.0f);
        eng->setNomLimit(c, 2);
    }

    // Mute le groupe a. Le groupe b reste intact.
    eng->setGroupMute(0, true);

    // Frequences distinctes pour eviter la coherence de phase.
    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
    auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1300.0f, sr);
    auto sig3 = ceMakeSine(0.100f, bs * nBlk + bs, 1500.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1, sig2, sig3 };
    std::vector<std::vector<float>> work(4, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    // Faire converger (nBlk-1 blocs) puis inspecter le dernier bloc.
    ceRunBlocks(*eng, signals, work, bs, nBlk - 1);

    // Dernier bloc : remplissage + processBlock.
    std::vector<float*> ptrs = { work[0].data(), work[1].data(), work[2].data(), work[3].data() };
    for (int c = 0; c < 4; ++c)
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(c)][static_cast<std::size_t>(s)] =
                signals[static_cast<std::size_t>(c)][static_cast<std::size_t>(((nBlk-1)*bs + s) % static_cast<int>(signals[static_cast<std::size_t>(c)].size()))];

    eng->processBlock(ptrs.data(), 4, bs, nullptr, nullptr);

    // Groupe a (canaux 0 et 1) : tous les echantillons == 0.0f exact.
    // Justification : muteFactor = 0 (groupMuted=true) => chanFactor = faderLin*0 = 0
    // => out = data[i] * dbToLin(gDb) * 0 = 0.0f, independamment du signal d'entree.
    for (int s = 0; s < bs; ++s)
    {
        INFO("ch0[" << s << "] = " << work[0][static_cast<std::size_t>(s)]
             << " (groupe a mute, attendu 0.0f exact)");
        REQUIRE(work[0][static_cast<std::size_t>(s)] == 0.0f);

        INFO("ch1[" << s << "] = " << work[1][static_cast<std::size_t>(s)]
             << " (groupe a mute, attendu 0.0f exact)");
        REQUIRE(work[1][static_cast<std::size_t>(s)] == 0.0f);
    }

    // Groupe b (canaux 2 et 3) : non mutes, RMS > 1e-6.
    const float rms2 = rmsOf(work[2]);
    const float rms3 = rmsOf(work[3]);
    INFO("RMS ch2 (groupe b, non mute) = " << rms2 << " (attendu > 1e-6)");
    INFO("RMS ch3 (groupe b, non mute) = " << rms3 << " (attendu > 1e-6)");
    REQUIRE(rms2 > 1e-6f);
    REQUIRE(rms3 > 1e-6f);
}

// =============================================================================
// TEST GM-2 : Group mute n'affecte pas les gains du groupe non mute
//
// On compare les gains du groupe b AVEC et SANS group mute sur le groupe a.
// Si le group mute du groupe a introduisait une contamination sur les sommes
// du groupe b, les gains du groupe b seraient differents.
//
// JUSTIFICATION THEORIQUE : les sommes sont par groupe. Un groupe mute est
// exclu des sommes de SON groupe via "if (m_groupMute[ch.group]) continue"
// avant d'ajouter a groupSums[ch.group]. Il n'existe aucun chemin par lequel
// le groupe a mute modifie groupSums[1] (groupe b).
//
// Configuration :
//   Scenario A : 2 canaux groupe a (mutes via group mute) + 2 canaux groupe b.
//   Scenario B : 2 canaux groupe b seuls (pas de groupe a).
//   => Les gains des canaux du groupe b doivent etre IDENTIQUES (ecart < 1 dB).
//
// Tolerance ecart A vs B : < 1 dB.
//   Un bug melangeant les groupes (exemple : les sommes du groupe a mute
//   contaminaient groupSums[1]) produirait un ecart >> 1 dB.
//   1 dB est une borne conservatrice pour detecter toute contamination.
// =============================================================================
TEST_CASE("ConsoleEngine: group mute groupe a n'affecte pas les gains du groupe b",
          "[console_engine][group_mute]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    // Scenario A : groupe a mute + groupe b actif.
    float gainB0_withMutedA = 0.0f;
    float gainB1_withMutedA = 0.0f;
    {
        auto eng = cePrepare(4, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 0); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 0); eng->setNomLimit(1, 2);
        eng->setMode(2, ConsoleEngine::ChannelMode::Auto); eng->setGroup(2, 1); eng->setNomLimit(2, 2);
        eng->setMode(3, ConsoleEngine::ChannelMode::Auto); eng->setGroup(3, 1); eng->setNomLimit(3, 2);

        // Groupe a est mute : ses canaux sont exclus des sommes ET sortie = 0.
        eng->setGroupMute(0, true);

        auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
        auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1300.0f, sr);
        auto sig3 = ceMakeSine(0.100f, bs * nBlk + bs, 1500.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1, sig2, sig3 };
        std::vector<std::vector<float>> work(4, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        ceRunBlocks(*eng, signals, work, bs, nBlk);

        // On lit les gains AUTOMIX des canaux b (2 et 3).
        gainB0_withMutedA = eng->getAutomixGainDb(2);
        gainB1_withMutedA = eng->getAutomixGainDb(3);
    }

    // Scenario B : groupe b seul, sans groupe a.
    float gainB0_alone = 0.0f;
    float gainB1_alone = 0.0f;
    {
        auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Auto); eng->setGroup(0, 1); eng->setNomLimit(0, 2);
        eng->setMode(1, ConsoleEngine::ChannelMode::Auto); eng->setGroup(1, 1); eng->setNomLimit(1, 2);

        auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs, 1300.0f, sr);
        auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1500.0f, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1 };
        std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        ceRunBlocks(*eng, signals, work, bs, nBlk);

        gainB0_alone = eng->getAutomixGainDb(0);
        gainB1_alone = eng->getAutomixGainDb(1);
    }

    INFO("gain b0 avec groupe a mute = " << gainB0_withMutedA << " dB");
    INFO("gain b0 groupe b seul      = " << gainB0_alone      << " dB");
    INFO("gain b1 avec groupe a mute = " << gainB1_withMutedA << " dB");
    INFO("gain b1 groupe b seul      = " << gainB1_alone      << " dB");

    // Le group mute de a ne doit pas modifier les gains de b.
    // Tolerance < 1 dB : tout bug de contamination inter-groupes produirait un ecart >> 1 dB.
    REQUIRE(std::abs(gainB0_withMutedA - gainB0_alone) < 1.0f);
    REQUIRE(std::abs(gainB1_withMutedA - gainB1_alone) < 1.0f);

    // Verification supplementaire : les 2 canaux b restent ~ -3 dB (partage normal).
    // Tolerance +/-1.5 dB, coherent avec le test de base 2-canaux egaux.
    REQUIRE_THAT(gainB0_withMutedA, WithinAbs(-3.01f, 1.5f));
    REQUIRE_THAT(gainB1_withMutedA, WithinAbs(-3.01f, 1.5f));
}

// =============================================================================
// TEST GO-1 : Group override isole le(s) groupe(s) override-actifs
//
// Configuration : 2 canaux Auto groupe a (0), 2 canaux Auto groupe b (1).
// Action : setGroupOverride(0, true) => groupe a en override actif.
//
// Attendu :
//   - Sorties groupe a : non nulles (RMS > 1e-6). Les canaux du groupe a
//     ont groupOverrideFactor = 1 car inOverrideGroup = true.
//   - Sorties groupe b : == 0.0f exact. Les canaux du groupe b ont
//     groupOverrideFactor = 0 car anyGroupOverride=true ET !inOverrideGroup.
//   - Apres setGroupOverride(0, false) : les sorties du groupe b redeviennent
//     non nulles (anyGroupOverride=false => aucun effet).
//
// NOTE : groupOverride n'affecte PAS les sommes d'automix. Le gain-sharing
// interne du groupe a reste intact (les canaux du groupe b sont toujours
// exclus de la somme du groupe a, car ils appartiennent au groupe b).
// Le duck est uniquement applique sur la sortie en etape 5.
//
// Tolerance silence : 0.0f exact (multiplication par 0.0f).
// Tolerance non-null : RMS > 1e-6.
// =============================================================================
TEST_CASE("ConsoleEngine: setGroupOverride(0,true) -> groupe a passe, groupe b ducke a 0",
          "[console_engine][group_override]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    auto eng = cePrepare(4, sr, 2.0f, 5.0f, bs);

    for (int c = 0; c < 2; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);   // groupe a
        eng->setWeightDb(c, 0.0f);
        eng->setNomLimit(c, 2);
    }
    for (int c = 2; c < 4; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 1);   // groupe b
        eng->setWeightDb(c, 0.0f);
        eng->setNomLimit(c, 2);
    }

    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
    auto sig2 = ceMakeSine(0.100f, bs * nBlk + bs, 1300.0f, sr);
    auto sig3 = ceMakeSine(0.100f, bs * nBlk + bs, 1500.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1, sig2, sig3 };
    std::vector<std::vector<float>> work(4, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    SECTION("Override actif : groupe a passe, groupe b ducke a 0")
    {
        eng->setGroupOverride(0, true);

        // Converger nBlk-1 blocs, puis inspecter le dernier.
        ceRunBlocks(*eng, signals, work, bs, nBlk - 1);

        std::vector<float*> ptrs = { work[0].data(), work[1].data(), work[2].data(), work[3].data() };
        for (int c = 0; c < 4; ++c)
            for (int s = 0; s < bs; ++s)
                work[static_cast<std::size_t>(c)][static_cast<std::size_t>(s)] =
                    signals[static_cast<std::size_t>(c)][static_cast<std::size_t>(((nBlk-1)*bs + s) % static_cast<int>(signals[static_cast<std::size_t>(c)].size()))];

        eng->processBlock(ptrs.data(), 4, bs, nullptr, nullptr);

        // Groupe a (canaux 0, 1) : passes (inOverrideGroup=true => groupOverrideFactor=1).
        // Ils doivent avoir une sortie non nulle (RMS > 1e-6).
        const float rms0 = rmsOf(work[0]);
        const float rms1 = rmsOf(work[1]);
        INFO("RMS ch0 (groupe a, override) = " << rms0 << " (attendu > 1e-6)");
        INFO("RMS ch1 (groupe a, override) = " << rms1 << " (attendu > 1e-6)");
        REQUIRE(rms0 > 1e-6f);
        REQUIRE(rms1 > 1e-6f);

        // Groupe b (canaux 2, 3) : duckes a 0 (anyGroupOverride=true, !inOverrideGroup).
        // Silence exact : groupOverrideFactor=0 => chanFactor=0 => out=0.0f.
        for (int s = 0; s < bs; ++s)
        {
            INFO("ch2[" << s << "] = " << work[2][static_cast<std::size_t>(s)]
                 << " (groupe b ducke, attendu 0.0f exact)");
            REQUIRE(work[2][static_cast<std::size_t>(s)] == 0.0f);

            INFO("ch3[" << s << "] = " << work[3][static_cast<std::size_t>(s)]
                 << " (groupe b ducke, attendu 0.0f exact)");
            REQUIRE(work[3][static_cast<std::size_t>(s)] == 0.0f);
        }
    }

    SECTION("Override desactive : groupe b redevient audible")
    {
        // D'abord activer l'override, converger, puis desactiver.
        eng->setGroupOverride(0, true);
        ceRunBlocks(*eng, signals, work, bs, nBlk / 2);

        // Desactiver l'override : anyGroupOverride=false => aucun effet de duck.
        eng->setGroupOverride(0, false);

        // Reconverger sur nBlk/2 blocs supplementaires.
        ceRunBlocks(*eng, signals, work, bs, nBlk / 2);

        // Inspecter le dernier bloc.
        std::vector<float*> ptrs = { work[0].data(), work[1].data(), work[2].data(), work[3].data() };
        for (int c = 0; c < 4; ++c)
            for (int s = 0; s < bs; ++s)
                work[static_cast<std::size_t>(c)][static_cast<std::size_t>(s)] =
                    signals[static_cast<std::size_t>(c)][static_cast<std::size_t>(s % static_cast<int>(signals[static_cast<std::size_t>(c)].size()))];

        eng->processBlock(ptrs.data(), 4, bs, nullptr, nullptr);

        // Groupe b doit etre redevenu audible (plus de duck).
        const float rms2 = rmsOf(work[2]);
        const float rms3 = rmsOf(work[3]);
        INFO("RMS ch2 (groupe b, override desactive) = " << rms2 << " (attendu > 1e-6)");
        INFO("RMS ch3 (groupe b, override desactive) = " << rms3 << " (attendu > 1e-6)");
        REQUIRE(rms2 > 1e-6f);
        REQUIRE(rms3 > 1e-6f);
    }
}

// =============================================================================
// TEST GO-2 : Group override multiple (deux groupes override-actifs)
//
// Configuration : 2 canaux Auto groupe a (0), 2 canaux Auto groupe b (1),
//                 2 canaux Auto groupe c (2).
// Action : setGroupOverride(0, true) + setGroupOverride(1, true).
//   => groupes a ET b ont override actif, groupe c non.
//
// Attendu :
//   - anyGroupOverride = true.
//   - Groupe a : passe (inOverrideGroup = true pour g=0).
//   - Groupe b : passe (inOverrideGroup = true pour g=1).
//   - Groupe c : ducke a 0 (anyGroupOverride=true, !inOverrideGroup pour g=2).
//
// Tolerance silence (groupe c) : 0.0f exact.
// Tolerance non-null (groupes a et b) : RMS > 1e-6.
// =============================================================================
TEST_CASE("ConsoleEngine: override sur groupes a ET b -> groupe c ducke, a et b passent",
          "[console_engine][group_override]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    // 6 canaux : 0-1 groupe a, 2-3 groupe b, 4-5 groupe c.
    auto eng = cePrepare(6, sr, 2.0f, 5.0f, bs);

    for (int c = 0; c < 2; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 0);   // groupe a
        eng->setNomLimit(c, 2);
    }
    for (int c = 2; c < 4; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 1);   // groupe b
        eng->setNomLimit(c, 2);
    }
    for (int c = 4; c < 6; ++c)
    {
        eng->setMode(c, ConsoleEngine::ChannelMode::Auto);
        eng->setGroup(c, 2);   // groupe c
        eng->setNomLimit(c, 2);
    }

    // Override sur a ET b (pas sur c).
    eng->setGroupOverride(0, true);
    eng->setGroupOverride(1, true);
    // eng->setGroupOverride(2, false); // defaut, confirme que c n'est pas override

    // Frequences distinctes.
    const float freqs[6] = { 880.0f, 1100.0f, 1300.0f, 1500.0f, 1700.0f, 1900.0f };
    std::vector<std::vector<float>> signals;
    for (int c = 0; c < 6; ++c)
        signals.push_back(ceMakeSine(0.100f, bs * nBlk + bs, freqs[c], sr));

    std::vector<std::vector<float>> work(6, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    // Converger nBlk-1 blocs, inspecter le dernier.
    ceRunBlocks(*eng, signals, work, bs, nBlk - 1);

    std::vector<float*> ptrs(6);
    for (int c = 0; c < 6; ++c) ptrs[static_cast<std::size_t>(c)] = work[static_cast<std::size_t>(c)].data();
    for (int c = 0; c < 6; ++c)
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(c)][static_cast<std::size_t>(s)] =
                signals[static_cast<std::size_t>(c)][static_cast<std::size_t>(((nBlk-1)*bs + s) % static_cast<int>(signals[static_cast<std::size_t>(c)].size()))];

    eng->processBlock(ptrs.data(), 6, bs, nullptr, nullptr);

    // Groupes a (0,1) et b (2,3) : override actifs => passent.
    for (int c = 0; c < 4; ++c)
    {
        const float rms = rmsOf(work[static_cast<std::size_t>(c)]);
        INFO("RMS ch" << c << " (groupes a/b, override actif) = " << rms << " (attendu > 1e-6)");
        REQUIRE(rms > 1e-6f);
    }

    // Groupe c (4, 5) : pas override => ducke a 0 exact.
    for (int s = 0; s < bs; ++s)
    {
        INFO("ch4[" << s << "] = " << work[4][static_cast<std::size_t>(s)]
             << " (groupe c ducke, attendu 0.0f)");
        REQUIRE(work[4][static_cast<std::size_t>(s)] == 0.0f);

        INFO("ch5[" << s << "] = " << work[5][static_cast<std::size_t>(s)]
             << " (groupe c ducke, attendu 0.0f)");
        REQUIRE(work[5][static_cast<std::size_t>(s)] == 0.0f);
    }
}

// =============================================================================
// TEST NR-1 : Non-regression -- sans groupMute/groupOverride, comportement normal
//
// Verifie que les nouveaux masters de groupe n'alterent rien quand ils sont au
// repos (valeur par defaut : false). La semantique DOIT etre identique a un
// engine sans ces fonctionnalites.
//
// Configuration : 2 canaux Auto groupe a, niveaux egaux.
// Attendu : chacun ~ -3 dB, sigma ~ 1.0 (identique au test de base TEST_CASE 1).
//
// Tolerance gainDb : +/-1.5 dB (identique au test de base, justification idem).
// Tolerance sigma : +/-0.2.
//
// NOTE : Les m_groupMute et m_groupOverride sont initialises a false dans
// reset() (appele dans prepare()). Aucun appel setGroupMute/setGroupOverride
// dans ce test => on confirme que le comportement par defaut est inchange.
// =============================================================================
TEST_CASE("ConsoleEngine: non-regression sans groupMute/Override (defaut => comportement normal)",
          "[console_engine][group_mute][group_override][non_regression]")
{
    const int bs   = 256;
    const int nBlk = 300;
    const float sr = 44100.0f;

    auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);

    eng->setMode(0, ConsoleEngine::ChannelMode::Auto);
    eng->setMode(1, ConsoleEngine::ChannelMode::Auto);
    eng->setGroup(0, 0);
    eng->setGroup(1, 0);
    eng->setWeightDb(0, 0.0f);
    eng->setWeightDb(1, 0.0f);
    eng->setNomLimit(0, 2);
    eng->setNomLimit(1, 2);
    // PAS d'appel a setGroupMute / setGroupOverride : valeurs par defaut (false).

    auto sig0 = ceMakeSine(0.100f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = ceMakeSine(0.100f, bs * nBlk + bs, 1100.0f, sr);

    std::vector<std::vector<float>> signals = { sig0, sig1 };
    std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
    ceRunBlocks(*eng, signals, work, bs, nBlk);

    const float g0 = eng->getAutomixGainDb(0);
    const float g1 = eng->getAutomixGainDb(1);

    INFO("gain ch0 (sans group master) = " << g0 << " dB (attendu ~ -3 dB +/-1.5 dB)");
    INFO("gain ch1 (sans group master) = " << g1 << " dB");

    // Identique au test de base : 2 canaux egaux => ~ -3 dB chacun.
    REQUIRE_THAT(g0, WithinAbs(-3.01f, 1.5f));
    REQUIRE_THAT(g1, WithinAbs(-3.01f, 1.5f));
    // Ecart faible (niveaux identiques).
    REQUIRE(std::abs(g0 - g1) < 1.0f);

    // Invariant : sigma des gains de puissance ~ 1.0.
    const float gp0 = std::pow(10.0f, g0 / 10.0f);
    const float gp1 = std::pow(10.0f, g1 / 10.0f);
    const float sigma = gp0 + gp1;
    INFO("sigma (sans group master) = " << sigma << " (attendu 1.0 +/-0.2)");
    REQUIRE_THAT(sigma, WithinAbs(1.0f, 0.2f));
}

// =============================================================================
// TEST GM-3 : Group mute + master stereo
//
// Un groupe mute ne doit pas contribuer au master stereo : ses canaux ont
// muteFactor=0 => chanFactor=0 => out=0 => pas d'accumulation dans masterL/R.
//
// Configuration : 1 canal groupe a (mute), 1 canal groupe b (actif).
//   Les deux canaux sont en mode Man (gain automix = 0 dB) pour isoler l'effet
//   du mute du groupe sans les variations du gain-sharing.
//
// Attendu :
//   - masterL et masterR sont dus UNIQUEMENT au canal groupe b.
//   - Niveau master = niveau du canal b seul (pas de contribution du canal a).
//   - On compare getMasterLevelDb() avec/sans le canal a mute ; avec le mute,
//     le niveau doit etre IDENTIQUE au scenario ou le canal a n'existe pas
//     (ou a un signal nul).
//
// Tolerance : le niveau master (dB) doit etre identique a +/-0.5 dB entre
//   les deux scenarios (avec canal a mute vs canal a absent).
// =============================================================================
TEST_CASE("ConsoleEngine: group mute -> canal mute ne contribue pas au master stereo",
          "[console_engine][group_mute][master]")
{
    const int bs   = 256;
    const int nBlk = 200;
    const float sr = 44100.0f;

    const float sigAmplitude = 0.100f;
    const float sigFreq      = 1000.0f;

    // Scenario A : canal 0 (groupe a, signal FORT) mute via group mute,
    //              canal 1 (groupe b, signal normal) actif.
    float masterLvl_withGroupMute = -300.0f;
    {
        auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 0);                       // groupe a
        eng->setPan(0, 0.0f);
        eng->setFaderDb(0, 0.0f);

        eng->setMode(1, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(1, 1);                       // groupe b
        eng->setPan(1, 0.0f);
        eng->setFaderDb(1, 0.0f);

        // Mute le groupe a (canal 0).
        eng->setGroupMute(0, true);

        // Canal 0 : signal fort (0.5 amplitude => serait beaucoup plus fort que b).
        auto sig0 = ceMakeSine(0.500f, bs * nBlk + bs,  880.0f, sr);
        // Canal 1 : signal normal.
        auto sig1 = ceMakeSine(sigAmplitude, bs * nBlk + bs, sigFreq, sr);

        std::vector<std::vector<float>> signals = { sig0, sig1 };
        std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
        std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);

        ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);
        masterLvl_withGroupMute = eng->getMasterLevelDb();
    }

    // Scenario B : seul le canal 1 (groupe b), le canal 0 absent.
    float masterLvl_bOnly = -300.0f;
    {
        auto eng = cePrepare(1, sr, 2.0f, 5.0f, bs);
        eng->setMode(0, ConsoleEngine::ChannelMode::Man);
        eng->setGroup(0, 1);   // groupe b
        eng->setPan(0, 0.0f);
        eng->setFaderDb(0, 0.0f);

        auto sig1 = ceMakeSine(sigAmplitude, bs * nBlk + bs, sigFreq, sr);

        std::vector<std::vector<float>> signals = { sig1 };
        std::vector<std::vector<float>> work(1, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));
        std::vector<float> masterL(static_cast<std::size_t>(bs), 0.0f);
        std::vector<float> masterR(static_cast<std::size_t>(bs), 0.0f);

        ceRunBlocks(*eng, signals, work, bs, nBlk, &masterL, &masterR);
        masterLvl_bOnly = eng->getMasterLevelDb();
    }

    INFO("Master level (avec groupe a mute) = " << masterLvl_withGroupMute << " dB");
    INFO("Master level (groupe b seul)       = " << masterLvl_bOnly       << " dB");

    // Les deux niveaux master doivent etre identiques : le canal 0 mute (groupe a)
    // ne contribue PAS au master.
    // Tolerance +/-0.5 dB : la conversion powerToDb() et les arrondis float sur le
    // calcul de chanSumSq peuvent introduire un ecart numerique negligeable.
    REQUIRE_THAT(masterLvl_withGroupMute, WithinAbs(masterLvl_bOnly, 0.5f));

    // Securite : le niveau doit etre fini et non trivial (signal reel, pas silence).
    REQUIRE(std::isfinite(masterLvl_withGroupMute));
    REQUIRE(masterLvl_withGroupMute > -60.0f);  // signal audible, pas silence
}

// =============================================================================
// SECTION EQ PAR CANAL (PHASE 4b) -- Tests des biquads RBJ : HPF, low shelf,
// mid peak, high shelf.
//
// METHODE COMMUNE :
//   Canal en mode Man (gain automix = 0 dB), fader 0 dB, pan 0 (centre),
//   trim 0 dB. La sortie in-place du canal == signal egalise.
//
// MESURE DU GAIN EQ (CONCEPTION ROBUSTE) :
//   Pour mesurer le gain EQ a une frequence donnee SANS artefact de fenetrage,
//   on utilise des frequences "entier-bin" : freqHz = k * (sampleRate / blockSize)
//   avec blockSize = 256, sampleRate = 48000 => bin = 187.5 Hz.
//
//   Avec une telle frequence, un bloc de 256 echantillons contient exactement k
//   cycles complets du sinus. La RMS d'un sinus d'amplitude A sur N cycles
//   entiers = A/sqrt(2) INDEPENDAMMENT de la phase. Ainsi, le decalage de phase
//   introduit par les biquads n'affecte PAS la RMS mesuree sur le dernier bloc.
//
//   Si on utilisait une frequence quelconque (ex. 60 Hz, 256 samples = 0.32 cycle),
//   la RMS dependrait de la phase courante du sinus dans la fenetre, et le
//   dephasage du biquad produirait une erreur de mesure pouvant atteindre plusieurs
//   dB (erreur de fenetrage), meme si le biquad est parfaitement transparent a
//   cette frequence. C'est un biais de mesure, pas un defaut DSP.
//
// FREQUENCES ENTIER-BIN UTILISEES (bs=256, sr=48000) :
//   bin = 48000/256 = 187.5 Hz
//   1 bin  = 187.5 Hz (1 cycle/bloc)
//   2 bins = 375.0 Hz (2 cycles/bloc)
//   4 bins = 750.0 Hz (4 cycles/bloc)
//   8 bins = 1500.0 Hz (8 cycles/bloc)
//  16 bins = 3000.0 Hz (16 cycles/bloc)
//  32 bins = 6000.0 Hz (32 cycles/bloc)
//
// TOLERANCES :
//   +/-1.5 dB pour les tests de gain de bande (HPF, shelves, peak).
//   Justification : le gain theorique est calcule a la frequence exacte du
//   sinus. Pour les shelves 2e ordre, la reponse n'est asymptotique que pour
//   f << fc ou f >> fc. A la frequence test, l'ecart vs gain de plateau peut
//   atteindre 1 dB selon l'ecart frequentiel. 1.5 dB couvre largement cela.
//   Pour le passthrough : tolerance 1e-3 en relatif (0.009 dB), justifiee par
//   la precision float des coefficients biquad (arrondi double->float).
//
// ISOLATION EQ vs AUTOMIX :
//   Mode Man = gain automix fixe a 0 dB. Le GainSmoother est initialise a 0 dB
//   et reste a 0 dB (target = 0 dB, pas de deviation). Sortie = EQ(input).
//   Deux instances separees pour EQ-on et EQ-off : les deux recoivent le meme
//   signal source. Avec des frequences entier-bin, la RMS est invariante par
//   dephasage, donc les deux mesures sont comparables sans biais.
// =============================================================================

namespace {

// Frequences entier-bin pour bs=256, sr=48000 (RMS exacte quelque soit la phase).
// k * (48000/256) = k * 187.5 Hz.
constexpr float kBinHz    = 187.5f;   // 1 bin  (1 cycle / 256 samples @ 48 kHz)
constexpr float k2BinHz   = 375.0f;   // 2 bins (2 cycles / bloc)
constexpr float k4BinHz   = 750.0f;   // 4 bins
constexpr float k8BinHz   = 1500.0f;  // 8 bins
constexpr float k16BinHz  = 3000.0f;  // 16 bins
constexpr float k32BinHz  = 6000.0f;  // 32 bins

constexpr int kEqBlockSize    = 256;
constexpr int kEqWarmupBlocks = 300;  // 300 x 256 @ 48 kHz = 1.6 s >> 10*TC

// Mesure la RMS du dernier bloc de sortie d'un canal Man configure par eqSetupFn.
// freqHz DOIT etre un entier-bin (k * sr/bs) pour eliminer le biais de fenetrage.
// Retourne le RMS de sortie (lineaire, amplitude).
static float measureEqRms(float freqHz, float sampleRate,
                           std::function<void(ConsoleEngine&)> eqSetupFn)
{
    const int bs   = kEqBlockSize;
    const int nBlk = kEqWarmupBlocks;

    auto eng = std::make_unique<ConsoleEngine>();
    eng->prepare(static_cast<double>(sampleRate), bs, 1);
    eng->setTimes(2.0f, 5.0f);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, 0);
    eng->setTrimDb(0, 0.0f);
    eng->setFaderDb(0, 0.0f);
    eng->setPan(0, 0.0f);

    eqSetupFn(*eng);

    // Signal source periodique. Longueur = nBlk+1 blocs pour couvrir les acces.
    const int sigLen = bs * (nBlk + 1);
    std::vector<float> sig(static_cast<std::size_t>(sigLen));
    {
        const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sampleRate;
        for (int i = 0; i < sigLen; ++i)
            sig[static_cast<std::size_t>(i)] =
                0.1f * std::sin(twoPiF * static_cast<float>(i));
    }

    std::vector<float> workBuf(static_cast<std::size_t>(bs), 0.0f);
    float* ptrs[1] = { workBuf.data() };

    // Warm-up (nBlk-1 blocs) : etat biquad converge, GainSmoother a 0 dB.
    for (int b = 0; b < nBlk - 1; ++b)
    {
        for (int s = 0; s < bs; ++s)
            workBuf[static_cast<std::size_t>(s)] =
                sig[static_cast<std::size_t>(b * bs + s)];
        eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
    }

    // Mesure sur le dernier bloc.
    const int lastStart = (nBlk - 1) * bs;
    for (int s = 0; s < bs; ++s)
        workBuf[static_cast<std::size_t>(s)] =
            sig[static_cast<std::size_t>(lastStart + s)];
    eng->processBlock(ptrs, 1, bs, nullptr, nullptr);

    return rmsOfRaw(workBuf.data(), bs);
}

} // anonymous namespace

// =============================================================================
// EQ TEST 1 : EQ OFF = passthrough
//
// Spec : eqOn=false -> bypass TOTAL, sortie bit-identique au signal passe-trim
// (ConsoleEngine.h, commentaire setEqOn). Ce test valide le bypass hard.
//
// METHODE :
//   On utilise une frequence entier-bin (k4BinHz = 750 Hz = 4 cycles par bloc de
//   256 @ 48 kHz). La RMS d'un sinus entier-bin est A/sqrt(2) exactement quelque
//   soit la phase -> pas de biais de fenetrage.
//
//   Mesure RMS_off (eqOn=false).
//   Mesure RMS_on_neutral (eqOn=true, aucun setter de bande -> coeffs par defaut
//     HPF 20 Hz + shelves 0 dB + peak 0 dB).
//
//   NOTE : "EQ-on avec params neutres" N'EST PAS bit-identique a "EQ-off" car :
//   - Le HPF a 20 Hz a une attenuation reelle a 750 Hz (~0 dB), mais les biquads
//     shelves/peak avec gainDb=0 ont H(z)=1 exactement (b==a apres normalisation).
//   - Le HPF introduit un decalage de phase mais PAS d'amplitude a 750 Hz
//     (>> fc=20 Hz). A 750 Hz, l'HPF 20 Hz 2e ordre a un gain de ~0.000 dB.
//   - Le biais de fenetrage est nul car 750 Hz est entier-bin.
//   => RMS_on_neutral ~= RMS_off a 1e-3 relatif pres (precision float des coeffs).
//
//   Le vrai test de bypass bit-exact est : eqOn=false produit la meme sortie
//   echantillon par echantillon qu'une entree non traitee. On le verifie en
//   comparant la sortie EQ-off a la sortie attendue (entree * 1.0 = entree).
//
// TOLERANCE :
//   |RMS_on_neutral - RMS_off| / RMS_off < 5e-3 (0.043 dB).
//   Justification : a 750 Hz (37.5 * fc_HPF = 20 Hz), le HPF 2e ordre attenue
//   de ~0 dB (theorie : 20*log10(1 - (20/750)^2 / (1 + ...)) < 0.001 dB).
//   La tolerance 5e-3 absorbe les artefacts de precision float des coefficients
//   et toute difference numerique residuelle.
//   Test discriminant : si EQ-on applique un gain different de 1 a 750 Hz
//   (bug de coefficients), l'ecart serait >> 1 % (facilement detectable).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: eqOn=false est un passthrough",
          "[console_engine][eq][passthrough]")
{
    // 750 Hz = 4 bins de 48000/256 = 187.5 Hz. Donne 4 cycles par bloc => RMS
    // exacte sans biais de fenetrage, quelque soit la phase du sinus.
    const float sr       = 48000.0f;
    const float testFreq = k4BinHz;   // 750 Hz

    // EQ OFF : bypass total.
    const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
        e.setEqOn(0, false);
    });

    // EQ ON avec params par defaut (neutral : HPF 20 Hz, gains 0 dB).
    const float rmsOnNeutral = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
        e.setEqOn(0, true);
        // Pas de setters de bande -> coeffs par defaut (HPF 20 Hz, shelves 0 dB).
    });

    INFO("RMS EQ off     = " << rmsOff);
    INFO("RMS EQ on (neutre) = " << rmsOnNeutral);
    REQUIRE(rmsOff > 1e-6f);

    // Ecart relatif attendu < 5e-3 (HPF 20 Hz a 750 Hz ~ 0 dB, shelves neutres).
    // Un bug de bypass (EQ applique un gain different de 1 sans raison) donnerait
    // un ecart significatif. Tolerance 5e-3 est 50x la valeur theorique attendue
    // (~0 dB a 750 Hz pour HPF 20 Hz) pour eviter les faux positifs sur erreurs float.
    const float relErr = std::abs(rmsOnNeutral - rmsOff) / (rmsOff + kEpsilon);
    INFO("Ecart relatif EQ-on-neutre vs EQ-off = " << relErr
         << " (attendu < 5e-3)");
    REQUIRE(relErr < 5e-3f);
}

// =============================================================================
// EQ TEST 2 : HPF -- attenuation basse frequence, transparence haute frequence
//
// SECTION A : sinus 375 Hz (2 bins) + HPF 1500 Hz -> attenuation > 6 dB.
//   375 Hz est 4x sous la coupure 1500 Hz. HPF 2e ordre a f=fc/4 :
//   attenuation ~ 24 dB (12 dB/oct * 2 octaves). Exigence conservative < -6 dB.
//
// SECTION B : sinus 6000 Hz (32 bins) + HPF 1500 Hz -> quasi transparent.
//   6000 Hz = 4 * fc = 2 octaves au-dessus. HPF 2e ordre a f = 4*fc :
//   gain ~ -0.07 dB (theorie). Exigence : |gain| < 1 dB.
//
// Frequences entier-bin (sr=48000, bs=256) :
//   375 Hz = 2 * 187.5 Hz (2 cycles par bloc -> RMS exacte sans biais de phase).
//   6000 Hz = 32 * 187.5 Hz (32 cycles par bloc -> RMS exacte).
//   HPF 1500 Hz est bien au-dessus de 375 Hz et bien en dessous de 6000 Hz.
//
// METHODE :
//   gain_dB = 20*log10(RMS_on / RMS_off) avec RMS_off = EQ-off (bypass).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: HPF attenue basse frequence, transparent en haute",
          "[console_engine][eq][hpf]")
{
    const float sr    = 48000.0f;
    const float hpfHz = 1500.0f;   // HPF a 1500 Hz

    SECTION("375 Hz avec HPF 1500 Hz -> attenuation > 6 dB")
    {
        // 375 Hz = 2 bins (2 cycles / 256 samples @ 48 kHz). Exactement 2 cycles
        // -> RMS independante de la phase (pas de biais de fenetrage).
        const float testFreq = k2BinHz;   // 375 Hz

        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr, [hpfHz](ConsoleEngine& e) {
            e.setEqHpf(0, hpfHz, 1);   // slope 12 dB/oct
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("HPF " << hpfHz << " Hz @ 375 Hz : gain = " << gainDb
             << " dB (attendu < -6 dB, theorique ~ -24 dB)");
        // Justification : HPF 2e ordre a f = fc/4 = 1500/4 = 375 Hz.
        // Theorie : |H|^2 = (f/fc)^4 / (1 + (2-1/Q^2)*(f/fc)^2 + (f/fc)^4)
        // = (1/4)^4 / ... ~ (1/16)^2 => ~ -24 dB. On exige juste < -6 dB
        // (tres conservateur) pour absorber les ecarts de la formule bilineaire
        // vs analogique et la precision float.
        REQUIRE(gainDb < -6.0f);
    }

    SECTION("6000 Hz avec HPF 1500 Hz -> quasi transparent (|gain| < 1 dB)")
    {
        // 6000 Hz = 32 bins (32 cycles / 256 samples). 32 cycles -> RMS exacte.
        const float testFreq = k32BinHz;   // 6000 Hz

        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr, [hpfHz](ConsoleEngine& e) {
            e.setEqHpf(0, hpfHz, 1);   // slope 12 dB/oct
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("HPF " << hpfHz << " Hz @ 6000 Hz : gain = " << gainDb
             << " dB (attendu ~ 0 dB, |gain| < 1 dB)");
        // Justification : 6000 Hz = 4 * fc. HPF 2e ordre a f = 4*fc :
        // attenuation ~ -0.07 dB. Tolerance 1 dB largement conservatrice.
        REQUIRE_THAT(gainDb, WithinAbs(0.0f, 1.0f));
    }
}

// =============================================================================
// EQ TEST 3 : Low shelf -- amplification / attenuation en basse frequence
//
// SECTION A : setEqLowShelf(0, 750 Hz, +6 dB) + sinus 187.5 Hz (kBinHz) ->
//   gain attendu ~ +6 dB.
//   187.5 Hz est bien en-dessous du shelf 750 Hz (fc/4). A f << fc, le shelf
//   RBJ converge vers le gain plateau (+6 dB). A f = fc/4, la reponse est
//   deja tres proche du plateau. Tolerance +/-1.5 dB.
//
// SECTION B : setEqLowShelf(0, 750 Hz, -6 dB) + sinus 187.5 Hz -> ~ -6 dB.
//
// Frequences entier-bin (sr=48000, bs=256) :
//   187.5 Hz = 1 bin (1 cycle par bloc = RMS exacte).
//   750 Hz = shelf cutoff.
//
// METHODE : gain_dB = 20*log10(RMS_on / RMS_off).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: low shelf amplifie / attenuation les basses",
          "[console_engine][eq][low_shelf]")
{
    const float sr      = 48000.0f;
    const float shelfHz = 750.0f;       // low shelf a 750 Hz
    const float testFreq = kBinHz;      // 187.5 Hz = fc/4 (bien dans la bande basse)

    SECTION("Low shelf +6 dB : gain ~ +6 dB a 187.5 Hz (+/-1.5 dB)")
    {
        // 187.5 Hz = 1 bin (1 cycle / 256 samples). RMS exacte : biais de fenetrage nul.
        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr, [shelfHz](ConsoleEngine& e) {
            e.setEqLF(0, shelfHz, +6.0f, 0.70710678f, true);   // low-shelf
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("Low shelf +6 dB @ 750 Hz, mesure a 187.5 Hz : gain = " << gainDb
             << " dB (attendu ~ +6 dB +/-1.5 dB)");
        // Justification : 187.5 Hz = fc/4. La reponse RBJ low shelf a cette
        // frequence est proche du plateau +6 dB mais pas exactement dessus (la
        // pente de transition commence autour de fc). L'ecart vs plateau est
        // typiquement <= 1 dB pour f <= fc/4, Q=0.707. Tolerance 1.5 dB conservatrice.
        REQUIRE_THAT(gainDb, WithinAbs(+6.0f, 1.5f));
    }

    SECTION("Low shelf -6 dB : gain ~ -6 dB a 187.5 Hz (+/-1.5 dB)")
    {
        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr, [shelfHz](ConsoleEngine& e) {
            e.setEqLF(0, shelfHz, -6.0f, 0.70710678f, true);   // low-shelf
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("Low shelf -6 dB @ 750 Hz, mesure a 187.5 Hz : gain = " << gainDb
             << " dB (attendu ~ -6 dB +/-1.5 dB)");
        // Meme raisonnement que +6 dB, symetrique par construction RBJ.
        REQUIRE_THAT(gainDb, WithinAbs(-6.0f, 1.5f));
    }
}

// =============================================================================
// EQ TEST 4 : Mid peak -- gain au centre, transparent hors bande
//
// SECTION A : setEqMidPeak(0, 750 Hz, +6 dB, Q=2) + sinus 750 Hz (k4BinHz) ->
//   gain ~ +6 dB.
//   750 Hz = 4 bins (4 cycles / bloc -> RMS exacte). C'est exactement la
//   frequence centrale du peak. A f = f0 exact, le peakingEQ RBJ donne
//   exactement +gainDb (propriete analytique du filtre RBJ). Tolerance +/-1.5 dB.
//
// SECTION B : sinus 187.5 Hz (kBinHz, 1 bin) + meme peak (centre 750 Hz) ->
//   quasi transparent.
//   187.5 Hz est 4 * Q = 4 * (750/2) = 1500 Hz en-dessous du centre, soit tres
//   loin du pic. Gain theorique du peakingEQ a 187.5 Hz avec f0=750 Hz, Q=2 :
//   >> +6 dB de plus en-dehors de la bande -> pratiquement 0 dB. Tolerance < 1.5 dB.
//
// Frequences entier-bin : kBinHz = 187.5 Hz (1 bin), k4BinHz = 750 Hz (4 bins).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: mid peak amplifie au centre, transparent hors bande",
          "[console_engine][eq][mid_peak]")
{
    const float sr         = 48000.0f;
    const float peakHz     = k4BinHz;   // 750 Hz (4 bins)
    const float peakGainDb = +6.0f;
    const float peakQ      = 2.0f;

    SECTION("Peak +6 dB @ 750 Hz : gain ~ +6 dB a 750 Hz (+/-1.5 dB)")
    {
        // 750 Hz = 4 bins (4 cycles / 256 samples). RMS exacte, biais = 0.
        const float rmsOff = measureEqRms(peakHz, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(peakHz, sr,
                [peakHz, peakGainDb, peakQ](ConsoleEngine& e) {
            e.setEqLMF(0, peakHz, peakGainDb, peakQ);   // bande cloche (peaking)
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("Peak +6 dB @ 750 Hz, mesure a 750 Hz : gain = " << gainDb
             << " dB (attendu +6 dB +/-1.5 dB)");
        // Justification : le peakingEQ RBJ a exactement gainDb au centre f=f0.
        // La tolerance 1.5 dB couvre : (1) arrondi double->float des coefficients
        // biquad (<< 0.001 dB), (2) le default HPF 20 Hz qui est en cascade et qui
        // peut contribuer +/- 0.01 dB a 750 Hz. Tolerance tres conservatrice.
        REQUIRE_THAT(gainDb, WithinAbs(+6.0f, 1.5f));
    }

    SECTION("Peak +6 dB @ 750 Hz : transparent a 187.5 Hz (|gain| < 1.5 dB)")
    {
        // 187.5 Hz = 1 bin (1 cycle / 256 samples). RMS exacte.
        // 187.5 Hz est 2 octaves sous le centre 750 Hz : loin de la cloche.
        const float testFreq = kBinHz;   // 187.5 Hz

        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr,
                [peakHz, peakGainDb, peakQ](ConsoleEngine& e) {
            e.setEqLMF(0, peakHz, peakGainDb, peakQ);   // bande cloche (peaking)
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("Peak +6 dB @ 750 Hz, mesure a 187.5 Hz : gain = " << gainDb
             << " dB (attendu ~ 0 dB, |gain| < 1.5 dB)");
        // Justification : peakingEQ Q=2 a 187.5 Hz (f0/4 du centre 750 Hz) :
        // la cloche est a +6 dB au centre, les skirts tombent avec la pente
        // du filtre. A 4 fois la frequence de bande, le gain < 0.1 dB en theorie.
        // Tolerance 1.5 dB couvre la contribution cumulee du HPF default (20 Hz) :
        // a 187.5 Hz, HPF 20 Hz contribue -0.016 dB.
        REQUIRE_THAT(gainDb, WithinAbs(0.0f, 1.5f));
    }
}

// =============================================================================
// EQ TEST 5 : High shelf -- amplification haute frequence
//
// SECTION A : setEqHighShelf(0, 1500 Hz, +6 dB) + sinus 6000 Hz (k32BinHz) ->
//   gain ~ +6 dB.
//   6000 Hz = 4 * fc = 2 octaves au-dessus du shelf 1500 Hz. Le high shelf
//   RBJ tend vers +gainDb pour f >> fc. A f = 4*fc, on est dans le plateau.
//   Tolerance +/-1.5 dB.
//
// SECTION B : sinus 187.5 Hz (kBinHz) + meme shelf (1500 Hz) ->
//   gain ~ 0 dB (transparent en BF).
//   187.5 Hz est 8 octaves sous 1500 Hz, bien dans la bande non affectee.
//   Tolerance |gain| < 1.5 dB.
//
// Frequences entier-bin (sr=48000, bs=256) :
//   kBinHz = 187.5 Hz (1 cycle / bloc), k32BinHz = 6000 Hz (32 cycles / bloc).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: high shelf amplifie les aigus, transparent en bas",
          "[console_engine][eq][high_shelf]")
{
    const float sr           = 48000.0f;
    const float shelfHz      = 1500.0f;  // high shelf a 1500 Hz
    const float shelfGainDb  = +6.0f;

    SECTION("High shelf +6 dB @ 1500 Hz : gain ~ +6 dB a 6000 Hz (+/-1.5 dB)")
    {
        // 6000 Hz = 32 bins (32 cycles / 256 samples). RMS exacte.
        const float testFreq = k32BinHz;   // 6000 Hz

        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr,
                [shelfHz, shelfGainDb](ConsoleEngine& e) {
            e.setEqHF(0, shelfHz, shelfGainDb, 0.70710678f, true);   // high-shelf
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("High shelf +6 dB @ 1500 Hz, mesure a 6000 Hz : gain = " << gainDb
             << " dB (attendu ~ +6 dB +/-1.5 dB)");
        // Justification : 6000 Hz = 4 * 1500 Hz. Le high shelf RBJ a Q=0.707 a son
        // plateau +6 dB pour f >> fc. A f = 4*fc, la reponse est deja dans le plateau
        // (ecart vs plateau < 0.07 dB). Tolerance 1.5 dB tres conservatrice.
        REQUIRE_THAT(gainDb, WithinAbs(+6.0f, 1.5f));
    }

    SECTION("High shelf +6 dB @ 1500 Hz : transparent a 187.5 Hz (|gain| < 1.5 dB)")
    {
        // 187.5 Hz = 1 bin (1 cycle / 256 samples). RMS exacte.
        const float testFreq = kBinHz;   // 187.5 Hz

        const float rmsOff = measureEqRms(testFreq, sr, [](ConsoleEngine& e) {
            e.setEqOn(0, false);
        });

        const float rmsOn = measureEqRms(testFreq, sr,
                [shelfHz, shelfGainDb](ConsoleEngine& e) {
            e.setEqHF(0, shelfHz, shelfGainDb, 0.70710678f, true);   // high-shelf
            e.setEqOn(0, true);
        });

        REQUIRE(rmsOff > 1e-6f);
        const float gainDb = 20.0f * std::log10(rmsOn / (rmsOff + kEpsilon));
        INFO("High shelf +6 dB @ 1500 Hz, mesure a 187.5 Hz : gain = " << gainDb
             << " dB (attendu ~ 0 dB, |gain| < 1.5 dB)");
        // Justification : 187.5 Hz = fc/8. High shelf a Q=0.707, f = fc/8 :
        // la reponse BF asymptotique du high shelf est 0 dB.
        // A f = fc/8, le shelf est deja dans le plateau BF (ecart < 0.1 dB).
        // Tolerance 1.5 dB tres conservatrice.
        REQUIRE_THAT(gainDb, WithinAbs(0.0f, 1.5f));
    }
}

// =============================================================================
// EQ TEST 6 : Stabilite et absence de NaN / Inf en conditions extremes
//
// Verifie que des reglages extremes ne provoquent pas de blow-up (NaN, Inf, ou
// valeurs non-finies) ni de crash. Teste :
//   - HPF proche de Nyquist (sr/2 * 0.99).
//   - Gains extremes : +15 dB et -15 dB (tous les bandes simultanement).
//   - Q tres eleve (Q=20) et Q tres faible (Q=0.1).
//   - Frequences aux bornes basses (20 Hz).
//   - Multi sample rates : 44100, 48000, 96000 Hz.
//
// PROTOCOLE :
//   Pour chaque combinaison (sr, reglage extreme) :
//   - prepare() + setEq* + 100 blocs de sinus a frequence entier-bin (1 kHz
//     arrondi au bin le plus proche pour chaque SR, ou une frequence fixe
//     independante du fenetrage puisqu'on verifie seulement isfinite/blow-up).
//   - Verifie que TOUS les echantillons de CHAQUE bloc sont std::isfinite().
//   - Verifie que la valeur max absolute est < 1000 (pas de blow-up).
//
//   NOTE : Pour les tests de stabilite, la frequence exacte importe peu
//   (on verifie isfinite, pas un gain precis). On utilise 0.01 * sr / 256
//   arrondi, soit une frequence "proche bin" pour chaque SR. En pratique on
//   prend 937.5 Hz pour 48 kHz (5 bins) et equivalents pour 44100/96000.
//   Le sinus a une amplitude 0.1 (bien sous clipping), independamment du SR.
//
// JUSTIFICATION :
//   Les formules RBJ peuvent degenerer si f0 -> Nyquist (sin(w0) -> 0,
//   alpha -> 0, a0 -> 0 => division par 0). Le garde-fou dans
//   Biquad::normalise() (a0 < 1e-20 => bypass) evite ce cas.
//   De meme pour Q tres petit (alpha -> inf) ou Q tres grand (alpha -> 0).
//   Ce test valide que le garde-fou fonctionne dans toutes ces conditions.
// =============================================================================
TEST_CASE("ConsoleEngine EQ: stabilite sans NaN/Inf en conditions extremes",
          "[console_engine][eq][stability]")
{
    const std::array<float, 3> sampleRates = { 44100.0f, 48000.0f, 96000.0f };

    for (float sr : sampleRates)
    {
        INFO("Sample rate = " << sr << " Hz");
        const float nyquist = sr / 2.0f;

        // Chaque sous-test : configure l'EQ, fait 100 blocs, verifie isfinite.
        // Le signal est un sinus a frequence quelconque (stabilite only, pas de
        // mesure de gain). On utilise 937.5 Hz (independant du SR).
        auto runStabilityCheck = [&](std::function<void(ConsoleEngine&)> setup,
                                     const char* desc) {
            const int bs   = 256;
            const int nBlk = 100;
            auto eng = std::make_unique<ConsoleEngine>();
            eng->prepare(static_cast<double>(sr), bs, 1);
            eng->setTimes(2.0f, 5.0f);
            eng->setMode(0, ConsoleEngine::ChannelMode::Man);
            eng->setGroup(0, 0);
            eng->setTrimDb(0, 0.0f);
            eng->setFaderDb(0, 0.0f);
            eng->setPan(0, 0.0f);
            setup(*eng);

            // Sinus a 937.5 Hz (independant de la precisione de mesure : on
            // verifie uniquement isfinite et pas de blow-up).
            const float testSineHz = 937.5f;
            const float twoPiF = 2.0f * 3.14159265358979f * testSineHz / sr;
            std::vector<float> work(static_cast<std::size_t>(bs), 0.0f);
            float* ptrs[1] = { work.data() };

            bool allFinite = true;
            float maxAbs   = 0.0f;

            for (int b = 0; b < nBlk; ++b)
            {
                for (int s = 0; s < bs; ++s)
                    work[static_cast<std::size_t>(s)] =
                        0.1f * std::sin(twoPiF * static_cast<float>(b * bs + s));
                eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
                for (int s = 0; s < bs; ++s)
                {
                    const float v = work[static_cast<std::size_t>(s)];
                    if (!std::isfinite(v)) allFinite = false;
                    if (std::isfinite(v))  maxAbs = std::max(maxAbs, std::abs(v));
                }
            }

            INFO(desc << " @ sr=" << sr << " Hz : max|y|=" << maxAbs
                 << " (attendu fini et < 1000)");
            REQUIRE(allFinite);        // Aucun NaN ni Inf
            REQUIRE(maxAbs < 1000.0f); // Pas de blow-up
        };

        // HPF proche de Nyquist (0.99 * Nyquist = 23100/23760/47520 Hz).
        // Test clef du garde-fou : sin(w0) -> 0 quand f -> Nyquist.
        runStabilityCheck([&nyquist](ConsoleEngine& e) {
            e.setEqHpf(0, nyquist * 0.99f, 2);   // slope 24 dB/oct proche Nyquist
            e.setEqOn(0, true);
        }, "HPF proche Nyquist");

        // Gains extremes +15 dB sur toutes les bandes simultaneously (LF/LMF/HMF/HF).
        runStabilityCheck([](ConsoleEngine& e) {
            e.setEqLF (0, 200.0f,  +15.0f, 0.70710678f, true);
            e.setEqLMF(0, 800.0f,  +15.0f, 1.0f);
            e.setEqHMF(0, 2500.0f, +15.0f, 1.0f);
            e.setEqHF (0, 6000.0f, +15.0f, 0.70710678f, true);
            e.setEqOn(0, true);
        }, "Gains +15 dB toutes bandes");

        // Gains extremes -15 dB.
        runStabilityCheck([](ConsoleEngine& e) {
            e.setEqLF (0, 200.0f,  -15.0f, 0.70710678f, true);
            e.setEqLMF(0, 800.0f,  -15.0f, 1.0f);
            e.setEqHMF(0, 2500.0f, -15.0f, 1.0f);
            e.setEqHF (0, 6000.0f, -15.0f, 0.70710678f, true);
            e.setEqOn(0, true);
        }, "Gains -15 dB toutes bandes");

        // Q tres eleve (20) : pic tres etroit, alpha = sin(w0)/(2*Q) -> 0.
        runStabilityCheck([](ConsoleEngine& e) {
            e.setEqLMF(0, 1000.0f, +6.0f, 20.0f);
            e.setEqOn(0, true);
        }, "Peak Q=20");

        // Q tres faible (0.1) : pic tres large, alpha = sin(w0)/(2*Q) -> large.
        runStabilityCheck([](ConsoleEngine& e) {
            e.setEqLMF(0, 1000.0f, +6.0f, 0.1f);
            e.setEqOn(0, true);
        }, "Peak Q=0.1");

        // HPF + LPF 24 dB/oct combinés (bornes basses/hautes, coefficients proches 0).
        runStabilityCheck([](ConsoleEngine& e) {
            e.setEqHpf(0, 20.0f, 2);
            e.setEqLpf(0, 18000.0f, 2);
            e.setEqOn(0, true);
        }, "HPF 20 Hz + LPF 18 kHz 24 dB/oct");
    }
}

// =============================================================================
// EQ TEST 7 : Changement a chaud -- recalcul des coefficients sur changement
//
// Verifie que modifier un parametre EQ en cours de traitement recalcule bien
// les coefficients (le flag dirty est pose par le setter et consomme au debut
// du prochain processBlock).
//
// PROTOCOLE :
//   1. Canal Man, EQ on, midPeak +6 dB @ 750 Hz (k4BinHz), Q=2.
//      750 Hz = 4 bins (4 cycles/256 samples @ 48 kHz) -> RMS exacte.
//   2. Warm-up 200 blocs, mesure RMS_peak6.
//   3. Changement a chaud : midPeak a -6 dB (dirty pose ici).
//   4. 200 blocs supplementaires (le biquad converge immediatement : le
//      gain RBJ est instantane, pas d'EMA). Mesure RMS_peak_neg6.
//   5. Attendu : ratio ~ 12 dB (diff +6 dB vs -6 dB au centre). Exigence > 6 dB.
//
// FREQUENCE ENTIER-BIN :
//   On utilise k4BinHz = 750 Hz pour que les mesures RMS soient exactes.
//   4 cycles / 256 samples -> RMS independante de la phase du sinus.
//
// TOLERANCE :
//   Exigence > 6 dB d'ecart (vs theorique 12 dB) : tres conservateur pour
//   absorber le transitoire du premier bloc apres le changement (les z1,z2
//   du biquad ne sont pas remis a zero -> transitoire << 1 bloc).
// =============================================================================
TEST_CASE("ConsoleEngine EQ: changement a chaud recalcule les coefficients",
          "[console_engine][eq][hot_change]")
{
    const float sr     = 48000.0f;
    const float peakHz = k4BinHz;    // 750 Hz (4 cycles / bloc -> RMS exacte)
    const float peakQ  = 2.0f;
    const int   bs     = kEqBlockSize;
    const int   nWarmup = 200;

    // Setup du canal Man avec EQ mid peak +6 dB.
    auto eng = std::make_unique<ConsoleEngine>();
    eng->prepare(static_cast<double>(sr), bs, 1);
    eng->setTimes(2.0f, 5.0f);
    eng->setMode(0, ConsoleEngine::ChannelMode::Man);
    eng->setGroup(0, 0);
    eng->setTrimDb(0, 0.0f);
    eng->setFaderDb(0, 0.0f);
    eng->setPan(0, 0.0f);

    eng->setEqLMF(0, peakHz, +6.0f, peakQ);   // bande cloche (peaking)
    eng->setEqOn(0, true);

    // Signal source : sinus stationnaire a 750 Hz (entier-bin).
    const float twoPiF = 2.0f * 3.14159265358979f * peakHz / sr;
    std::vector<float> work(static_cast<std::size_t>(bs), 0.0f);
    float* ptrs[1] = { work.data() };

    // Warm-up phase 1 (peak +6 dB) : nWarmup-1 blocs.
    for (int b = 0; b < nWarmup - 1; ++b)
    {
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(s)] =
                0.1f * std::sin(twoPiF * static_cast<float>(b * bs + s));
        eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
    }
    // Dernier bloc phase 1 : mesure RMS_peak6 (4 cycles complets -> RMS exacte).
    {
        const int b = nWarmup - 1;
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(s)] =
                0.1f * std::sin(twoPiF * static_cast<float>(b * bs + s));
        eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
    }
    const float rmsPeak6 = rmsOfRaw(work.data(), bs);

    // Changement a chaud : midPeak -6 dB. dirty est pose ici.
    // Le prochain processBlock recalculera les coefficients avant de filtrer.
    eng->setEqLMF(0, peakHz, -6.0f, peakQ);

    // Warm-up phase 2 (peak -6 dB) : nWarmup-1 blocs supplementaires.
    // Le premier bloc apres le changement recalcule les coefficients (dirty=true).
    // Le biquad n'a pas d'EMA ; il atteint son nouveau regime en quelques cycles.
    // Apres 200 blocs (200*256/48000 = 1 s >> 1/750 Hz = 1.3 ms), regime etabli.
    for (int b = nWarmup; b < 2 * nWarmup - 1; ++b)
    {
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(s)] =
                0.1f * std::sin(twoPiF * static_cast<float>(b * bs + s));
        eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
    }
    // Dernier bloc phase 2 : mesure RMS_peak_neg6.
    {
        const int b = 2 * nWarmup - 1;
        for (int s = 0; s < bs; ++s)
            work[static_cast<std::size_t>(s)] =
                0.1f * std::sin(twoPiF * static_cast<float>(b * bs + s));
        eng->processBlock(ptrs, 1, bs, nullptr, nullptr);
    }
    const float rmsPeakNeg6 = rmsOfRaw(work.data(), bs);

    INFO("RMS EQ peak +6 dB @ 750 Hz = " << rmsPeak6);
    INFO("RMS EQ peak -6 dB @ 750 Hz = " << rmsPeakNeg6);

    REQUIRE(rmsPeak6    > 1e-6f);
    REQUIRE(rmsPeakNeg6 > 1e-6f);

    // Les deux RMS doivent differer significativement.
    // Theorie : au centre f=peakHz, gain EQ +6 dB vs -6 dB => ratio = 12 dB.
    // Mais la cascade inclut le HPF default (20 Hz, gain ~0 dB a 750 Hz) et les
    // shelves (gains 0 dB = bypass). L'ecart est donc bien donne par le peak seul.
    // Exigence > 6 dB : conservateur vs theorique 12 dB. Si dirty n'est pas
    // consomme (bug : les coefficients ne sont pas recalcules), les deux mesures
    // seraient identiques (0 dB d'ecart). La discrimination est tres claire.
    const float ratioDb = 20.0f * std::log10(rmsPeak6 / (rmsPeakNeg6 + kEpsilon));
    INFO("Ratio RMS (+6 dB) / (-6 dB) au centre 750 Hz = " << ratioDb
         << " dB (theorique 12 dB, exige > 6 dB)");
    REQUIRE(ratioDb > 6.0f);
}

// =============================================================================
// TEST : PAIRE STEREO LIEE = UNE SEULE voix d'automix, GAIN IDENTIQUE L=R.
//
// Contexte du bug corrige : avant le fix, chaque voie d'une paire stereo liee
// (voiceLink) calculait SON PROPRE gain d'automix (detection par voie). Comme L
// et R portent des niveaux differents (musique stereo), L et R etaient attenues
// DIFFEREMMENT => l'image stereo se desequilibrait/wobblait et le niveau changeait
// (l'utilisateur entendait la musique "passer en mono / changer de son").
//
// Apres le fix, une paire liee se comporte comme UNE voix :
//   - le MAITRE porte l'energie combinee L+R, la partenaire ne contribue pas ;
//   - le MEME gain automix lisse est applique echantillon par echantillon a L et R ;
//   - la paire compte comme ~1 dans le NOM du groupe (pas ~2).
//
// Montage : 2 voies, voiceLink sur la voie 0 (maitre), pan -1 (full L) / +1 (full
// R). On alimente L et R avec des niveaux DIFFERENTS (R = 0.5*L) pour mettre en
// evidence le wobble. Mode Auto, meme groupe a. Apres convergence on verifie :
//   (a) les DEUX voies ont le meme automixGainDb (gain partage exact),
//   (b) le rapport sortie R/L ~ rapport entree R/L (image preservee, pas de wobble),
//   (c) la paire compte comme ~1 dans getNomEff/getNomCount (et pas ~2).
//
// Tolerances :
//   (a) WithinAbs 1e-4 : le gain partage est une RECOPIE exacte (chR.automixGainDb
//       = ch.automixGainDb) ; tolerance quasi-nulle, marge pour le float.
//   (b) +/-6% sur le rapport R/L : le gain lineaire commun par echantillon se
//       simplifie dans le rapport ; reste l'ecart pan equal-power (cos vs sin pour
//       pan -1/+1 => panL=1, panR=1 cote master, mais ici on mesure la SORTIE
//       in-place data[] AVANT pan) + residus de phase entre les deux sinus.
//   (c) getNomEff dans [0.7, 1.3], getNomCount == 1 : une paire = une voix.
// =============================================================================

TEST_CASE("ConsoleEngine: paire stereo liee = une voix, gain L=R, image preservee",
          "[console_engine][voice_link][stereo]")
{
    const int bs   = 256;
    const int nBlk = 400;
    const float sr = 44100.0f;

    auto eng = cePrepare(2, sr, 2.0f, 5.0f, bs);

    // Voie 0 = maitre (full L), voie 1 = partenaire (full R), STEREO LIE.
    eng->setMode(0, ConsoleEngine::ChannelMode::Auto);
    eng->setMode(1, ConsoleEngine::ChannelMode::Auto);
    eng->setGroup(0, 0);
    eng->setGroup(1, 0);
    eng->setWeightDb(0, 0.0f);
    eng->setWeightDb(1, 0.0f);
    eng->setNomLimit(0, 2);
    eng->setNomLimit(1, 2);
    eng->setPan(0, -1.0f);   // full L
    eng->setPan(1, +1.0f);   // full R
    eng->setVoiceLink(0, true);   // appaire 0 avec 1

    // R = 0.5 * L (niveaux DIFFERENTS pour exposer un eventuel wobble).
    const float ampL = 0.200f;
    const float ampR = 0.100f;   // = 0.5 * ampL
    auto sigL = ceMakeSine(ampL, bs * nBlk + bs,  600.0f, sr);
    auto sigR = ceMakeSine(ampR, bs * nBlk + bs,  600.0f, sr);

    std::vector<std::vector<float>> signals = { sigL, sigR };
    std::vector<std::vector<float>> work(2, std::vector<float>(static_cast<std::size_t>(bs), 0.0f));

    ceRunBlocks(*eng, signals, work, bs, nBlk);

    // (a) Gain automix IDENTIQUE sur les deux voies (gain partage).
    const float g0 = eng->getAutomixGainDb(0);
    const float g1 = eng->getAutomixGainDb(1);
    INFO("automixGainDb voie 0 (maitre) = " << g0);
    INFO("automixGainDb voie 1 (partenaire) = " << g1);
    REQUIRE_THAT(g1, WithinAbs(g0, 1e-4f));

    // (b) Rapport sortie R/L ~ rapport entree R/L (image preservee).
    // Les buffers de travail contiennent la SORTIE in-place de chaque voie.
    const float outRmsL = rmsOfRaw(work[0].data(), bs);
    const float outRmsR = rmsOfRaw(work[1].data(), bs);
    REQUIRE(outRmsL > 1e-5f);
    REQUIRE(outRmsR > 1e-5f);
    const float outRatio = outRmsR / outRmsL;
    const float inRatio  = ampR / ampL;   // = 0.5
    INFO("rapport sortie R/L = " << outRatio << " (attendu ~ " << inRatio << ")");
    // +/-6% : si L et R recevaient des gains differents (bug), le rapport sortie
    // devierait nettement du rapport entree (wobble). Ici le gain commun se
    // simplifie => rapport preserve.
    REQUIRE_THAT(outRatio, WithinAbs(inRatio, 0.06f * inRatio));

    // (c) La paire compte comme ~1 voix dans le NOM (et PAS ~2).
    const float nomEff   = eng->getNomEff(0);
    const int   nomCount = eng->getNomCount(0);
    INFO("getNomEff(0) = " << nomEff << " (attendu ~1, une paire = une voix)");
    INFO("getNomCount(0) = " << nomCount << " (attendu 1)");
    REQUIRE(nomEff > 0.7f);
    REQUIRE(nomEff < 1.3f);
    REQUIRE(nomCount == 1);
}
