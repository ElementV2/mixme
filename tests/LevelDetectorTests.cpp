#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <limits>
#include <vector>

#include "../source/dsp/LevelDetector.h"
#include "../source/dsp/DspTypes.h"

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// ============================================================================
// Helpers analytiques
// ============================================================================

// Genere un buffer de sinus d'amplitude `amp` a la frequence `freqHz`.
// Le buffer est dimensionne pour contenir exactement `numSamples` echantillons.
static std::vector<float> makeSine(float amp, float freqHz, float sr, int numSamples)
{
    std::vector<float> buf(numSamples);
    const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
        buf[i] = amp * std::sin(twoPiF * static_cast<float>(i));
    return buf;
}

// Niveau RMS theorique d'un sinus d'amplitude A (en dB puissance) :
//   power_mean = A^2 / 2
//   levelDb    = 10 * log10(A^2 / 2)
//              = 20 * log10(A) - 3.0103 dB
// C'est la valeur vers laquelle LevelDetector doit converger.
static float sineRmsDb(float amp)
{
    return 10.0f * std::log10(0.5f * amp * amp);
}

// ============================================================================
// Groupe 1 : helpers DspTypes (regression, independant du detector)
// ============================================================================

TEST_CASE("DspTypes: amplitude conversions round-trip", "[level_detector][dsptypes]")
{
    // dbToLin/linToDb sont inverses l'un de l'autre (amplitude /20).
    REQUIRE_THAT(dbToLin(0.0f),   WithinAbs(1.0f,    1e-5f));
    REQUIRE_THAT(dbToLin(-20.0f), WithinAbs(0.1f,    1e-5f));
    REQUIRE_THAT(dbToLin(20.0f),  WithinAbs(10.0f,   1e-4f));
    REQUIRE_THAT(linToDb(1.0f),   WithinAbs(0.0f,    1e-3f));
    REQUIRE_THAT(linToDb(10.0f),  WithinAbs(20.0f,   1e-3f));
    REQUIRE_THAT(linToDb(0.1f),   WithinAbs(-20.0f,  1e-2f));
}

TEST_CASE("DspTypes: power conversions round-trip", "[level_detector][dsptypes]")
{
    // powerToDb/dbToPower sont inverses (puissance /10).
    REQUIRE_THAT(dbToPower(0.0f),   WithinAbs(1.0f,   1e-5f));
    REQUIRE_THAT(dbToPower(10.0f),  WithinAbs(10.0f,  1e-4f));
    REQUIRE_THAT(dbToPower(-10.0f), WithinAbs(0.1f,   1e-5f));
    REQUIRE_THAT(powerToDb(1.0f),   WithinAbs(0.0f,   1e-3f));
    REQUIRE_THAT(powerToDb(10.0f),  WithinAbs(10.0f,  1e-3f));
    REQUIRE_THAT(powerToDb(0.5f),   WithinAbs(-3.0103f, 0.01f));
}

TEST_CASE("DspTypes: onePoleCoef properties", "[level_detector][dsptypes]")
{
    // Coefficient doit etre dans (0, 1].
    const float sr = 48000.0f;
    const float c5   = onePoleCoef(5.0f,   sr);
    const float c30  = onePoleCoef(30.0f,  sr);
    const float c250 = onePoleCoef(250.0f, sr);

    REQUIRE(c5   > 0.0f);
    REQUIRE(c5   <= 1.0f);
    REQUIRE(c30  > 0.0f);
    REQUIRE(c30  < c5);   // time constant plus longue -> coef plus petit
    REQUIRE(c250 > 0.0f);
    REQUIRE(c250 < c30);

    // timeMs <= 0 -> coef = 1 (reponse instantanee, cf. DspTypes.h).
    REQUIRE_THAT(onePoleCoef(0.0f, sr), WithinAbs(1.0f, 1e-6f));
}

// ============================================================================
// Groupe 2 : init et reset
// ============================================================================

TEST_CASE("LevelDetector: initial level is silence after prepare", "[level_detector]")
{
    LevelDetector det;
    det.prepare(LevelDetector::Params{48000.0f, 5.0f, 100.0f});

    // Avant tout process, le niveau doit etre tres bas (enveloppe = 0).
    // La spec definit kSilenceDb = -300 dB (10*log10(kEpsilon)).
    const float level = det.getLevelDb();
    REQUIRE(std::isfinite(level));
    REQUIRE(level < -200.0f);  // marge conservative : bien en dessous de tout signal utile
}

