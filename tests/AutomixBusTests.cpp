// =============================================================================
// AutomixBusTests.cpp — Tests rigoureux du registre lock-free AutomixBus.
// Reference : DSP_SPEC.md §4 et ARCHITECTURE.md §AutomixBus.
//
// ISOLATION : chaque TEST_CASE utilise un groupId DISTINCT et deregistre ses
// slots en fin de test, afin de ne pas polluer l'etat du singleton entre tests.
// Les groupId 1..8 sont repartis comme suit pour eviter toute collision :
//   groupe 1 : readSumPower initial (lecture seule, pas d'enregistrement)
//   groupe 2 : registerChannel slots distincts + activeCount
//   groupe 3 : [partage avec AutomixEngineTests, RAII garanti]
//              REGRESSION gel barriere : canal enregistre non-contributeur
//   groupe 4 : double-buffer un-bloc-de-retard (contribute)
//   groupe 5 : somme >= epsilon (anti division par zero) via contribute
//   groupe 6 : aggregation correcte mono-thread via contribute
//   groupe 7 : writepower + updateSum (chemin alternatif)
//   groupe 8 : invariant globalalement via updatesum
// =============================================================================

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../source/dsp/AutomixBus.h"
#include "../source/dsp/DspTypes.h"

#include <cmath>
#include <array>

using namespace mixme::dsp;
using Catch::Matchers::WithinAbs;

// =============================================================================
// Helpers locaux
// =============================================================================

// RAII pour deregistrement garanti meme en cas d'assertion ratee.
struct SlotGuard
{
    int groupId;
    int slotIndex;

    SlotGuard(int gid, int slot) : groupId(gid), slotIndex(slot) {}
    ~SlotGuard()
    {
        if (slotIndex != AutomixBus::kInvalidSlot)
            AutomixBus::getInstance().unregisterChannel(groupId, slotIndex);
    }
    SlotGuard(const SlotGuard&) = delete;
    SlotGuard& operator=(const SlotGuard&) = delete;
};

// =============================================================================
// TEST 0 : singleton
// =============================================================================

TEST_CASE("AutomixBus: singleton renvoie toujours la meme instance", "[automix_bus]")
{
    auto& a = AutomixBus::getInstance();
    auto& b = AutomixBus::getInstance();
    REQUIRE(&a == &b);
}

// =============================================================================
// TEST 1 : enregistrement — slots distincts, activeCount, reutilisation apres unregister
// =============================================================================

TEST_CASE("AutomixBus: registerChannel renvoie des slots distincts", "[automix_bus]")
{
    // Groupe 2 : reserve a ce test uniquement.
    const int gid = 2;
    auto& bus = AutomixBus::getInstance();

    const int slot0 = bus.registerChannel(gid);
    const int slot1 = bus.registerChannel(gid);
    const int slot2 = bus.registerChannel(gid);

    SlotGuard g0{gid, slot0};
    SlotGuard g1{gid, slot1};
    SlotGuard g2{gid, slot2};

    // Chaque slot doit etre valide.
    REQUIRE(slot0 != AutomixBus::kInvalidSlot);
    REQUIRE(slot1 != AutomixBus::kInvalidSlot);
    REQUIRE(slot2 != AutomixBus::kInvalidSlot);

    // Plage valide.
    REQUIRE(slot0 >= 0);
    REQUIRE(slot0 < kMaxChannels);
    REQUIRE(slot1 >= 0);
    REQUIRE(slot1 < kMaxChannels);
    REQUIRE(slot2 >= 0);
    REQUIRE(slot2 < kMaxChannels);

    // Tous distincts.
    REQUIRE(slot0 != slot1);
    REQUIRE(slot1 != slot2);
    REQUIRE(slot0 != slot2);

    SECTION("activeCount reflete le nombre de slots enregistres")
    {
        // 3 slots enregistres => activeCount == 3.
        REQUIRE(bus.getActiveCount(gid) == 3);
    }

    SECTION("unregister decrement activeCount")
    {
        // On libere slot2 manuellement (le guard le referait, mais on verifie d'abord).
        bus.unregisterChannel(gid, slot2);
        g2.slotIndex = AutomixBus::kInvalidSlot;  // eviter double unregister.
        REQUIRE(bus.getActiveCount(gid) == 2);

        bus.unregisterChannel(gid, slot1);
        g1.slotIndex = AutomixBus::kInvalidSlot;
        REQUIRE(bus.getActiveCount(gid) == 1);

        bus.unregisterChannel(gid, slot0);
        g0.slotIndex = AutomixBus::kInvalidSlot;
        REQUIRE(bus.getActiveCount(gid) == 0);
    }

    SECTION("slot libere peut etre reassigne")
    {
        // Libere slot0 et verifie qu'un nouveau register peut obtenir ce slot
        // (ou un slot valide quelconque, l'impl est libre de reordonner).
        bus.unregisterChannel(gid, slot0);
        g0.slotIndex = AutomixBus::kInvalidSlot;

        const int slotNew = bus.registerChannel(gid);
        SlotGuard gNew{gid, slotNew};

        REQUIRE(slotNew != AutomixBus::kInvalidSlot);
        REQUIRE(slotNew >= 0);
        REQUIRE(slotNew < kMaxChannels);
        // Doit etre different des slots encore actifs (slot1, slot2).
        REQUIRE(slotNew != slot1);
        REQUIRE(slotNew != slot2);
    }
}

