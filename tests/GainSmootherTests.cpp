#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>

#include "../source/dsp/GainSmoother.h"
#include "../source/dsp/DspTypes.h"

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// ============================================================================
// Utilitaires locaux
// ============================================================================

// Nombre d'echantillons correspondant a une time constant en ms a un sampleRate.
static int tcSamples(float timeMs, float sr)
{
    return static_cast<int>(std::round(timeMs * 0.001f * sr));
}

// Valeur attendue du filtre un-pole apres exactement N echantillons :
//   x[N] = target - (target - x0) * (1 - coef)^N
// Apres exactement N_tc = round(timeMs * 0.001 * sr) echantillons avec le coef
// onePoleCoef(timeMs, sr), la valeur doit etre a ~63.2% de l'ecart
// (definition de la constante de temps pour un filtre un-pole).
//
// Note : la valeur exacte apres N_tc echantillons est :
//   gap_remaining = (target - x0) * (1 - coef)^N_tc
//   reached_fraction = 1 - (1 - coef)^N_tc
// On peut verifier que cette fraction est proche de 0.632 (= 1 - e^{-1}).

// ============================================================================
// Groupe 1 : initialisation et reset
// ============================================================================

TEST_CASE("GainSmoother: initial state after prepare is 0 dB", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Apres prepare(), currentDb doit etre exactement 0 dB.
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("GainSmoother: getCurrentDb and getCurrentGainDb are identical", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Appliquer quelques pas pour mettre l'etat hors repos.
    for (int i = 0; i < 100; ++i)
        (void) gs.processSample(6.0f);

    REQUIRE(gs.getCurrentDb() == gs.getCurrentGainDb());
}

TEST_CASE("GainSmoother: reset sets currentDb to initialDb", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Avancer l'etat, puis reset vers une valeur arbitraire.
    for (int i = 0; i < 1000; ++i)
        (void) gs.processSample(12.0f);

    gs.reset(-6.0f);
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(-6.0f, 1e-6f));

    gs.reset(3.0f);
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(3.0f, 1e-6f));

    gs.reset(0.0f);
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(0.0f, 1e-6f));
}

TEST_CASE("GainSmoother: 0 dB gives linear gain 1.0", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Etat initial = 0 dB -> facteur lineaire d'amplitude = 10^(0/20) = 1.0.
    REQUIRE_THAT(gs.getCurrentGainLinear(), WithinAbs(1.0f, 1e-5f));
}

TEST_CASE("GainSmoother: getCurrentGainLinear matches dbToLin of currentDb", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Amener a un etat non-trivial et verifier la coherence.
    for (int i = 0; i < 500; ++i)
        (void) gs.processSample(-6.0f);

    const float currentDb     = gs.getCurrentDb();
    const float linearFromApi = gs.getCurrentGainLinear();
    const float linearExpected = dbToLin(currentDb);

    // dbToLin(db) = 10^(db/20), coherence interne.
    REQUIRE_THAT(linearFromApi, WithinAbs(linearExpected, 1e-5f));
}

// ============================================================================
// Groupe 2 : time constant attack (DSP_SPEC.md §5 : "step de gain -> temps
//            pour atteindre 63% == time constant")
//
// Methodologie :
//   - On part de x0 = initialDb, cible = targetDb.
//   - On applique exactement N_tc = round(attackMs * 0.001 * sr) echantillons.
//   - On mesure la fraction de l'ecart couverte.
//   - La valeur attendue est (1 - exp(-1)) ~ 0.6321 de l'ecart.
//   - Tolerance : ±1.5 % du step (soit ±0.18 dB pour un step de 12 dB).
//     Cette tolerance est justifiee par l'arrondi entier de N_tc.
// ============================================================================

TEST_CASE("GainSmoother: attack time constant at 48kHz", "[gain_smoother][attack]")
{
    const float sr       = 48000.0f;
    const float attackMs = 30.0f;
    const float x0       = 0.0f;
    const float target   = 12.0f;  // step de +12 dB

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, 250.0f});
    gs.reset(x0);

    const int N_tc = tcSamples(attackMs, sr);  // = 1440 ech a 48kHz

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float reached = gs.getCurrentDb() - x0;
    const float step    = target - x0;           // 12 dB
    const float fraction = reached / step;

    // Fraction attendue : 1 - exp(-1) = 0.6321.
    // Tolerance ±0.02 (2%) pour l'arrondi de N_tc sur les entiers.
    REQUIRE_THAT(fraction, WithinAbs(1.0f - std::exp(-1.0f), 0.02f));
}

