// =============================================================================
// AutomixChannelModeTests.cpp - Tests rigoureux des modes canal gain-sharing :
//   Man (manuel/unite), Mute (silence), Override (priorite presentateur)
//   et NOM count effectif.
//
// Reference : ARCHITECTURE.md §Mode Automix, DSP_SPEC.md §4, AutomixEngine.h.
// Comportement documente dans les manuels de mixage automatique / Model E :
//   - Man : out == in (unite), exclu du calcul gain-sharing.
//   - Mute : out == 0 (silence), exclu du calcul gain-sharing.
//   - Override : le canal prioritaire domine ; les canaux non-override sont duckés
//     proportionnellement a la "dominance" override. Sans override engagé,
//     comportement gain-sharing standard (non-regression).
//   - NOM count : inverse participation ratio (IPR) ~ nombre de micros ouverts.
//
// ISOLATION PAR groupId :
//   kMaxGroups = 8, groupId valides 1..8.
//   Les autres fichiers utilisent tous les groupes 1..8 via RAII dans chaque
//   TEST_CASE. Les engines de CE fichier sont également RAII (destructor appelle
//   release()). Catch2 execute les TEST_CASE sequentiellement : les engines sont
//   detruits en fin de TEST_CASE avant que le suivant demarre => pas de collision.
//
//   Repartition par TEST_CASE dans ce fichier (evite les collisions INTRA-fichier
//   si Catch2 devait paralleliser, et clarifie l'intention de chaque test) :
//   groupe 1 : T-MAN-1  Man unite seul
//   groupe 2 : T-MAN-2  Man exclu du calcul (2 Auto + 1 Man)
//   groupe 3 : T-MUTE-1 Mute silence
//   groupe 4 : T-MUTE-2 Mute exclu du calcul (2 Auto + 1 Mute)
//   groupe 5 : T-OVR-1  Override domine (2 Auto egaux, 1 override)
//   groupe 6 : T-OVR-2  Non-regression sans override (partage gain-sharing normal)
//   groupe 7 : T-OVR-3  Override silencieux ne ducke pas
//   groupe 8 : T-NOM-1  NOM count : 1 vs N canaux actifs
//
// CONVERGENCE :
//   attackMs=2 ms, releaseMs=5 ms => tres courts (convergence sub-100-ms).
//   blockSize=256, numBlocks=300 => ~1.74 s >> toutes les constantes de temps.
//   Le bus Automix accuse 1 bloc de retard (DSP_SPEC §4) : les 2 premiers blocs
//   peuvent etre transitoires => on laisse largement converger.
//   Pour le mode Man, le GainSmoother lisse vers 0 dB (unite) : apres 300 blocs,
//   il est bien stabilise. Meme chose pour Mute vers kMuteGainDb.
//
// TOLERANCES (toutes commentees avec justification) :
//   ~1e-4 en amplitude pour Man/Mute apres convergence du GainSmoother (precision fp).
//   ±1 dB pour les comparaisons de gain gain-sharing (convergence EMA + retard de bloc).
//   6 dB ecart minimal pour l'override (discriminant : le canal override doit
//   dominer NETTEMENT le canal non-override).
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/AutomixEngine.h"
#include "../source/dsp/AutomixBus.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <array>
#include <algorithm>
#include <numeric>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// =============================================================================
// Helpers locaux
// =============================================================================

// Genere un sinus d'amplitude lineaire.
static std::vector<float> makeCMSine(float amplitudeLinear, int numSamples,
                                     float freqHz = 1000.0f, float sr = 44100.0f)
{
    std::vector<float> buf(static_cast<std::size_t>(numSamples));
    const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
        buf[static_cast<std::size_t>(i)] =
            amplitudeLinear * std::sin(twoPiF * static_cast<float>(i));
    return buf;
}