// =============================================================================
// TEST 1b : groupId hors bornes => kInvalidSlot
// =============================================================================

TEST_CASE("AutomixBus: groupId invalide retourne kInvalidSlot", "[automix_bus]")
{
    auto& bus = AutomixBus::getInstance();
    REQUIRE(bus.registerChannel(0)              == AutomixBus::kInvalidSlot);
    REQUIRE(bus.registerChannel(-1)             == AutomixBus::kInvalidSlot);
    REQUIRE(bus.registerChannel(kMaxGroups + 1) == AutomixBus::kInvalidSlot);
    REQUIRE(bus.registerChannel(999)            == AutomixBus::kInvalidSlot);
}

// =============================================================================
// TEST 2 : double-buffer un-bloc-de-retard avec contribute()
//
// Le DSP_SPEC §4 stipule : la somme renvoyee par contribute() au bloc N est
// la somme CONTRIBUEE au bloc N-1. On verifie cette propriete de facon
// deterministe avec UN SEUL thread appelant contribute() plusieurs blocs de
// suite (il est a la fois le premier et le dernier contributeur => il cloture
// chaque bloc).
//
// Schema :
//   Bloc 0 : contribute(p0) -> somme retournee = somme initiale (epsilon)
//   Bloc 1 : contribute(p1) -> somme retournee = p0 (publie par bloc 0)
//   Bloc 2 : contribute(p2) -> somme retournee = p1
//   ...
// =============================================================================

TEST_CASE("AutomixBus: contribute() accuse un bloc de retard", "[automix_bus]")
{
    const int gid = 4;
    auto& bus = AutomixBus::getInstance();

    const int slot = bus.registerChannel(gid);
    SlotGuard g{gid, slot};
    REQUIRE(slot != AutomixBus::kInvalidSlot);

    // Puissances connues pour chaque bloc.
    const float p0 = 0.10f;
    const float p1 = 0.25f;
    const float p2 = 0.50f;
    const float p3 = 0.75f;

    // Bloc 0 : premier contribute — la somme retournee est la valeur initiale
    // (kEpsilon, guard-fou de l'init). On ne peut pas predire sa valeur exacte
    // sauf qu'elle est >= kEpsilon et finite.
    const float sum0 = bus.contribute(gid, slot, p0);
    REQUIRE(std::isfinite(sum0));
    REQUIRE(sum0 >= kEpsilon);

    // Bloc 1 : la somme retournee doit etre la contribution du bloc 0 (p0).
    // Un seul contributeur => il cloture => sumPublished = p0.
    const float sum1 = bus.contribute(gid, slot, p1);
    REQUIRE_THAT(sum1, WithinAbs(p0, 1e-5f));

    // Bloc 2 : la somme retournee doit etre p1.
    const float sum2 = bus.contribute(gid, slot, p2);
    REQUIRE_THAT(sum2, WithinAbs(p1, 1e-5f));

    // Bloc 3 : la somme retournee doit etre p2.
    const float sum3 = bus.contribute(gid, slot, p3);
    REQUIRE_THAT(sum3, WithinAbs(p2, 1e-5f));

    // Verifie egalement que readSumPower() renvoie la derniere somme publiee
    // (la contribution du bloc 3, p3), c'est-a-dire la valeur qui sera retournee
    // par le prochain contribute().
    const float readBack = bus.readSumPower(gid);
    REQUIRE_THAT(readBack, WithinAbs(p3, 1e-5f));
}

