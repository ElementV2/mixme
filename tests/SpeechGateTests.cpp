#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/SpeechGate.h"
#include "../source/dsp/DspTypes.h"

#include <cmath>
#include <algorithm>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// ============================================================================
// Utilitaires locaux
// ============================================================================

static int msToSamples(float timeMs, float sr)
{
    return static_cast<int>(std::ceil(timeMs * 0.001f * sr));
}

static SpeechGate::Params defaultParams(float sr = 44100.0f,
                                        float sensitivityDb = 0.0f,
                                        float holdMs = 80.0f,
                                        float noiseTrackMs = 2000.0f)
{
    SpeechGate::Params p;
    p.sampleRate    = sr;
    p.sensitivityDb = sensitivityDb;
    p.holdMs        = holdMs;
    p.noiseTrackMs  = noiseTrackMs;
    return p;
}

static SpeechGate::Result feedConstant(SpeechGate& gate, float levelDb, int numSamples)
{
    SpeechGate::Result r;
    for (int i = 0; i < numSamples; ++i)
        r = gate.process(levelDb);
    return r;
}

// ============================================================================
// Procedure de convergence correcte du noise floor.
//
// Le suivi du noise floor utilise deux vitesses asymetriques (DSP_SPEC §2) :
//   - Descente rapide : onePoleCoef(noiseTrackMs, sr)
//   - Montee lente   : coef * kNoiseRiseRatio (0.01)
//
// Pour amener le noise floor estimé VERS un niveau cible (ex. -50 dBFS) via la
// descente RAPIDE, il faut partir d'un niveau PLUS HAUT que le bruit cible :
//   1. Alimenter a un niveau plus eleve (ex. -30 dBFS) via la montee lente
//      PENDANT longtemps -> le floor monte vers -30 (tres lentement).
//   2. OU partir du niveau initial (-60 dBFS) et alimenter a un niveau
//      SUPERIEUR au noise target -> le floor monte TRES lentement (100x
//      plus lent que la descente) -> cette approche converge trop lentement
//      pour un test.
//
// Solution pratique pour les tests : initialiser le noise floor a une valeur
// connue AU-DESSUS du bruit test, puis nourrir le bruit test pour que le
// floor DESCENDE rapidement par la voie de descente rapide. La descente atteint
// 99% de la cible apres 5 * noiseTrackMs.
//
// Algorithme d'initialisation :
//   a) Alimenter a un niveau "root" (ex. -20 dBFS) pendant longtemps pour
//      que le floor monte via la voie lente jusqu'a la valeur desiree.
//      OU b) Faire reset() + alimenter a un niveau tres bas d'abord pour faire
//      descendre le floor, puis basculer.
//
// Approche utilisee : alimenter a (-50 - ecart) ou noiseLevelDb et laisser
// le floor descendre VERS cette valeur par la voie RAPIDE. On part d'un point
// ou le floor est PLUS HAUT que le bruit :
//   - reset() -> floor = -60 dBFS (kInitialNoiseFloorDb)
//   - Le bruit a -50 dBFS est PLUS HAUT que -60 dBFS -> chemin de montee (lent)
// Donc on doit utiliser une autre approche :
//   - Alimenter un signal fort (ex. -20 dBFS) pour monter le floor
//   - Puis basculer au niveau de bruit (ex. -50 dBFS) qui est SOUS le floor
//     -> descente rapide vers -50 dBFS.
//
// La descente rapide a onePoleCoef(noiseTrackMs, sr). Apres 5 TC le floor est
// a 99.3% de la cible. Pour noiseTrackMs = 200 ms : 5 * 200 = 1000 ms.
// ============================================================================

