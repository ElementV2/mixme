#pragma once

#include "DspTypes.h"

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>

// =============================================================================
// AutomixBus — registre partagé lock-free pour le gain-sharing Automix.
// Voir DSP_SPEC.md §4 et ARCHITECTURE.md §AutomixBus.
//
// SINGLETON process-wide, accessible via AutomixBus::getInstance(). Maintient,
// PAR groupId (1..kMaxGroups), un tableau fixe de slots (un par instance plugin
// enregistrée). kMaxChannels / kMaxGroups sont fixés à la compilation
// (DspTypes.h) -> std::array de taille fixe, ZÉRO allocation dynamique runtime.
//
// ── Deux mondes, deux régimes de synchronisation ─────────────────────────────
//
//   (A) Enregistrement / désenregistrement de slot : HORS audio thread
//       (constructeur/destructeur du Processor, ou changement de groupId).
//       Protégé par un std::mutex -> ACCEPTABLE car non temps réel
//       (CLAUDE.md §1.1, DSP_SPEC.md §4). Ce mutex ne protège QUE l'allocation
//       d'un index de slot libre, jamais l'échange de données par bloc.
//
//   (B) Échange de données PAR BLOC : audio thread, LOCK-FREE (std::atomic seul).
//       Plusieurs threads audio (un par instance) appellent contribute()/readSum()
//       EN MÊME TEMPS. Aucun lock, aucun spin-wait bloquant, aucune allocation.
//
// ── Agrégation SANS barrière : somme directe sur les slots actifs ────────────
//
// Conception conforme à DSP_SPEC.md §4 (« un seul agrégateur recalcule
// sumPrev = Σ slots.power une fois par bloc ; la somme accuse un bloc de
// retard ; ne PAS introduire de barrière bloquante »).
//
// Chaque groupe expose UN SEUL champ de vérité pour la somme : `sumPublished`.
// À chaque contribute(groupId, slotIndex, weightedPower) pour le slot s :
//
//   1) prevSum = sumPublished.load(acquire)  -> valeur RENVOYÉE (somme du bloc
//      précédent = UN BLOC DE RETARD, DSP_SPEC §4). Clampée >= kEpsilon.
//   2) slots[s].power.store(weightedPower, release)  -> écrit sa puissance.
//   3) newSum = Σ_{slots actifs} power.load(acquire) ; sumPublished.store(
//      max(newSum, kEpsilon), release)  -> republie la somme.
//   4) return prevSum.
//
// PROPRIÉTÉ FREEZE-PROOF : un canal ENREGISTRÉ qui ne contribue PAS laisse son
// `power` inchangé (0 ou sa dernière valeur). La somme est RECALCULÉE à CHAQUE
// contribute par N'IMPORTE QUEL contributeur actif -> elle continue d'être
// republiée bloc après bloc. AUCUN « dernier arrivé » requis : plus de gel
// possible (le défaut de l'ancien schéma à barrière arrived/expected).
//
// UN BLOC DE RETARD PRÉSERVÉ : prevSum est lu AVANT le recalcul/republication
// du bloc courant ; un contributeur reçoit donc toujours la somme telle qu'elle
// était avant sa propre écriture -> la valeur d'un bloc précédent.
//
// CONCURRENCE : tous les accès (power, active, sumPublished) sont atomiques ->
// PAS de data race. Si deux threads recalculent la somme simultanément, chacun
// lit un état des `power` qui peut différer d'au plus un bloc côté un autre
// contributeur : l'approximation reste bornée à « ≈ un bloc de retard »,
// explicitement acceptée par DSP_SPEC §4. Un slot qui se (dé)enregistre bascule
// `active` atomiquement (sous mutex hors RT) ; au pire son inclusion/exclusion
// dans la somme est décalée d'un bloc — acceptable, sans race.
//
// COÛT : O(kMaxChannels) loads atomiques par appel (64 max) -> borné, sans
// allocation ni lock -> RT-safe.
// =============================================================================

namespace mixme::dsp {

class AutomixBus
{
public:
    /// Accès au singleton (Meyers, thread-safe depuis C++11).
    static AutomixBus& getInstance();

