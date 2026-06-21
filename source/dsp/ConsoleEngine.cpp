#include "ConsoleEngine.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace mixme::dsp {

// ── Préparation / cycle de vie (HORS audio thread) ──────────────────────────

void ConsoleEngine::prepare(double sampleRate, int maxBlockSize, int numChannels) noexcept
{
    m_sampleRate = static_cast<float>(sampleRate);
    m_maxBlock   = (maxBlockSize > 0) ? maxBlockSize : 1;
    m_numChannels = std::clamp(numChannels, 0, kMaxConsoleChannels);

    // Prépare LevelDetector + GainSmoother de CHAQUE voie de capacité (pas seulement
    // les voies actives : ainsi un changement ultérieur de numChannels ne laisse pas
    // de sous-module non préparé). Allocation autorisée ici (hors audio thread).
    LevelDetector::Params ldParams;
    ldParams.sampleRate = m_sampleRate;
    ldParams.attackMs   = m_attackMs;
    ldParams.releaseMs  = m_releaseMs;

    GainSmoother::Params gsParams;
    gsParams.sampleRate = m_sampleRate;
    gsParams.attackMs   = m_attackMs;
    gsParams.releaseMs  = m_releaseMs;

    for (auto& ch : m_channels)
    {
        ch.levelDetector.prepare(ldParams);
        ch.gainSmoother.prepare(gsParams);
    }

    // EQ : (re)calcule les coeffs des 4 biquads de CHAQUE voie à partir des valeurs
    // courantes mémorisées. Indispensable au changement de sampleRate (les coeffs
    // RBJ en dépendent). Marque dirty d'abord pour forcer le recalcul effectif.
    for (auto& ch : m_channels)
    {
        ch.eq.dirty = true;
        recomputeEq(ch.eq);
    }

    // Denoise + dynamique : (re)calcul des coeffs dépendant du sampleRate.
    for (auto& ch : m_channels)
    {
        ch.voice.prepare(sampleRate);
        ch.dynamics.prepare(sampleRate);
    }

    // ── Lisseurs anti-clic LINÉAIRES (P1.1/P1.2/P1.3) : coefficients un-pôle ──
    // Constantes de temps FIXES (indépendantes de attack/release de l'automix),
    // calculées à partir du sampleRate. Recalculées ici à chaque prepare (SR peut
    // changer). Les valeurs courantes sont snappées à leur cible dans reset().
    const float gainCoef = onePoleCoef(kSmoothGainMs,    m_sampleRate);
    const float cutCoef  = onePoleCoef(kSmoothCutMs,     m_sampleRate);
    const float xfCoef   = onePoleCoef(kSmoothEqXfadeMs, m_sampleRate);
    for (auto& ch : m_channels)
    {
        ch.trimSmoother.setCoef(gainCoef);
        ch.chanSmoother.setCoef(cutCoef);   // fader+mute+solo+override fusionnés
        ch.panLSmoother.setCoef(gainCoef);
        ch.panRSmoother.setCoef(gainCoef);
        ch.eqMixSmoother.setCoef(xfCoef);
    }
    m_masterSmoother.setCoef(gainCoef);

    // Scratch master (mètre quand le bus master n'est pas routé). Alloué ici.
    m_masterScratchL.assign(static_cast<size_t>(m_maxBlock), 0.0f);
    m_masterScratchR.assign(static_cast<size_t>(m_maxBlock), 0.0f);
    m_masterFactorScratch.assign(static_cast<size_t>(m_maxBlock), 0.0f);

    reset();
}

void ConsoleEngine::resetChannelState(Channel& ch) noexcept
{
    ch.levelDetector.reset();
    ch.gainSmoother.reset(0.0f);
    ch.automixGainDb = 0.0f;
    ch.meterLevelDb  = -300.0f;
    ch.weightedPower = 0.0f;

    // États biquad (z1,z2) -> 0. Ne touche pas aux coeffs (déjà à jour).
    ch.eq.hpf1.reset();
    ch.eq.hpf2.reset();
    ch.eq.lf.reset();
    ch.eq.lmf.reset();
    ch.eq.hmf.reset();
    ch.eq.hf.reset();
    ch.eq.lpf1.reset();
    ch.eq.lpf2.reset();

    ch.voice.reset();
    ch.dynamics.reset();

    // ── Lisseurs anti-clic : SNAP à la cible courante (pas de rampe au démarrage)
    // P1.1/P1.2/P1.3 : on initialise current = target pour que le premier bloc
    // après reset/prepare soit EXACT (non-régression). Les cibles sont calculées
    // à partir des paramètres stockés de la voie. Les facteurs contextuels au
    // niveau moteur (solo global, override de groupe) ne sont pas connus ici :
    // au reset l'état console est neutre (pas de solo/override) ou redeviendra
    // exact en quelques ms si ce n'est pas le cas (cas anti-NaN, rare).
    const float groupMuted = (ch.group >= 0 && ch.group < kNumGroups
                              && m_groupMute[static_cast<size_t>(ch.group)]) ? 1.0f : 0.0f;
    const float muteFactor = (ch.mode == ChannelMode::Mute || ch.mute || groupMuted != 0.0f)
                                 ? 0.0f : 1.0f;
    ch.trimSmoother.snap(dbToLin(ch.trimDb));
    ch.chanSmoother.snap(dbToLin(ch.faderDb) * muteFactor);
    {
        const float theta = (ch.pan + 1.0f) * 0.25f * 3.14159265358979323846f;
        ch.panLSmoother.snap(std::cos(theta));
        ch.panRSmoother.snap(std::sin(theta));
    }
    ch.eqMixSmoother.snap(ch.eq.on ? 1.0f : 0.0f);
}