// Amene le noise floor estimer a une valeur approximative de targetFloorDb
// en deux etapes : montee (via signal fort) puis descente rapide (signal bruit).
// Returns : nombre total d'echantillons utilises.
static int primeNoiseFloor(SpeechGate& gate, float targetFloorDb,
                           float sr, float noiseTrackMs)
{
    // Etape 1 : alimenter au-dessus du target floor pour que le floor depasse
    // le bruit. On choisit un niveau 20 dB au-dessus.
    // Comme la montee est 100x plus lente que la descente, on fait N_primeUp
    // echantillons. On utilise un niveau SOUS le floor courant ou bien on
    // force d'abord via alimentation forte.
    //
    // En pratique : alimenter a (targetFloorDb - 5) dB pour que le floor
    // descende du niveau initial (-60 dBFS) VERS (targetFloorDb - 5).
    // Si targetFloorDb = -50 : on alimente a -50.
    //   - floor initial -60 < -50 -> montee lente (1/100 speed)
    //
    // Alternative FIABLE : alimenter un signal TRES bas (sous le floor initial
    // -60 dBFS) pour que le floor descende VERS ce bas niveau, puis alimenter
    // le bruit cible. Si bruit cible = -50, et le floor est desormais < -50,
    // on retombe dans le chemin de montee lente.
    //
    // VRAIE solution fiable pour les tests : alimenter un signal au MEME niveau
    // que le floor initial (-60 dBFS) ne change rien; alimenter un signal PLUS BAS
    // fait descendre le floor. Si on veut un floor converge a targetFloorDb,
    // on doit alimenter a CE niveau via la voie de DESCENTE :
    //   -> Il faut que le floor soit PLUS HAUT que targetFloorDb.
    //   -> Alimenter d'abord un signal fort pour monter le floor DOUCEMENT,
    //      puis basculer vers targetFloorDb pour decente rapide.
    //
    // Pour monter le floor de -60 a -30 via voie lente (coef/100) :
    //   onePoleCoef_rise = onePoleCoef(noiseTrackMs, sr) * 0.01
    //   Pour 90% de convergence : -ln(0.1) / coef_rise samples
    //   A 44100 Hz, noiseTrackMs=200 :
    //     coef = 1 - exp(-1/(200*0.001*44100)) = 1.134e-4
    //     coef_rise = 1.134e-6
    //     N_90% = 2.3e6 / 1.134e-6 ~ 2e9 samples : beaucoup trop long.
    //
    // CONCLUSION : le noise floor part de -60 dBFS (initial). Pour des tests
    // courts, on doit travailler AVEC ce point de depart :
    //   - Si on alimente un bruit a -50 dBFS, le floor monte TRES lentement
    //     de -60 vers -50. La gate s'ouvre quand floor + sensitivity + 3 < level.
    //     floor initial = -60, threshold = -57, level = -50 > -57 -> gate ouvre
    //     apres holdMs. DONC alimenter du bruit a -50 dBFS ouvre la gate.
    //   - Pour que la gate reste IDLE au bruit, il faut que le bruit soit
    //     SOUS le threshold initial : bruit < -60 + sensitivity + 3 dB.
    //     Avec sensitivity = 0 : bruit < -57 dBFS.
    //
    // POUR LES TESTS : le bruit "faible" doit etre significativement en dessous
    // du floor initial (-60 dBFS). On utilise -70 dBFS comme bruit test.
    // Apres que le floor soit descendu vers -70, le threshold = -70 + 0 + 3 = -67.
    // Un "bruit" a -70 < -67 : gate Idle.
    // La "voix" peut alors etre a -50 : -50 > -67 -> gate s'ouvre.

    // Alimentation du bruit pour faire descendre le floor vers targetFloorDb.
    // On alimente directement a targetFloorDb ; comme le floor initial (-60) peut
    // etre AU-DESSUS ou EN-DESSOUS de targetFloorDb :
    //   - Si targetFloorDb < -60 (ex. -70) : targetFloorDb < floor initial -> descente rapide
    //   - Si targetFloorDb > -60 (ex. -50) : targetFloorDb > floor initial -> montee lente
    //
    // Pour les tests on choisit toujours targetFloorDb = -70 (sous le plancher initial).

    const int convergeN = 5 * msToSamples(noiseTrackMs, sr);
    feedConstant(gate, targetFloorDb, convergeN);
    return convergeN;
}

// ============================================================================
// Groupe 1 : bruit faible seul -> Idle (DSP_SPEC §2)
//
// Protocole :
//   1. Reset -> noiseFloor initial = -60 dBFS.
//   2. Alimenter le bruit a -70 dBFS : -70 < -60 -> descente rapide du floor
//      vers -70. Apres 5 * noiseTrackMs le floor est a ~99.3% de -70 dBFS.
//   3. openThreshold ~ -70 + sensitivity + 3 dB.
//   4. Continuer a alimenter -70 dBFS : -70 < openThreshold ~ -67 -> Idle.
// ============================================================================