    AutomixBus(const AutomixBus&)            = delete;
    AutomixBus& operator=(const AutomixBus&) = delete;

    /// Sentinelle : slot invalide (groupe plein, ou groupId hors borne).
    static constexpr int kInvalidSlot = -1;

    // ── (A) Registre — HORS audio thread (sous mutex) ────────────────────────

    /// Enregistre une instance dans le groupe `groupId` (1..kMaxGroups).
    /// Retourne un slotIndex 0..(kMaxChannels-1), ou kInvalidSlot si plein /
    /// groupId hors borne. APPELÉ HORS AUDIO THREAD. Protégé par mutex.
    [[nodiscard]] int registerChannel(int groupId) noexcept;

    /// Désenregistre le slot d'une instance (active=false, power=0). APPELÉ HORS
    /// AUDIO THREAD. Protégé par mutex.
    void unregisterChannel(int groupId, int slotIndex) noexcept;

    // ── (B) Échange par bloc — audio thread, LOCK-FREE ───────────────────────

    /// Contribution d'une instance pour le bloc courant (lock-free, slot s).
    /// - Lit la somme du bloc précédent (valeur renvoyée, un bloc de retard).
    /// - Écrit `weightedPower` (= w_i * p_i, linéaire) dans son slot.
    /// - Recalcule et republie Σ (slots actifs).power.
    /// @returns la somme du groupe au bloc N-1 (DSP_SPEC §4). >= kEpsilon
    ///          (garde-fou anti division par zéro).
    [[nodiscard]] float contribute(int groupId, int slotIndex, float weightedPower) noexcept;

    /// Surcharge avec flag override (présentateur prioritaire, à gain partagé).
    /// Identique à contribute() mais écrit AUSSI le flag override du slot (release)
    /// avant le recalcul -> sa puissance pondérée est incluse dans
    /// `overrideSumPublished` du groupe (Σ des slots actifs DONT override==true).
    /// @returns la somme TOTALE du groupe au bloc N-1 (un bloc de retard, >= kEpsilon).
    [[nodiscard]] float contribute(int groupId, int slotIndex, float weightedPower,
                                   bool overrideOn) noexcept;

    /// Lit la somme publiée du groupe sans contribuer (lecture seule, lock-free).
    /// Renvoie la somme du dernier bloc clôturé. >= kEpsilon.
    [[nodiscard]] float readSumPower(int groupId) const noexcept;

    /// Lit la somme des CARRÉS des puissances pondérées publiée (Σ wp_i²) du
    /// groupe, sans contribuer (lecture seule, lock-free). Sert au calcul du NOM
    /// effectif (inverse participation ratio) côté AutomixEngine (DSP_SPEC §4) :
    ///   NOM_eff = (Σ wp_i)² / Σ wp_i².
    /// Même schéma « un bloc de retard » et mêmes orderings que readSumPower().
    /// >= kEpsilon (garde-fou anti division par zéro au dénominateur du NOM_eff).
    [[nodiscard]] float readSumSquaredPower(int groupId) const noexcept;

    /// Lit la somme des puissances pondérées des slots actifs DONT le flag
    /// override est true (Σ_{actifs, override} wp_i), publiée par la MÊME passe
    /// recomputeAndPublish() que sum/sumSq (mêmes orderings, un bloc de retard).
    /// Sert au ducking « override toujours audible » (priorité présentateur) côté
    /// AutomixEngine. Si aucun canal n'est en override, vaut kEpsilon (garde-fou)
    /// -> le ratio override/total tend vers 0 -> comportement IDENTIQUE au gain-sharing
    /// standard (condition de non-régression). >= kEpsilon.
    [[nodiscard]] float readOverrideSumPower(int groupId) const noexcept;

    /// Nombre d'instances actuellement actives dans un groupe (lecture atomique).
    /// Utile aux moteurs pour le NOM limiting (DSP_SPEC §4) et aux tests.
    [[nodiscard]] int getActiveCount(int groupId) const noexcept;