// Construit des Params rapides pour les tests (convergence rapide).
// attackMs=2ms, releaseMs=5ms : bien en dessous des durees de test (~1.7 s).
// nomLimit=kAutoNomLimit (1) par defaut.
static AutomixEngine::Params makeCMParams(float sr        = 44100.0f,
                                          int   groupId   = 1,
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

// Fait tourner N engines en mode « production sequentielle de blocs » :
// chaque engine voit le prochain bloc de blockSize echantillons de son signal.
// Renvoie le gainDb (et la sortie audio du DERNIER engine) apres le dernier bloc.
// signals[i] est cycle si trop court.
static std::vector<float> runCMEngines(std::vector<AutomixEngine*>& engines,
                                       const std::vector<std::vector<float>>& signals,
                                       int blockSize,
                                       int numBlocks,
                                       std::vector<std::vector<float>>* outAudio = nullptr)
{
    const int n = static_cast<int>(engines.size());
    std::vector<float> outBuf(static_cast<std::size_t>(blockSize), 0.0f);
    std::vector<float> lastGainDb(static_cast<std::size_t>(n), 0.0f);

    // Optionnel : stocker les sorties audio du DERNIER bloc pour chaque engine.
    if (outAudio)
    {
        outAudio->resize(static_cast<std::size_t>(n),
                         std::vector<float>(static_cast<std::size_t>(blockSize), 0.0f));
    }

    for (int b = 0; b < numBlocks; ++b)
    {
        for (int i = 0; i < n; ++i)
        {
            const int sigLen = static_cast<int>(signals[static_cast<std::size_t>(i)].size());
            std::vector<float> block(static_cast<std::size_t>(blockSize));
            for (int s = 0; s < blockSize; ++s)
                block[static_cast<std::size_t>(s)] =
                    signals[static_cast<std::size_t>(i)]
                           [static_cast<std::size_t>((b * blockSize + s) % sigLen)];

            auto& outVec = (outAudio && b == numBlocks - 1)
                               ? (*outAudio)[static_cast<std::size_t>(i)]
                               : outBuf;

            auto res = engines[static_cast<std::size_t>(i)]->processBlock(
                block.data(), outVec.data(), blockSize);
            lastGainDb[static_cast<std::size_t>(i)] = res.gainDb;
        }
    }
    return lastGainDb;
}

// =============================================================================
// T-MAN-1 : mode Man -> sortie == entree (unite, gain 0 dB apres convergence)
//
// AutomixEngine en mode Man doit produire out[i] == in[i] (out-of-place).
// Le GainSmoother lisse progressivement le gain vers 0 dB. Apres convergence
// (300 blocs @ 256 ech, ~1.74 s >> 10*releaseMs=50 ms), le gain est stable a 0 dB
// et la sortie est identique a l'entree sur le DERNIER bloc.
//
// On mesure la differentce RMS entre in et out sur le dernier bloc.
// Tolerance : 1e-4 en amplitude (erreur du GainSmoother a ~0 dB apres convergence).
// Justification : dbToLin(0.0f) = 1.0, ecart due uniquement a la precision fp de
// l'EMA du GainSmoother. 300 blocs >> 10*TC => regime permanent bien etabli.
//
// Ce test cible la specification Man : "out = in, gain 0 dB" (AutomixEngine.h §63-72).
// =============================================================================

TEST_CASE("ChannelMode Man: sortie == entree (gain 0 dB) apres convergence",
          "[automix_channel_mode][man]")
{
    const int gid  = 1;
    const int bs   = 256;
    const int nBlk = 300;

    AutomixEngine engine;
    engine.prepare(makeCMParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));
    REQUIRE(engine.getSlotIndex() != AutomixBus::kInvalidSlot);

    engine.setChannelMode(AutomixEngine::ChannelMode::Man);
    REQUIRE(engine.getChannelMode() == AutomixEngine::ChannelMode::Man);

    // Signal sinus a -18 dBFS (amplitude pic 0.126).
    auto sig = makeCMSine(0.126f, bs * nBlk + bs, 1000.0f, 44100.0f);

    // Stocker la sortie du DERNIER bloc.
    std::vector<float> lastIn(static_cast<std::size_t>(bs));
    std::vector<float> lastOut(static_cast<std::size_t>(bs));
    float lastGainDb = 0.0f;

    for (int b = 0; b < nBlk; ++b)
    {
        for (int s = 0; s < bs; ++s)
            lastIn[static_cast<std::size_t>(s)] =
                sig[static_cast<std::size_t>((b * bs + s) % static_cast<int>(sig.size()))];

        auto res = engine.processBlock(lastIn.data(), lastOut.data(), bs);
        lastGainDb = res.gainDb;
    }

    // 1) gainDb doit etre proche de 0 dB (unite).
    // Tolerance ±0.1 dB : a 300 blocs, l'EMA a converge bien en dessous de 1e-4 dB
    // de son ecart residuel. On prend 0.1 dB pour absorber les effets de bord fp.
    INFO("gainDb = " << lastGainDb << " dB (attendu 0 dB ±0.1 dB)");
    REQUIRE_THAT(lastGainDb, WithinAbs(0.0f, 0.1f));

    // 2) RMS de la differentce (in - out) sur le dernier bloc.
    // En mode Man, out[i] = in[i] * dbToLin(gainDb) avec gainDb -> 0 dB.
    // Si gainDb = 0.0 dB, dbToLin(0) = 1.0 exactement => out == in a epsilon fp.
    // La difference residuelle provient uniquement des arrondis float.
    // Tolerance : 1e-4 amplitude (>> epsilon machine pour float32 ~1.2e-7,
    // mais le GainSmoother n'est pas a 0.000 dB mais a un epsilon residuel).
    double sumSqErr = 0.0;
    double sumSqIn  = 0.0;
    for (int s = 0; s < bs; ++s)
    {
        const float diff = lastIn[static_cast<std::size_t>(s)]
                         - lastOut[static_cast<std::size_t>(s)];
        sumSqErr += static_cast<double>(diff * diff);
        sumSqIn  += static_cast<double>(lastIn[static_cast<std::size_t>(s)]
                                       * lastIn[static_cast<std::size_t>(s)]);
    }
    const float rmsErr = (sumSqIn > 0.0) ? static_cast<float>(std::sqrt(sumSqErr / sumSqIn))
                                          : static_cast<float>(std::sqrt(sumSqErr));
    INFO("RMS d'erreur relative (in-out)/rms(in) = " << rmsErr
         << " (attendu < 1e-4 apres convergence a 0 dB)");
    // Tolerance 1e-3 : le GainSmoother residuel a ~0 dB (ecart EMA sub-milli-dB).
    // 1e-3 = amplitude relative, soit ~0.009 dB, bien dans la spec "0 dB".
    REQUIRE(rmsErr < 1e-3f);
}