// =============================================================================
// TEST 3 : pas de division par zero — somme toujours >= epsilon
//
// La somme publiee par contribute() ou readSumPower() doit toujours etre >=
// kEpsilon, meme quand les contributions valent 0, pour etre utilisable comme
// denominateur dans le calcul de gain-sharing (DSP_SPEC §4, §6).
// =============================================================================

TEST_CASE("AutomixBus: somme >= epsilon meme avec contribution nulle", "[automix_bus]")
{
    const int gid = 5;
    auto& bus = AutomixBus::getInstance();

    const int slot = bus.registerChannel(gid);
    SlotGuard g{gid, slot};
    REQUIRE(slot != AutomixBus::kInvalidSlot);

    // Contribution nulle sur plusieurs blocs.
    for (int b = 0; b < 5; ++b)
    {
        const float sum = bus.contribute(gid, slot, 0.0f);
        // La somme doit toujours etre >= kEpsilon (anti division par zero).
        REQUIRE(sum >= kEpsilon);
        REQUIRE(std::isfinite(sum));
    }

    // readSumPower aussi.
    REQUIRE(bus.readSumPower(gid) >= kEpsilon);
    REQUIRE(std::isfinite(bus.readSumPower(gid)));
}

// =============================================================================
// TEST 4 : aggregation correcte — 1 puis 2 contributeurs, chemin contribute()
//
// Avec UN seul contributeur (il cloture toujours lui-meme) : la somme publiee
// au bloc N+1 == sa puissance contribuee au bloc N.
//
// Avec DEUX contributeurs (dans un appel sequentiel sur le meme thread simulant
// 2 instances "back-to-back" dans le meme bloc) : la somme publiee == p0 + p1.
// Note : pour simuler 2 contributeurs du MEME bloc avec activeCount == 2, on
// doit appeler contribute() deux fois AVANT que le groupe cloture. Avec le
// schema ping-pong, le premier arrived=0, le second arrived=1 == expected(2)-1,
// donc seul le second cloture le bloc => la somme publiee est p0+p1.
// =============================================================================

TEST_CASE("AutomixBus: aggregation correcte 1 contributeur", "[automix_bus]")
{
    const int gid = 6;
    auto& bus = AutomixBus::getInstance();

    const int slot = bus.registerChannel(gid);
    SlotGuard g{gid, slot};
    REQUIRE(slot != AutomixBus::kInvalidSlot);

    const float p = 0.42f;

    // Bloc 0 : contribue p, somme retournee = initiale (ne pas tester sa valeur
    // exacte, voir test double-buffer).
    (void) bus.contribute(gid, slot, p);

    // Bloc 1 : la somme retournee est la contribution du bloc 0 (p).
    const float sum = bus.contribute(gid, slot, p);
    REQUIRE_THAT(sum, WithinAbs(p, 1e-5f));
}

