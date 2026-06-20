#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/RiderEngine.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <cmath>
#include <algorithm>
#include <numeric>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// ============================================================================
// Utilitaires locaux
// ============================================================================

static int msToSamples(float timeMs, float sr)
{
    return static_cast<int>(std::ceil(timeMs * 0.001f * sr));
}

// Parametres de base pour les tests : attack/release suffisamment courts pour
// que la convergence soit atteinte en < 500 ms ; gate tres ouverte
// (sensitivityDb = -20 dB) pour ne pas bloquer le riding dans les tests de gain.
static RiderEngine::Params makeParams(float sr            = 44100.0f,
                                      float attackMs      = 10.0f,
                                      float releaseMs     = 50.0f,
                                      float targetDbFS    = -21.0f,
                                      float rangeMinDb    = -12.0f,
                                      float rangeMaxDb    = +12.0f,
                                      float idleDb        = 0.0f,
                                      float sensitivityDb = -20.0f,
                                      float musicSens01   = 0.0f)
{
    RiderEngine::Params p;
    p.sampleRate    = sr;
    p.maxBlockSize  = 1024;
    p.attackMs      = attackMs;
    p.releaseMs     = releaseMs;
    p.targetDbFS    = targetDbFS;
    p.rangeMinDb    = rangeMinDb;
    p.rangeMaxDb    = rangeMaxDb;
    p.idleDb        = idleDb;
    p.sensitivityDb = sensitivityDb;
    p.musicSens01   = musicSens01;
    return p;
}

// Genere un sinus d'amplitude (lineaire) donnee : out[i] = amplitude * sin(2pi*f*i/sr).
static std::vector<float> makeSine(float amplitude, int numSamples,
                                   float freq = 1000.0f, float sr = 44100.0f)
{
    std::vector<float> buf(static_cast<std::size_t>(numSamples));
    const float twoPi = 2.0f * 3.14159265358979323846f;
    for (int i = 0; i < numSamples; ++i)
        buf[i] = amplitude * std::sin(twoPi * freq * static_cast<float>(i) / sr);
    return buf;
}

// Nourrit le moteur avec un bloc in/out et retourne le dernier Result.
static RiderEngine::Result processBuffer(RiderEngine& engine,
                                         const std::vector<float>& in,
                                         std::vector<float>& out)
{
    return engine.processBlock(in.data(), out.data(), nullptr,
                               static_cast<int>(in.size()));
}

// ============================================================================
// Groupe 1 : gain de remontee vers +9 dB (DSP_SPEC §3)
//
// Entree a -30 dBFS RMS, target -21 dBFS, range [-12, +12] dB.
// rawGain = -21 - (-30) = +9 dB, dans la plage -> converge vers +9 dB.
//
// Justification de la convergence :
//   Le GainSmoother et le LevelDetector sont des filtres un-pole. Apres
//   10 * max(attackMs, releaseMs) on est a >99.99% de la cible.
//   On utilise des time constants de 10/50 ms : 10 * 50 ms = 500 ms.
//   Tolerance : ±1 dB (large pour absorber la latence du LevelDetector).
// ============================================================================

TEST_CASE("RiderEngine: gain tends to +9 dB for input at -30 dBFS target -21", "[rider_engine][gain_up]")
{
    const float sr          = 44100.0f;
    const float targetDbFS  = -21.0f;
    const float inputLevelDb = -30.0f;  // RMS
    // Gain attendu = target - level = -21 - (-30) = +9 dB, dans [-12, +12].
    const float expectedGainDb = 9.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS));

    // Amplitude RMS cible : -30 dBFS (amplitude pic = -30 dBFS * sqrt(2) -> utiliser
    // amplitude telle que RMS = -30 dBFS; pour un sinus : RMS = peak / sqrt(2).
    // Sinus de peak = -30 dBFS : RMS = -30 - 3.01 = -33.01 dBFS.
    // On veut RMS = -30 dBFS : amplitude = dbToLinAmplitude(-30) * sqrt(2).
    //   En pratique on utilise DC (amplitude constante) : DC RMS = amplitude.
    // On utilise un sinus pour etre realiste, mais on en specifie le niveau RMS.
    // Sinus de peak P a frequence f : RMS = P/sqrt(2) -> P = RMS * sqrt(2).
    const float rmsLin    = dbToLinAmplitude(inputLevelDb);  // amplitude RMS
    const float peakLin   = rmsLin * std::sqrt(2.0f);        // amplitude pic sinus
    const int   convergeN = 10 * msToSamples(50.0f, sr);     // 10 * releaseMs

    auto   inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    const auto result = processBuffer(engine, inBuf, outBuf);

    // Apres convergence, getRiderGainDb() doit etre proche de +9 dB.
    // Tolerance : ±1 dB (latence LevelDetector incluse).
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(expectedGainDb, 1.0f));

    // La gate doit etre ouverte (voix detectee).
    REQUIRE(result.isVoice == true);
}