void ConsoleEngine::reset() noexcept
{
    for (auto& ch : m_channels)
        resetChannelState(ch);

    for (auto& g : m_groupSums)
        g = GroupSums {};

    m_groupMute.fill(false);
    m_groupOverride.fill(false);

    m_anySolo       = false;
    m_masterLevelDb = -300.0f;

    // Master smoother : snap à la cible (mute->0, sinon dbToLin(masterDb)).
    m_masterSmoother.snap(m_masterMute ? 0.0f : dbToLin(m_masterDb));

    // Force le ré-amorçage des lisseurs anti-clic au prochain processBlock (les
    // cibles définitives dépendent de params posés APRÈS reset par l'hôte/test).
    m_primed = false;
}

void ConsoleEngine::setTimes(float attackMs, float releaseMs) noexcept
{
    m_attackMs  = attackMs;
    m_releaseMs = releaseMs;
    for (auto& ch : m_channels)
    {
        ch.levelDetector.setTimes(attackMs, releaseMs);
        ch.gainSmoother.setTimes(attackMs, releaseMs);
    }
}

// ── Setters par voie (RT-safe, index borné) ─────────────────────────────────

void ConsoleEngine::setTrimDb(int ch, float trimDb) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].trimDb = trimDb;
}

void ConsoleEngine::setMode(int ch, ChannelMode mode) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].mode = mode;
}

void ConsoleEngine::setGroup(int ch, int group) noexcept
{
    if (!indexValid(ch)) return;
    // Borne le groupe : -1 (aucun) ou [0, kNumGroups). Toute autre valeur -> aucun.
    const int g = (group >= 0 && group < kNumGroups) ? group : kNoGroup;
    m_channels[static_cast<size_t>(ch)].group = g;
}

void ConsoleEngine::setWeightDb(int ch, float weightDb) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].weightDb = weightDb;
}

void ConsoleEngine::setOverride(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].override_ = on;
}

void ConsoleEngine::setFaderDb(int ch, float faderDb) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].faderDb = faderDb;
}

void ConsoleEngine::setPan(int ch, float pan) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].pan = std::clamp(pan, -1.0f, 1.0f);
}

void ConsoleEngine::setMute(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].mute = on;
}

void ConsoleEngine::setSolo(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].solo = on;
}

void ConsoleEngine::setNomLimit(int ch, int nomLimit) noexcept
{
    if (indexValid(ch))
        m_channels[static_cast<size_t>(ch)].nomLimit = (nomLimit < 1) ? 1 : nomLimit;
}

// ── EQ par voie (RT-safe : stores scalaires + flag dirty, recalcul hors per-sample) ──

void ConsoleEngine::setEqOn(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].eq.on = on;
}

// Borne un slope HPF/LPF à {Off, 12, 24 dB/oct}.
static int clampSlope(int slope) noexcept
{
    if (slope <= ConsoleEngine::kSlopeOff)  return ConsoleEngine::kSlopeOff;
    if (slope >= ConsoleEngine::kSlope24dB) return ConsoleEngine::kSlope24dB;
    return ConsoleEngine::kSlope12dB;
}

void ConsoleEngine::setEqHpf(int ch, float freq, int slope) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    const int s = clampSlope(slope);
    if (eq.hpfHz != freq || eq.hpfSlope != s)
    {
        eq.hpfHz = freq; eq.hpfSlope = s; eq.dirty = true;
    }
}

void ConsoleEngine::setEqLF(int ch, float freq, float gainDb, float q, bool shelf) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    if (eq.lfHz != freq || eq.lfGainDb != gainDb || eq.lfQ != q || eq.lfShelf != shelf)
    {
        eq.lfHz = freq; eq.lfGainDb = gainDb; eq.lfQ = q; eq.lfShelf = shelf;
        eq.dirty = true;
    }
}

void ConsoleEngine::setEqLMF(int ch, float freq, float gainDb, float q) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    if (eq.lmfHz != freq || eq.lmfGainDb != gainDb || eq.lmfQ != q)
    {
        eq.lmfHz = freq; eq.lmfGainDb = gainDb; eq.lmfQ = q; eq.dirty = true;
    }
}

void ConsoleEngine::setEqHMF(int ch, float freq, float gainDb, float q) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    if (eq.hmfHz != freq || eq.hmfGainDb != gainDb || eq.hmfQ != q)
    {
        eq.hmfHz = freq; eq.hmfGainDb = gainDb; eq.hmfQ = q; eq.dirty = true;
    }
}

void ConsoleEngine::setEqHF(int ch, float freq, float gainDb, float q, bool shelf) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    if (eq.hfHz != freq || eq.hfGainDb != gainDb || eq.hfQ != q || eq.hfShelf != shelf)
    {
        eq.hfHz = freq; eq.hfGainDb = gainDb; eq.hfQ = q; eq.hfShelf = shelf;
        eq.dirty = true;
    }
}

void ConsoleEngine::setEqLpf(int ch, float freq, int slope) noexcept
{
    if (!indexValid(ch)) return;
    ChannelEq& eq = m_channels[static_cast<size_t>(ch)].eq;
    const int s = clampSlope(slope);
    if (eq.lpfHz != freq || eq.lpfSlope != s)
    {
        eq.lpfHz = freq; eq.lpfSlope = s; eq.dirty = true;
    }
}