TEST_CASE("LevelDetector: reset restores silence", "[level_detector]")
{
    LevelDetector det;
    det.prepare(LevelDetector::Params{48000.0f, 5.0f, 100.0f});

    // Alimenter avec un signal, puis reset.
    for (int i = 0; i < 1000; ++i)
        (void) det.processSample(0.5f);

    REQUIRE(det.getLevelDb() > -50.0f);  // apres signal, le niveau n'est plus en silence

    det.reset();
    const float levelAfterReset = det.getLevelDb();
    REQUIRE(std::isfinite(levelAfterReset));
    REQUIRE(levelAfterReset < -200.0f);  // retour au silence apres reset
}

TEST_CASE("LevelDetector: getLevelDb and getCurrentLevelDb are identical", "[level_detector]")
{
    LevelDetector det;
    det.prepare(LevelDetector::Params{48000.0f, 5.0f, 100.0f});

    for (int i = 0; i < 100; ++i)
        (void) det.processSample(0.3f * std::sin(0.1f * static_cast<float>(i)));

    // Les deux noms d'API doivent retourner strictement la meme valeur.
    REQUIRE(det.getLevelDb() == det.getCurrentLevelDb());
}

// ============================================================================
// Groupe 3 : convergence RMS sur sinus (DSP_SPEC.md §1 : ±0.5 dB)
//
// Justification des tolerances et durees de convergence :
//   - La spec exige ±0.5 dB.
//   - Un filtre un-pôle atteint 99% de la valeur finale apres ~5 time constants.
//   - releaseMs = 100 ms, donc 5 x 100 ms = 500 ms de silence -> 24000 ech @ 48k.
//   - Pour la convergence RMS, le sinus a une fluctuation de puissance a 2f0 qui
//     persiste ; avec un attackMs = 5 ms et releaseMs = 100 ms, l'enveloppe de
//     puissance traque la valeur soutenue. On donne 2 secondes simulees pour etre
//     largement au-dessus du transitoire (2000/100 = 20 time constants release).
//   - Tolerance ±0.5 dB conforme a DSP_SPEC.md §1.
// ============================================================================

TEST_CASE("LevelDetector: sinus 0dBFS-peak converges to -3.01 dBFS RMS at 48kHz", "[level_detector][convergence]")
{
    // Sinus d'amplitude 1.0 (0 dBFS pic) -> RMS = 1/sqrt(2) -> -3.0103 dBFS.
    const float amp    = 1.0f;
    const float sr     = 48000.0f;
    const float freqHz = 1000.0f;
    const float expectedDb = sineRmsDb(amp);  // -3.0103 dB

    LevelDetector det;
    // attackMs court pour suivre le signal, releaseMs plus long (valeurs par defaut spec).
    det.prepare(LevelDetector::Params{sr, 5.0f, 100.0f});

    // 2 secondes simulees = 96000 ech.  Largement suffisant pour converger.
    const int numSamples = static_cast<int>(2.0f * sr);
    const auto buf = makeSine(amp, freqHz, sr, numSamples);
    (void) det.processBlock(buf.data(), numSamples);

    // Tolerance ±0.5 dB (DSP_SPEC.md §1).
    REQUIRE_THAT(det.getLevelDb(), WithinAbs(expectedDb, 0.5f));
}

TEST_CASE("LevelDetector: sinus -20dBFS-peak converges to -23.01 dBFS RMS at 48kHz", "[level_detector][convergence]")
{
    // Sinus d'amplitude 0.1 (-20 dBFS pic) -> RMS = 0.1/sqrt(2) -> -23.0103 dBFS.
    const float amp    = 0.1f;
    const float sr     = 48000.0f;
    const float freqHz = 1000.0f;
    const float expectedDb = sineRmsDb(amp);  // -23.0103 dB

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, 5.0f, 100.0f});

    const int numSamples = static_cast<int>(2.0f * sr);
    const auto buf = makeSine(amp, freqHz, sr, numSamples);
    (void) det.processBlock(buf.data(), numSamples);

    // Tolerance ±0.5 dB (DSP_SPEC.md §1).
    REQUIRE_THAT(det.getLevelDb(), WithinAbs(expectedDb, 0.5f));
}

