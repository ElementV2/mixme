#include "RiderEngine.h"

namespace mixme::dsp {

void RiderEngine::prepare(const Params& params) noexcept
{
    m_attackMs    = params.attackMs;
    m_releaseMs   = params.releaseMs;
    m_targetDbFS  = params.targetDbFS;
    m_rangeMinDb  = params.rangeMinDb;
    m_rangeMaxDb  = params.rangeMaxDb;
    m_idleDb      = params.idleDb;
    m_musicSens01 = params.musicSens01;
    m_sensitivityDb = params.sensitivityDb;  // BUG #6 : mémoriser pour re-prepare

    // Détecteur de niveau du signal principal : time constants alignées sur le
    // riding (attack/release du fader) — DSP_SPEC §1/§3.
    LevelDetector::Params ldParams;
    ldParams.sampleRate = params.sampleRate;
    ldParams.attackMs   = params.attackMs;
    ldParams.releaseMs  = params.releaseMs;
    m_levelDetector.prepare(ldParams);

    // Détecteur du sidechain musique : suivi plus lent (on suit l'ambiance
    // globale du mix, pas ses transitoires) — DSP_SPEC §3.
    LevelDetector::Params musicParams;
    musicParams.sampleRate = params.sampleRate;
    musicParams.attackMs   = 100.0f;
    musicParams.releaseMs  = 500.0f;
    m_musicDetector.prepare(musicParams);

    SpeechGate::Params sgParams;
    sgParams.sampleRate    = params.sampleRate;
    sgParams.sensitivityDb = params.sensitivityDb;
    m_speechGate.prepare(sgParams);

    GainSmoother::Params gsParams;
    gsParams.sampleRate = params.sampleRate;
    gsParams.attackMs   = params.attackMs;
    gsParams.releaseMs  = params.releaseMs;
    m_gainSmoother.prepare(gsParams);

    reset();
}

void RiderEngine::prepare(double sampleRate, int maxBlockSize) noexcept
{
    Params p;
    p.sampleRate    = static_cast<float>(sampleRate);
    p.maxBlockSize  = maxBlockSize;
    p.attackMs      = m_attackMs;   ///< conserve les time constants courantes
    p.releaseMs     = m_releaseMs;  ///< (riding : fader + détection)
    p.targetDbFS    = m_targetDbFS;
    p.rangeMinDb    = m_rangeMinDb;
    p.rangeMaxDb    = m_rangeMaxDb;
    p.idleDb        = m_idleDb;
    p.musicSens01   = m_musicSens01;
    // BUG #6 : reconduire la sensibilité mémorisée (sinon Params la remettrait au
    // défaut 0 et le re-prepare réinitialiserait la SpeechGate). Setter == prepare.
    p.sensitivityDb = m_sensitivityDb;
    prepare(p);
}

void RiderEngine::reset() noexcept
{
    m_levelDetector.reset();
    m_musicDetector.reset();
    m_speechGate.reset();
    m_gainSmoother.reset(0.0f);
    m_riderGainDb = 0.0f;
}

RiderEngine::Result RiderEngine::processBlock(float* mainChannel, int numSamples,
                                              const float* sidechain) noexcept
{
    return processBlock(mainChannel, mainChannel, sidechain, numSamples);
}

RiderEngine::Result RiderEngine::processBlock(const float* mainIn, float* mainOut,
                                              const float* sidechain,
                                              int numSamples) noexcept
{
    Result result;

    // ── Mode automation READ : court-circuite tout le calcul de gain ──────────
    // (DSP_SPEC §3/§6). On applique directement la valeur lue depuis l'hôte.
    // On la lisse quand même via le GainSmoother pour éviter un saut en sortie
    // de mode et un zipper si la valeur lue varie par bloc, mais on NE calcule
    // PAS de niveau/voix/cible.
    if (m_automationRead)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float gainDb = m_gainSmoother.processSample(m_readModeGainDb);
            mainOut[i] = mainIn[i] * dbToLin(gainDb);
        }
        m_riderGainDb  = m_gainSmoother.getCurrentDb();
        result.gainDb  = m_riderGainDb;
        result.isVoice = false;
        return result;
    }

    // ── Mode Write/Off : le moteur pilote le fader ────────────────────────────
    // BUG #4 : on ALIMENTE TOUJOURS le détecteur de musique dès qu'un sidechain
    // est présent (hasSidechain), même quand musicSens=0, pour que son enveloppe
    // reste « chaude » et suive l'ambiance en continu. Ainsi, en montant musicSens
    // à chaud, musicDb part de sa vraie valeur (pas de -300 dB gelé) -> plus de
    // transitoire/glitch. SEULE l'APPLICATION de l'offset musique est conditionnée
    // par musicSens>0 (applyMusic). Coût : un processSample/échantillon (négligeable),
    // résultat inchangé en régime établi.
    const bool hasSidechain = (sidechain != nullptr);
    const bool applyMusic   = (m_musicSens01 > 0.0f && hasSidechain);

    for (int i = 0; i < numSamples; ++i)
    {
        const float levelDb  = m_levelDetector.processSample(mainIn[i]);
        const auto  gate     = m_speechGate.process(levelDb);

        // Détecteur de musique alimenté en continu (anti-gel, BUG #4).
        float musicDb = kMusicRefDb;
        if (hasSidechain)
            musicDb = m_musicDetector.processSample(sidechain[i]);

        // Le target suit la musique : effectiveTgt = target + sens*(musicDb-ref).
        float effectiveTgt = m_targetDbFS;
        if (applyMusic)
            effectiveTgt += m_musicSens01 * (musicDb - kMusicRefDb);

        // Gain cible : riding sur la voix, repos (idle) sinon — pas de riding du
        // bruit de fond (DSP_SPEC §3).
        const float rawGainDb = gate.isVoice ? (effectiveTgt - levelDb)
                                             : m_idleDb;

        // Clamp défensif : std::clamp(x, lo, hi) est UB si lo > hi. Les plages
        // APVTS garantissent rangeMin <= 0 <= rangeMax, mais le DSP core tourne
        // aussi headless (tests) / sur état potentiellement corrompu -> on borne
        // l'ordre des bornes. min/max sont RT-safe et triviaux.
        const float loDb = std::min(m_rangeMinDb, m_rangeMaxDb);
        const float hiDb = std::max(m_rangeMinDb, m_rangeMaxDb);
        const float targetGainDb = std::clamp(rawGainDb, loDb, hiDb);

        // Lissage attack/release EN dB, par échantillon -> conversion linéaire
        // douce, anti-zipper (DSP_SPEC §3/§5).
        const float gainDb = m_gainSmoother.processSample(targetGainDb);

        mainOut[i] = mainIn[i] * dbToLin(gainDb);  // amplitude /20
    }

    m_riderGainDb  = m_gainSmoother.getCurrentDb();
    result.gainDb  = m_riderGainDb;
    result.isVoice = m_speechGate.isVoice();
    return result;
}

} // namespace mixme::dsp