TEST_CASE("SpeechGate: low noise stays Idle after floor convergence", "[speech_gate][idle]")
{
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;
    // Bruit a -70 dBFS : en dessous du floor initial (-60 dBFS) -> descente rapide.
    // Apres convergence : floor ~ -70, openThreshold ~ -67.
    // -70 < -67 -> Idle.
    const float noiseLevelDb  = -70.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    // Convergence du noise floor vers -70 dBFS (descente rapide).
    primeNoiseFloor(gate, noiseLevelDb, sr, noiseTrackMs);

    // Verifier sur 500 ms que la gate reste Idle.
    const int checkN = msToSamples(500.0f, sr);
    for (int i = 0; i < checkN; ++i)
    {
        const auto r = gate.process(noiseLevelDb);
        REQUIRE(r.isVoice == false);
        // confidence doit etre 0 quand isVoice == false (DSP_SPEC §2).
        REQUIRE_THAT(r.confidence, WithinAbs(0.0f, 1e-6f));
    }
}

TEST_CASE("SpeechGate: noise just below open threshold stays Idle", "[speech_gate][idle]")
{
    // Un niveau juste en dessous du seuil d'ouverture ne doit pas ouvrir la gate,
    // meme apres holdMs.
    const float sr            = 48000.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;
    const float kHysteresisDb = 3.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    // Etablir le floor a -70 dBFS via descente rapide.
    const float noiseLevelDb = -70.0f;
    primeNoiseFloor(gate, noiseLevelDb, sr, noiseTrackMs);

    const float noiseFloor    = gate.getNoiseFloorDb();
    const float openThreshold = noiseFloor + sensitivityDb + kHysteresisDb;

    // Alimenter 1 dB sous le seuil d'ouverture : ne doit pas ouvrir.
    const float testLevel = openThreshold - 1.0f;
    const int   holdN     = msToSamples(holdMs, sr);

    for (int i = 0; i < 3 * holdN; ++i)
    {
        const auto r = gate.process(testLevel);
        REQUIRE(r.isVoice == false);
    }
}

// ============================================================================
// Groupe 2 : voix soutenue au-dessus du seuil -> Ride (DSP_SPEC §2)
// ============================================================================

TEST_CASE("SpeechGate: strong voice above threshold triggers Ride", "[speech_gate][ride]")
{
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    // Etablir le floor a -70 dBFS.
    const float noiseLevelDb = -70.0f;
    primeNoiseFloor(gate, noiseLevelDb, sr, noiseTrackMs);

    // Voix a -30 dBFS : -30 >> openThreshold (-67). Apres holdMs -> Ride.
    const float voiceLevelDb = -30.0f;
    const int   triggerN     = 2 * msToSamples(holdMs, sr);

    SpeechGate::Result lastResult;
    for (int i = 0; i < triggerN; ++i)
        lastResult = gate.process(voiceLevelDb);

    REQUIRE(lastResult.isVoice == true);
    REQUIRE(lastResult.confidence > 0.0f);
    REQUIRE(lastResult.confidence <= 1.0f);
}

TEST_CASE("SpeechGate: voice triggers Ride at 48kHz", "[speech_gate][ride][multisr]")
{
    const float sr            = 48000.0f;
    const float noiseTrackMs  = 200.0f;
    const float holdMs        = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);

    SpeechGate::Result r;
    for (int i = 0; i < 2 * msToSamples(holdMs, sr); ++i)
        r = gate.process(-30.0f);

    REQUIRE(r.isVoice == true);
}

TEST_CASE("SpeechGate: voice triggers Ride at 96kHz", "[speech_gate][ride][multisr]")
{
    const float sr           = 96000.0f;
    const float noiseTrackMs = 200.0f;
    const float holdMs       = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);

    SpeechGate::Result r;
    for (int i = 0; i < 2 * msToSamples(holdMs, sr); ++i)
        r = gate.process(-30.0f);

    REQUIRE(r.isVoice == true);
}

// ============================================================================
// Groupe 3 : burst court < holdMs -> reste Idle (anti-respiration, DSP_SPEC §2)
//
// Le holdCounter est remis a 0 si le niveau retombe sous openThreshold avant
// d'avoir atteint holdSamples. Un burst de duree < holdMs reste Idle.
//
// Note : le burst doit etre clairement au-dessus de openThreshold pour que
// le holdCounter s'incremente, puis retomber sous openThreshold.
// ============================================================================