    // ── Primitives bas niveau (compat / tests) ───────────────────────────────
    // writePower + updateSum reproduisent explicitement le schéma « écrire dans
    // son slot puis recalculer Σ slots ». Elles partagent EXACTEMENT le même
    // stockage (slots.power / sumPublished) et la même routine de somme que
    // contribute(), garantissant un SEUL mécanisme de vérité pour la somme.

    /// Écrit la puissance pondérée du slot dans son emplacement (lock-free).
    void writePower(int groupId, int slotIndex, float weightedPower) noexcept;

    /// Recalcule la somme publiée = Σ (slots actifs).power (lock-free).
    void updateSum(int groupId) noexcept;

private:
    AutomixBus() = default;
    ~AutomixBus() = default;

    // Un slot = la puissance pondérée d'une instance + son flag d'occupation.
    struct GroupSlot
    {
        std::atomic<float> power  { 0.0f  };
        std::atomic<bool>  active { false };

        // Flag override (présentateur prioritaire) : écrit en release par
        // l'instance à CHAQUE bloc via contribute(...,overrideOn). Lu en acquire
        // dans recomputeAndPublish() pour accumuler overrideSumPublished. Remis à
        // false par register/unregister (sous mutex hors RT). Même schéma atomique
        // que power/active -> aucun nouveau mécanisme de synchro.
        std::atomic<bool> overrideOn { false };
    };

    struct Group
    {
        // Slots des instances : source unique des puissances pondérées.
        std::array<GroupSlot, kMaxChannels> slots {};

        // Somme publiée = Σ (slots actifs).power du dernier recalcul. C'est le
        // résultat RENVOYÉ par le contributeur suivant (un bloc de retard).
        // Lue par contribute()/readSumPower()/updateSum(), écrite par tout
        // contributeur. Garde-fou : toujours >= kEpsilon.
        std::atomic<float> sumPublished { kEpsilon };

        // Somme des CARRÉS publiée = Σ (slots actifs).power² du même recalcul.
        // Variable PARALLÈLE à sumPublished : calculée par recomputeAndPublish()
        // au cours de la MÊME passe sur les slots (mêmes loads acquire, même
        // store release), suit donc EXACTEMENT le même schéma « un bloc de
        // retard » et les mêmes memory orderings — aucun nouveau mécanisme, aucune
        // barrière. Sert au NOM effectif (inverse participation ratio, DSP_SPEC
        // §4). Garde-fou : toujours >= kEpsilon.
        std::atomic<float> sumSquaredPublished { kEpsilon };

        // Somme des puissances pondérées des slots actifs DONT overrideOn==true,
        // publiée par la MÊME passe recomputeAndPublish() (mêmes loads acquire,
        // même store release). 3e accumulateur PARALLÈLE à sum/sumSq -> strictement
        // le même schéma « un bloc de retard », aucune barrière nouvelle. Sert au
        // ducking « override toujours audible » (priorité présentateur, DSP_SPEC
        // §4, mixage automatique). Garde-fou : toujours >= kEpsilon. Vaut kEpsilon quand
        // aucun canal n'est en override -> non-régression (D~0, voir AutomixEngine).
        std::atomic<float> overrideSumPublished { kEpsilon };

        // Nombre d'instances actives (maintenu par register/unregister sous
        // mutex, lu atomiquement côté RT). Sert au NOM limiting.
        std::atomic<int> activeCount { 0 };
    };

    // Tableau fixe de groupes : zéro allocation dynamique (DSP_SPEC.md §4).
    std::array<Group, kMaxGroups> m_groups {};

    // Mutex du registre (chemin HORS RT uniquement : register/unregister).
    std::mutex m_registryMutex;

    // ── Helpers internes ─────────────────────────────────────────────────────

    [[nodiscard]] static bool isValidGroup(int groupId) noexcept
    {
        return groupId >= 1 && groupId <= kMaxGroups;
    }

    /// Routine UNIQUE de somme : Σ (slots actifs).power. Recalcule, clampe à
    /// kEpsilon et publie dans sumPublished. Partagée par contribute()/updateSum()
    /// -> un seul mécanisme de vérité. Lock-free, O(kMaxChannels), zéro alloc.
    static float recomputeAndPublish(Group& group) noexcept;
};

} // namespace mixme::dsp