// Recalcule les coeffs de tous les biquads. Clamp Nyquist / Q AVANT calcul (anti-NaN).
// Les étages dont le slope est Off (HPF/LPF) ne sont pas recalculés ici : ils seront
// simplement sautés à la cascade (drapeau slope lu dans processBlock).
void ConsoleEngine::recomputeEq(ChannelEq& eq) const noexcept
{
    // Borne haute des fréquences : juste sous Nyquist (95 %) pour garder les
    // formules bilinéaires stables ; borne basse > 0.
    const float nyquist = 0.5f * m_sampleRate;
    const float fMax    = 0.95f * nyquist;
    const float fMin    = 1.0f;
    auto clampFreq = [fMin, fMax](float f) noexcept
    {
        return std::clamp(f, fMin, fMax);
    };
    auto clampQ = [](float q) noexcept
    {
        return (q > 1.0e-4f) ? q : 1.0e-4f;   // Q strictement > 0
    };
    // Clamp défensif des gains (l'APVTS borne déjà ±15..±18 ; audit suggéré).
    auto clampGain = [](float g) noexcept
    {
        return std::clamp(g, -24.0f, 24.0f);
    };

    // ── HPF (coupe-bas). 12 dB = 1 biquad Q=0.707 ; 24 dB = 2 biquads Butterworth.
    if (eq.hpfSlope != kSlopeOff)
    {
        const float f = clampFreq(eq.hpfHz);
        if (eq.hpfSlope == kSlope24dB)
        {
            eq.hpf1.setHighpass(f, kButterQ4Lo, m_sampleRate);
            eq.hpf2.setHighpass(f, kButterQ4Hi, m_sampleRate);
        }
        else
        {
            eq.hpf1.setHighpass(f, kHpfQ, m_sampleRate);
            eq.hpf2.setBypass();   // section 2 inutilisée en 12 dB/oct
        }
    }

    // ── LF : low-shelf OU peaking (cloche).
    {
        const float f = clampFreq(eq.lfHz);
        const float q = clampQ(eq.lfQ);
        const float g = clampGain(eq.lfGainDb);
        if (eq.lfShelf) eq.lf.setLowShelf(f, g, q, m_sampleRate);
        else            eq.lf.setPeaking (f, g, q, m_sampleRate);
    }

    // ── LMF : cloche (peaking).
    eq.lmf.setPeaking(clampFreq(eq.lmfHz), clampGain(eq.lmfGainDb),
                      clampQ(eq.lmfQ), m_sampleRate);

    // ── HMF : cloche (peaking).
    eq.hmf.setPeaking(clampFreq(eq.hmfHz), clampGain(eq.hmfGainDb),
                      clampQ(eq.hmfQ), m_sampleRate);

    // ── HF : high-shelf OU peaking (cloche).
    {
        const float f = clampFreq(eq.hfHz);
        const float q = clampQ(eq.hfQ);
        const float g = clampGain(eq.hfGainDb);
        if (eq.hfShelf) eq.hf.setHighShelf(f, g, q, m_sampleRate);
        else            eq.hf.setPeaking  (f, g, q, m_sampleRate);
    }

    // ── LPF (coupe-haut). Même schéma que HPF.
    if (eq.lpfSlope != kSlopeOff)
    {
        const float f = clampFreq(eq.lpfHz);
        if (eq.lpfSlope == kSlope24dB)
        {
            eq.lpf1.setLowpass(f, kButterQ4Lo, m_sampleRate);
            eq.lpf2.setLowpass(f, kButterQ4Hi, m_sampleRate);
        }
        else
        {
            eq.lpf1.setLowpass(f, kHpfQ, m_sampleRate);
            eq.lpf2.setBypass();   // section 2 inutilisée en 12 dB/oct
        }
    }

    eq.dirty = false;
}

// ── Dynamique (gate + comp) par voie : délègue à ChannelDynamics ─────────────

void ConsoleEngine::setGateOn(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].dynamics.setGateOn(on);
}

void ConsoleEngine::setGate(int ch, float thresholdDb, float rangeDb, float ratio,
                            float attackMs, float holdMs, float releaseMs,
                            float hysteresisDb) noexcept
{
    if (indexValid(ch))
        m_channels[static_cast<size_t>(ch)].dynamics.setGate(
            thresholdDb, rangeDb, ratio, attackMs, holdMs, releaseMs, hysteresisDb);
}

void ConsoleEngine::setCompOn(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].dynamics.setCompOn(on);
}

void ConsoleEngine::setComp(int ch, float thresholdDb, float ratio, float attackMs,
                            float releaseMs, float kneeDb, float makeupDb) noexcept
{
    if (indexValid(ch))
        m_channels[static_cast<size_t>(ch)].dynamics.setComp(
            thresholdDb, ratio, attackMs, releaseMs, kneeDb, makeupDb);
}

// ── Voice de-noise par voie : délègue à VoiceDenoiser ─────────────────────

void ConsoleEngine::setVoiceOn(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].voice.setOn(on);
}

void ConsoleEngine::setVoiceParams(int ch, float thresholdDb, float reductionDb,
                                   float smoothing) noexcept
{
    if (indexValid(ch))
        m_channels[static_cast<size_t>(ch)].voice.setParams(thresholdDb, reductionDb, smoothing);
}

void ConsoleEngine::setVoiceLink(int ch, bool on) noexcept
{
    if (indexValid(ch)) m_channels[static_cast<size_t>(ch)].voiceLink = on;
}

void ConsoleEngine::setGroupMute(int g, bool on) noexcept
{
    if (g >= 0 && g < kNumGroups) m_groupMute[static_cast<size_t>(g)] = on;
}

void ConsoleEngine::setGroupOverride(int g, bool on) noexcept
{
    if (g >= 0 && g < kNumGroups) m_groupOverride[static_cast<size_t>(g)] = on;
}

// ── Traitement (audio thread, RT-safe) ──────────────────────────────────────

