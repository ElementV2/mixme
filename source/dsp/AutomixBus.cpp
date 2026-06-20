#include "AutomixBus.h"

#include <algorithm>

namespace mixme::dsp {

// =============================================================================
// Choix des memory orderings — justification globale
// -----------------------------------------------------------------------------
// Plus de barrière, plus de génération, plus d'accumulateur ping-pong : l'unique
// source de vérité de la somme est `sumPublished`, recalculée par
// recomputeAndPublish() comme Σ (slots actifs).power. L'invariant de correction
// se réduit à : « la somme publiée reflète les puissances des slots actifs à un
// bloc de retard près ». On l'obtient avec acquire/release simples :
//
//   - power.store(release) dans writePower()/contribute() PUIS recomputeAndPublish()
//     lit power.load(acquire) : un contributeur voit au moins sa propre écriture
//     et celles déjà publiées par les autres.
//   - active.load(acquire) décide de l'inclusion d'un slot ; il est basculé en
//     release par register/unregister (sous mutex hors RT). Le pire cas est une
//     inclusion/exclusion décalée d'un bloc — accepté par DSP_SPEC §4, sans race.
//   - sumPublished.store(release) / load(acquire) : un lecteur du bloc suivant
//     voit la dernière somme publiée.
//
// La somme recalculée à partir d'atomiques individuelles tolère qu'un slot soit
// écrit concurremment par un autre thread : au pire sa valeur est d'un bloc de
// retard côté ce contributeur -> approximation bornée « ≈ un bloc de retard »,
// conforme DSP_SPEC §4. TOUS les accès étant atomiques, il n'y a PAS de data race.
//
// Aucune de ces opérations n'alloue, ne verrouille, ni ne bloque : pas de
// spin-wait, pas de « dernier arrivé » à attendre. Coût O(kMaxChannels) borné.
// =============================================================================

AutomixBus& AutomixBus::getInstance()
{
    static AutomixBus instance;
    return instance;
}

// ── Routine UNIQUE de somme (partagée contribute/updateSum) ──────────────────

float AutomixBus::recomputeAndPublish(Group& group) noexcept
{
    // Σ power, Σ power² ET Σ power des slots override en UNE SEULE passe.
    // O(kMaxChannels) loads atomiques : borné, RT-safe. Les trois accumulateurs
    // sont des variables PARALLÈLES : mêmes loads acquire, même store release,
    // donc strictement le même schéma « un bloc de retard » que la somme simple
    // (aucune barrière, aucun mécanisme supplémentaire — DSP_SPEC §4).
    float sum         = 0.0f;
    float sumSq       = 0.0f;
    float overrideSum = 0.0f;
    for (auto& slot : group.slots)
    {
        // active en acquire : décide l'inclusion ; power en acquire : voit la
        // dernière publication du slot (au pire un bloc de retard côté un autre
        // contributeur concurrent — accepté par DSP_SPEC §4).
        if (slot.active.load(std::memory_order_acquire))
        {
            const float p = slot.power.load(std::memory_order_acquire);
            sum   += p;
            sumSq += p * p;

            // overrideOn en acquire : un slot prioritaire ajoute SA puissance au
            // sous-total override (même instant, même passe que sum/sumSq).
            if (slot.overrideOn.load(std::memory_order_acquire))
                overrideSum += p;
        }
    }

    // Garde-fou anti division par zéro (DSP_SPEC §4/§6). release : visible au
    // prochain lecteur (contribute/readSumPower/readSumSquaredPower/
    // readOverrideSumPower/updateSum) qui acquiert. Les TROIS stores sont en
    // release et publient la même passe.
    const float published    = std::max(sum,         kEpsilon);
    const float publishedSq   = std::max(sumSq,       kEpsilon);
    const float publishedOvr  = std::max(overrideSum, kEpsilon);
    group.sumPublished.store(published,             std::memory_order_release);
    group.sumSquaredPublished.store(publishedSq,    std::memory_order_release);
    group.overrideSumPublished.store(publishedOvr,  std::memory_order_release);
    return published;
}

// ── (A) Registre — HORS audio thread (sous mutex) ───────────────────────────

int AutomixBus::registerChannel(int groupId) noexcept
{
    if (! isValidGroup(groupId))
        return kInvalidSlot;

    auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];

    // Mutex : acceptable ici car HORS audio thread (DSP_SPEC.md §4).
    std::lock_guard<std::mutex> lock(m_registryMutex);

    for (int i = 0; i < kMaxChannels; ++i)
    {
        auto& slot = group.slots[static_cast<std::size_t>(i)];
        bool expected = false;
        // CAS pour réserver un slot libre. Sous mutex, donc pas de course entre
        // deux register, mais le CAS reste correct vis-à-vis d'un unregister
        // concurrent d'un AUTRE slot (qui ne touche pas celui-ci).
        if (slot.active.compare_exchange_strong(expected, true,
                                                std::memory_order_acq_rel,
                                                std::memory_order_relaxed))
        {
            // Slot frais : puissance remise à 0 et flag override à false (release
            // pour cohérence avec la somme côté RT qui acquiert power/overrideOn).
            slot.power.store(0.0f, std::memory_order_release);
            slot.overrideOn.store(false, std::memory_order_release);
            group.activeCount.fetch_add(1, std::memory_order_release);
            return i;
        }
    }
    return kInvalidSlot;  // groupe plein
}