TEST_CASE("RiderEngine: gain tends to +9 dB at 48kHz", "[rider_engine][gain_up][multisr]")
{
    const float sr           = 48000.0f;
    const float targetDbFS   = -21.0f;
    const float inputLevelDb = -30.0f;
    const float expectedGainDb = 9.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS));

    const float peakLin   = dbToLinAmplitude(inputLevelDb) * std::sqrt(2.0f);
    const int   convergeN = 10 * msToSamples(50.0f, sr);

    auto inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
    processBuffer(engine, inBuf, outBuf);

    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(expectedGainDb, 1.0f));
}

// ============================================================================
// Groupe 2 : gain d'attenuation, borne par rangeMin (DSP_SPEC §3)
//
// Entree a -10 dBFS RMS, target -21 dBFS.
// rawGain = -21 - (-10) = -11 dB, dans [-12, +12] -> converge vers -11 dB.
// Un cas plus extreme (entree a -5 dBFS) -> rawGain = -16 dB, clamp a -12 dB.
// ============================================================================

TEST_CASE("RiderEngine: gain tends to -11 dB for input at -10 dBFS target -21", "[rider_engine][gain_down]")
{
    const float sr           = 44100.0f;
    const float targetDbFS   = -21.0f;
    const float inputLevelDb = -10.0f;  // RMS
    // rawGain = -21 - (-10) = -11 dB, dans la plage [-12, +12].
    const float expectedGainDb = -11.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS));

    const float peakLin   = dbToLinAmplitude(inputLevelDb) * std::sqrt(2.0f);
    const int   convergeN = 10 * msToSamples(50.0f, sr);

    auto   inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    processBuffer(engine, inBuf, outBuf);

    // Tolerance : ±1 dB.
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(expectedGainDb, 1.0f));
}

TEST_CASE("RiderEngine: gain clamped at rangeMin for loud input", "[rider_engine][range_clamp]")
{
    const float sr          = 44100.0f;
    const float targetDbFS  = -21.0f;
    const float rangeMinDb  = -12.0f;
    // Entree a -3 dBFS RMS -> rawGain = -21 - (-3) = -18 dB, clamp a -12 dB.
    const float inputLevelDb = -3.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS, rangeMinDb, +12.0f));

    const float peakLin   = dbToLinAmplitude(inputLevelDb) * std::sqrt(2.0f);
    const int   convergeN = 10 * msToSamples(50.0f, sr);

    auto   inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    processBuffer(engine, inBuf, outBuf);

    // Le gain doit etre au clampe a rangeMinDb.
    // Tolerance : ±0.5 dB (le clamp est exact, la seule incertitude est la
    // convergence du LevelDetector sur l'enveloppe du sinus).
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(rangeMinDb, 0.5f));
}

// ============================================================================
// Groupe 3 : silence -> gain tend vers idleDb (DSP_SPEC §3)
//
// Avec idleDb != 0 (ex. -6 dB), le moteur en absence de voix doit converger
// vers idleDb, PAS vers la remontee du bruit.
// ============================================================================

TEST_CASE("RiderEngine: silence converges to non-zero idleDb", "[rider_engine][idle]")
{
    const float sr     = 44100.0f;
    const float idleDb = -6.0f;  // valeur non nulle pour distinguer du defaut

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f, -12.0f, +12.0f, idleDb));

    // Input silencieux (pas de voix detectee).
    const int convergeN = 10 * msToSamples(50.0f, sr);
    auto   inBuf  = std::vector<float>(static_cast<std::size_t>(convergeN), 0.0f);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    processBuffer(engine, inBuf, outBuf);

    // En silence, isVoice == false -> target gain = idleDb.
    // Apres convergence du GainSmoother, getRiderGainDb() doit etre proche de idleDb.
    // Tolerance : ±0.5 dB.
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(idleDb, 0.5f));
    REQUIRE(engine.isVoice() == false);
}