TEST_CASE("SpeechGate: short burst stays Idle due to holdMs anti-breath", "[speech_gate][anti_breath]")
{
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    // Etablir floor a -70 dBFS.
    const float noiseLevelDb = -70.0f;
    primeNoiseFloor(gate, noiseLevelDb, sr, noiseTrackMs);

    // Burst a -30 dBFS pendant holdMs/2 (assez court pour ne pas ouvrir la gate).
    const float voiceLevelDb = -30.0f;
    const int   burstN       = msToSamples(holdMs * 0.5f, sr);  // < holdSamples

    bool gateOpenedDuringBurst = false;
    for (int i = 0; i < burstN; ++i)
    {
        const auto r = gate.process(voiceLevelDb);
        if (r.isVoice) { gateOpenedDuringBurst = true; break; }
    }
    REQUIRE_FALSE(gateOpenedDuringBurst);

    // Retour au bruit : le holdCounter se remet a 0, gate reste Idle.
    const auto rAfter = feedConstant(gate, noiseLevelDb, msToSamples(50.0f, sr));
    REQUIRE(rAfter.isVoice == false);
}

TEST_CASE("SpeechGate: two successive short bursts stay Idle", "[speech_gate][anti_breath]")
{
    // Deux bursts courts successifs (chacun < holdMs) separes par du bruit
    // -> la gate doit rester Idle car le holdCounter est remis a 0 entre les deux.
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);

    const float voiceDb = -30.0f;
    const float noiseDb = -70.0f;
    const int   shortN  = msToSamples(holdMs * 0.4f, sr);  // < holdSamples

    for (int burst = 0; burst < 2; ++burst)
    {
        bool opened = false;
        for (int i = 0; i < shortN; ++i)
        {
            const auto r = gate.process(voiceDb);
            if (r.isVoice) { opened = true; break; }
        }
        REQUIRE_FALSE(opened);

        // Interruption : retour bruit -> remet holdCounter a 0.
        feedConstant(gate, noiseDb, msToSamples(20.0f, sr));
    }

    REQUIRE(gate.isVoice() == false);
}

// ============================================================================
// Groupe 4 : hysteresis — pas de chattering (DSP_SPEC §2)
//
// Une fois en Ride, alimenter dans la zone morte [closeThreshold, openThreshold]
// ne doit PAS fermer la gate. Seul un passage sous closeThreshold la ferme.
// ============================================================================

TEST_CASE("SpeechGate: hysteresis zone keeps gate open", "[speech_gate][hysteresis]")
{
    const float sr             = 44100.0f;
    const float noiseTrackMs   = 200.0f;
    const float sensitivityDb  = 0.0f;
    const float holdMs         = 80.0f;
    const float kHysteresisDb  = 3.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    // Etablir floor a -70 dBFS.
    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);

    // Ouvrir la gate.
    feedConstant(gate, -30.0f, 2 * msToSamples(holdMs, sr));
    REQUIRE(gate.isVoice() == true);

    // Snapshot des seuils apres ouverture.
    const float noiseFloor    = gate.getNoiseFloorDb();
    const float closeThreshold = noiseFloor + sensitivityDb;
    const float openThreshold  = closeThreshold + kHysteresisDb;

    // Zone morte : milieu entre closeThreshold et openThreshold.
    const float deadZoneLevel = (closeThreshold + openThreshold) * 0.5f;

    // Alimenter la zone morte pendant 200 ms : la gate doit rester ouverte.
    const int deadZoneN = msToSamples(200.0f, sr);
    for (int i = 0; i < deadZoneN; ++i)
    {
        const auto r = gate.process(deadZoneLevel);
        REQUIRE(r.isVoice == true);
    }

    // Passer sous closeThreshold : la gate doit se fermer.
    const float underCloseLevel = closeThreshold - 2.0f;
    const auto rClose = gate.process(underCloseLevel);
    REQUIRE(rClose.isVoice == false);
}