void AutomixBus::unregisterChannel(int groupId, int slotIndex) noexcept
{
    if (! isValidGroup(groupId))                       return;
    if (slotIndex < 0 || slotIndex >= kMaxChannels)    return;

    auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    auto& slot  = group.slots[static_cast<std::size_t>(slotIndex)];

    std::lock_guard<std::mutex> lock(m_registryMutex);

    // power=0 ET override=false AVANT de désactiver : un contributeur concurrent
    // qui lit encore ce slot actif n'ajoutera plus qu'une puissance nulle et ne le
    // comptera plus comme override (pas de valeur fantôme).
    slot.power.store(0.0f, std::memory_order_release);
    slot.overrideOn.store(false, std::memory_order_release);
    // Ne décrémenter que si le slot était réellement actif (idempotence).
    bool wasActive = slot.active.exchange(false, std::memory_order_acq_rel);
    if (wasActive)
        group.activeCount.fetch_sub(1, std::memory_order_acq_rel);
}

// ── (B) Échange par bloc — audio thread, LOCK-FREE ──────────────────────────

float AutomixBus::contribute(int groupId, int slotIndex, float weightedPower) noexcept
{
    if (! isValidGroup(groupId))
        return kEpsilon;
    if (slotIndex < 0 || slotIndex >= kMaxChannels)
        return kEpsilon;

    auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];

    // 1) La somme à RENVOYER est celle déjà publiée (bloc précédent), lue AVANT
    //    de réécrire notre slot et de republier -> UN BLOC DE RETARD (DSP_SPEC §4).
    const float prevSum = group.sumPublished.load(std::memory_order_acquire);

    // 2) Écrire notre puissance pondérée dans NOTRE slot (release).
    group.slots[static_cast<std::size_t>(slotIndex)]
        .power.store(weightedPower, std::memory_order_release);

    // 3) Recalculer et republier Σ (slots actifs) : republication à CHAQUE
    //    contribute -> un slot enregistré non contributeur ne gèle plus rien.
    (void) recomputeAndPublish(group);

    // 4) Renvoyer la somme du bloc précédent (garde-fou anti division par zéro).
    return std::max(prevSum, kEpsilon);
}

float AutomixBus::contribute(int groupId, int slotIndex, float weightedPower,
                             bool overrideOn) noexcept
{
    if (! isValidGroup(groupId))
        return kEpsilon;
    if (slotIndex < 0 || slotIndex >= kMaxChannels)
        return kEpsilon;

    auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    auto& slot  = group.slots[static_cast<std::size_t>(slotIndex)];

    // 1) Somme TOTALE à renvoyer = celle publiée au bloc précédent (un bloc de
    //    retard, DSP_SPEC §4), lue AVANT de réécrire notre slot et de republier.
    const float prevSum = group.sumPublished.load(std::memory_order_acquire);

    // 2) Écrire notre puissance pondérée ET notre flag override (release) AVANT le
    //    recalcul -> recomputeAndPublish() les inclura dans la même passe.
    slot.power.store(weightedPower, std::memory_order_release);
    slot.overrideOn.store(overrideOn, std::memory_order_release);

    // 3) Recalculer/republier Σ power, Σ power² et Σ power(override) en une passe.
    (void) recomputeAndPublish(group);

    // 4) Renvoyer la somme totale du bloc précédent (garde-fou anti division par 0).
    return std::max(prevSum, kEpsilon);
}

float AutomixBus::readSumPower(int groupId) const noexcept
{
    if (! isValidGroup(groupId))
        return kEpsilon;
    const auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    return group.sumPublished.load(std::memory_order_acquire);
}

float AutomixBus::readSumSquaredPower(int groupId) const noexcept
{
    if (! isValidGroup(groupId))
        return kEpsilon;
    const auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    return group.sumSquaredPublished.load(std::memory_order_acquire);
}

float AutomixBus::readOverrideSumPower(int groupId) const noexcept
{
    if (! isValidGroup(groupId))
        return kEpsilon;
    const auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    return group.overrideSumPublished.load(std::memory_order_acquire);
}

int AutomixBus::getActiveCount(int groupId) const noexcept
{
    if (! isValidGroup(groupId))
        return 0;
    const auto& group = m_groups[static_cast<std::size_t>(groupId - 1)];
    return group.activeCount.load(std::memory_order_acquire);
}

// ── Primitives bas niveau (chemin writePower/updateSum, compat tests) ───────
// Même stockage, même routine de somme que contribute() : un seul mécanisme de
// vérité (recomputeAndPublish).

void AutomixBus::writePower(int groupId, int slotIndex, float weightedPower) noexcept
{
    if (! isValidGroup(groupId))                    return;
    if (slotIndex < 0 || slotIndex >= kMaxChannels) return;

    // release : cohérent avec recomputeAndPublish() qui acquiert power.
    m_groups[static_cast<std::size_t>(groupId - 1)]
        .slots[static_cast<std::size_t>(slotIndex)]
        .power.store(weightedPower, std::memory_order_release);
}

void AutomixBus::updateSum(int groupId) noexcept
{
    if (! isValidGroup(groupId))
        return;
    (void) recomputeAndPublish(m_groups[static_cast<std::size_t>(groupId - 1)]);
}

} // namespace mixme::dsp
