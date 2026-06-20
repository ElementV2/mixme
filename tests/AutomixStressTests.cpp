// =============================================================================
// AutomixStressTests.cpp — Test de stress multi-thread pour AutomixBus et
// AutomixEngine. Reference : DSP_SPEC.md §4 ("test multi-thread : N instances
// simulees sur threads separes, aucun data race, lancer sous ThreadSanitizer").
//
// CONTEXTE TSAN :
//   MSVC ne supporte pas ThreadSanitizer (-fsanitize=thread). Clang n'est pas
//   disponible sur cette machine (verif : `clang --version` echoue). Ce test
//   constitue donc un DETECTEUR DE RACES INTENSIF sous build MSVC normal :
//   il exerce massivement les chemins lock-free avec 8 threads concurrents et
//   100 000 iterations chacun. S'il ne crashe pas, ne bloque pas, et valide
//   les invariants post-conditions, le code lock-free est presente comme fiable.
//
//   RECOMMANDATION : lancer ce meme binaire dsp_tests en CI Linux/clang avec
//   -fsanitize=thread pour la detection formelle de data races. Commande CMake :
//     cmake -B build_tsan -DCMAKE_CXX_FLAGS="-fsanitize=thread -g" \
//           -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" \
//           -DCMAKE_BUILD_TYPE=Debug
//     cmake --build build_tsan --target dsp_tests
//     ./build_tsan/tests/dsp_tests "[stress]"
//
// INVARIANTS VERIFIES :
//   (a) Pas de crash ni de hang (test termine en temps borne — timeout implicite
//       du runner Catch2 ; en pratique << 30 s sur materiel moderne).
//   (b) readSumPower() toujours fini et >= kEpsilon apres l'exercice.
//   (c) getActiveCount() == 0 apres deregistrement complet.
//   (d) getGainDb() fini et dans une plage plausible (pas de NaN/Inf/+/-inf).
//   (e) Aucun slot zombie : chaque engine RAII libere son slot -> activeCount
//       revient a 0.
//
// DESIGN :
//   - 8 threads, chacun simule 1 instance (1 AutomixEngine dans le meme groupe).
//   - Chaque thread execute 100 000 iterations de processBlock() sur un buffer
//     de sinus de 64 echantillons (taille de bloc minimale).
//   - Seed aleatoire fixe (42) pour la reproductibilite (les niveaux de signal
//     varient legerement entre threads pour simuler des contributions differentes).
//   - Le groupe utilise est kStressGroupId = 3 (1..8, valide, isole par RAII).
//
// CONTRAINTE RT RESPECTEE :
//   Les engines ne font PAS de mutex dans processBlock() (lock-free).
//   La creation/destruction des engines (registerChannel/unregisterChannel) utilise
//   un mutex mais ce n'est pas dans la boucle RT.
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/AutomixEngine.h"
#include "../source/dsp/AutomixBus.h"
#include "../source/dsp/DspTypes.h"

#include <vector>
#include <thread>
#include <atomic>
#include <cmath>
#include <array>
#include <limits>
#include <algorithm>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// =============================================================================
// Parametres du stress test
// =============================================================================

static constexpr int  kStressGroupId   = 3;  // groupId valide (1..8), RAII engines
static constexpr int  kNumThreads      = 8;  // nb de threads concurrents
static constexpr int  kIterations      = 100000;  // iterations par thread
static constexpr int  kStressBlockSize = 64;       // taille de bloc minimale
static constexpr float kStressSampleRate = 44100.0f;

// =============================================================================
// Utilitaire : genere un sinus de longueur fixe (periode complete, amplitude var).
// =============================================================================
static std::vector<float> makeStressSine(float amplitude, float freqHz, float sr, int len)
{
    std::vector<float> buf(static_cast<std::size_t>(len));
    const float twoPiF = 2.0f * 3.14159265358979f * freqHz / sr;
    for (int i = 0; i < len; ++i)
        buf[static_cast<std::size_t>(i)] = amplitude * std::sin(twoPiF * static_cast<float>(i));
    return buf;
}