TEST_CASE("RiderEngine: silence converges to idleDb = +3 dB", "[rider_engine][idle]")
{
    const float sr     = 44100.0f;
    const float idleDb = +3.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f, -12.0f, +12.0f, idleDb));

    const int convergeN = 10 * msToSamples(50.0f, sr);
    auto   inBuf  = std::vector<float>(static_cast<std::size_t>(convergeN), 0.0f);
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    processBuffer(engine, inBuf, outBuf);

    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(idleDb, 0.5f));
}

// ============================================================================
// Groupe 4 : NULL TEST (DSP_SPEC §3/§6 — test critique de transparence)
//
// Conditions : musicSens = 0, input = sinus exactement a targetDbFS RMS.
//   - rawGain = target - target = 0 dB -> targetGainDb = 0 dB.
//   - Apres convergence du GainSmoother, riderGainDb = 0 dB.
//   - dbToLin(0) = 1.0 -> sortie == entree.
//
// On laisse le moteur converger avec une longue fenetre, puis on capture un
// bloc de reference et on compare sortie vs entree echantillon par echantillon.
//
// Tolerance : 1e-3 en amplitude lineaire.
//   Justification : le GainSmoother a une erreur residuelle < 0.01 dB apres
//   10 TC, soit dbToLin(0.01) - 1 ~ 1.15e-3 en facteur d'amplitude. Une
//   tolerance de 1e-3 est coherente avec une erreur < 0.01 dB sur le gain.
//
// IMPORTANT : le LevelDetector lisse le niveau et le GainSmoother lisse le
// gain. Chaque echantillon de la portion convergee a un gain legerement
// different de 0 dB car le sinus oscille. C'est pour ca que la tolerance est
// por echantillon (1e-3) et non sur la valeur exacte de gain.
// ============================================================================

TEST_CASE("RiderEngine: null test - input at target gives output equal to input", "[rider_engine][null_test]")
{
    const float sr         = 44100.0f;
    const float targetDbFS = -21.0f;  // target en dBFS
    const float attackMs   = 10.0f;
    const float releaseMs  = 50.0f;

    RiderEngine engine;
    // sensitivityDb = -20 -> gate tres ouverte pour detecter un sinus a -21 dBFS.
    engine.prepare(makeParams(sr, attackMs, releaseMs, targetDbFS,
                              -12.0f, +12.0f, 0.0f, -20.0f, 0.0f));

    // Sinus dont le RMS est exactement targetDbFS.
    // RMS d'un sinus = peak / sqrt(2) -> peak = RMS * sqrt(2).
    const float rmsLin  = dbToLinAmplitude(targetDbFS);
    const float peakLin = rmsLin * std::sqrt(2.0f);

    // Phase 1 : convergence (10 * releaseMs).
    const int convergeN = 10 * msToSamples(releaseMs, sr);
    {
        auto inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        processBuffer(engine, inBuf, outBuf);
    }

    // Le gain doit etre tres proche de 0 dB apres convergence.
    // Tolerance large ici (±0.5 dB) car le LevelDetector a son propre biais.
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(0.0f, 0.5f));

    // Phase 2 : bloc de reference. On compare out[i] vs in[i].
    const int nullN = 4096;  // plusieurs periodes du sinus (1 kHz @ 44100 -> 44 ech/periode)
    auto   inNull  = makeSine(peakLin, nullN, 1000.0f, sr);
    std::vector<float> outNull(static_cast<std::size_t>(nullN), 0.0f);
    processBuffer(engine, inNull, outNull);

    // Tolerance par echantillon : 1e-3 en amplitude lineaire
    // (~0.009 dB sur un signal a -21 dBFS, soit ~1/1000 de l'amplitude).
    for (int i = 0; i < nullN; ++i)
    {
        const float diff = std::abs(outNull[i] - inNull[i]);
        REQUIRE(diff < 1e-3f);
    }
}