TEST_CASE("GainSmoother: attack time constant at 44100 Hz", "[gain_smoother][attack][multisr]")
{
    const float sr       = 44100.0f;
    const float attackMs = 30.0f;
    const float x0       = -6.0f;
    const float target   = 6.0f;   // step de +12 dB

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, 250.0f});
    gs.reset(x0);

    const int N_tc = tcSamples(attackMs, sr);

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float reached  = gs.getCurrentDb() - x0;
    const float step     = target - x0;
    const float fraction = reached / step;

    REQUIRE_THAT(fraction, WithinAbs(1.0f - std::exp(-1.0f), 0.02f));
}

TEST_CASE("GainSmoother: attack time constant at 96000 Hz", "[gain_smoother][attack][multisr]")
{
    const float sr       = 96000.0f;
    const float attackMs = 30.0f;
    const float x0       = 0.0f;
    const float target   = 9.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, 250.0f});
    gs.reset(x0);

    const int N_tc = tcSamples(attackMs, sr);

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float reached  = gs.getCurrentDb() - x0;
    const float step     = target - x0;
    const float fraction = reached / step;

    REQUIRE_THAT(fraction, WithinAbs(1.0f - std::exp(-1.0f), 0.02f));
}

TEST_CASE("GainSmoother: attack time constant with small attackMs", "[gain_smoother][attack]")
{
    // Cas avec une time constant courte : 5 ms.
    const float sr       = 48000.0f;
    const float attackMs = 5.0f;
    const float x0       = -12.0f;
    const float target   = 0.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, 250.0f});
    gs.reset(x0);

    const int N_tc = tcSamples(attackMs, sr);  // = 240 ech

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float reached  = gs.getCurrentDb() - x0;
    const float step     = target - x0;
    const float fraction = reached / step;

    REQUIRE_THAT(fraction, WithinAbs(1.0f - std::exp(-1.0f), 0.02f));
}

// ============================================================================
// Groupe 3 : time constant release
// ============================================================================

TEST_CASE("GainSmoother: release time constant at 48kHz", "[gain_smoother][release]")
{
    const float sr        = 48000.0f;
    const float attackMs  = 1.0f;   // attack quasi-instantanee pour isoler le release
    const float releaseMs = 250.0f;
    const float x0        = 12.0f;  // on part de +12 dB
    const float target    = 0.0f;   // step vers 0 dB (descente)

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gs.reset(x0);

    const int N_tc = tcSamples(releaseMs, sr);  // = 12000 ech a 48kHz

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    // Ecart initial = 12 - 0 = 12 dB. Apres 1 TC de release, reste ~37% de l'ecart.
    // currentDb attendu = 0 + 12 * exp(-1) = 12 * 0.3679 = 4.41 dB.
    const float remaining = gs.getCurrentDb() - target;  // ce qu'il reste
    const float step      = x0 - target;                 // 12 dB
    const float fractionRemaining = remaining / step;

    // Fraction restante attendue : exp(-1) = 0.3679.
    REQUIRE_THAT(fractionRemaining, WithinAbs(std::exp(-1.0f), 0.02f));
}

TEST_CASE("GainSmoother: release time constant at 44100 Hz", "[gain_smoother][release][multisr]")
{
    const float sr        = 44100.0f;
    const float attackMs  = 1.0f;
    const float releaseMs = 250.0f;
    const float x0        = 6.0f;
    const float target    = -6.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gs.reset(x0);

    const int N_tc = tcSamples(releaseMs, sr);

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float remaining        = gs.getCurrentDb() - target;
    const float step             = x0 - target;
    const float fractionRemaining = remaining / step;

    REQUIRE_THAT(fractionRemaining, WithinAbs(std::exp(-1.0f), 0.02f));
}

TEST_CASE("GainSmoother: release time constant at 96000 Hz", "[gain_smoother][release][multisr]")
{
    const float sr        = 96000.0f;
    const float attackMs  = 1.0f;
    const float releaseMs = 250.0f;
    const float x0        = 9.0f;
    const float target    = -3.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gs.reset(x0);

    const int N_tc = tcSamples(releaseMs, sr);

    for (int i = 0; i < N_tc; ++i)
        (void) gs.processSample(target);

    const float remaining        = gs.getCurrentDb() - target;
    const float step             = x0 - target;
    const float fractionRemaining = remaining / step;

    REQUIRE_THAT(fractionRemaining, WithinAbs(std::exp(-1.0f), 0.02f));
}