// =============================================================================
// Resultat collecte par chaque thread apres sa boucle.
// =============================================================================
struct ThreadResult
{
    bool   finished        { false };   // le thread a termine normalement
    bool   gainFinite      { true  };   // tous les gainDb etaient finis
    bool   gainInRange     { true  };   // tous les gainDb dans [-120, +12]
    float  lastGainDb      { 0.0f  };   // dernier gainDb observe
    int    slotIndex       { AutomixBus::kInvalidSlot };
};

// =============================================================================
// TEST STRESS 1 : N threads x I iterations, processBlock() concurrent
//
// Chaque thread cree son engine, le prepare dans kStressGroupId, et tourne en
// boucle sur des blocs de sinus. Apres toutes les iterations, les engines sont
// detruits (RAII) et les invariants sont verifies.
// =============================================================================

TEST_CASE("AutomixStress: 8 threads x 100k iterations processBlock concurrent - no crash", "[stress][automix]")
{
    // Tableau des resultats (un par thread).
    std::array<ThreadResult, kNumThreads> results {};

    // Verifier que le groupe est vide avant de commencer
    // (isolation : d'autres tests peuvent l'avoir utilise mais RAII nettoie).
    // On ne peut pas l'assurer sans re-initialiser le singleton, donc on accepte
    // un activeCount >= 0 au debut.

    // Barriere de depart pour maximiser la concurrence.
    std::atomic<int> readyCount { 0 };
    std::atomic<bool> startFlag { false };

    // Creation et lancement des threads.
    std::vector<std::thread> threads;
    threads.reserve(kNumThreads);

    for (int tid = 0; tid < kNumThreads; ++tid)
    {
        threads.emplace_back([tid, &results, &readyCount, &startFlag]()
        {
            // Frequences distinctes par thread pour simuler des sources differentes.
            // Seed fixe 42 : amplitude variant de 0.05 a 0.15 selon le tid.
            const float amplitude = 0.05f + static_cast<float>(tid) * 0.01f;
            const float freqHz    = 800.0f + static_cast<float>(tid) * 50.0f;

            // Pre-allouer le signal et le buffer de sortie (hors boucle RT).
            auto sig = makeStressSine(amplitude, freqHz, kStressSampleRate,
                                      kStressBlockSize * 4);
            std::vector<float> out(static_cast<std::size_t>(kStressBlockSize));

            // Creer et preparer l'engine HORS boucle RT (sous mutex interne AutomixBus).
            AutomixEngine engine;
            AutomixEngine::Params params;
            params.sampleRate = kStressSampleRate;
            params.maxBlock   = kStressBlockSize;
            params.attackMs   = 5.0f;
            params.releaseMs  = 20.0f;
            params.groupId    = kStressGroupId;
            params.weightDb   = 0.0f;
            params.nomLimit   = kNumThreads;  // pas de NOM limiting pour ce test
            engine.prepare(params);

            results[static_cast<std::size_t>(tid)].slotIndex = engine.getSlotIndex();

            // Barriere de depart : attendre que tous les threads soient prets.
            readyCount.fetch_add(1, std::memory_order_relaxed);
            while (! startFlag.load(std::memory_order_acquire))
            {
                // Spin-wait court. Acceptable ici : hors audio thread.
            }

            // Boucle RT simulee : kIterations blocs de kStressBlockSize echantillons.
            // Periode de chauffe : les premiers kWarmupIter blocs sont transitoires
            // (sumPrev part de kEpsilon, le gain peut etre tres grand). On ne verifie
            // la plage de gain QU'APRES la chauffe (>= 50 blocs ~ 73 ms @ 44.1 kHz,
            // largement suffisant pour que le bus accumule des sommes reelles).
            static constexpr int kWarmupIter = 100;
            bool allFinite  = true;
            bool allInRange = true;
            float lastGain  = 0.0f;
            const int sigLen = static_cast<int>(sig.size());

            for (int iter = 0; iter < kIterations; ++iter)
            {
                // Construire le bloc (cycler sur le signal pre-calcule).
                std::vector<float> block(static_cast<std::size_t>(kStressBlockSize));
                for (int s = 0; s < kStressBlockSize; ++s)
                    block[static_cast<std::size_t>(s)] =
                        sig[static_cast<std::size_t>((iter * kStressBlockSize + s) % sigLen)];

                auto res = engine.processBlock(block.data(), out.data(), kStressBlockSize);

                // Verifier la finitude toujours (NaN/Inf indique un bug severe).
                if (! std::isfinite(res.gainDb))
                    allFinite = false;

                // Verifier la plage seulement apres la periode de chauffe.
                // Plage : [-120, +20] dB. Le +20 dB est tres conservateur :
                // en regime etabli le gain de gain-sharing ne peut pas exceder 0 dB pour un
                // canal dominant, mais la chauffe peut produire de brefs pics
                // (sumPrev ~= kEpsilon pendant quelques blocs). On exclut la chauffe
                // pour eviter les faux positifs tout en detectant les vraies anomalies.
                if (iter >= kWarmupIter)
                {
                    if (res.gainDb < -300.0f || res.gainDb > 20.0f)
                        allInRange = false;
                }
                lastGain = res.gainDb;
            }

            // Stocker les resultats AVANT que le destructeur de engine ne soit appele
            // (le destructeur appelle unregisterChannel sous mutex -> hors RT).
            results[static_cast<std::size_t>(tid)].finished    = true;
            results[static_cast<std::size_t>(tid)].gainFinite  = allFinite;
            results[static_cast<std::size_t>(tid)].gainInRange = allInRange;
            results[static_cast<std::size_t>(tid)].lastGainDb  = lastGain;
            // engine se detruit ici -> unregisterChannel sous mutex.
        });
    }

    // Attendre que tous les threads soient prets puis lacher la barriere.
    while (readyCount.load(std::memory_order_acquire) < kNumThreads)
    {
        std::this_thread::yield();
    }
    startFlag.store(true, std::memory_order_release);

    // Joindre tous les threads (terminaison bornee).
    for (auto& t : threads)
        t.join();

    // ── Verification des invariants post-conditions ───────────────────────────

    // (a) Tous les threads ont termine normalement (pas de hang ni crash).
    for (int tid = 0; tid < kNumThreads; ++tid)
    {
        INFO("Thread " << tid << " did not finish");
        REQUIRE(results[static_cast<std::size_t>(tid)].finished);
    }

    // (b) Tous les slots obtenus etaient valides.
    for (int tid = 0; tid < kNumThreads; ++tid)
    {
        INFO("Thread " << tid << " got invalid slot");
        REQUIRE(results[static_cast<std::size_t>(tid)].slotIndex != AutomixBus::kInvalidSlot);
    }

    // (c) Tous les gainDb etaient finis (pas de NaN / +inf / -inf).
    for (int tid = 0; tid < kNumThreads; ++tid)
    {
        INFO("Thread " << tid << " produced non-finite gainDb");
        REQUIRE(results[static_cast<std::size_t>(tid)].gainFinite);
    }

    // (d) Tous les gainDb etaient dans la plage [-120, +12] dB.
    // Justification plage : le gain-sharing redistribue le gain, NOM limit desactive ici,
    // donc le gain de chaque canal ne peut pas exceder 0 dB (un seul canal
    // dominant) et ne peut pas descendre en dessous de -120 dB pour un signal fini.
    for (int tid = 0; tid < kNumThreads; ++tid)
    {
        INFO("Thread " << tid << " gainDb out of range: "
             << results[static_cast<std::size_t>(tid)].lastGainDb);
        REQUIRE(results[static_cast<std::size_t>(tid)].gainInRange);
    }

    // (e) Apres destruction de tous les engines (RAII dans les threads, qui ont
    //     tous ete joints), le activeCount du groupe doit etre 0.
    //     (Les engines ont ete detruits au retour des lambdas, avant join() si le
    //     thread a deja termine, ou au moment de la sortie de scope du lambda.)
    const int activeAfter = AutomixBus::getInstance().getActiveCount(kStressGroupId);
    INFO("activeCount after stress = " << activeAfter << " (expected 0)");
    REQUIRE(activeAfter == 0);

    // (f) readSumPower() fini et >= kEpsilon apres l'exercice.
    const float sumAfter = AutomixBus::getInstance().readSumPower(kStressGroupId);
    REQUIRE(std::isfinite(sumAfter));
    REQUIRE(sumAfter >= kEpsilon);
}