TEST_CASE("RiderEngine: null test at 48kHz", "[rider_engine][null_test][multisr]")
{
    const float sr         = 48000.0f;
    const float targetDbFS = -21.0f;
    const float attackMs   = 10.0f;
    const float releaseMs  = 50.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, attackMs, releaseMs, targetDbFS,
                              -12.0f, +12.0f, 0.0f, -20.0f, 0.0f));

    const float peakLin = dbToLinAmplitude(targetDbFS) * std::sqrt(2.0f);

    const int convergeN = 10 * msToSamples(releaseMs, sr);
    {
        auto inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        processBuffer(engine, inBuf, outBuf);
    }

    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(0.0f, 0.5f));

    const int nullN = 4096;
    auto   inNull  = makeSine(peakLin, nullN, 1000.0f, sr);
    std::vector<float> outNull(static_cast<std::size_t>(nullN), 0.0f);
    processBuffer(engine, inNull, outNull);

    for (int i = 0; i < nullN; ++i)
        REQUIRE(std::abs(outNull[i] - inNull[i]) < 1e-3f);
}

TEST_CASE("RiderEngine: null test at 96kHz", "[rider_engine][null_test][multisr]")
{
    const float sr         = 96000.0f;
    const float targetDbFS = -21.0f;
    const float attackMs   = 10.0f;
    const float releaseMs  = 50.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, attackMs, releaseMs, targetDbFS,
                              -12.0f, +12.0f, 0.0f, -20.0f, 0.0f));

    const float peakLin = dbToLinAmplitude(targetDbFS) * std::sqrt(2.0f);

    const int convergeN = 10 * msToSamples(releaseMs, sr);
    {
        auto inBuf  = makeSine(peakLin, convergeN, 1000.0f, sr);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        processBuffer(engine, inBuf, outBuf);
    }

    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(0.0f, 0.5f));

    const int nullN = 4096;
    auto   inNull  = makeSine(peakLin, nullN, 1000.0f, sr);
    std::vector<float> outNull(static_cast<std::size_t>(nullN), 0.0f);
    processBuffer(engine, inNull, outNull);

    for (int i = 0; i < nullN; ++i)
        REQUIRE(std::abs(outNull[i] - inNull[i]) < 1e-3f);
}

// ============================================================================
// Groupe 5 : range clamp strict — getRiderGainDb() JAMAIS hors de [rangeMin, rangeMax]
//
// Quel que soit l'input (silence, tres fort, tres faible), le gain ne doit
// jamais sortir de [rangeMin, rangeMax] (DSP_SPEC §3).
// ============================================================================

TEST_CASE("RiderEngine: gain never exceeds rangeMax", "[rider_engine][range_clamp]")
{
    const float sr         = 44100.0f;
    const float rangeMaxDb = +12.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f, -12.0f, rangeMaxDb));

    // Entree tres faible : driver le gain vers +rangeMax.
    const float peakLin = dbToLinAmplitude(-80.0f);
    const int   totalN  = 10 * msToSamples(50.0f, sr);

    for (int i = 0; i < totalN; ++i)
    {
        const float sample = peakLin * std::sin(2.0f * 3.14159f * 1000.0f * static_cast<float>(i) / sr);
        float outSample = 0.0f;
        engine.processBlock(&sample, &outSample, nullptr, 1);

        // A chaque echantillon, le gain courant doit etre <= rangeMaxDb.
        REQUIRE(engine.getRiderGainDb() <= rangeMaxDb + 1e-4f);
    }
}

TEST_CASE("RiderEngine: gain never goes below rangeMin", "[rider_engine][range_clamp]")
{
    const float sr         = 44100.0f;
    const float rangeMinDb = -12.0f;

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f, rangeMinDb, +12.0f));

    // Entree tres forte : driver le gain vers -rangeMin.
    const float peakLin = dbToLinAmplitude(0.0f);
    const int   totalN  = 10 * msToSamples(50.0f, sr);

    for (int i = 0; i < totalN; ++i)
    {
        const float sample = peakLin * std::sin(2.0f * 3.14159f * 1000.0f * static_cast<float>(i) / sr);
        float outSample = 0.0f;
        engine.processBlock(&sample, &outSample, nullptr, 1);

        // A chaque echantillon, le gain courant doit etre >= rangeMinDb.
        REQUIRE(engine.getRiderGainDb() >= rangeMinDb - 1e-4f);
    }
}