TEST_CASE("SpeechGate: reopening from Idle requires exceeding openThreshold", "[speech_gate][hysteresis]")
{
    // Depuis Idle, un signal dans la zone morte (entre closeThreshold et
    // openThreshold) ne doit pas ouvrir la gate (meme apres holdMs).
    // En effet, le holdCounter ne s'incremente que si level > openThreshold.
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float sensitivityDb = 0.0f;
    const float holdMs        = 80.0f;
    const float kHysteresisDb = 3.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, sensitivityDb, holdMs, noiseTrackMs));

    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);
    REQUIRE(gate.isVoice() == false);

    const float noiseFloor    = gate.getNoiseFloorDb();
    const float closeThreshold = noiseFloor + sensitivityDb;
    const float openThreshold  = closeThreshold + kHysteresisDb;

    // Signal dans la zone morte : closeThreshold < testLevel < openThreshold.
    const float deadZoneLevel = closeThreshold + 1.0f;

    // Doit rester Idle meme apres 5 * holdMs.
    const int longN = 5 * msToSamples(holdMs, sr);
    for (int i = 0; i < longN; ++i)
    {
        const auto r = gate.process(deadZoneLevel);
        REQUIRE(r.isVoice == false);
    }

    // Confirmer qu'un signal AU-DESSUS de openThreshold ouvre bien la gate.
    const float aboveOpen = openThreshold + 5.0f;
    feedConstant(gate, aboveOpen, 2 * msToSamples(holdMs, sr));
    REQUIRE(gate.isVoice() == true);
}

// ============================================================================
// Groupe 5 : sensitivity decale le seuil (DSP_SPEC §2, CLAUDE.md §5)
//
// Deux gates avec sensitivity differente, meme noise floor, meme signal de test.
// La gate basse-sensitivity (seuil plus bas) s'ouvre sur un signal intermediaire
// que la gate haute-sensitivity (seuil plus haut) ignore.
// ============================================================================

TEST_CASE("SpeechGate: higher sensitivity requires higher level to trigger", "[speech_gate][sensitivity]")
{
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float holdMs        = 80.0f;
    const float kHysteresisDb = 3.0f;
    // Niveaux de bruit identiques pour les deux gates.
    const float noiseLevelDb  = -70.0f;

    // Gate A : sensitivity = -6 dB (seuil plus bas -> ouvre facilement)
    // Gate B : sensitivity = +6 dB (seuil plus haut -> ouvre difficilement)
    const float sensA = -6.0f;
    const float sensB = +6.0f;

    SpeechGate gateA, gateB;
    gateA.prepare(defaultParams(sr, sensA, holdMs, noiseTrackMs));
    gateB.prepare(defaultParams(sr, sensB, holdMs, noiseTrackMs));

    // Meme floor pour les deux.
    primeNoiseFloor(gateA, noiseLevelDb, sr, noiseTrackMs);
    primeNoiseFloor(gateB, noiseLevelDb, sr, noiseTrackMs);

    // openThreshold_A = floorA + sensA + 3 ~ -70 + (-6) + 3 = -73 dB
    // openThreshold_B = floorB + sensB + 3 ~ -70 + (+6) + 3 = -61 dB
    // Signal de test a -65 dBFS :
    //   -65 > -73 -> gateA devrait s'ouvrir
    //   -65 < -61 -> gateB devrait rester Idle
    const float floorA = gateA.getNoiseFloorDb();
    const float floorB = gateB.getNoiseFloorDb();
    const float openA  = floorA + sensA + kHysteresisDb;
    const float openB  = floorB + sensB + kHysteresisDb;

    // Choisir un niveau entre les deux seuils d'ouverture.
    // openA ~ -73, openB ~ -61. Milieu ~ -67 dBFS.
    const float testLevel = (openA + openB) * 0.5f;

    // Verifier que le niveau est bien dans l'intervalle attendu.
    REQUIRE(testLevel > openA);
    REQUIRE(testLevel < openB);

    const int triggerN = 2 * msToSamples(holdMs, sr);
    SpeechGate::Result rA, rB;
    for (int i = 0; i < triggerN; ++i)
    {
        rA = gateA.process(testLevel);
        rB = gateB.process(testLevel);
    }

    // Gate A (sensitivity basse, seuil bas) doit etre en Ride.
    REQUIRE(rA.isVoice == true);
    // Gate B (sensitivity haute, seuil haut) doit rester Idle.
    REQUIRE(rB.isVoice == false);
}

// ============================================================================
// Groupe 6 : confidence dans [0,1] et == 0 quand isVoice==false (DSP_SPEC §2)
// ============================================================================

TEST_CASE("SpeechGate: confidence is always in [0,1]", "[speech_gate][confidence]")
{
    const float sr           = 44100.0f;
    const float noiseTrackMs = 200.0f;
    const float holdMs       = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

    // Parcourir differents niveaux : depuis tres bas (descend le floor) vers haut.
    const float levels[] = { -80.0f, -70.0f, -60.0f, -50.0f, -40.0f, -30.0f, -20.0f };
    for (float lvl : levels)
    {
        for (int i = 0; i < msToSamples(200.0f, sr); ++i)
        {
            const auto r = gate.process(lvl);
            REQUIRE(r.confidence >= 0.0f);
            REQUIRE(r.confidence <= 1.0f);
            // confidence == 0 quand !isVoice (invariant DSP_SPEC §2).
            if (!r.isVoice)
                REQUIRE_THAT(r.confidence, WithinAbs(0.0f, 1e-6f));
        }
    }
}