TEST_CASE("AutomixBus: aggregation correcte 2 contributeurs via writePower+updateSum", "[automix_bus]")
{
    // On utilise le chemin writePower/updateSum (interface de test documentee)
    // pour verifier que la somme == p0 + p1 de facon deterministe.
    // Groupe 7 dedie.
    const int gid = 7;
    auto& bus = AutomixBus::getInstance();

    const int slot0 = bus.registerChannel(gid);
    const int slot1 = bus.registerChannel(gid);
    SlotGuard g0{gid, slot0};
    SlotGuard g1{gid, slot1};
    REQUIRE(slot0 != AutomixBus::kInvalidSlot);
    REQUIRE(slot1 != AutomixBus::kInvalidSlot);

    const float p0 = 0.30f;
    const float p1 = 0.70f;

    bus.writePower(gid, slot0, p0);
    bus.writePower(gid, slot1, p1);
    bus.updateSum(gid);

    const float sum = bus.readSumPower(gid);
    // Tolerance 1e-5 : flottants simples, precision suffisante.
    REQUIRE_THAT(sum, WithinAbs(p0 + p1, 1e-5f));

    SECTION("3 contributeurs via writePower+updateSum")
    {
        const int slot2 = bus.registerChannel(gid);
        SlotGuard g2{gid, slot2};
        REQUIRE(slot2 != AutomixBus::kInvalidSlot);

        const float p2 = 0.15f;
        bus.writePower(gid, slot0, p0);
        bus.writePower(gid, slot1, p1);
        bus.writePower(gid, slot2, p2);
        bus.updateSum(gid);

        // Somme des trois contributions.
        REQUIRE_THAT(bus.readSumPower(gid), WithinAbs(p0 + p1 + p2, 1e-5f));
    }
}

TEST_CASE("AutomixBus: unregister exclut le slot de updateSum", "[automix_bus]")
{
    // Groupe 8 : test d'exclusion apres unregister.
    const int gid = 8;
    auto& bus = AutomixBus::getInstance();

    const int slot0 = bus.registerChannel(gid);
    const int slot1 = bus.registerChannel(gid);
    REQUIRE(slot0 != AutomixBus::kInvalidSlot);
    REQUIRE(slot1 != AutomixBus::kInvalidSlot);

    // Ecrire des valeurs dans les deux slots.
    bus.writePower(gid, slot0, 0.4f);
    bus.writePower(gid, slot1, 0.6f);
    bus.updateSum(gid);
    REQUIRE_THAT(bus.readSumPower(gid), WithinAbs(1.0f, 1e-5f));

    // Deregistrer slot1 et reverifier.
    bus.unregisterChannel(gid, slot1);

    // Remettre la valeur de slot0, recalculer.
    bus.writePower(gid, slot0, 0.4f);
    bus.updateSum(gid);

    // Seul slot0 est actif => somme == 0.4.
    REQUIRE_THAT(bus.readSumPower(gid), WithinAbs(0.4f, 1e-5f));
    REQUIRE(bus.getActiveCount(gid) == 1);

    // Nettoyage.
    bus.unregisterChannel(gid, slot0);
    REQUIRE(bus.getActiveCount(gid) == 0);
}

TEST_CASE("AutomixBus: readSumPower initial >= epsilon (pas de division par zero)", "[automix_bus]")
{
    // Groupe 1 : lecture seule de la valeur initiale (aucun enregistrement).
    // L'etat du singleton peut avoir ete touche par d'autres tests si le groupe
    // 1 est utilise ailleurs ; mais comme ce test est en lecture seule et que la
    // somme doit TOUJOURS etre >= kEpsilon, la propriete reste verifiable.
    const float initialSum = AutomixBus::getInstance().readSumPower(1);
    REQUIRE(initialSum >= kEpsilon);
    REQUIRE(std::isfinite(initialSum));
}