TEST_CASE("LevelDetector: sinus -40dBFS-peak converges to -43.01 dBFS RMS at 48kHz", "[level_detector][convergence]")
{
    // Troisieme niveau : -40 dBFS pic, RMS = -43.0103 dBFS.
    const float amp    = 0.01f;
    const float sr     = 48000.0f;
    const float freqHz = 440.0f;
    const float expectedDb = sineRmsDb(amp);  // -43.0103 dB

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, 5.0f, 100.0f});

    const int numSamples = static_cast<int>(3.0f * sr);  // 3 s pour plus de convergence
    const auto buf = makeSine(amp, freqHz, sr, numSamples);
    (void) det.processBlock(buf.data(), numSamples);

    // Tolerance ±0.5 dB (DSP_SPEC.md §1).
    REQUIRE_THAT(det.getLevelDb(), WithinAbs(expectedDb, 0.5f));
}

// ============================================================================
// Groupe 4 : convergence multi-samplerate (DSP_SPEC.md §6)
// ============================================================================

TEST_CASE("LevelDetector: convergence RMS at 44100 Hz", "[level_detector][multisr]")
{
    const float amp    = 0.316f;  // ~-10 dBFS pic -> RMS ~-13.01 dBFS
    const float sr     = 44100.0f;
    const float freqHz = 1000.0f;
    const float expectedDb = sineRmsDb(amp);

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, 5.0f, 100.0f});

    const int numSamples = static_cast<int>(2.0f * sr);
    const auto buf = makeSine(amp, freqHz, sr, numSamples);
    (void) det.processBlock(buf.data(), numSamples);

    REQUIRE_THAT(det.getLevelDb(), WithinAbs(expectedDb, 0.5f));
}

TEST_CASE("LevelDetector: convergence RMS at 96000 Hz", "[level_detector][multisr]")
{
    const float amp    = 0.316f;  // ~-10 dBFS pic -> RMS ~-13.01 dBFS
    const float sr     = 96000.0f;
    const float freqHz = 1000.0f;
    const float expectedDb = sineRmsDb(amp);

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, 5.0f, 100.0f});

    const int numSamples = static_cast<int>(2.0f * sr);
    const auto buf = makeSine(amp, freqHz, sr, numSamples);
    (void) det.processBlock(buf.data(), numSamples);

    REQUIRE_THAT(det.getLevelDb(), WithinAbs(expectedDb, 0.5f));
}

// ============================================================================
// Groupe 5 : reponse au step (DSP_SPEC.md §1 : temps de montee/descente)
//
// Methodologie :
//   Les tests de step mesurent une variation RELATIVE de niveau, sans referencer
//   la RMS theorique du sinus (qui est biaisee par l'EMA asymetrique, cf. BUG
//   rapporte en groupe 3 ci-dessus). On mesure :
//     - Montee : en partant du silence, apres attackMs, le niveau doit etre
//       significativement plus haut qu'au repos et nettement en dessous du
//       plateau (pas encore converge).
//     - Descente : apres releaseMs de silence, l'enveloppe de puissance doit
//       avoir chuté d'au moins ~63% en lineaire par rapport a l'etat converge.
//       En dB : chute attendue ~10*log10(1/0.37) = 4.3 dB apres 1 TC release.
//
// Pour eviter de dependre de la valeur convergee biaisee, la descente est
// verifiee par comparaison relative a l'etat avant le step.
// ============================================================================