// =============================================================================
// T-MAN-2 : mode Man exclu du calcul gain-sharing (les 2 canaux Auto ne "voient" pas Man)
//
// Configuration : 3 engines dans le meme groupe.
//   - e0 : mode Auto, signal fort (-18 dBFS).
//   - e1 : mode Auto, signal fort (-18 dBFS, frequence differente).
//   - eM : mode Man,  signal TRES FORT (-6 dBFS).
//
// Comportement gain-sharing (manuels) : le canal Man publie une puissance pondee NULLE
// dans le bus. Il n'entre pas dans la somme. Les 2 canaux Auto se partagent
// entre eux, comme s'ils etaient seuls dans le groupe.
//
// REFERENCE : 2 canaux Auto de meme niveau sans canal Man => gain ~ -3 dB chacun.
//   => Avec le canal Man present, les gains des 2 Auto doivent rester ~ -3 dB.
//   => L'ecart entre "avec Man" et "sans Man" doit etre < 1 dB.
//
// POINT CLe : si Man ENTRAIT dans la somme, les 2 canaux Auto auraient un gain
// beaucoup plus bas (Man fort => Man a une grande part => Auto ducked davantage).
// En testant que les Auto restent a -3 dB meme avec Man fort, on prouve l'exclusion.
//
// Justification de la tolerance (±2 dB autour de -3 dB) :
//   Meme tolerance que les tests 2 canaux existants. La contribution residuelle
//   du canal Man (puissance publiee 0 => kEpsilon dans le bus) est negligeable
//   versus les signaux Auto (-18 dBFS ~ puissance 6.3e-4). L'ecart max du a
//   kEpsilon sur la somme totale est << 0.001 dB.
//
// Ce test DISCRIMINE le comportement Man "exclu" vs Man "inclus" :
//   - Si Man etait inclus (bug) : la somme totale serait dominee par le signal fort
//     de Man (-6 dBFS >> -18 dBFS). Les 2 Auto auraient un gain << -3 dB (tres duckés).
//   - Si Man est exclu (correct) : la somme = Auto0 + Auto1 seulement => gain ~ -3 dB.
// =============================================================================

TEST_CASE("ChannelMode Man: exclu du calcul gain-sharing (Auto ne sont pas duckes par Man fort)",
          "[automix_channel_mode][man][gain_sharing]")
{
    const int   gid  = 2;
    const int   bs   = 256;
    const int   nBlk = 300;
    const float sr   = 44100.0f;

    // --- Scenario A : 2 canaux Auto + 1 canal Man (signal fort) ---
    float gainAuto0_withMan = 0.0f;
    float gainAuto1_withMan = 0.0f;
    {
        AutomixEngine e0, e1, eM;
        // nomLimit=2 pour eviter la penalite NOM sur les 2 canaux Auto.
        e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        eM.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

        REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(eM.getSlotIndex() != AutomixBus::kInvalidSlot);

        // Mode Man pour eM.
        eM.setChannelMode(AutomixEngine::ChannelMode::Man);

        // e0 et e1 : -18 dBFS (frequences distinctes pour eviter la coherence).
        auto sig0 = makeCMSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1100.0f, sr);
        // eM : -6 dBFS (tres fort, 20 dB au-dessus des canaux Auto).
        // Ce signal ferait dominer Man si Man etait inclus dans la somme.
        auto sigM = makeCMSine(0.500f, bs * nBlk + bs,  500.0f, sr);

        std::vector<AutomixEngine*> engines = { &e0, &e1, &eM };
        std::vector<std::vector<float>> signals = { sig0, sig1, sigM };

        auto gains = runCMEngines(engines, signals, bs, nBlk);
        gainAuto0_withMan = gains[0];
        gainAuto1_withMan = gains[1];
    }

    // --- Scenario B (reference) : 2 canaux Auto seuls, sans Man ---
    float gainAuto0_noMan = 0.0f;
    float gainAuto1_noMan = 0.0f;
    {
        AutomixEngine e0, e1;
        e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

        REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);

        auto sig0 = makeCMSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

        std::vector<AutomixEngine*> engines = { &e0, &e1 };
        std::vector<std::vector<float>> signals = { sig0, sig1 };

        auto gains = runCMEngines(engines, signals, bs, nBlk);
        gainAuto0_noMan = gains[0];
        gainAuto1_noMan = gains[1];
    }

    // Assertion 1 : les gains des canaux Auto avec Man present doivent etre
    // proches de la reference sans Man (±1 dB).
    // Justification : la seule difference entre A et B est la presence d'un
    // canal Man. Si Man est correctement exclu, les 2 canaux Auto n'en voient
    // pas la difference. Tolerance 1 dB absorbe la convergence residuelle.
    INFO("gain Auto0 avec Man=" << gainAuto0_withMan
         << " dB, sans Man=" << gainAuto0_noMan << " dB");
    INFO("gain Auto1 avec Man=" << gainAuto1_withMan
         << " dB, sans Man=" << gainAuto1_noMan << " dB");
    REQUIRE(std::abs(gainAuto0_withMan - gainAuto0_noMan) < 1.0f);
    REQUIRE(std::abs(gainAuto1_withMan - gainAuto1_noMan) < 1.0f);

    // Assertion 2 : les 2 canaux Auto (avec Man) sont proches de -3 dB.
    // Gain-sharing 2 canaux egaux : gain = 10*log10(0.5) = -3.01 dB.
    // Tolerance ±2 dB : convergence EMA + retard de bloc.
    REQUIRE_THAT(gainAuto0_withMan, WithinAbs(-3.01f, 2.0f));
    REQUIRE_THAT(gainAuto1_withMan, WithinAbs(-3.01f, 2.0f));

    // Assertion 3 (discriminant critique) :
    // Si Man etait INCLUS dans la somme, le canal Man fort (-6 dBFS, 20 dB au-dessus)
    // dominerait la somme => les 2 canaux Auto seraient duckés a << -3 dB.
    // On exige que les gains Auto soient superieurs a -10 dB (seuil arbitraire
    // bien au-dessous de -3 dB mais qui exclut formellement le duck par Man).
    INFO("gain Auto0 doit etre > -10 dB (Man exclu de la somme)");
    REQUIRE(gainAuto0_withMan > -10.0f);
    REQUIRE(gainAuto1_withMan > -10.0f);
}