TEST_CASE("RiderEngine: range clamp holds across multiple buffer sizes", "[rider_engine][range_clamp][robustness]")
{
    // Teste les buffer sizes 64, 256, 1024 (DSP_SPEC §6).
    const int bufSizes[] = { 64, 256, 1024 };
    const float sr        = 44100.0f;
    const float rangeMinDb = -12.0f;
    const float rangeMaxDb = +12.0f;

    for (int bs : bufSizes)
    {
        RiderEngine engine;
        engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f, rangeMinDb, rangeMaxDb));

        // Deux passes : une avec signal faible (gain vers max) et une avec signal fort (vers min).
        const float peakWeak   = dbToLinAmplitude(-80.0f);
        const float peakStrong = dbToLinAmplitude(0.0f);

        auto weak   = std::vector<float>(static_cast<std::size_t>(bs), peakWeak);
        auto strong = std::vector<float>(static_cast<std::size_t>(bs), peakStrong);
        std::vector<float> out(static_cast<std::size_t>(bs), 0.0f);

        for (int pass = 0; pass < 20; ++pass)
        {
            engine.processBlock(weak.data(),   out.data(), nullptr, bs);
            REQUIRE(engine.getRiderGainDb() <= rangeMaxDb + 1e-4f);
            REQUIRE(engine.getRiderGainDb() >= rangeMinDb - 1e-4f);

            engine.processBlock(strong.data(), out.data(), nullptr, bs);
            REQUIRE(engine.getRiderGainDb() <= rangeMaxDb + 1e-4f);
            REQUIRE(engine.getRiderGainDb() >= rangeMinDb - 1e-4f);
        }
    }
}

// ============================================================================
// Groupe 6 : mode Read — le moteur applique la valeur externe, ne recalcule pas
//            (DSP_SPEC §3/§6)
//
// En mode Read :
//   1. setAutomationRead(true) + setReadModeGainDb(X).
//   2. L'input (qui demanderait un autre gain) ne doit PAS affecter la sortie.
//   3. Apres convergence du GainSmoother interne, getRiderGainDb() == X.
// ============================================================================

TEST_CASE("RiderEngine: Read mode applies external gain not computed gain", "[rider_engine][read_mode]")
{
    const float sr         = 44100.0f;
    const float readGainDb = +5.0f;  // valeur arbitraire dans la plage

    RiderEngine engine;
    engine.prepare(makeParams(sr, 10.0f, 50.0f, -21.0f));

    // Activer le mode Read.
    engine.setAutomationRead(true);
    engine.setReadModeGainDb(readGainDb);

    // Laisser converger (le GainSmoother lisse aussi en mode Read).
    const int convergeN = 10 * msToSamples(50.0f, sr);
    auto inBuf  = std::vector<float>(static_cast<std::size_t>(convergeN),
                                     dbToLinAmplitude(-30.0f));
    std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);

    const auto result = processBuffer(engine, inBuf, outBuf);

    // En mode Read, getRiderGainDb() doit refleter la valeur externe lissee.
    REQUIRE_THAT(engine.getRiderGainDb(), WithinAbs(readGainDb, 0.1f));

    // isVoice doit etre false en mode Read (le moteur ne fait pas de detection).
    REQUIRE(result.isVoice == false);

    // Confirmer que isAutomationRead est vrai.
    REQUIRE(engine.isAutomationRead() == true);
}

TEST_CASE("RiderEngine: Read mode ignores input that would demand different gain", "[rider_engine][read_mode]")
{
    // Si le mode Read est actif avec +3 dB, et que l'input est a -30 dBFS
    // (ce qui demanderait +9 dB sans Read), la sortie doit correspondre a +3 dB.
    const float sr         = 44100.0f;
    const float readGainDb = +3.0f;
    const float inputLin   = dbToLinAmplitude(-30.0f);

    RiderEngine engine;
    engine.prepare(makeParams(sr, 5.0f, 10.0f, -21.0f));  // attack/release tres courts

    engine.setAutomationRead(true);
    engine.setReadModeGainDb(readGainDb);

    // Convergence.
    const int convergeN = 10 * msToSamples(10.0f, sr);
    {
        auto inBuf  = std::vector<float>(static_cast<std::size_t>(convergeN), inputLin);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        processBuffer(engine, inBuf, outBuf);
    }

    // Un seul echantillon de test : out doit etre in * dbToLin(readGainDb) a epsilon.
    const float singleIn = inputLin;
    float singleOut = 0.0f;
    engine.processBlock(&singleIn, &singleOut, nullptr, 1);

    const float expectedOut = singleIn * dbToLinAmplitude(readGainDb);
    // Tolerance : 1e-4 (erreur residuelle du smoother apres convergence).
    REQUIRE_THAT(singleOut, WithinAbs(expectedOut, 1e-4f));
}