TEST_CASE("SpeechGate: confidence is zero when Idle", "[speech_gate][confidence]")
{
    const float sr           = 44100.0f;
    const float noiseTrackMs = 200.0f;
    const float holdMs       = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

    // Etablir le floor a -70 dBFS : gate doit rester Idle au niveau de bruit.
    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);

    const int checkN = msToSamples(300.0f, sr);
    for (int i = 0; i < checkN; ++i)
    {
        const auto r = gate.process(-70.0f);
        if (!r.isVoice)
            REQUIRE_THAT(r.confidence, WithinAbs(0.0f, 1e-6f));
    }
}

// ============================================================================
// Groupe 7 : reset remet l'etat a zero
// ============================================================================

TEST_CASE("SpeechGate: reset clears voice state", "[speech_gate][reset]")
{
    const float sr            = 44100.0f;
    const float noiseTrackMs  = 200.0f;
    const float holdMs        = 80.0f;

    SpeechGate gate;
    gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

    // Ouvrir la gate.
    primeNoiseFloor(gate, -70.0f, sr, noiseTrackMs);
    feedConstant(gate, -30.0f, 2 * msToSamples(holdMs, sr));
    REQUIRE(gate.isVoice() == true);

    // Reset : doit fermer la gate.
    gate.reset();
    REQUIRE(gate.isVoice() == false);
    REQUIRE_THAT(gate.confidence(), WithinAbs(0.0f, 1e-6f));
}

// ============================================================================
// Groupe 8 : comportement a plusieurs sample rates (robustesse, DSP_SPEC §6)
//
// L'anti-respiration (holdMs -> holdSamples) depend du sampleRate. Verifier
// que le burst court (< holdMs) reste Idle aux trois sample rates.
// ============================================================================

TEST_CASE("SpeechGate: anti-breath hold works at multiple sample rates", "[speech_gate][multisr]")
{
    const float rates[]      = { 44100.0f, 48000.0f, 96000.0f };
    const float noiseLevelDb = -70.0f;
    const float voiceLevelDb = -30.0f;
    const float holdMs       = 80.0f;
    const float noiseTrackMs = 200.0f;

    for (float sr : rates)
    {
        SpeechGate gate;
        gate.prepare(defaultParams(sr, 0.0f, holdMs, noiseTrackMs));

        // Convergence du noise floor.
        primeNoiseFloor(gate, noiseLevelDb, sr, noiseTrackMs);

        // Burst trop court (< holdMs) : aucun echantillon ne doit ouvrir la gate.
        const int burstN = msToSamples(holdMs * 0.45f, sr);
        bool burstOpened = false;
        for (int i = 0; i < burstN; ++i)
        {
            const auto r = gate.process(voiceLevelDb);
            if (r.isVoice) { burstOpened = true; break; }
        }
        REQUIRE_FALSE(burstOpened);

        // Retour bruit, puis voix soutenue (> 2 * holdMs) : doit ouvrir.
        feedConstant(gate, noiseLevelDb, msToSamples(30.0f, sr));
        SpeechGate::Result rVoice;
        for (int i = 0; i < 3 * msToSamples(holdMs, sr); ++i)
            rVoice = gate.process(voiceLevelDb);

        REQUIRE(rVoice.isVoice == true);
    }
}

// ============================================================================
// Groupe 9 : getter coherence
// ============================================================================

TEST_CASE("SpeechGate: isVoice and confidence accessors match process result", "[speech_gate][api]")
{
    SpeechGate gate;
    gate.prepare(defaultParams());

    primeNoiseFloor(gate, -70.0f, 44100.0f, 200.0f);

    // Voix : ouvrir la gate.
    feedConstant(gate, -30.0f, 2 * msToSamples(80.0f, 44100.0f));
    auto r = gate.process(-30.0f);

    // Les getters doivent correspondre au dernier Result.
    REQUIRE(gate.isVoice() == r.isVoice);
    REQUIRE_THAT(gate.confidence(), WithinAbs(r.confidence, 1e-6f));
}