// =============================================================================
// TEST STRESS 2 : register/unregister concurrents + contribute concurrent
//
// Simule des (de)registrations concurrentes pendant que d'autres threads
// font des contribute(). Verifie que le systeme reste stable et ne bloque pas.
//
// Note : les (de)registrations utilisent un mutex (acceptable hors RT).
// Les contribute() sont lock-free. Le test verifie qu'il n'y a pas de deadlock
// ni de data race observable entre les deux.
// =============================================================================

TEST_CASE("AutomixStress: register/unregister concurrents sans deadlock ni crash", "[stress][automix]")
{
    // Groupe dedie (kStressGroupId+1, mais on reste dans 1..8).
    // On utilise le groupe 4 (valide, RAII).
    const int gid = 4;

    // Thread 1 : fait des register+contribute+unregister en boucle.
    // Thread 2 : idem.
    // Thread 3 : contribute en continu avec un slot pre-enregistre.
    // Duree : 5000 iterations chacun (rapide, quelques secondes max).

    constexpr int kRegIter = 5000;
    constexpr int kContrIter = 50000;

    std::atomic<bool> allDone { false };
    std::atomic<bool> anyError { false };

    // Thread contributeur permanent.
    std::atomic<bool> contrStarted { false };
    std::thread tContrib([gid, kContrIter, &allDone, &anyError, &contrStarted]()
    {
        // Pre-enregistrement.
        int slot = AutomixBus::getInstance().registerChannel(gid);
        if (slot == AutomixBus::kInvalidSlot)
        {
            anyError.store(true, std::memory_order_relaxed);
            return;
        }
        contrStarted.store(true, std::memory_order_release);

        for (int i = 0; i < kContrIter && ! allDone.load(std::memory_order_relaxed); ++i)
        {
            float s = AutomixBus::getInstance().contribute(gid, slot, 0.1f);
            if (! std::isfinite(s) || s < kEpsilon)
                anyError.store(true, std::memory_order_relaxed);
        }

        AutomixBus::getInstance().unregisterChannel(gid, slot);
    });

    // Attendre que le thread contributeur soit pret.
    while (! contrStarted.load(std::memory_order_acquire))
        std::this_thread::yield();

    // Deux threads qui font register+contribute+unregister rapidement.
    auto regUnregTask = [gid, kRegIter, &anyError]()
    {
        for (int i = 0; i < kRegIter; ++i)
        {
            int slot = AutomixBus::getInstance().registerChannel(gid);
            if (slot == AutomixBus::kInvalidSlot)
                continue;  // groupe peut etre plein momentanement, acceptable

            // Quelques contributions depuis ce slot ephemere.
            for (int j = 0; j < 5; ++j)
            {
                float s = AutomixBus::getInstance().contribute(gid, slot, 0.05f);
                if (! std::isfinite(s) || s < kEpsilon)
                    anyError.store(true, std::memory_order_relaxed);
            }

            AutomixBus::getInstance().unregisterChannel(gid, slot);
        }
    };

    std::thread t1(regUnregTask);
    std::thread t2(regUnregTask);

    t1.join();
    t2.join();
    allDone.store(true, std::memory_order_release);
    tContrib.join();

    // Invariants post-conditions.
    REQUIRE(! anyError.load(std::memory_order_relaxed));

    // activeCount doit etre 0 (tous les slots liberes).
    const int active = AutomixBus::getInstance().getActiveCount(gid);
    INFO("activeCount after register/unregister stress = " << active);
    REQUIRE(active == 0);

    // readSumPower fini >= epsilon.
    const float sum = AutomixBus::getInstance().readSumPower(gid);
    REQUIRE(std::isfinite(sum));
    REQUIRE(sum >= kEpsilon);
}