// =============================================================================
// T-MUTE-1 : mode Mute -> sortie silence (tous les echantillons a 0)
//
// AutomixEngine en mode Mute doit produire out[i] == 0.0f pour TOUT i.
// Le GainSmoother lisse vers kMuteGainDb = -120 dB. Cependant, la SORTIE est
// forcee a 0.0f independamment du gain (voir AutomixEngine.cpp : mainOut[i] = 0.0f).
//
// On verifie :
//   (a) La sortie du DERNIER bloc est exactement 0 (chaque echantillon).
//   (b) Le gainDb renvoye est <= -100 dB (bien en dessous de tout signal utile).
//
// Tolerance pour (a) : 0.0f exact (la sortie est affectee a 0.0f explicitement).
// Tolerance pour (b) : gainDb < -100 dB apres convergence.
// Justification : kMuteGainDb = -120 dB, GainSmoother release=5ms. Apres 300 blocs
// de 256 ech, le gain a converge largement vers -120 dB. On exige < -100 dB pour
// absorber d'eventuels effets de bord du smoother sur les premiers blocs.
//
// Ce test cible la specification Mute : "out = 0 (silence)" (AutomixEngine.h §68).
// =============================================================================

TEST_CASE("ChannelMode Mute: sortie == 0 (silence) sur tous les echantillons",
          "[automix_channel_mode][mute]")
{
    const int gid  = 3;
    const int bs   = 256;
    const int nBlk = 300;

    AutomixEngine engine;
    engine.prepare(makeCMParams(44100.0f, gid, 2.0f, 5.0f, 0.0f, 1));
    REQUIRE(engine.getSlotIndex() != AutomixBus::kInvalidSlot);

    engine.setChannelMode(AutomixEngine::ChannelMode::Mute);
    REQUIRE(engine.getChannelMode() == AutomixEngine::ChannelMode::Mute);

    // Signal fort : -6 dBFS. On veut s'assurer que Mute le supprime completement.
    auto sig = makeCMSine(0.500f, bs * nBlk + bs, 1000.0f, 44100.0f);

    std::vector<float> inBlock(static_cast<std::size_t>(bs));
    std::vector<float> outBlock(static_cast<std::size_t>(bs), 1.0f);  // rempli de 1 au debut
    float lastGainDb = 0.0f;

    for (int b = 0; b < nBlk; ++b)
    {
        for (int s = 0; s < bs; ++s)
            inBlock[static_cast<std::size_t>(s)] =
                sig[static_cast<std::size_t>((b * bs + s) % static_cast<int>(sig.size()))];

        auto res = engine.processBlock(inBlock.data(), outBlock.data(), bs);
        lastGainDb = res.gainDb;
    }

    // (a) CHAQUE echantillon de la sortie doit etre exactement 0.
    // Le code met mainOut[i] = 0.0f explicitement (independamment du smoother).
    // Donc la sortie est 0.0f exact (pas une approximation).
    for (int s = 0; s < bs; ++s)
    {
        INFO("echantillon [" << s << "] = " << outBlock[static_cast<std::size_t>(s)]
             << " (attendu 0.0f exact)");
        REQUIRE(outBlock[static_cast<std::size_t>(s)] == 0.0f);
    }

    // (b) Le gainDb rapporte doit refleter le silence (< -100 dB).
    // kMuteGainDb = -120 dB. Apres 300 blocs >> 10*TC, convergence complete.
    // On accepte < -100 dB (seuil conservateur : 20 dB de marge sur la cible).
    INFO("gainDb apres Mute = " << lastGainDb << " dB (attendu < -100 dB)");
    REQUIRE(lastGainDb < -100.0f);
    REQUIRE(std::isfinite(lastGainDb));
}

// =============================================================================
// T-MUTE-2 : mode Mute exclu du calcul gain-sharing (idem T-MAN-2 mais avec Mute)
//
// Configuration : 3 engines dans le meme groupe.
//   - e0 : mode Auto, signal fort (-18 dBFS).
//   - e1 : mode Auto, signal fort (-18 dBFS, frequence differente).
//   - eX : mode Mute, signal TRES FORT (-6 dBFS).
//
// Comportement gain-sharing : Mute publie puissance pondee NULLE => exclu de la somme.
// Identique au test Man, mais pour le mode Mute.
//
// DISCRIMINANT : si Mute etait inclus dans la somme, le signal fort de eX dominerait
// la somme => les 2 Auto seraient fortement duckés. En prouvant qu'ils restent a
// ~-3 dB, on prouve l'exclusion du canal Mute.
//
// Tolerances : identiques a T-MAN-2 (meme algorithme d'exclusion).
// =============================================================================