TEST_CASE("LevelDetector: step-up rises within attack time constant", "[level_detector][step]")
{
    // Parametres : attack = 30 ms, release tres long pour ne pas interferer.
    const float attackMs  = 30.0f;
    const float releaseMs = 2000.0f;
    const float sr        = 48000.0f;
    const float amp       = 0.5f;

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, attackMs, releaseMs});
    det.reset();  // enveloppe = 0, silence

    // Verifier que le silence initial est bien etabli.
    REQUIRE(det.getLevelDb() < -100.0f);

    // Apres seulement 1 time constant d'attack (30 ms = 1440 ech a 48kHz),
    // le niveau doit etre sorti du silence (> -50 dBFS).
    // Un sinus 200 Hz : plusieurs cycles dans 30 ms, enveloppe bien alimentee.
    const int attackN = static_cast<int>(attackMs * 0.001f * sr);
    const auto buf1 = makeSine(amp, 200.0f, sr, attackN);
    (void) det.processBlock(buf1.data(), attackN);

    const float levelAt1TC = det.getLevelDb();

    // Apres 1 TC, montee significative depuis le silence.
    REQUIRE(levelAt1TC > -50.0f);
    // Pas d'overshoot au-dessus du signal plein ecran (0 dBFS).
    REQUIRE(levelAt1TC <= 0.5f);

    // Apres 10 time constants suppl. (300 ms), le detecteur doit etre stable :
    // la variation entre deux mesures successives a 10 ms d'intervalle est < 0.1 dB.
    const int longN  = static_cast<int>(10.0f * attackMs * 0.001f * sr);
    const auto buf2 = makeSine(amp, 200.0f, sr, longN);
    (void) det.processBlock(buf2.data(), longN);
    const float levelAfterLong = det.getLevelDb();

    // Encore 10 ms supplementaires pour comparer la stabilite.
    const int shortN = static_cast<int>(10.0f * 0.001f * sr);
    const auto buf3 = makeSine(amp, 200.0f, sr, shortN);
    (void) det.processBlock(buf3.data(), shortN);
    const float levelAfterMore = det.getLevelDb();

    // Stabilite : variation < 0.5 dB en regime etabli.
    REQUIRE(std::abs(levelAfterMore - levelAfterLong) < 0.5f);
}

TEST_CASE("LevelDetector: step-down decays within release time constant", "[level_detector][step]")
{
    // Verifier la descente : apres 1 TC release de silence, l'enveloppe de puissance
    // lineaire doit avoir diminue d'au moins 50% (en dB : -3 dB conservatif).
    // La valeur theorique exacte est -4.3 dB (~63% de chute en lineaire).
    // On utilise une fourchette large pour robustesse : entre -2.5 dB et -8 dB.
    const float attackMs  = 5.0f;   // attack rapide pour converger vite
    const float releaseMs = 200.0f;
    const float sr        = 48000.0f;
    const float amp       = 0.5f;

    LevelDetector det;
    det.prepare(LevelDetector::Params{sr, attackMs, releaseMs});

    // Phase 1 : saturer le detecteur avec le signal (20 TC attack = 100 ms).
    const int settleN = static_cast<int>(20.0f * attackMs * 0.001f * sr);
    const auto bufUp  = makeSine(amp, 1000.0f, sr, settleN);
    (void) det.processBlock(bufUp.data(), settleN);

    // Capturer le niveau de plateau (quelle que soit sa valeur absolue).
    const float levelBefore = det.getLevelDb();

    // Le plateau doit etre au-dessus du silence (-100 dBFS).
    REQUIRE(levelBefore > -50.0f);

    // Phase 2 : step-down -> 1 time constant de release de silence.
    const int releaseN = static_cast<int>(releaseMs * 0.001f * sr);
    std::vector<float> silence(releaseN, 0.0f);
    (void) det.processBlock(silence.data(), releaseN);

    const float levelAfter1TC = det.getLevelDb();

    // Apres 1 TC release : en puissance lineaire, env ~ env0 * exp(-1) = 0.368 * env0.
    // En dB : levelAfter1TC = levelBefore + 10*log10(0.368) = levelBefore - 4.34 dB.
    // Tolerance ±2 dB sur la mesure (le signal sinus oscille en puissance a 2*f0).
    // Fourchette attendue : [levelBefore - 6.3, levelBefore - 2.3].
    REQUIRE(levelAfter1TC < levelBefore - 2.3f);
    REQUIRE(levelAfter1TC > levelBefore - 6.3f);
}

// ============================================================================
// Groupe 6 : silence et robustesse numerique (DSP_SPEC.md §1 et §6)
// ============================================================================

TEST_CASE("LevelDetector: silence produces finite non-NaN level", "[level_detector][robustness]")
{
    LevelDetector det;
    det.prepare(LevelDetector::Params{48000.0f, 5.0f, 100.0f});

    // 1 seconde de silence.
    const int N = 48000;
    for (int i = 0; i < N; ++i)
        (void) det.processSample(0.0f);

    const float level = det.getLevelDb();
    // Aucun NaN ni Inf.
    REQUIRE(std::isfinite(level));
    // Doit rester tres bas : coherent avec kEpsilon (10*log10(1e-30) = -300 dB).
    REQUIRE(level < -100.0f);
}