// ============================================================================
// Groupe 4 : convergence vers la cible (repos)
//
// Justification :
//   Apres 10 time constants, un filtre un-pole est a (1 - e^{-10}) ~= 99.995%
//   de la cible. On tolerera 0.01 dB d'ecart residuel.
// ============================================================================

TEST_CASE("GainSmoother: converges to target after many iterations", "[gain_smoother][convergence]")
{
    const float sr        = 48000.0f;
    const float attackMs  = 30.0f;
    const float releaseMs = 250.0f;
    const float target    = 7.5f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gs.reset(0.0f);

    // 10 time constants d'attack = 300 ms -> 14400 ech.
    const int N = 10 * tcSamples(attackMs, sr);
    for (int i = 0; i < N; ++i)
        (void) gs.processSample(target);

    // Apres 10 TC, l'erreur residuelle est < (1 - 0.99995) * step = 0.0006 dB.
    // On utilise une tolerance conservative de 0.01 dB.
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(target, 0.01f));
}

TEST_CASE("GainSmoother: converges to negative target after many iterations", "[gain_smoother][convergence]")
{
    const float sr        = 48000.0f;
    const float attackMs  = 30.0f;
    const float releaseMs = 250.0f;
    const float target    = -9.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gs.reset(0.0f);

    // Target < currentDb -> chemin release.
    const int N = 10 * tcSamples(releaseMs, sr);
    for (int i = 0; i < N; ++i)
        (void) gs.processSample(target);

    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(target, 0.01f));
}

TEST_CASE("GainSmoother: converges to 0 dB from positive and negative initial", "[gain_smoother][convergence]")
{
    const float sr = 48000.0f;

    // Depuis un niveau positif.
    {
        GainSmoother gs;
        gs.prepare(GainSmoother::Params{sr, 30.0f, 250.0f});
        gs.reset(12.0f);
        const int N = 10 * tcSamples(250.0f, sr);
        for (int i = 0; i < N; ++i)
            (void) gs.processSample(0.0f);
        REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(0.0f, 0.01f));
    }

    // Depuis un niveau negatif.
    {
        GainSmoother gs;
        gs.prepare(GainSmoother::Params{sr, 30.0f, 250.0f});
        gs.reset(-12.0f);
        const int N = 10 * tcSamples(30.0f, sr);
        for (int i = 0; i < N; ++i)
            (void) gs.processSample(0.0f);
        REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(0.0f, 0.01f));
    }
}

// ============================================================================
// Groupe 5 : absence d'overshoot (invariant filtre un-pole)
//
// Un filtre un-pole ideal ne peut pas depasser sa cible (propriete de monotonie).
// Verifier que currentDb reste entre x0 et target a chaque etape.
// ============================================================================

TEST_CASE("GainSmoother: no overshoot on step up", "[gain_smoother][monotonicity]")
{
    const float sr     = 48000.0f;
    const float x0     = 0.0f;
    const float target = 12.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, 30.0f, 250.0f});
    gs.reset(x0);

    float prev = x0;
    for (int i = 0; i < 5000; ++i)
    {
        const float cur = gs.processSample(target);
        // Monotone croissant et borne par la cible.
        REQUIRE(cur >= prev - 1e-5f);   // pas de recul (marge fp)
        REQUIRE(cur <= target + 1e-5f); // pas de depassement
        prev = cur;
    }
}

TEST_CASE("GainSmoother: no overshoot on step down", "[gain_smoother][monotonicity]")
{
    const float sr     = 48000.0f;
    const float x0     = 12.0f;
    const float target = -12.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, 30.0f, 250.0f});
    gs.reset(x0);

    float prev = x0;
    for (int i = 0; i < 20000; ++i)
    {
        const float cur = gs.processSample(target);
        // Monotone decroissant et borne par la cible.
        REQUIRE(cur <= prev + 1e-5f);     // pas de remontee
        REQUIRE(cur >= target - 1e-5f);   // pas de depassement vers le bas
        prev = cur;
    }
}

// ============================================================================
// Groupe 6 : attack vs release - le bon coefficient est choisi
//
// On verifie que le chemin attack (targetDb > currentDb) est plus rapide que
// le chemin release (targetDb < currentDb) quand attackMs < releaseMs.
// ============================================================================