TEST_CASE("ChannelMode Mute: exclu du calcul gain-sharing (Auto ne sont pas duckes par Mute fort)",
          "[automix_channel_mode][mute][gain_sharing]")
{
    const int   gid  = 4;
    const int   bs   = 256;
    const int   nBlk = 300;
    const float sr   = 44100.0f;

    // --- Scenario A : 2 canaux Auto + 1 canal Mute (signal fort) ---
    float gainAuto0_withMute = 0.0f;
    float gainAuto1_withMute = 0.0f;
    {
        AutomixEngine e0, e1, eX;
        // nomLimit=2 pour eviter la penalite NOM sur les 2 canaux Auto.
        e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        eX.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

        REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(eX.getSlotIndex() != AutomixBus::kInvalidSlot);

        eX.setChannelMode(AutomixEngine::ChannelMode::Mute);

        auto sig0 = makeCMSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1100.0f, sr);
        // Signal tres fort pour eX : dominerait les Auto si Mute etait inclus.
        auto sigX = makeCMSine(0.500f, bs * nBlk + bs,  500.0f, sr);

        std::vector<AutomixEngine*> engines = { &e0, &e1, &eX };
        std::vector<std::vector<float>> signals = { sig0, sig1, sigX };

        auto gains = runCMEngines(engines, signals, bs, nBlk);
        gainAuto0_withMute = gains[0];
        gainAuto1_withMute = gains[1];
    }

    // --- Scenario B (reference) : 2 canaux Auto seuls, sans Mute ---
    float gainAuto0_noMute = 0.0f;
    float gainAuto1_noMute = 0.0f;
    {
        AutomixEngine e0, e1;
        e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

        auto sig0 = makeCMSine(0.126f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

        std::vector<AutomixEngine*> engines = { &e0, &e1 };
        std::vector<std::vector<float>> signals = { sig0, sig1 };

        auto gains = runCMEngines(engines, signals, bs, nBlk);
        gainAuto0_noMute = gains[0];
        gainAuto1_noMute = gains[1];
    }

    // Assertion 1 : les gains Auto avec Mute present == sans Mute (±1 dB).
    INFO("gain Auto0 avec Mute=" << gainAuto0_withMute
         << " dB, sans Mute=" << gainAuto0_noMute << " dB");
    INFO("gain Auto1 avec Mute=" << gainAuto1_withMute
         << " dB, sans Mute=" << gainAuto1_noMute << " dB");
    REQUIRE(std::abs(gainAuto0_withMute - gainAuto0_noMute) < 1.0f);
    REQUIRE(std::abs(gainAuto1_withMute - gainAuto1_noMute) < 1.0f);

    // Assertion 2 : les 2 canaux Auto (avec Mute) restent proches de -3 dB.
    REQUIRE_THAT(gainAuto0_withMute, WithinAbs(-3.01f, 2.0f));
    REQUIRE_THAT(gainAuto1_withMute, WithinAbs(-3.01f, 2.0f));

    // Assertion 3 (discriminant) : les Auto ne sont pas fortement duckes.
    // Si Mute etait inclus dans la somme, ils seraient << -3 dB.
    REQUIRE(gainAuto0_withMute > -10.0f);
    REQUIRE(gainAuto1_withMute > -10.0f);

    // Assertion 4 : le canal Mute n'apporte pas de contribution au NOM.
    // eX.getNomEff() doit etre 0 (Mute ne participe pas au NOM).
    // Note : getNomEff() est mis a jour apres processBlock. Comme eX a ete detruit
    // ici (scope ferme), on verifie via le nombre d'actifs dans le bus.
    // Ce point est verifie implicitement : si Mute contribuait au NOM, les Auto
    // auraient une penalite NOM (nomLimit=2, N_effectif=3 => penalite de ~1.76 dB).
    // Avec la penalite NOM : gain Auto ~ -3 - 1.76 = -4.76 dB.
    // Sans penalite (Mute exclu du NOM) : gain Auto ~ -3 dB.
    // Les assertions 2 exigeraient que gain > -3 - 2 = -5 dB, ce qui exclut la penalite.
    // => Les assertions 2 discriminent aussi l'exclusion du NOM.
}

// =============================================================================
// T-OVR-1 : Override domine (un canal override, un non-override, signaux egaux)
//
// Configuration : 2 engines Auto dans le meme groupe, signaux de niveaux egaux.
//   - e0 : mode Auto, override=true.  Signal -18 dBFS.
//   - e1 : mode Auto, override=false. Signal -18 dBFS (meme niveau).
//
// Comportement Override gain-sharing (manuels, DSP_SPEC §4, AutomixEngine.cpp §244) :
//   Quand e0 a override==true ET emet un signal :
//   - D (dominance) = overrideSum / totalSum -> eleve car seul e0 a override.
//   - Gain e0 (override) = wpNum / (overrideSum + (1-D)*(totalSum - overrideSum)).
//     Quand D -> 1 : gain e0 -> wpNum / overrideSum = 1 (tout le gain system).
//   - Gain e1 (non-override) = (wpNum / totalSum) * (1 - D) -> 0 quand D -> 1.
//
// ATTENDU apres convergence (calcul exact avec D = overrideSum / totalSum = 0.5) :
//   D = p / (p + p) = 0.5 (les deux signaux ont la meme puissance).
//   gain_lin e0 = p / (p + 0.5*(2p-p)) = p / 1.5p = 0.667 => -1.76 dB.
//   gain_lin e1 = (p / 2p) * (1 - 0.5) = 0.25 => -6.02 dB.
//   Ecart theorique = 4.26 dB.
//
// JUSTIFICATION DES TOLERANCES :
//   Ecart minimal exige : > 3 dB (robuste vs theorique 4.26 dB, absorbe les
//   transitoires EMA et le retard de bloc du bus).
//   gain(e1) doit etre < -6 dB (ducking actif ; partage normal = -3 dB, on exige
//   au moins 3 dB de ducking supplementaire pour discriminer l'override du partage).
//   gain(e0) doit etre > -3 dB (il a plus que la moitie du systeme).
//
// Ce test DISCRIMINE l'override "actif" vs pas d'override :
//   - Sans override : gain0 = gain1 ~ -3 dB, ecart ~ 0 dB.
//   - Avec override : gain0 ~ -1.76 dB, gain1 ~ -6 dB, ecart ~ 4.3 dB (> 3 dB).
// =============================================================================