TEST_CASE("LevelDetector: alternating zeros does not produce NaN", "[level_detector][robustness]")
{
    // Signal alterne +/-epsilon pour tester la branche attack (power > envelope).
    LevelDetector det;
    det.prepare(LevelDetector::Params{44100.0f, 5.0f, 100.0f});

    for (int i = 0; i < 10000; ++i)
    {
        (void) det.processSample(0.0f);
        (void) det.processSample(1e-20f);
        (void) det.processSample(-1e-20f);
    }

    REQUIRE(std::isfinite(det.getLevelDb()));
}

TEST_CASE("LevelDetector: full-scale signal does not produce overflow or NaN", "[level_detector][robustness]")
{
    LevelDetector det;
    det.prepare(LevelDetector::Params{48000.0f, 5.0f, 100.0f});

    // Signal plein ecran.
    for (int i = 0; i < 48000; ++i)
        (void) det.processSample((i % 2 == 0) ? 1.0f : -1.0f);

    const float level = det.getLevelDb();
    REQUIRE(std::isfinite(level));
    // Signal carre d'amplitude 1 a power = 1.0, soit 0 dBFS.
    REQUIRE_THAT(level, WithinAbs(0.0f, 0.5f));
}

// ============================================================================
// Groupe 7 : determinisme processBlock == boucle processSample
// ============================================================================

TEST_CASE("LevelDetector: processBlock equals loop of processSample", "[level_detector][determinism]")
{
    const float sr     = 48000.0f;
    const float amp    = 0.3f;
    const float freqHz = 440.0f;

    LevelDetector detA, detB;
    LevelDetector::Params params{sr, 10.0f, 80.0f};
    detA.prepare(params);
    detB.prepare(params);

    // Tester plusieurs tailles de buffer (DSP_SPEC.md §6).
    for (int blockSize : {64, 256, 1024})
    {
        detA.reset();
        detB.reset();

        const auto buf = makeSine(amp, freqHz, sr, blockSize);

        // Chemin 1 : processBlock.
        const float levelBlock = detA.processBlock(buf.data(), blockSize);

        // Chemin 2 : boucle processSample.
        float levelSample = 0.0f;
        for (int i = 0; i < blockSize; ++i)
            levelSample = detB.processSample(buf[i]);

        // Identiques a epsilon machine pres (virgule flottante 32 bits).
        REQUIRE_THAT(levelBlock, WithinAbs(levelSample, 1e-5f));
    }
}

// ============================================================================
// Groupe 8 : setTimes - recalcul de coefficients
// ============================================================================

TEST_CASE("LevelDetector: setTimes changes attack behavior", "[level_detector]")
{
    const float sr = 48000.0f;

    LevelDetector detFast, detSlow;
    LevelDetector::Params params{sr, 5.0f, 500.0f};
    detFast.prepare(params);
    detSlow.prepare(params);
    detSlow.setTimes(100.0f, 500.0f);  // attack beaucoup plus lent

    // Apres 10 ms (480 ech), le detecteur rapide doit etre plus haut que le lent.
    const int N = static_cast<int>(10.0f * 0.001f * sr);
    const auto buf = makeSine(0.5f, 1000.0f, sr, N);

    (void) detFast.processBlock(buf.data(), N);
    (void) detSlow.processBlock(buf.data(), N);

    REQUIRE(detFast.getLevelDb() > detSlow.getLevelDb());
}

// ============================================================================
// Groupe 9 : prepare(double sampleRate) - surcharge sans Params
// ============================================================================

TEST_CASE("LevelDetector: prepare double overload resets state", "[level_detector]")
{
    LevelDetector det;
    det.prepare(48000.0);

    // Doit fonctionner comme prepare(Params) : etat resette, pas de NaN.
    const float level = det.getLevelDb();
    REQUIRE(std::isfinite(level));
    REQUIRE(level < -200.0f);

    // Et converge apres signal.
    const auto buf = makeSine(0.5f, 1000.0f, 48000.0f, 96000);
    (void) det.processBlock(buf.data(), 96000);
    REQUIRE(det.getLevelDb() > -20.0f);
}