void ConsoleEngine::processBlock(float* const* channelData, int numCh, int numSamples,
                                 float* masterL, float* masterR) noexcept
{
    // Contrat : numSamples <= maxBlock préparé (les scratch master/factor sont
    // dimensionnés à m_maxBlock). En prod le Processor garde cette borne (nS == nMix).
    // assert documente le contrat en debug ; le code reste sûr en release car tous
    // les accès au scratch master sont bornés à nMix (P3.3). DSP core = headless
    // (pas de JUCE) -> on utilise assert() de <cassert>, pas jassert.
    assert(numSamples <= m_maxBlock);

    const int nCh = std::clamp(numCh, 0, m_numChannels);
    const int nS  = (numSamples < 0) ? 0 : numSamples;

    // Bus master STÉRÉO : sortie réelle SEULEMENT si l'hôte fournit les buffers.
    const bool outputMaster = (masterL != nullptr && masterR != nullptr);

    // On accumule TOUJOURS le mix master (somme pannée des voies) pour pouvoir
    // afficher le VU-MÈTRE master même quand le bus master n'est pas routé (cas
    // courant) : si l'hôte ne fournit pas de buffers, on accumule dans un scratch
    // interne (pré-alloué) qui sert uniquement au mètre. Le fader/mute master agit
    // sur CE mix master — PAS sur les sorties par canal (qui restent indépendantes).
    float* mL = outputMaster ? masterL : m_masterScratchL.data();
    float* mR = outputMaster ? masterR : m_masterScratchR.data();
    const int nMix = std::min(nS, m_maxBlock);   // borne le scratch
    for (int i = 0; i < nMix; ++i) { mL[i] = 0.0f; mR[i] = 0.0f; }

    if (nS <= 0)
        return;

    // ── Étape 0 : détecter un solo actif (parmi les voies non-Mute) ──────────
    bool anySolo = false;
    for (int c = 0; c < nCh; ++c)
    {
        const Channel& ch = m_channels[static_cast<size_t>(c)];
        if (ch.solo && ch.mode != ChannelMode::Mute)
        {
            anySolo = true;
            break;
        }
    }
    m_anySolo = anySolo;

    // ── Étape 0bis : recalcul des coeffs EQ des voies « dirty » (HORS per-sample)
    //   Un setter EQ a pu changer une bande depuis le dernier bloc -> on recalcule
    //   ICI, une seule fois par bloc et seulement pour les voies marquées dirty
    //   (et seulement si l'EQ est actif : inutile de recalculer un EQ bypassé).
    //   sin/cos/sqrt bornés, RT-acceptables car non répétés par échantillon.
    for (int c = 0; c < nCh; ++c)
    {
        ChannelEq& eq = m_channels[static_cast<size_t>(c)].eq;
        if (eq.on && eq.dirty)
            recomputeEq(eq);
    }

    // ── Étape 0ter : appairage stéréo lié (voiceLink) ────────────────────────
    //   Recalcule le marqueur runtime `linkedPartner` pour TOUT le bloc. Une PAIRE
    //   stéréo liée (maître = voie en voiceLink avec c+1 existant ; partenaire = c+1)
    //   se comporte comme UNE SEULE voix d'automix : la partenaire est marquée pour
    //   être EXCLUE des sommes/NOM/override et recevoir le gain du maître (gain
    //   identique L/R -> image stéréo préservée, plus de wobble). Appairage glouton
    //   gauche->droite (c += 2) : une voie déjà partenaire ne redevient pas maître.
    for (int c = 0; c < nCh; ++c)
        m_channels[static_cast<size_t>(c)].linkedPartner = false;
    {
        int c = 0;
        while (c < nCh)
        {
            const Channel& ch = m_channels[static_cast<size_t>(c)];
            if (ch.voiceLink && (c + 1 < nCh))
            {
                m_channels[static_cast<size_t>(c + 1)].linkedPartner = true;
                c += 2;
            }
            else
            {
                c += 1;
            }
        }
    }

    // ── Amorçage anti-clic (1er bloc après prepare/reset) ────────────────────
    // Snap tous les lisseurs à leur cible pour que la config STATIQUE posée avant
    // le démarrage audio ne produise AUCUNE rampe (sortie exacte dès le 1er bloc,
    // non-régression). Les rampes anti-clic n'apparaissent qu'aux changements
    // de paramètre EN COURS de lecture. Les cibles ici sont identiques à celles
    // calculées plus bas (mêmes formules), évaluées avec l'état console courant.
    if (!m_primed)
    {
        bool anyGroupOverridePrime = false;
        for (int g = 0; g < kNumGroups; ++g)
            if (m_groupOverride[static_cast<size_t>(g)]) { anyGroupOverridePrime = true; break; }

        for (int c = 0; c < nCh; ++c)
        {
            Channel& ch = m_channels[static_cast<size_t>(c)];
            const bool groupValid = (ch.group >= 0 && ch.group < kNumGroups);
            const bool groupMuted = groupValid && m_groupMute[static_cast<size_t>(ch.group)];
            const float muteFactor = (ch.mode == ChannelMode::Mute || ch.mute || groupMuted)
                                         ? 0.0f : 1.0f;
            const float soloFactor = (m_anySolo && !ch.solo) ? 0.0f : 1.0f;
            const bool inOverrideGroup = groupValid && m_groupOverride[static_cast<size_t>(ch.group)];
            const float grpOvr = (anyGroupOverridePrime && !inOverrideGroup) ? 0.0f : 1.0f;

            ch.trimSmoother.snap(dbToLin(ch.trimDb));
            ch.chanSmoother.snap(dbToLin(ch.faderDb) * muteFactor * soloFactor * grpOvr);
            const float theta = (ch.pan + 1.0f) * 0.25f * 3.14159265358979323846f;
            ch.panLSmoother.snap(std::cos(theta));
            ch.panRSmoother.snap(std::sin(theta));
            ch.eqMixSmoother.snap(ch.eq.on ? 1.0f : 0.0f);
        }
        m_masterSmoother.snap(m_masterMute ? 0.0f : dbToLin(m_masterDb));
        m_primed = true;
    }

    // ── Étape 1 : trim + EQ -> denoise -> gate/comp -> détection, par voie ─────
    // Découpée en 3 passes pour permettre le denoise STÉRÉO LIÉ (qui a besoin des
    // deux canaux d'une paire en même temps) :
    //   1a) trim + EQ in-place (par voie),
    //   1b) voice de-noise in-place (mono OU paire stéréo liée),
    //   1c) gate/comp + détection automix (par voie).
    // Ordre per-sample préservé : trim->EQ->denoise->gate->comp->détection.

    // ── Étape 1a : trim + EQ in-place ────────────────────────────────────────
    for (int c = 0; c < nCh; ++c)
    {
        Channel& ch = m_channels[static_cast<size_t>(c)];
        float* data = channelData[c];
        // Trim cible (linéaire, lissé par échantillon -> plus de zipper au geste).
        const float trimTarget = dbToLin(ch.trimDb);

        const bool eqOn = ch.eq.on;
        ChannelEq& eq = ch.eq;
        const bool hpfOn = eq.hpfSlope != kSlopeOff;
        const bool hpf24 = eq.hpfSlope == kSlope24dB;
        const bool lpfOn = eq.lpfSlope != kSlopeOff;
        const bool lpf24 = eq.lpfSlope == kSlope24dB;

        // Activité des 4 bandes peaking/shelf (P2.4) : un biquad peaking/shelf à
        // EXACTEMENT 0 dB est BIT-EXACT transparent (A=1 -> b0=1, b1=a1, b2=a2 :
        // y=x dès le 1er échantillon, états z1/z2 restant à 0). On hoiste ces
        // booléens hors de la boucle per-sample (1×/bloc) et on saute la bande à
        // 0 dB -> économie CPU sans changer le rendu. NE skip QUE si gain == 0.0f
        // exactement : une bande à 0 dB sautée n'avance pas son état, ce qui est
        // cohérent puisqu'elle est transparente (états déjà nuls).
        const bool lfActive  = (eq.lfGainDb  != 0.0f);
        const bool lmfActive = (eq.lmfGainDb != 0.0f);
        const bool hmfActive = (eq.hmfGainDb != 0.0f);
        const bool hfActive  = (eq.hfGainDb  != 0.0f);

        // Crossfade dry↔wet de l'EQ (P1.3) : cible 1=wet (eqOn) / 0=dry. Le
        // bascule setEqOn ne fait plus de saut sec -> plus de clic. Quand
        // mix==0 (EQ resté off) on saute la cascade biquad (économie + bit-exact).
        const float eqMixTarget = eqOn ? 1.0f : 0.0f;
        // Si l'EQ est off ET le crossfade déjà convergé à 0 -> bypass total exact
        // (aucun biquad évalué : sortie bit-identique au signal pré-EQ).
        const bool eqActive = eqOn || ch.eqMixSmoother.current > 1.0e-6f;

        for (int i = 0; i < nS; ++i)
        {
            const float trimLin = ch.trimSmoother.process(trimTarget);
            float s = data[i] * trimLin;   // signal SEC (post-trim, pré-EQ)
            if (eqActive)
            {
                const float mix = ch.eqMixSmoother.process(eqMixTarget);
                float w = s;
                if (hpfOn) { w = eq.hpf1.processSample(w); if (hpf24) w = eq.hpf2.processSample(w); }
                if (lfActive)  w = eq.lf.processSample(w);
                if (lmfActive) w = eq.lmf.processSample(w);
                if (hmfActive) w = eq.hmf.processSample(w);
                if (hfActive)  w = eq.hf.processSample(w);
                if (lpfOn) { w = eq.lpf1.processSample(w); if (lpf24) w = eq.lpf2.processSample(w); }
                // Crossfade : out = mix·wet + (1−mix)·dry. À mix==1 -> wet pur.
                s = mix * w + (1.0f - mix) * s;
            }
            data[i] = s;
        }
    }

    // ── Étape 1b : voice de-noise in-place (si moteur global actif) ──────────
    // Appairage glouton gauche->droite : si la voie c est en STÉRÉO LIÉ et que
    // c+1 existe, le denoiser de c traite la PAIRE (c, c+1) avec un masque commun
    // (image stéréo préservée) ; sinon traitement mono. Latence N identique partout.
    if (m_denoiseEnabled)
    {
        int c = 0;
        while (c < nCh)
        {
            Channel& ch = m_channels[static_cast<size_t>(c)];
            const bool link = ch.voiceLink && (c + 1 < nCh);
            if (link)
            {
                ch.voice.setLinked(true);
                float* L = channelData[c];
                float* R = channelData[c + 1];
                for (int i = 0; i < nS; ++i)
                    ch.voice.processSampleStereo(L[i], R[i]);
                c += 2;   // la voie c+1 est traitée par le denoiser de c
            }
            else
            {
                ch.voice.setLinked(false);
                float* L = channelData[c];
                for (int i = 0; i < nS; ++i)
                    L[i] = ch.voice.processSample(L[i]);
                c += 1;
            }
        }
    }

    // ── Étape 1c : gate/comp + détection automix ─────────────────────────────
    // Même appairage glouton que le denoise (voiceLink) : une PAIRE stéréo liée
    // partage le gate/comp (détection commune via processStereoSample -> pas de
    // pompage L/R). La détection de niveau pour l'automix reste PAR voie.
    {
        int c = 0;
        while (c < nCh)
        {
            Channel& ch = m_channels[static_cast<size_t>(c)];
            const bool link = ch.voiceLink && (c + 1 < nCh);
            if (link)
            {
                Channel& chR = m_channels[static_cast<size_t>(c + 1)];
                float* L = channelData[c];
                float* R = channelData[c + 1];
                float lvlL = ch.levelDetector.getLevelDb();
                float lvlR = chR.levelDetector.getLevelDb();
                for (int i = 0; i < nS; ++i)
                {
                    ch.dynamics.processStereoSample(L[i], R[i]);  // gate+comp commun
                    lvlL = ch.levelDetector.processSample(L[i]);
                    lvlR = chR.levelDetector.processSample(R[i]);
                }
                // Une PAIRE liée = UNE voix d'automix : le MAÎTRE porte l'énergie
                // COMBINÉE L+R (somme des puissances), pondérée par son weightDb.
                // La PARTENAIRE ne contribue PAS séparément (wp = 0) -> elle est
                // exclue des sommes/NOM/override (cf. Étape 2/3 et 4).
                const float masterCombinedPower = dbToPower(lvlL) + dbToPower(lvlR);
                ch.weightedPower  = masterCombinedPower * dbToPower(ch.weightDb);
                chR.weightedPower = 0.0f;
                c += 2;
            }
            else
            {
                float* data = channelData[c];
                float levelDb = ch.levelDetector.getLevelDb();
                for (int i = 0; i < nS; ++i)
                {
                    const float s = ch.dynamics.processSample(data[i]);  // gate -> comp
                    data[i] = s;
                    levelDb = ch.levelDetector.processSample(s);
                }
                ch.weightedPower = dbToPower(levelDb) * dbToPower(ch.weightDb);
                c += 1;
            }
        }
    }

    // ── Étape 2/3 : sommes EXACTES par groupe (synchrone, AUCUN atomic) ──────
    for (auto& g : m_groupSums)
        g = GroupSums {};

    for (int c = 0; c < nCh; ++c)
    {
        const Channel& ch = m_channels[static_cast<size_t>(c)];
        // Seuls les canaux Auto d'un groupe valide contribuent (Man/Mute exclus,
        // group == kNoGroup exclu) : règle standard du gain-sharing.
        if (ch.mode != ChannelMode::Auto) continue;
        if (ch.group < 0 || ch.group >= kNumGroups) continue;
        // Partenaire d'une paire stéréo liée : exclue des sommes/NOM/override (son
        // énergie a déjà été combinée dans le MAÎTRE, qui représente la paire).
        if (ch.linkedPartner) continue;
        // Group MUTE : un canal d'un groupe muté est exclu des sommes, exactement
        // comme un canal muté (il ne vole pas de gain aux autres). PHASE 4a.
        if (m_groupMute[static_cast<size_t>(ch.group)]) continue;

        GroupSums& gs = m_groupSums[static_cast<size_t>(ch.group)];
        const float wp = ch.weightedPower;
        gs.total      += wp;
        gs.sumSquared += wp * wp;
        if (ch.override_) gs.overrideSum += wp;
    }

    // NOM effectif par groupe = total² / max(sumSq, kEps) (inverse participation
    // ratio, DSP_SPEC §4). Stocké pour getNomCount()/getNomEff().
    for (auto& gs : m_groupSums)
    {
        const float t = gs.total;
        gs.nomEff = (t * t) / std::max(gs.sumSquared, kEpsilon);
    }

    // ── Étape 4 : gain automix cible (dB) + lissage, par voie ────────────────
    for (int c = 0; c < nCh; ++c)
    {
        Channel& ch = m_channels[static_cast<size_t>(c)];

        float targetGainDb;

        if (ch.linkedPartner)
        {
            // Partenaire d'une paire liée : MÊME gain automix cible que le MAÎTRE
            // (la voie précédente, appairage glouton c-1). Gain partagé identique
            // L/R -> image stéréo préservée. Le maître a été calculé juste avant.
            targetGainDb = (c > 0) ? m_channels[static_cast<size_t>(c - 1)].automixGainDb
                                   : 0.0f;
            ch.automixGainDb = targetGainDb;
            continue;
        }

        if (ch.mode == ChannelMode::Mute)
        {
            // Mute : silence ; gain rapporté au plancher (sortie forcée à 0 plus bas).
            targetGainDb = kMuteGainDb;
        }
        else if (ch.mode == ChannelMode::Man || ch.group < 0 || ch.group >= kNumGroups)
        {
            // Manuel OU hors groupe : pas d'automixage -> unité (0 dB).
            targetGainDb = 0.0f;
        }
        else
        {
            // Auto dans un groupe : gain-sharing + override, avec les sommes
            // exactes calculées sur le bloc courant.
            const GroupSums& gs = m_groupSums[static_cast<size_t>(ch.group)];

            const float totalSum    = std::max(gs.total,       kEpsilon);
            const float overrideSum = std::max(gs.overrideSum, kEpsilon);
            float dominance = overrideSum / totalSum;
            dominance = std::clamp(dominance, 0.0f, 1.0f);

            const float wpNum = std::max(ch.weightedPower, kEpsilon);
            float gainLinear;  // ratio de PUISSANCE
            if (ch.override_)
            {
                const float denom = overrideSum
                                  + (1.0f - dominance) * (totalSum - overrideSum);
                gainLinear = wpNum / std::max(denom, kEpsilon);
            }
            else
            {
                gainLinear = (wpNum / totalSum) * (1.0f - dominance);
            }

            // gain_lin est un ratio de PUISSANCE -> dB via powerToDb (10*log10).
            targetGainDb = powerToDb(std::max(gainLinear, kEpsilon));

            // NOM limiting : pénalité système si NOM_eff > nomLimit (DSP_SPEC §4).
            const float nomEff = gs.nomEff;
            if (nomEff > static_cast<float>(ch.nomLimit))
                targetGainDb -= 10.0f * std::log10(nomEff / static_cast<float>(ch.nomLimit));
        }

        // Lissage attack/release EN dB par échantillon (anti-zipper : le facteur
        // linéaire dbToLin appliqué plus bas varie alors en douceur).
        // On lisse par échantillon dans la boucle d'application (étape 5).
        ch.automixGainDb = targetGainDb;  // cible figée du bloc, lissée échantillon.
    }

    // ── Étape 5/6/7 : application + pan/master + mètres ──────────────────────
    double masterSumSqL = 0.0;
    double masterSumSqR = 0.0;
    // Facteur master CIBLE (linéaire ; mute->0). Lissé PAR ÉCHANTILLON par
    // m_masterSmoother (P1.1) -> plus de clic au mute/au geste du fader master.
    // Un seul lisseur pour tout le moteur -> cohérence L/R et inter-voies.
    const float masterLin = dbToLin(m_masterDb);          // amplitude /20
    const float masterTarget = m_masterMute ? 0.0f : masterLin;
    // Pré-calcule le facteur master lissé pour TOUT le bloc (m_masterSmoother
    // avancé EXACTEMENT nS fois). Chaque voie lit ensuite mFac[min(i,nF-1)] ->
    // master cohérent et identique partout (pas d'avancement nCh× trop rapide).
    // Borné à maxBlock (taille du scratch) : au-delà on fige (host ne dépasse pas).
    float* mFac = m_masterFactorScratch.data();
    const int nF = std::min(nS, m_maxBlock);
    for (int i = 0; i < nF; ++i)
        mFac[i] = m_masterSmoother.process(masterTarget);

    // Group OVERRIDE (PHASE 4a) : si AU MOINS un groupe a override actif, seules
    // les voies des groupes override-actifs passent (solo de groupe au monitoring).
    // Aucun override actif -> anyGroupOverride == false -> facteur toujours 1 ->
    // comportement strictement identique à avant. N'affecte PAS les sommes automix.
    bool anyGroupOverride = false;
    for (int g = 0; g < kNumGroups; ++g)
        if (m_groupOverride[static_cast<size_t>(g)]) { anyGroupOverride = true; break; }

    // Calcule le facteur de canal CIBLE (fader×mute×solo×groupOverride) et le pan
    // equal-power CIBLE d'une voie. Sans état, RT-safe (capture par référence,
    // aucune alloc). Ces CIBLES sont ensuite lissées PAR ÉCHANTILLON (P1.1/P1.2)
    // via chanSmoother / panLSmoother / panRSmoother -> mute/solo/groupMute/
    // groupOverride et le fader ne font plus de saut sec (anti-clic/pop).
    auto computeChanFactor = [&](const Channel& ch) noexcept -> float
    {
        const float faderLin = dbToLin(ch.faderDb);        // amplitude /20
        const bool groupValid = (ch.group >= 0 && ch.group < kNumGroups);
        const bool groupMuted = groupValid && m_groupMute[static_cast<size_t>(ch.group)];
        const float muteFactor = (ch.mode == ChannelMode::Mute || ch.mute || groupMuted)
                                     ? 0.0f : 1.0f;
        const float soloFactor = (anySolo && !ch.solo) ? 0.0f : 1.0f;
        const bool inOverrideGroup = groupValid && m_groupOverride[static_cast<size_t>(ch.group)];
        const float groupOverrideFactor = (anyGroupOverride && !inOverrideGroup) ? 0.0f : 1.0f;
        return faderLin * muteFactor * soloFactor * groupOverrideFactor;
    };
    auto computePan = [](const Channel& ch, float& panL, float& panR) noexcept
    {
        // Pan equal-power : gL = cos(theta), gR = sin(theta), theta dans [0, pi/2]
        // pour pan dans [-1, +1]. Centre (pan=0) -> gL = gR ≈ 0.707 (-3 dB par côté).
        const float theta = (ch.pan + 1.0f) * 0.25f * 3.14159265358979323846f;
        panL = std::cos(theta);
        panR = std::sin(theta);
    };

    int c = 0;
    while (c < nCh)
    {
        Channel& ch = m_channels[static_cast<size_t>(c)];
        const bool link = ch.voiceLink && (c + 1 < nCh);

        if (link)
        {
            // ── PAIRE STÉRÉO LIÉE : gain automix lissé IDENTIQUE sur L et R ────
            // UN SEUL GainSmoother (celui du MAÎTRE) avance pour la paire ; la
            // partenaire NE fait PAS avancer le sien (sinon dérive L/R). Le même
            // gDb par échantillon est appliqué aux deux voies -> image préservée,
            // plus de wobble. Pan dur (maître L, partenaire R) + fader/mute/solo
            // propres à chaque voie, accumulés dans le master.
            Channel& chR = m_channels[static_cast<size_t>(c + 1)];
            float* dL = channelData[c];
            float* dR = channelData[c + 1];

            const float targetGainDb = ch.automixGainDb;   // = chR.automixGainDb (Étape 4)

            // Cibles (lissées par échantillon ci-dessous). Le master est lissé par
            // m_masterSmoother APRÈS la paire (cohérence L/R inter-voies) : ici on
            // garde le facteur master constant par échantillon en l'avançant une
            // seule fois pour la paire dans la boucle.
            const float chanTargetL = computeChanFactor(ch);
            const float chanTargetR = computeChanFactor(chR);
            float panLlT, panLrT; computePan(ch,  panLlT, panLrT);
            float panRlT, panRrT; computePan(chR, panRlT, panRrT);

            double sumSqL = 0.0;
            double sumSqR = 0.0;
            bool badL = false;
            bool badR = false;

            for (int i = 0; i < nS; ++i)
            {
                // UN SEUL lissage de gain automix pour la paire (smoother du maître).
                const float gLin = dbToLin(ch.gainSmoother.processSample(targetGainDb));
                // Lissages anti-clic LINÉAIRES par échantillon (P1.1/P1.2).
                const float chanFactorL = ch.chanSmoother.process(chanTargetL);
                const float chanFactorR = chR.chanSmoother.process(chanTargetR);
                const float panLl = ch.panLSmoother.process(panLlT);
                const float panLr = ch.panRSmoother.process(panLrT);
                const float panRl = chR.panLSmoother.process(panRlT);
                const float panRr = chR.panRSmoother.process(panRrT);
                const float masterFactor = mFac[i < nF ? i : nF - 1];

                float preL = dL[i] * gLin * chanFactorL;
                float outL = preL * masterFactor;
                if (!std::isfinite(outL)) { outL = 0.0f; preL = 0.0f; badL = true; }
                dL[i] = outL;

                float preR = dR[i] * gLin * chanFactorR;
                float outR = preR * masterFactor;
                if (!std::isfinite(outR)) { outR = 0.0f; preR = 0.0f; badR = true; }
                dR[i] = outR;

                sumSqL += static_cast<double>(preL) * static_cast<double>(preL);
                sumSqR += static_cast<double>(preR) * static_cast<double>(preR);

                // Accumulation du mix master : bornée à nMix (taille du scratch). En
                // prod nS <= m_maxBlock -> nMix == nS -> bit-exact (P3.3). Les écritures
                // dans dL/dR (channelData, dimensionné à nS) restent, elles, à nS.
                if (i < nMix)
                {
                    mL[i] += outL * panLl + outR * panRl;
                    mR[i] += outL * panLr + outR * panRr;
                }
            }

            if (badL) resetChannelState(ch);
            if (badR) resetChannelState(chR);

            ch.meterLevelDb  = powerToDb(static_cast<float>(sumSqL / static_cast<double>(nS)));
            chR.meterLevelDb = powerToDb(static_cast<float>(sumSqR / static_cast<double>(nS)));

            c += 2;
            continue;
        }

        // ── Voie MONO (non liée) : comportement strictement identique à avant ──
        float* data = channelData[c];

        const float targetGainDb = ch.automixGainDb;       // cible figée du bloc
        // Cibles lissées par échantillon (P1.1/P1.2).
        const float chanTarget = computeChanFactor(ch);
        float panLT, panRT; computePan(ch, panLT, panRT);

        // Mètre de la voie : puissance moyenne du signal de SORTIE de la voie
        // (post gain automix lissé, post fader/mute/solo) sur le bloc.
        double chanSumSq = 0.0;

        // FILET DE SÉCURITÉ anti-NaN : si une valeur non-finie (NaN/Inf) apparaît
        // dans la sortie (état de filtre/denoise/gate/smoother bloqué), on la met à
        // 0 (jamais de NaN vers le master/l'hôte) et on marque la voie pour
        // AUTO-RÉINITIALISATION -> le son revient tout seul, sans intervention.
        bool chanBad = false;

        for (int i = 0; i < nS; ++i)
        {
            // Lissage du gain automix dB par échantillon -> amplitude /20.
            const float gDb = ch.gainSmoother.processSample(targetGainDb);
            // Lissages anti-clic LINÉAIRES par échantillon (P1.1/P1.2).
            const float chanFactor = ch.chanSmoother.process(chanTarget);
            const float panL = ch.panLSmoother.process(panLT);
            const float panR = ch.panRSmoother.process(panRT);
            const float masterFactor = mFac[i < nF ? i : nF - 1];
            // pre = niveau de PISTE post-fader/voie, AVANT master (sert au mètre de
            // voie -> stable quand on bouge le master).
            float pre = data[i] * dbToLin(gDb) * chanFactor;
            // Le MASTER est un gain de SORTIE GLOBAL : il baisse la sortie réelle
            // par-canal (ce qu'on entend) ET le bus master, UNE seule fois.
            float out = pre * masterFactor;
            if (!std::isfinite(out)) { out = 0.0f; pre = 0.0f; chanBad = true; }
            data[i] = out;

            chanSumSq += static_cast<double>(pre) * static_cast<double>(pre);  // mètre voie PRÉ-master

            // Mix master (somme pannée, master DÉJÀ appliqué dans out) : accumulé
            // TOUJOURS (bus master de l'hôte OU scratch de mesure) -> mètre master.
            // Borné à nMix (taille du scratch). En prod nS <= m_maxBlock -> nMix == nS
            // -> bit-exact (P3.3). L'écriture data[i] (channelData sizé à nS) reste à nS.
            if (i < nMix)
            {
                mL[i] += out * panL;
                mR[i] += out * panR;
            }
        }

        if (chanBad)
            resetChannelState(ch);   // auto-guérison : la voie repart propre

        const float chanPower = static_cast<float>(chanSumSq / static_cast<double>(nS));
        ch.meterLevelDb = powerToDb(chanPower);

        c += 1;
    }

    // ── Mètre MASTER (post-master) : le master est DÉJÀ appliqué dans mL/mR via
    //   out -> on ne ré-applique pas. Calculé TOUJOURS (mL/mR = bus master de
    //   l'hôte si routé, sinon scratch) -> le mètre master affiche le niveau du mix
    //   global et suit le fader/mute master, même sans bus master routé. ────────
    // Lecture bornée à nMix (taille du scratch). En prod nS <= m_maxBlock -> nMix == nS
    // -> somme et division identiques (bit-exact, P3.3). La normalisation reste /nS.
    for (int i = 0; i < nMix; ++i)
    {
        const float l = mL[i];
        const float r = mR[i];
        masterSumSqL += static_cast<double>(l) * static_cast<double>(l);
        masterSumSqR += static_cast<double>(r) * static_cast<double>(r);
    }

    const float powL = static_cast<float>(masterSumSqL / static_cast<double>(nS));
    const float powR = static_cast<float>(masterSumSqR / static_cast<double>(nS));
    m_masterLevelDb = powerToDb(std::max(powL, powR));   // max(L, R)
}