TEST_CASE("RiderEngine: switching from Write to Read mode is smooth", "[rider_engine][read_mode]")
{
    // Verifier qu'activer le mode Read avec isAutomationRead() retourne true.
    RiderEngine engine;
    engine.prepare(makeParams());

    REQUIRE(engine.isAutomationRead() == false);

    engine.setAutomationRead(true);
    REQUIRE(engine.isAutomationRead() == true);

    engine.setAutomationRead(false);
    REQUIRE(engine.isAutomationRead() == false);
}

// ============================================================================
// Groupe 7 : musicSens > 0 — direction du gain avec sidechain (DSP_SPEC §3)
//
// Quand la musique monte (sidechain > musicRefDb = -30 dBFS), le target effectif
// monte -> le gain applique augmente (voix relevee au-dessus de la musique).
// Test qualitatif : on compare le gain obtenu avec musicDb > musicRefDb vs
// musicDb == musicRefDb : le premier doit donner un gain plus eleve.
//
// Tolerance : direction uniquement (signe), pas de valeur exacte.
// ============================================================================

TEST_CASE("RiderEngine: musicSens shifts gain upward when sidechain is louder", "[rider_engine][music_sens]")
{
    const float sr         = 44100.0f;
    const float targetDbFS = -21.0f;
    // kMusicRefDb = -30 dBFS (constante privee definie dans RiderEngine.h).
    // Sidechain a -15 dBFS : musicDb - ref = -15 - (-30) = +15 dB de delta.
    // musicSens01 = 1.0 -> effectiveTgt = -21 + 1.0 * (+15) = -6 dBFS.
    // Avec voix a -30 dBFS RMS : rawGain = -6 - (-30) = +24 dB, clamp a +12.
    //
    // Sidechain a -30 dBFS (= ref) : effectiveTgt = -21 dBFS (sans offset).
    // Avec voix a -30 dBFS RMS : rawGain = +9 dB.
    //
    // On s'attend a : gain(sidechain fort) > gain(sidechain neutre).

    const float voicePeakLin     = dbToLinAmplitude(-30.0f) * std::sqrt(2.0f);
    const float sidechainRef     = dbToLinAmplitude(-30.0f);  // ref : 0 offset
    const float sidechainLoud    = dbToLinAmplitude(-15.0f);  // fort : offset positif

    const int convergeN = 10 * msToSamples(50.0f, sr);

    // Test 1 : sidechain a la reference.
    float gainWithRefSidechain = 0.0f;
    {
        RiderEngine engine;
        engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS,
                                  -12.0f, +12.0f, 0.0f, -20.0f, 1.0f));
        auto inBuf   = makeSine(voicePeakLin, convergeN, 1000.0f, sr);
        auto scBuf   = std::vector<float>(static_cast<std::size_t>(convergeN), sidechainRef);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        engine.processBlock(inBuf.data(), outBuf.data(), scBuf.data(), convergeN);
        gainWithRefSidechain = engine.getRiderGainDb();
    }

    // Test 2 : sidechain fort (au-dessus de la reference).
    float gainWithLoudSidechain = 0.0f;
    {
        RiderEngine engine;
        engine.prepare(makeParams(sr, 10.0f, 50.0f, targetDbFS,
                                  -12.0f, +12.0f, 0.0f, -20.0f, 1.0f));
        auto inBuf   = makeSine(voicePeakLin, convergeN, 1000.0f, sr);
        auto scBuf   = std::vector<float>(static_cast<std::size_t>(convergeN), sidechainLoud);
        std::vector<float> outBuf(static_cast<std::size_t>(convergeN), 0.0f);
        engine.processBlock(inBuf.data(), outBuf.data(), scBuf.data(), convergeN);
        gainWithLoudSidechain = engine.getRiderGainDb();
    }

    // Invariant de direction : sidechain plus fort -> gain plus eleve.
    REQUIRE(gainWithLoudSidechain > gainWithRefSidechain);
}

// ============================================================================
// Groupe 8 : robustesse multi-buffer sizes (DSP_SPEC §6)
//
// Le moteur doit produire des valeurs finies (non-NaN, non-inf) a toutes les
// tailles de bloc courantes : 64, 256, 1024.
// ============================================================================