// =============================================================================
// REGRESSION : canal enregistre non-contributeur gele la publication de la somme
//
// DEFAUT IDENTIFIE (audit RT) : l'agregateur ping-pong utilise une barriere
// (arrived >= expectedContributors) pour determiner quel contributeur cloture le
// bloc et publie sumPublished. Si un canal est ENREGISTRE (activeCount = 3) mais
// ne CONTRIBUE PAS (canal bypasse, instance en mode Rider, ou hote qui ne pompe
// pas), la condition `arrived == expected` n'est jamais satisfaite dans le meme
// bloc logique. Consequence :
//
//   - Le premier bloc : arrived atteint 2, expected est 3. Aucune cloture.
//     sumPublished reste a kEpsilon (valeur initiale). La generation ne progresse pas.
//   - Le deuxieme bloc : s0 arrive avec arrivedBefore=2 (non 0, donc le snapshot
//     expected n'est PAS reinitiaise). arrived passe a 3 >= expected(3) => cloture,
//     mais l'accumulateur contient la SOMME DE DEUX BLOCS (p0+p1 du bloc 1 et p0
//     du debut du bloc 2, soit 3*p0 + p1 si p0=p1). La valeur publiee est donc
//     GONFL2E et ne correspond pas a la somme d'un seul bloc.
//   - Le cycle recommence : la "cloture" se produit a un rythme impair, alternant
//     blocs vides et publications gonflees.
//
// CE QUE CE TEST VERIFIE (assertions qui doivent ECHOUER sur le code actuel) :
//   1. Cas "stabilite" : avec p0=p1=0.01 constants, la somme publiee apres
//      stabilisation doit etre p0+p1 = 0.02. Sur le code bugue, elle sera soit
//      kEpsilon (gel apres le premier bloc : arrived bloque a 2 < expected 3),
//      soit ~3*p0+p1 = 0.05 (si la cloture se produit au mauvais moment).
//   2. Cas "dynamique" : en alternant p0=p1=0.01 puis p0=p1=0.02, la somme doit
//      refleter le changement. Sur le code bugue, la somme reste sur la valeur
//      du bloc precedent ou diverge : elle ne converge jamais correctement vers
//      0.04 = p0_new + p1_new.
//
// ISOLATION : groupe 3 (reservee a ce test dans AutomixBusTests, partage avec
// AutomixEngineTests qui utilise des AutomixEngine RAII — leurs slots sont
// liberes avant que ce test s'execute si l'ordre Catch2 est sequentiel).
// Les SlotGuards RAII ci-dessous garantissent le deregistrement meme si une
// assertion echoue.
// =============================================================================