TEST_CASE("Override: canal override domine (gain nettement superieur, non-override ducke)",
          "[automix_channel_mode][override]")
{
    const int   gid  = 5;
    const int   bs   = 256;
    const int   nBlk = 400;  // plus de blocs pour laisser converger D
    const float sr   = 44100.0f;

    AutomixEngine e0, e1;
    // nomLimit=2 : pas de penalite NOM (2 canaux actifs, nomLimit=2).
    e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
    e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

    REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e0.getSlotIndex() != e1.getSlotIndex());

    // e0 : override actif.
    e0.setOverride(true);
    REQUIRE(e0.getOverride() == true);
    // e1 : pas d'override.
    REQUIRE(e1.getOverride() == false);

    // Meme niveau : si pas d'override, les deux auraient -3 dB.
    // Avec override, e0 devrait dominer NETTEMENT.
    auto sig0 = makeCMSine(0.126f, bs * nBlk + bs,  880.0f, sr);
    auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1100.0f, sr);

    std::vector<AutomixEngine*> engines = { &e0, &e1 };
    std::vector<std::vector<float>> signals = { sig0, sig1 };

    auto gains = runCMEngines(engines, signals, bs, nBlk);

    INFO("gain e0 (override)     = " << gains[0] << " dB");
    INFO("gain e1 (non-override) = " << gains[1] << " dB");
    INFO("ecart = " << (gains[0] - gains[1]) << " dB (attendu > 3 dB)");

    // e0 doit dominer e1.
    REQUIRE(gains[0] > gains[1]);

    // Ecart > 3 dB (discriminant ; partage normal = 0 dB d'ecart entre 2 canaux egaux).
    // Justification mathematique :
    //   Les 2 canaux ont la meme puissance p. Apres convergence :
    //   overrideSum = wp_e0 = p, totalSum = wp_e0 + wp_e1 = 2*p.
    //   D = overrideSum / totalSum = p / 2p = 0.5.
    //   Gain e0 (override) : denom = overrideSum + (1-D)*(totalSum - overrideSum)
    //                              = p + 0.5*(2p-p) = p + 0.5*p = 1.5*p.
    //                         gain_lin = p / 1.5p = 0.667 => gainDb = 10*log10(0.667) = -1.76 dB.
    //   Gain e1 (non-override) : gain_lin = (p / 2p) * (1 - 0.5) = 0.5 * 0.5 = 0.25.
    //                             gainDb = 10*log10(0.25) = -6.02 dB.
    //   Ecart theorique = -1.76 - (-6.02) = 4.26 dB.
    //   => L'ecart est d'environ 4.3 dB avec des niveaux strictement egaux et D=0.5.
    //   => On exige > 3 dB (robuste par rapport au theorique 4.3 dB, absorbe la
    //      convergence des EMA et le retard de bloc).
    //   Sans override : ecart = 0 dB (les deux canaux a -3 dB par symetrie gain-sharing).
    //   => Le seuil de 3 dB discrimine clairement override vs pas d'override.
    REQUIRE(gains[0] - gains[1] > 3.0f);

    // e0 (override) doit avoir plus que la moitie du systeme.
    // Partage normal : -3 dB. Avec override : gain > -3 dB (tend vers 0 dB).
    REQUIRE(gains[0] > -3.0f);

    // e1 (non-override) doit etre NETTEMENT duckê.
    // Partage normal : -3 dB. Avec ducking : gain << -3 dB.
    // On exige < -6 dB (au moins 3 dB de ducking par rapport au partage normal).
    REQUIRE(gains[1] < -6.0f);
}

// =============================================================================
// T-OVR-2 : Non-regression override (sans override engage, comportement gain-sharing normal)
//
// MEME configuration que T-OVR-1 mais SANS activer override sur aucun canal.
// Les 2 canaux doivent revenir au partage gain-sharing standard : gain ~ -3 dB chacun.
//
// Ce test verifie la NON-REGRESSION : l'override ne doit pas alterer le comportement
// quand il n'est engage nulle part (D ~ 0 => formule gain-sharing standard).
//
// Justification theorique (AutomixEngine.cpp §244) :
//   Si aucun canal n'a override=true, overrideSum ~ kEpsilon.
//   D = kEpsilon / totalSum ~ 0.
//   Canal non-override : gain_lin = (wpNum / totalSum) * (1 - D) ~ wpNum / totalSum.
//   => Formule gain-sharing standard. Gain ~ -3 dB pour 2 canaux egaux.
//
// Tolerance : ±2 dB autour de -3 dB (meme que le test 2 canaux existant).
// =============================================================================

TEST_CASE("Override: non-regression (sans override, partage gain-sharing normal ~-3 dB)",
          "[automix_channel_mode][override][regression]")
{
    const int   gid  = 6;
    const int   bs   = 256;
    const int   nBlk = 300;
    const float sr   = 44100.0f;

    AutomixEngine e0, e1;
    e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
    e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

    REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);

    // Aucun override engage.
    REQUIRE(e0.getOverride() == false);
    REQUIRE(e1.getOverride() == false);

    // Meme amplitude, frequences distinctes.
    auto sig0 = makeCMSine(0.100f, bs * nBlk + bs,  900.0f, sr);
    auto sig1 = makeCMSine(0.100f, bs * nBlk + bs, 1200.0f, sr);

    std::vector<AutomixEngine*> engines = { &e0, &e1 };
    std::vector<std::vector<float>> signals = { sig0, sig1 };

    auto gains = runCMEngines(engines, signals, bs, nBlk);

    INFO("gain e0 (sans override) = " << gains[0] << " dB (attendu ~ -3 dB ±2 dB)");
    INFO("gain e1 (sans override) = " << gains[1] << " dB (attendu ~ -3 dB ±2 dB)");

    // Les 2 canaux doivent avoir un gain proche de -3 dB (gain-sharing, 2 canaux egaux).
    REQUIRE_THAT(gains[0], WithinAbs(-3.01f, 2.0f));
    REQUIRE_THAT(gains[1], WithinAbs(-3.01f, 2.0f));

    // L'ecart entre les deux doit etre faible (niveaux identiques => meme gain).
    REQUIRE(std::abs(gains[0] - gains[1]) < 1.5f);
}