// ── Getters lecture (RT-safe) ───────────────────────────────────────────────

float ConsoleEngine::getAutomixGainDb(int ch) const noexcept
{
    if (!indexValid(ch)) return 0.0f;
    // Retourne le gain LISSÉ courant (état du GainSmoother), cohérent avec le
    // dernier échantillon traité, et non la cible figée du bloc.
    return m_channels[static_cast<size_t>(ch)].gainSmoother.getCurrentDb();
}

float ConsoleEngine::getChannelLevelDb(int ch) const noexcept
{
    if (!indexValid(ch)) return -300.0f;
    return m_channels[static_cast<size_t>(ch)].meterLevelDb;
}

int ConsoleEngine::getNomCount(int group) const noexcept
{
    if (group < 0 || group >= kNumGroups) return 0;
    const float n = m_groupSums[static_cast<size_t>(group)].nomEff;
    return (n < 0.0f) ? 0 : static_cast<int>(n + 0.5f);
}

float ConsoleEngine::getNomEff(int group) const noexcept
{
    if (group < 0 || group >= kNumGroups) return 0.0f;
    return m_groupSums[static_cast<size_t>(group)].nomEff;
}

float ConsoleEngine::getMasterLevelDb() const noexcept
{
    return m_masterLevelDb;
}

} // namespace mixme::dsp