TEST_CASE("GainSmoother: attack path is faster than release path", "[gain_smoother]")
{
    const float sr        = 48000.0f;
    const float attackMs  = 5.0f;   // rapide
    const float releaseMs = 500.0f; // lent

    // Step identique de 12 dB, mais l'un monte (attack) et l'autre descend (release).
    GainSmoother gsAttack, gsRelease;
    gsAttack.prepare(GainSmoother::Params{sr, attackMs, releaseMs});
    gsRelease.prepare(GainSmoother::Params{sr, attackMs, releaseMs});

    gsAttack.reset(0.0f);
    gsRelease.reset(12.0f);

    // Apres 10 ms (480 ech), la montee (attack) doit etre plus avancee que la descente
    // (release), car le coefficient attack est plus grand.
    const int N = static_cast<int>(10.0f * 0.001f * sr);
    float afterAttack  = 0.0f;
    float afterRelease = 12.0f;

    for (int i = 0; i < N; ++i)
    {
        afterAttack  = gsAttack.processSample(12.0f);
        afterRelease = gsRelease.processSample(0.0f);
    }

    // Distance parcourue en attack (vers la cible 12) vs release (vers la cible 0).
    const float attackProgress  = afterAttack  - 0.0f;   // parcours montee
    const float releaseProgress = 12.0f - afterRelease;  // parcours descente

    REQUIRE(attackProgress > releaseProgress);
}

// ============================================================================
// Groupe 7 : setTimes - changement de time constants sans reset d'etat
// ============================================================================

TEST_CASE("GainSmoother: setTimes updates coefficients without resetting state", "[gain_smoother]")
{
    const float sr = 48000.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{sr, 30.0f, 250.0f});
    gs.reset(6.0f);  // etat initial a 6 dB

    // Changer les time constants.
    gs.setTimes(1.0f, 10.0f);

    // L'etat ne doit pas avoir change.
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(6.0f, 1e-5f));

    // Mais la dynamique doit etre plus rapide (attack de 1 ms).
    const int N = tcSamples(1.0f, sr);  // 48 ech
    for (int i = 0; i < N; ++i)
        (void) gs.processSample(0.0f);

    // Apres 1 TC de release (10 ms / 1 ms = on a utilise 48 ech = 1 TC de 1ms en attack...
    // non, on va vers 0 donc c'est release). Release est 10 ms -> 1 TC = 480 ech.
    // On a execute 48 ech = 0.1 TC de release.
    // Apres 0.1 TC de release : reste ~ exp(-0.1) * 6 dB ~ 0.905 * 6 = 5.43 dB.
    // Le point important : l'etat a bien change et n'est plus bloque a 6 dB.
    REQUIRE(gs.getCurrentDb() < 6.0f);
    REQUIRE(gs.getCurrentDb() > 0.0f);
}

// ============================================================================
// Groupe 8 : prepare(double) - surcharge sans Params
// ============================================================================

TEST_CASE("GainSmoother: prepare double overload resets to 0 dB", "[gain_smoother]")
{
    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});

    // Avancer l'etat : utiliser 5 time constants d'attack (5 * 1440 = 7200 ech a 48kHz)
    // pour etre a >99% de la cible (9 dB -> ~8.93 dB).
    const int settleN = 5 * tcSamples(30.0f, 48000.0f);
    for (int i = 0; i < settleN; ++i)
        (void) gs.processSample(9.0f);

    // Apres 5 TC, le smoother doit etre bien au-dessus de 8 dB.
    REQUIRE(gs.getCurrentDb() > 8.0f);

    // Preparer avec double sampleRate -> doit remettre a 0 dB.
    gs.prepare(44100.0);
    REQUIRE_THAT(gs.getCurrentDb(), WithinAbs(0.0f, 1e-5f));
}

// ============================================================================
// Groupe 9 : target constant = cible atteinte (repos exact)
// ============================================================================

TEST_CASE("GainSmoother: already at target gives no change", "[gain_smoother]")
{
    const float target = 5.0f;

    GainSmoother gs;
    gs.prepare(GainSmoother::Params{48000.0f, 30.0f, 250.0f});
    gs.reset(target);

    // Appliquer la cible == etat courant -> aucune evolution.
    for (int i = 0; i < 1000; ++i)
    {
        const float out = gs.processSample(target);
        // La valeur ne doit pas bouger (pas d'oscillation numerique).
        REQUIRE_THAT(out, WithinAbs(target, 1e-5f));
    }
}