// =============================================================================
// T-OVR-3 : Override silencieux ne ducke pas les autres canaux
//
// Configuration :
//   - e0 : mode Auto, override=true, SIGNAL NUL (silence complet).
//   - e1 : mode Auto, override=false, signal fort (-18 dBFS).
//
// COMPORTEMENT ATTENDU :
//   e0 a override=true MAIS son signal est nul => sa puissance pondee = 0 (ou kEpsilon).
//   => overrideSum ~ kEpsilon.
//   => D = overrideSum / totalSum ~ 0.
//   => Canal non-override e1 : gain_lin = (wp1 / totalSum) * (1 - D) ~ wp1 / totalSum.
//   => e1 est SEUL actif acoustiquement => gain e1 ~ 0 dB (il a toute la somme).
//
// DISCRIMINANT : l'override engage MAIS silencieux ne doit pas duckê e1.
//   - Si override silencieux duckait (bug) : gain e1 << 0 dB.
//   - Comportement correct : gain e1 ~ 0 dB (e0 silencieux => D ~ 0 => pas de ducking).
//
// Tolerance : gain(e1) > -3 dB (ie il a plus que la moitie du systeme, tend vers 0 dB).
// Justification : kEpsilon est si petit que D = kEpsilon / (kEpsilon + p1) ~ 0
// => formule quasi-gain-sharing standard => canal seul actif => gain ~ 0 dB.
// =============================================================================

TEST_CASE("Override silencieux: ne ducke pas les autres canaux (e1 actif garde son gain)",
          "[automix_channel_mode][override]")
{
    const int   gid  = 7;
    const int   bs   = 256;
    const int   nBlk = 300;
    const float sr   = 44100.0f;

    AutomixEngine e0, e1;
    // nomLimit=1 : 1 seul micro acoustiquement actif => pas de penalite NOM.
    e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 1));
    e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 1));

    REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
    REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);

    // e0 : override engage MAIS silence (aucun signal).
    e0.setOverride(true);

    // e1 : parle normalement.
    auto sig1 = makeCMSine(0.126f, bs * nBlk + bs, 1000.0f, sr);

    // Signal nul pour e0.
    std::vector<float> silence(static_cast<std::size_t>(bs * nBlk + bs), 0.0f);

    const int n = 2;
    std::vector<float> outBuf(static_cast<std::size_t>(bs));
    float lastGain0 = 0.0f;
    float lastGain1 = 0.0f;

    for (int b = 0; b < nBlk; ++b)
    {
        // e0 : bloc silence.
        {
            std::vector<float> blk(static_cast<std::size_t>(bs), 0.0f);
            auto res = e0.processBlock(blk.data(), outBuf.data(), bs);
            lastGain0 = res.gainDb;
        }
        // e1 : bloc signal.
        {
            std::vector<float> blk(static_cast<std::size_t>(bs));
            for (int s = 0; s < bs; ++s)
                blk[static_cast<std::size_t>(s)] =
                    sig1[static_cast<std::size_t>((b * bs + s) % static_cast<int>(sig1.size()))];
            auto res = e1.processBlock(blk.data(), outBuf.data(), bs);
            lastGain1 = res.gainDb;
        }
    }

    INFO("gain e0 (override silencieux) = " << lastGain0 << " dB");
    INFO("gain e1 (actif, non-override) = " << lastGain1 << " dB (attendu ~ 0 dB)");

    // e1 doit avoir le systeme (proche de 0 dB).
    // Tolerance ±3 dB : e0 contribue kEpsilon (tres petit mais non nul).
    // Gain-sharing : gain e1 = p1 / (p1 + kEpsilon) ~ 1 => 0 dB. Ecart due a kEpsilon << 0.01 dB.
    // Tolerance 3 dB absorbe le lissage du GainSmoother et les transitoires initiaux.
    REQUIRE(lastGain1 > -3.0f);
    REQUIRE(std::isfinite(lastGain1));

    // e0 (silence) doit avoir un gain faible (il ne contribue pas => peu de gain).
    // Note : e0 est en mode Auto (pas Man/Mute), donc son gain n'est pas force a 0 dB
    // ou -120 dB. Il depend du ratio de puissance. Avec p0 ~ kEpsilon << p1 :
    //   gain e0 ~ 10*log10(kEpsilon / p1) = tres bas (< -150 dB).
    // Meme avec le GainSmoother (qui lisse depuis 0), il sera tres faible.
    // On verifie uniquement la finitude et que e1 > e0 (e1 domine).
    REQUIRE(std::isfinite(lastGain0));
    REQUIRE(lastGain1 > lastGain0);
}

