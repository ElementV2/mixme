#include "AutomixEngine.h"

#include <algorithm>
#include <cmath>

namespace mixme::dsp {

// ── Préparation / cycle de vie (HORS audio thread) ──────────────────────────

void AutomixEngine::prepare(const Params& params) noexcept
{
    // (Ré)enregistrement si le groupe change ou si pas encore enregistré.
    if (m_slotIndex == AutomixBus::kInvalidSlot || m_groupId != params.groupId)
    {
        unregisterFromBus();
        m_groupId = params.groupId;
        registerToBus();
    }

    m_weightDb  = params.weightDb;
    m_nomLimit  = (params.nomLimit < 1) ? 1 : params.nomLimit;
    m_attackMs  = params.attackMs;
    m_releaseMs = params.releaseMs;

    LevelDetector::Params ldParams;
    ldParams.sampleRate = params.sampleRate;
    ldParams.attackMs   = params.attackMs;
    ldParams.releaseMs  = params.releaseMs;
    m_levelDetector.prepare(ldParams);

    GainSmoother::Params gsParams;
    gsParams.sampleRate = params.sampleRate;
    gsParams.attackMs   = params.attackMs;
    gsParams.releaseMs  = params.releaseMs;
    m_gainSmoother.prepare(gsParams);

    reset();
}

void AutomixEngine::prepare(double sampleRate, int maxBlock, int groupId) noexcept
{
    Params p;
    p.sampleRate = static_cast<float>(sampleRate);
    p.maxBlock   = maxBlock;
    p.groupId    = groupId;
    // Conserve les réglages courants (attack/release portés par les sous-modules,
    // weight/nomLimit par les membres).
    p.weightDb   = m_weightDb;
    p.nomLimit   = m_nomLimit;
    prepare(p);
}

void AutomixEngine::release() noexcept
{
    unregisterFromBus();
}

void AutomixEngine::reset() noexcept
{
    m_levelDetector.reset();
    m_gainSmoother.reset(0.0f);
    m_nomEff = 0.0f;
}

// ── Registre (HORS audio thread) ────────────────────────────────────────────

void AutomixEngine::registerToBus() noexcept
{
    m_slotIndex = AutomixBus::getInstance().registerChannel(m_groupId);
}

void AutomixEngine::unregisterFromBus() noexcept
{
    if (m_slotIndex != AutomixBus::kInvalidSlot)
    {
        AutomixBus::getInstance().unregisterChannel(m_groupId, m_slotIndex);
        m_slotIndex = AutomixBus::kInvalidSlot;
    }
}

void AutomixEngine::setGroupId(int newGroupId) noexcept
{
    if (newGroupId == m_groupId && m_slotIndex != AutomixBus::kInvalidSlot)
        return;  // rien à faire

    unregisterFromBus();      // ancien groupe
    m_groupId = newGroupId;
    registerToBus();          // nouveau groupe
}

void AutomixEngine::setAttack(float attackMs) noexcept
{
    // setTimes recalcule les coefs sans toucher à l'état (hors RT). On compose
    // avec le release mémorisé pour rester cohérent sur les deux sous-modules.
    m_attackMs = attackMs;
    m_levelDetector.setTimes(m_attackMs, m_releaseMs);
    m_gainSmoother.setTimes(m_attackMs, m_releaseMs);
}

void AutomixEngine::setRelease(float releaseMs) noexcept
{
    m_releaseMs = releaseMs;
    m_levelDetector.setTimes(m_attackMs, m_releaseMs);
    m_gainSmoother.setTimes(m_attackMs, m_releaseMs);
}

// ── Traitement (audio thread, RT-safe) ──────────────────────────────────────

AutomixEngine::Result AutomixEngine::processBlock(float* channel, int numSamples) noexcept
{
    return processBlock(channel, channel, numSamples);
}

AutomixEngine::Result AutomixEngine::processBlock(const float* mainIn,
                                                  float*       mainOut,
                                                  int          numSamples) noexcept
{
    // Slot invalide -> bypass transparent (copie si out-of-place). Pas de bus.
    if (m_slotIndex == AutomixBus::kInvalidSlot)
    {
        if (mainIn != mainOut)
            for (int i = 0; i < numSamples; ++i)
                mainOut[i] = mainIn[i];
        return {};
    }

    if (numSamples <= 0)
        return { m_gainSmoother.getCurrentDb() };

    auto& bus = AutomixBus::getInstance();

    // ── Modes Man / Mute (à gain partagé) ────────────────────────────────────
    //   Man  : canal manuel -> sortie à l'UNITÉ (out = in), gain rapporté 0 dB.
    //   Mute : canal coupé   -> sortie SILENCE (out = 0), gain rapporté très bas.
    // Dans LES DEUX cas le canal est EXCLU du calcul automix : il PUBLIE une
    // puissance pondérée NULLE (0) ET un flag override=false dans son slot, donc
    // il n'influence ni la somme ni le NOM des autres canaux du groupe (confirmé
    // par la référence de gain-sharing). Le slot reste enregistré (active=true) ; seule sa
    // contribution est nulle. On continue d'alimenter le LevelDetector (cohérence
    // d'enveloppe au retour en Auto) mais sa sortie n'est PAS publiée.
    if (m_channelMode != ChannelMode::Auto)
    {
        for (int i = 0; i < numSamples; ++i)
            (void) m_levelDetector.processSample(mainIn[i]);

        // Contribue 0 au bus (override forcé false) : exclusion du gain-sharing.
        (void) bus.contribute(m_groupId, m_slotIndex, 0.0f, false);

        // En Man et Mute le canal n'est pas « ouvert » au sens NOM.
        m_nomEff = 0.0f;

        // Cible de gain lissée : 0 dB (unité) en Man, plancher silence en Mute.
        const float targetDb = (m_channelMode == ChannelMode::Mute)
                                   ? kMuteGainDb : 0.0f;

        float lastGainDb = m_gainSmoother.getCurrentDb();
        if (m_channelMode == ChannelMode::Mute)
        {
            // Sortie silencieuse : on lisse quand même le gain interne (évite un
            // clic au retour), mais la sortie est forcée à 0.
            for (int i = 0; i < numSamples; ++i)
            {
                lastGainDb = m_gainSmoother.processSample(targetDb);
                mainOut[i] = 0.0f;
            }
        }
        else // Man : unité, out = in (gain lissé vers 0 dB pour le report).
        {
            for (int i = 0; i < numSamples; ++i)
            {
                lastGainDb = m_gainSmoother.processSample(targetDb);
                mainOut[i] = mainIn[i];
            }
        }
        return { lastGainDb };
    }

    // ── Mode Auto : gain-sharing (avec override éventuel) ─────────────────────

    // 1) Puissance du canal = ENVELOPPE du LevelDetector (puissance lissée
    //    attack/release sur fenêtre RMS, DSP_SPEC §1/§4). On alimente le détecteur
    //    échantillon par échantillon ; sa SORTIE (levelDb, en dB de PUISSANCE)
    //    après le bloc est l'estimation de p_i. C'est l'enveloppe lissée qui pilote
    //    la dynamique du gain-sharing -> attack/release ont un effet réel, et le
    //    résultat est ~indépendant de la taille de bloc (contrairement à la moyenne
    //    brute Σx²/N du bloc courant qui ignorait totalement le détecteur).
    float levelDb = m_levelDetector.getLevelDb();
    for (int i = 0; i < numSamples; ++i)
        levelDb = m_levelDetector.processSample(mainIn[i]);

    // Puissance linéaire de l'enveloppe lissée (dbToPower, /10 — DSP_SPEC §6 :
    // ne pas confondre amplitude /20 et puissance /10).
    const float channelPower = dbToPower(levelDb);

    // 2) Poids EN PUISSANCE (dbToPower, /10). La puissance pondérée wp_i ainsi
    //    construite est PUBLIÉE au bus ET utilisée au numérateur du gain : MÊME
    //    définition des deux côtés (cohérence numérateur/dénominateur exigée).
    const float weightLinearPower = dbToPower(m_weightDb);
    const float weightedPower      = channelPower * weightLinearPower;

    // 3a) Σ wp² du bloc N-1, LUE AVANT contribute() pour qu'elle corresponde au
    //     MÊME bloc de retard que la somme simple renvoyée par contribute()
    //     (laquelle est aussi celle du bloc N-1, lue avant republication). Lire
    //     après contribute() la décalerait d'un bloc (la passe courante l'aurait
    //     déjà republiée) -> NOM_eff incohérent. Ici numérateur et dénominateur du
    //     NOM_eff partagent exactement le même instant.
    const float sumSquaredPrev = bus.readSumSquaredPower(m_groupId);

    // 3a-bis) Σ override du bloc N-1 (Σ des wp des slots actifs override==true),
    //    lue AVANT contribute() pour partager EXACTEMENT le même bloc de retard que
    //    sumPower (cohérence numérateur/dénominateur du ducking override).
    const float overrideSumPrev = bus.readOverrideSumPower(m_groupId);

    // 3b) Contribution lock-free au bus + lecture de la somme du groupe au bloc N-1.
    //    Surcharge avec flag override : contribute(groupId, slotIndex, wp, override)
    //    écrit NOTRE slot ET NOTRE flag override (true seulement si engagé ET mode
    //    Auto — on est ici dans la branche Auto) puis renvoie la somme TOTALE du
    //    bloc précédent (un bloc de retard, DSP_SPEC §4).
    const float sumPower = bus.contribute(m_groupId, m_slotIndex, weightedPower,
                                          m_override);

    // 4) Gain de partage (gain-sharing), étendu à la priorité override (« présentateur
    //    toujours audible »). Tout en PUISSANCE linéaire pondérée.
    //
    //    totalSum    = Σ wp du groupe (bloc N-1)
    //    overrideSum = Σ wp des canaux override (bloc N-1)
    //    D = clamp(overrideSum / max(totalSum, kEps), 0, 1)  -> « dominance override »
    //
    //    - Canal override (m_override == true) :
    //        gain_lin = wp_i / max( overrideSum + (1-D)*(totalSum - overrideSum), kEps )
    //      Quand l'override DOMINE (D->1) : dénominateur -> overrideSum -> les
    //      canaux override se partagent à eux seuls le gain système (Σ=1 entre eux).
    //      Quand l'override est minoritaire (D->0) : dénominateur -> totalSum ->
    //      partage à gain partagé normal.
    //
    //    - Canal non-override (m_override == false) :
    //        gain_lin = (wp_i / max(totalSum, kEps)) * (1 - D)
    //      Ducké proportionnellement à la dominance override : -> 0 quand l'override
    //      domine (D->1), -> partage normal wp_i/totalSum quand l'override est
    //      silencieux (D->0).
    //
    //    NON-RÉGRESSION : si AUCUN canal n'est en override, overrideSum ~ kEps,
    //    donc D ~ 0. Canal non-override -> wp_i/totalSum * 1 = wp_i/totalSum
    //    (formule de gain-sharing d'origine). Aucun canal override n'existe -> branche
    //    override jamais prise. Le comportement est IDENTIQUE à l'actuel.
    const float totalSum    = std::max(sumPower,        kEpsilon);
    const float overrideSum = std::max(overrideSumPrev, kEpsilon);
    float dominance = overrideSum / totalSum;
    dominance = std::clamp(dominance, 0.0f, 1.0f);

    const float wpNum = std::max(weightedPower, kEpsilon);
    float gainLinear;
    if (m_override)
    {
        // Dénominateur : interpole entre overrideSum (D=1) et totalSum (D=0).
        const float denom = overrideSum
                          + (1.0f - dominance) * (totalSum - overrideSum);
        gainLinear = wpNum / std::max(denom, kEpsilon);
    }
    else
    {
        gainLinear = (wpNum / totalSum) * (1.0f - dominance);
    }
    float targetGainDb = powerToDb(std::max(gainLinear, kEpsilon));  // puissance -> dB

    // 5) NOM limiting (DSP_SPEC §4) — NOM = « Number of Open Mics » : on compte
    //    les micros ACTIFS ACOUSTIQUEMENT, pas les slots simplement ENREGISTRÉS.
    //    Compter les enregistrés (ancien getActiveCount) pénalisait en permanence
    //    de 10*log10(N) dB même quand un seul micro parlait : faux vs gain-sharing.
    //
    //    NOM EFFECTIF via l'inverse participation ratio des puissances pondérées :
    //        NOM_eff = (Σ wp_i)² / Σ wp_i²
    //    - N canaux d'égale puissance -> NOM_eff ≈ N (tous « ouverts ») ;
    //    - 1 canal dominant -> NOM_eff ≈ 1 (un seul « ouvert »).
    //    Les deux sommes proviennent du bus au MÊME bloc de retard (mêmes
    //    orderings, variable parallèle) -> cohérence temporelle avec le gain.
    //
    //    Pénalité appliquée UNIQUEMENT si NOM_eff > nomLimit (sinon 0) : abaisse le
    //    gain système de 10*log10(NOM_eff / nomLimit) dB pour préserver la marge
    //    avant larsen. À 1 micro actif NOM_eff ≈ 1 <= nomLimit(>=1) -> pas de
    //    pénalité (cohérent avec le test « 1 canal -> 0 dB »).
    const float sumPow   = std::max(sumPower, kEpsilon);
    const float sumSqPow = std::max(sumSquaredPrev, kEpsilon);
    const float nomEff   = (sumPow * sumPow) / sumSqPow;  // inverse participation ratio
    m_nomEff = nomEff;  // exposé à l'UI via getNomCount()/getNomEff().
    if (nomEff > static_cast<float>(m_nomLimit))
    {
        targetGainDb -= 10.0f * std::log10(nomEff / static_cast<float>(m_nomLimit));
    }

    // 6) Lissage attack/release EN dB par bloc (valeur cible figée pour le bloc),
    //    puis conversion dB->amplitude lissée PAR ÉCHANTILLON via le smoother :
    //    on appelle processSample() à chaque échantillon pour un facteur linéaire
    //    qui varie en douceur -> anti-zipper (même schéma que RiderEngine).
    float lastGainDb = m_gainSmoother.getCurrentDb();
    for (int i = 0; i < numSamples; ++i)
    {
        lastGainDb       = m_gainSmoother.processSample(targetGainDb);
        mainOut[i]       = mainIn[i] * dbToLin(lastGainDb);  // amplitude /20
    }

    return { lastGainDb };
}

} // namespace mixme::dsp