TEST_CASE("AutomixBus: enrolled non-contributing channel does not freeze sum publication",
          "[automix_bus][freeze][regression]")
{
    // Groupe dedie a ce test de regression (groupe 3 reutilisable).
    // On choisit un groupId dont on sait qu'il sera propre a l'entree de ce test
    // (AutomixEngineTests utilise des RAII engines qui se deregistrent).
    const int gid = 3;
    auto& bus = AutomixBus::getInstance();

    // --- Enregistrement de 3 canaux ---
    // s0 et s1 : contributeurs actifs (simulent deux micros traites).
    // s2 : enregistre mais JAMAIS contribute (simule un canal bypasse ou une
    //      instance en mode Rider inscrite dans le meme groupe par erreur).
    const int s0 = bus.registerChannel(gid);
    const int s1 = bus.registerChannel(gid);
    const int s2 = bus.registerChannel(gid);

    // RAII : deregistrement garanti meme si une REQUIRE echoue.
    SlotGuard g0{gid, s0};
    SlotGuard g1{gid, s1};
    SlotGuard g2{gid, s2};

    REQUIRE(s0 != AutomixBus::kInvalidSlot);
    REQUIRE(s1 != AutomixBus::kInvalidSlot);
    REQUIRE(s2 != AutomixBus::kInvalidSlot);

    // Les trois canaux sont enregistres : expectedContributors sera fige a 3.
    REQUIRE(bus.getActiveCount(gid) == 3);

    // =========================================================================
    // CAS 1 : somme stable avec 2 contributeurs sur 3 enregistres
    //
    // Puissances constantes : p0 = p1 = 0.01 (lineaire, ~ -20 dB de puissance).
    // Somme ATTENDUE apres stabilisation : p0 + p1 = 0.02.
    //
    // Sur le code BUGUE :
    //   - Bloc 1 : arrived monte a 2, expected=3, aucune cloture.
    //              sumPublished reste kEpsilon.
    //   - Bloc 2 : s0 arrive, arrivedBefore=2 (snapshot non reinitialise).
    //              arrived=3 >= 3 : cloture avec accum contenant les contributions
    //              de DEUX blocs non vides (2*p0 + p1 du bloc 1 + p0 du bloc 2
    //              = 3*p0 + p1 = 0.04 pour p0=p1=0.01... ou different selon l'ordre).
    //              La somme publiee ne vaut PAS p0+p1.
    //   - Le cycle repart avec arrived bloque a 1 au lieu de 0 au 3e bloc.
    //
    // ASSERTION QUI CAPTURE LE BUG : apres 50 blocs, la somme lue doit etre
    // dans [0.015, 0.025] (tolerance ±25 % autour de 0.02). Sur le code bugue,
    // elle sera soit kEpsilon (~0), soit ~0.04-0.05 (gonflée de 2 blocs), soit
    // fluctuante et hors tolerance.
    // =========================================================================
    SECTION("somme stable : 2 contributeurs sur 3 enregistres, valeur correcte apres 50 blocs")
    {
        const float p0 = 0.01f;
        const float p1 = 0.01f;
        const float expectedSum = p0 + p1;  // 0.02f

        // Tolerance : ±25 % de la somme attendue, soit ±0.005.
        // Un ecart > 25 % signifie que la cloture accumule plusieurs blocs (bug).
        const float tolerance = 0.005f;

        // Prechauffage : on autorise les premiers blocs a etre transitoires.
        // A partir du bloc 3, on considere que la somme doit etre stable.
        // Sur le code correct, elle se stabilise apres 1-2 blocs de retard.
        // On collecte les sommes des 10 derniers blocs (blocs 40..49) et on
        // verifie qu'elles sont TOUTES dans la tolerance.
        //
        // Sur le code bugue, chaque "cloture" se produit a un mauvais rythme
        // et la somme alterne entre kEpsilon et des valeurs gonflees (>= 0.04).
        float lastSums[10] = {};
        float lastReadSums[10] = {};

        for (int bloc = 0; bloc < 50; ++bloc)
        {
            // s0 contribue.
            const float ret0 = bus.contribute(gid, s0, p0);
            // s1 contribue.
            const float ret1 = bus.contribute(gid, s1, p1);
            // s2 NE contribue PAS (canal bypasse).

            if (bloc >= 40)
            {
                const int k = bloc - 40;
                // On enregistre la somme retournee par le dernier contributeur
                // actif (s1) : c'est la somme publiee au bloc precedent.
                lastSums[k] = ret1;
                // Et la valeur lue directement apres ce "bloc".
                lastReadSums[k] = bus.readSumPower(gid);
            }
        }

        // Verification : sur les 10 derniers blocs, la somme retournee par
        // contribute(s1) doit etre dans [expectedSum - tolerance, expectedSum + tolerance].
        // Sur le code bugue, cette assertion ECHOUE car la somme est soit kEpsilon
        // (~0 : gel), soit ~0.04 ou plus (accumulation multi-blocs).
        for (int k = 0; k < 10; ++k)
        {
            INFO("bloc " << (40 + k) << " : contribute(s1) a retourne " << lastSums[k]
                 << ", attendu dans [" << (expectedSum - tolerance)
                 << ", " << (expectedSum + tolerance) << "]");
            // La somme retournee doit etre finie et non nulle.
            REQUIRE(std::isfinite(lastSums[k]));
            // ASSERTION CLE : la somme doit refleter p0+p1 (±25 %).
            // Sur le code bugue, elle est kEpsilon ou ~0.04-0.05 => ECHEC ici.
            REQUIRE(lastSums[k] >= expectedSum - tolerance);
            REQUIRE(lastSums[k] <= expectedSum + tolerance);
        }

        // Verification de readSumPower : coherence avec la derniere publication.
        for (int k = 0; k < 10; ++k)
        {
            INFO("bloc " << (40 + k) << " : readSumPower a retourne " << lastReadSums[k]);
            REQUIRE(std::isfinite(lastReadSums[k]));
            REQUIRE(lastReadSums[k] >= expectedSum - tolerance);
            REQUIRE(lastReadSums[k] <= expectedSum + tolerance);
        }
    }

    // =========================================================================
    // CAS 2 : somme dynamique — la publication doit se mettre a jour quand
    //          les contributions changent.
    //
    // Schema :
    //   blocs  0..24 : p0 = p1 = 0.01  => somme attendue ~ 0.02
    //   blocs 25..49 : p0 = p1 = 0.02  => somme attendue ~ 0.04
    //
    // Sur le code CORRECT, apres 1-2 blocs de retard, la somme lue reflète le
    // changement : elle passe de ~0.02 a ~0.04 (mesure sur les blocs 35..49).
    //
    // Sur le code BUGUE, la somme est gelee ou decalee et ne reflete pas le
    // changement proprement : elle peut rester a kEpsilon, ou a ~0.02, ou
    // fluctuer entre des valeurs correspondant a des melanges de plusieurs blocs.
    // L'assertion que la somme sur les blocs 35..49 est >= 0.03 (mi-chemin vers
    // 0.04) ECHOUE si la publication est gelee.
    // =========================================================================
    SECTION("somme dynamique : le changement de contributions doit etre reflechi apres max 3 blocs")
    {
        // Phase A : contributions basses.
        const float pA = 0.01f;
        for (int bloc = 0; bloc < 25; ++bloc)
        {
            (void) bus.contribute(gid, s0, pA);
            (void) bus.contribute(gid, s1, pA);
            // s2 ne contribue pas.
        }

        // Phase B : contributions doublees.
        const float pB = 0.02f;
        const float expectedSumB = pB + pB;  // 0.04f

        // Fenetre de tolerance : ±25 % autour de 0.04 => [0.030, 0.050].
        // Justification de la borne BASSE (0.030) : le retard d'un bloc peut
        // maintenir la valeur de la phase A pendant exactement 1 bloc, mais pas
        // davantage. Apres 15 blocs en phase B, toute valeur correcte doit refleter
        // pB+pB = 0.04. Si elle reste <= 0.030, la publication est gelee.
        // Justification de la borne HAUTE (0.050) : sur le code bugue, l'accum
        // accumule les contributions de PLUSIEURS blocs avant de cloturer.
        // Avec 3 canaux enregistres et 2 contribuant, la cloture se produit tous
        // les 1.5 blocs, accumulant 3*pB = 0.06 dans l'accum. La somme publiee
        // vaut donc 0.06 > 0.050 => ECHEC sur le code bugue.
        // Un code correct cloturerait a 2 contributions par bloc => 0.04 <= 0.050.
        const float minAcceptableB = 0.030f;
        const float maxAcceptableB = 1.25f * expectedSumB;  // 0.050f

        float lastSumB[10] = {};
        for (int bloc = 0; bloc < 25; ++bloc)
        {
            const float r0 = bus.contribute(gid, s0, pB);
            const float r1 = bus.contribute(gid, s1, pB);
            // s2 ne contribue pas.

            if (bloc >= 15)
            {
                const int k = bloc - 15;
                lastSumB[k] = r1;  // somme retournee par le dernier contributeur actif.
            }
        }

        // Sur les 10 derniers blocs de la phase B (blocs 15..24 de la phase B),
        // la somme doit etre dans [minAcceptableB, maxAcceptableB].
        // Sur le code BUGUE : la somme vaut ~0.06 (accumulation de 3 blocs) =>
        // 0.06 > maxAcceptableB(0.05) => ECHEC sur la borne haute.
        // Sur le code CORRECT : la somme vaut ~0.04 => PASSE.
        for (int k = 0; k < 10; ++k)
        {
            INFO("phase B, bloc " << (15 + k) << " : contribute(s1) a retourne " << lastSumB[k]
                 << ", attendu dans [" << minAcceptableB << ", " << maxAcceptableB << "]"
                 << " (somme > max indique une accumulation multi-blocs : bug de barriere)");
            REQUIRE(std::isfinite(lastSumB[k]));
            // Borne basse : la publication doit se mettre a jour apres la transition.
            REQUIRE(lastSumB[k] >= minAcceptableB);
            // ASSERTION CLE : borne haute anti-accumulation multi-blocs.
            // Sur le code bugue, 0.06 > 0.05 => ECHEC ici (preuve du gel/gonflement).
            REQUIRE(lastSumB[k] <= maxAcceptableB);
        }
    }
}