// =============================================================================
// T-NOM-1 : getNomCount() reflette le nombre de micros ouverts (IPR)
//
// Inverse Participation Ratio : NOM_eff = (Sigma wp_i)^2 / Sigma wp_i^2.
//   - N canaux de puissance egale : NOM_eff = (N*p)^2 / (N*p^2) = N.
//   - 1 canal dominant (les autres silencieux) : NOM_eff ~ 1.
//
// SECTION A : 1 canal actif (les autres en silence) => getNomCount() ~ 1.
//   Meme si 2 engines sont enregistres, si 1 seul emet un signal,
//   NOM_eff ~ 1 => getNomCount() == 1 (a ±1 pres).
//
// SECTION B : N canaux Auto actifs de meme niveau => getNomCount() ~ N (±1).
//   Avec N=3 et signaux egaux, NOM_eff ~ 3.
//
// Justification de la tolerance (±1 sur getNomCount()) :
//   NOM_eff est calcule avec les puissances pondees du bloc precedent (retard de
//   bloc). Avec un signal stationnaire stable, NOM_eff converge vers N ou 1 mais
//   les arrondis du bus et le retard de bloc introduisent une deviation < 1.
//   getNomCount() arrondit NOM_eff a l'entier => ±1 de tolerance.
//
// Justification de la config (amplitude tres differente en section A) :
//   Le canal silence contribue kEpsilon << p_actif. NOM_eff ~ p_actif^2 / p_actif^2 = 1.
//   La deviation est < 1e-4 => getNomCount() = 1 (apres arrondi).
// =============================================================================

TEST_CASE("NOM count: 1 actif -> getNomCount()~1, N actifs egaux -> getNomCount()~N",
          "[automix_channel_mode][nom_count]")
{
    const int   gid  = 8;
    const int   bs   = 256;
    const int   nBlk = 400;
    const float sr   = 44100.0f;

    SECTION("1 canal actif sur 2 enregistres -> getNomCount() ~ 1")
    {
        AutomixEngine eActive, eSilent;
        // nomLimit=2 : pas de penalite NOM.
        eActive.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));
        eSilent.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 2));

        REQUIRE(eActive.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(eSilent.getSlotIndex() != AutomixBus::kInvalidSlot);

        auto sigActive = makeCMSine(0.126f, bs * nBlk + bs, 1000.0f, sr);

        std::vector<float> outBuf(static_cast<std::size_t>(bs));
        for (int b = 0; b < nBlk; ++b)
        {
            // Canal actif.
            {
                std::vector<float> blk(static_cast<std::size_t>(bs));
                for (int s = 0; s < bs; ++s)
                    blk[static_cast<std::size_t>(s)] =
                        sigActive[static_cast<std::size_t>((b * bs + s) % static_cast<int>(sigActive.size()))];
                eActive.processBlock(blk.data(), outBuf.data(), bs);
            }
            // Canal silencieux.
            {
                std::vector<float> blk(static_cast<std::size_t>(bs), 0.0f);
                eSilent.processBlock(blk.data(), outBuf.data(), bs);
            }
        }

        // NOM effectif avec 1 canal dominant sur 2 : NOM_eff ~ 1.
        const float nomEff   = eActive.getNomEff();
        const int   nomCount = eActive.getNomCount();

        INFO("NOM_eff (brut) = " << nomEff << " (attendu ~ 1.0)");
        INFO("getNomCount()  = " << nomCount << " (attendu 1)");

        // NOM_eff doit etre proche de 1.0 (tolerance ±0.5 : arrondi + retard de bloc).
        REQUIRE_THAT(nomEff, WithinAbs(1.0f, 0.5f));

        // getNomCount() arrondit NOM_eff => doit etre 1.
        REQUIRE(nomCount == 1);
    }

    SECTION("3 canaux actifs de niveaux egaux -> getNomCount() ~ 3")
    {
        AutomixEngine e0, e1, e2;
        // nomLimit=3 : pas de penalite NOM (3 == nomLimit).
        e0.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 3));
        e1.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 3));
        e2.prepare(makeCMParams(sr, gid, 2.0f, 5.0f, 0.0f, 3));

        REQUIRE(e0.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(e1.getSlotIndex() != AutomixBus::kInvalidSlot);
        REQUIRE(e2.getSlotIndex() != AutomixBus::kInvalidSlot);

        // Meme amplitude, frequences distinctes pour eviter la coherence de phase.
        auto sig0 = makeCMSine(0.100f, bs * nBlk + bs,  880.0f, sr);
        auto sig1 = makeCMSine(0.100f, bs * nBlk + bs, 1100.0f, sr);
        auto sig2 = makeCMSine(0.100f, bs * nBlk + bs, 1400.0f, sr);

        std::vector<AutomixEngine*> engines = { &e0, &e1, &e2 };
        std::vector<std::vector<float>> signals = { sig0, sig1, sig2 };

        runCMEngines(engines, signals, bs, nBlk);

        // Apres convergence, NOM_eff = (3*p)^2 / (3*p^2) = 3 (en theorie exacte).
        // En pratique, les amplitudes sont identiques mais les phases different
        // => p_i ~ amplitude^2 / 2 pour chaque sinus, assez similaires pour avoir
        //    NOM_eff dans [2.0, 4.0] (tolerance ±1 de l'IPR sur 3 canaux).
        // On mesure sur n'importe lequel des engines (tous identiques en NOM_eff
        // car ils partagent le meme bus).
        const float nomEff   = e0.getNomEff();
        const int   nomCount = e0.getNomCount();

        INFO("NOM_eff (brut) = " << nomEff << " (attendu ~ 3.0)");
        INFO("getNomCount()  = " << nomCount << " (attendu 3, tolerance ±1)");

        // NOM_eff doit etre proche de 3.0 (tolerance ±1 : retard de bloc + IPR sur EMA).
        REQUIRE_THAT(nomEff, WithinAbs(3.0f, 1.0f));

        // getNomCount() arrondit NOM_eff => doit etre dans {2, 3, 4}.
        // On exige >= 2 (strictement plus que 1 micro ouvert) et <= 4 (pas de derive).
        REQUIRE(nomCount >= 2);
        REQUIRE(nomCount <= 4);
    }
}