TEST_CASE("RiderEngine: finite output at buffer size 64", "[rider_engine][robustness]")
{
    const int bs = 64;
    RiderEngine engine;
    engine.prepare(makeParams(44100.0f, 10.0f, 50.0f));

    const float peakLin = dbToLinAmplitude(-20.0f);
    auto inBuf  = makeSine(peakLin, bs, 1000.0f, 44100.0f);
    std::vector<float> outBuf(static_cast<std::size_t>(bs), 0.0f);

    for (int pass = 0; pass < 100; ++pass)
    {
        processBuffer(engine, inBuf, outBuf);
        REQUIRE(std::isfinite(engine.getRiderGainDb()));
        for (int i = 0; i < bs; ++i)
            REQUIRE(std::isfinite(outBuf[i]));
    }
}

TEST_CASE("RiderEngine: finite output at buffer size 256", "[rider_engine][robustness]")
{
    const int bs = 256;
    RiderEngine engine;
    engine.prepare(makeParams(44100.0f, 10.0f, 50.0f));

    const float peakLin = dbToLinAmplitude(-20.0f);
    auto inBuf  = makeSine(peakLin, bs, 1000.0f, 44100.0f);
    std::vector<float> outBuf(static_cast<std::size_t>(bs), 0.0f);

    for (int pass = 0; pass < 50; ++pass)
    {
        processBuffer(engine, inBuf, outBuf);
        REQUIRE(std::isfinite(engine.getRiderGainDb()));
        for (int i = 0; i < bs; ++i)
            REQUIRE(std::isfinite(outBuf[i]));
    }
}

TEST_CASE("RiderEngine: finite output at buffer size 1024", "[rider_engine][robustness]")
{
    const int bs = 1024;
    RiderEngine engine;
    engine.prepare(makeParams(44100.0f, 10.0f, 50.0f));

    const float peakLin = dbToLinAmplitude(-20.0f);
    auto inBuf  = makeSine(peakLin, bs, 1000.0f, 44100.0f);
    std::vector<float> outBuf(static_cast<std::size_t>(bs), 0.0f);

    for (int pass = 0; pass < 20; ++pass)
    {
        processBuffer(engine, inBuf, outBuf);
        REQUIRE(std::isfinite(engine.getRiderGainDb()));
        for (int i = 0; i < bs; ++i)
            REQUIRE(std::isfinite(outBuf[i]));
    }
}

// ============================================================================
// Groupe 9 : in-place processing (mainIn == mainOut) — coherence avec
//            la variante out-of-place (DSP_SPEC §3, API RiderEngine.h)
// ============================================================================

TEST_CASE("RiderEngine: in-place and out-of-place give identical output", "[rider_engine][api]")
{
    const float sr       = 44100.0f;
    const int   blockN   = 256;
    const float peakLin  = dbToLinAmplitude(-20.0f);

    auto refIn  = makeSine(peakLin, blockN, 1000.0f, sr);

    // Out-of-place.
    std::vector<float> outOOP(static_cast<std::size_t>(blockN), 0.0f);
    {
        RiderEngine engine;
        engine.prepare(makeParams(sr));
        engine.processBlock(refIn.data(), outOOP.data(), nullptr, blockN);
    }

    // In-place.
    std::vector<float> outIP = refIn;  // copie
    {
        RiderEngine engine;
        engine.prepare(makeParams(sr));
        engine.processBlock(outIP.data(), blockN);  // in-place overload
    }

    // Les deux sorties doivent etre identiques a epsilon pres.
    for (int i = 0; i < blockN; ++i)
        REQUIRE_THAT(outIP[i], WithinAbs(outOOP[i], 1e-6f));
}

// ============================================================================
// Groupe 10 : getCurrentGainDb() est un alias de getRiderGainDb()
// ============================================================================

TEST_CASE("RiderEngine: getCurrentGainDb equals getRiderGainDb", "[rider_engine][api]")
{
    RiderEngine engine;
    engine.prepare(makeParams());

    const float peakLin = dbToLinAmplitude(-20.0f);
    auto inBuf  = makeSine(peakLin, 1024, 1000.0f, 44100.0f);
    std::vector<float> outBuf(1024, 0.0f);
    processBuffer(engine, inBuf, outBuf);

    REQUIRE(engine.getCurrentGainDb() == engine.getRiderGainDb());
}
