#include "ConsoleProcessor.h"
#include "ConsoleParameterLayout.h"
#include "ConsoleParameterIDs.h"
#include "ui/ConsoleEditor.h"

#include <juce_audio_basics/juce_audio_basics.h>

// =============================================================================
// ConsoleProcessor.cpp — implémentation de MixMeConsole (PHASE 2).
//
// Route TOUTES les voies du bus principal "Channels" vers mixme::dsp::ConsoleEngine
// dans UN seul processBlock (gain-sharing synchrone, pas d'AutomixBus). Le master
// stéréo optionnel reçoit la somme pannée des voies.
//
// RT-safety (CLAUDE.md §1.1) : tous les setters du moteur sont des stores
// scalaires ; ScopedNoDenormals ; aucune allocation/lock/IO/exception ; m_chanPtrs
// pré-alloué dans prepareToPlay. setTimes n'est appelé que sur changement réel.
// =============================================================================

namespace mixme::console {

// ── Bus (CLAUDE.md §6, adapté multi-canal) ───────────────────────────────────
//   Entrée "Channels" : discrete, kDefaultChannels par défaut (négociable 1..64).
//   Sortie "Channels" : même compte (sorties par canal traitées in-place).
//   Sortie "Master"   : stéréo, OPTIONNELLE (false).
ConsoleAudioProcessor::BusesProperties ConsoleAudioProcessor::buildBusesProperties()
{
    const auto chans = juce::AudioChannelSet::discreteChannels(kDefaultChannels);

    return BusesProperties()
        .withInput ("Channels", chans, true)
        .withOutput("Channels", chans, true)
        .withOutput("Master",   juce::AudioChannelSet::stereo(), false);
}

// ── Constructeur ─────────────────────────────────────────────────────────────
ConsoleAudioProcessor::ConsoleAudioProcessor()
    : AudioProcessor(buildBusesProperties())
    , m_apvts(*this, nullptr, "MixMeConsoleState", createConsoleParameterLayout())
{
    cacheParameterPointers();

    // Pré-réserver le tableau de pointeurs canaux à la capacité MAX (hors RT) :
    // jamais réalloué ensuite (prepareToPlay ne fait que .assign à la même taille).
    m_chanPtrs.assign(static_cast<std::size_t>(kMaxCh), nullptr);

    // Pré-allouer le buffer de stockage du FIFO spectre (HORS RT). Dimensionné une
    // seule fois ici : en RT on n'écrit que dans les cases fournies par AbstractFifo.
    m_specBuf.assign(static_cast<std::size_t>(kSpecFifoSize), 0.0f);

    // Initialiser les mirrors de visualisation à des valeurs neutres (les atomics
    // dans std::array sont value-initialisés à 0 ; les mètres veulent -100 dB).
    for (auto& m : m_chMeterDb)       m.store(-100.0f, std::memory_order_relaxed);
    for (auto& g : m_chAutomixGainDb) g.store(0.0f,    std::memory_order_relaxed);
    for (auto& n : m_nomCount)        n.store(0,       std::memory_order_relaxed);
    m_masterMeterDb.store(-100.0f, std::memory_order_relaxed);
    m_anySolo.store(false,         std::memory_order_relaxed);

    // Écoute le moteur denoise global pour (re)déclarer la latence à l'hôte quand
    // l'utilisateur bascule Live <-> Studio (message thread).
    m_apvts.addParameterListener(params::kDnEnable, this);
}

ConsoleAudioProcessor::~ConsoleAudioProcessor()
{
    m_apvts.removeParameterListener(params::kDnEnable, this);
}

// ── Latence voice de-noise : déclarée quand dnEnable change (APVTS listener) ─
void ConsoleAudioProcessor::parameterChanged(const juce::String& paramID, float newValue)
{
    if (paramID == params::kDnEnable)
        setLatencySamples(newValue > 0.5f
                              ? mixme::dsp::VoiceDenoiser::kLatencySamples : 0);
}

// ── Cache des pointeurs de paramètres (lecture RT-safe) ──────────────────────
void ConsoleAudioProcessor::cacheParameterPointers()
{
    using namespace mixme::console::params;

    for (int ch = 0; ch < kMaxCh; ++ch)
    {
        const auto i = static_cast<std::size_t>(ch);
        m_pTrim    [i] = m_apvts.getRawParameterValue(chParam(ch, kChTrim));
        m_pMode    [i] = m_apvts.getRawParameterValue(chParam(ch, kChMode));
        m_pGroup   [i] = m_apvts.getRawParameterValue(chParam(ch, kChGroup));
        m_pWeight  [i] = m_apvts.getRawParameterValue(chParam(ch, kChWeight));
        m_pOverride[i] = m_apvts.getRawParameterValue(chParam(ch, kChOverride));
        m_pFader   [i] = m_apvts.getRawParameterValue(chParam(ch, kChFader));
        m_pPan     [i] = m_apvts.getRawParameterValue(chParam(ch, kChPan));
        m_pMute    [i] = m_apvts.getRawParameterValue(chParam(ch, kChMute));
        m_pSolo    [i] = m_apvts.getRawParameterValue(chParam(ch, kChSolo));

        // EQ PRO par canal (6 étages, PHASE 4b-3).
        m_pEqOn      [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqOn));
        m_pEqHpfFreq [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHpfFreq));
        m_pEqHpfSlope[i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHpfSlope));
        m_pEqLfFreq  [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLfFreq));
        m_pEqLfGain  [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLfGain));
        m_pEqLfQ     [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLfQ));
        m_pEqLfShelf [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLfShelf));
        m_pEqLmfFreq [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLmfFreq));
        m_pEqLmfGain [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLmfGain));
        m_pEqLmfQ    [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLmfQ));
        m_pEqHmfFreq [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHmfFreq));
        m_pEqHmfGain [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHmfGain));
        m_pEqHmfQ    [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHmfQ));
        m_pEqHfFreq  [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHfFreq));
        m_pEqHfGain  [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHfGain));
        m_pEqHfQ     [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHfQ));
        m_pEqHfShelf [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqHfShelf));
        m_pEqLpfFreq [i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLpfFreq));
        m_pEqLpfSlope[i] = m_apvts.getRawParameterValue(chParam(ch, kChEqLpfSlope));

        // GATE + COMP (PHASE 4c).
        m_pGateOn     [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateOn));
        m_pGateThresh [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateThresh));
        m_pGateRange  [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateRange));
        m_pGateRatio  [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateRatio));
        m_pGateAttack [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateAttack));
        m_pGateHold   [i] = m_apvts.getRawParameterValue(chParam(ch, kChGateHold));
        m_pGateRelease[i] = m_apvts.getRawParameterValue(chParam(ch, kChGateRelease));
        m_pCompOn     [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompOn));
        m_pCompThresh [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompThresh));
        m_pCompRatio  [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompRatio));
        m_pCompAttack [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompAttack));
        m_pCompRelease[i] = m_apvts.getRawParameterValue(chParam(ch, kChCompRelease));
        m_pCompKnee   [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompKnee));
        m_pCompMakeup [i] = m_apvts.getRawParameterValue(chParam(ch, kChCompMakeup));

        // VOICE DE-NOISE (PHASE 4d).
        m_pDnOn        [i] = m_apvts.getRawParameterValue(chParam(ch, kChDnOn));
        m_pDnThreshold [i] = m_apvts.getRawParameterValue(chParam(ch, kChDnThreshold));
        m_pDnReduction [i] = m_apvts.getRawParameterValue(chParam(ch, kChDnReduction));
        m_pDnSmoothing [i] = m_apvts.getRawParameterValue(chParam(ch, kChDnSmoothing));
        m_pDnStereoLink[i] = m_apvts.getRawParameterValue(chParam(ch, kChDnStereoLink));
    }

    m_pMasterGain = m_apvts.getRawParameterValue(kMasterGain);
    m_pMasterMute = m_apvts.getRawParameterValue(kMasterMute);
    m_pAutomixOn  = m_apvts.getRawParameterValue(kAutomixOn);
    m_pAttackMs   = m_apvts.getRawParameterValue(kAttackMs);
    m_pReleaseMs  = m_apvts.getRawParameterValue(kReleaseMs);

    m_pGroupMuteA     = m_apvts.getRawParameterValue(kGroupMuteA);
    m_pGroupMuteB     = m_apvts.getRawParameterValue(kGroupMuteB);
    m_pGroupMuteC     = m_apvts.getRawParameterValue(kGroupMuteC);
    m_pGroupOverrideA = m_apvts.getRawParameterValue(kGroupOverrideA);
    m_pGroupOverrideB = m_apvts.getRawParameterValue(kGroupOverrideB);
    m_pGroupOverrideC = m_apvts.getRawParameterValue(kGroupOverrideC);

    m_pDnEnable = m_apvts.getRawParameterValue(kDnEnable);
}

// ── Cycle de vie audio ───────────────────────────────────────────────────────
void ConsoleAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    m_maxBlockSize = samplesPerBlock;

    // Nombre de voies = canaux du bus d'entrée principal, clampé à la capacité
    // moteur. C'est ici (hors RT) que le moteur (ré)alloue ses fenêtres RMS.
    const int inCh = getMainBusNumInputChannels();
    m_numEngineChannels = juce::jlimit(0, kMaxCh, inCh);

    m_engine.prepare(sampleRate, samplesPerBlock, m_numEngineChannels);

    // Appliquer les times courants au moteur et aligner le cache de détection de
    // changement (évite un recalcul exp superflu au 1er bloc).
    m_lastAttackMs  = m_pAttackMs->load();
    m_lastReleaseMs = m_pReleaseMs->load();
    m_engine.setTimes(m_lastAttackMs, m_lastReleaseMs);

    // m_chanPtrs déjà dimensionné à kMaxCh dans le constructeur : on garantit la
    // taille ici aussi (idempotent, hors RT) sans jamais réduire la capacité.
    if (static_cast<int>(m_chanPtrs.size()) < kMaxCh)
        m_chanPtrs.assign(static_cast<std::size_t>(kMaxCh), nullptr);

    // Latence : 0 si denoise OFF, kLatencySamples si voice de-noise actif. Opt-in,
    // déclarée à l'hôte (CLAUDE.md §1.2). Aligne aussi le moteur sur l'état courant.
    const bool dnOn = (m_pDnEnable != nullptr) && (m_pDnEnable->load() > 0.5f);
    m_engine.setDenoiseEnabled(dnOn);
    setLatencySamples(dnOn ? mixme::dsp::VoiceDenoiser::kLatencySamples : 0);
}

void ConsoleAudioProcessor::releaseResources()
{
    // Rien à libérer : m_chanPtrs reste alloué (réutilisé), pas d'I/O ici.
}

// =============================================================================
// isBusesLayoutSupported
//   Accepte : main IN channels == main OUT channels, compte ∈ [1, kMaxCh] ;
//             master OUT = désactivé OU stéréo. Refuse le reste.
//   Tolérant sur le TYPE de set du bus principal (discrete/named) pour que des
//   hôtes variés négocient n'importe quel compte 1..64 -> on ne teste QUE le
//   nombre de canaux, pas l'identité exacte du AudioChannelSet.
// =============================================================================
bool ConsoleAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto& mainIn  = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();

    if (mainIn.isDisabled() || mainOut.isDisabled())
        return false;

    const int inCount  = mainIn.size();
    const int outCount = mainOut.size();

    // Compte du bus principal dans [1, kMaxCh] et IN == OUT (sorties par canal).
    if (inCount < 1 || inCount > kMaxCh)
        return false;
    if (inCount != outCount)
        return false;

    // Bus de sortie "Master" (index 1) : optionnel. S'il est actif, stéréo only.
    if (layouts.outputBuses.size() > 1)
    {
        const auto& master = layouts.outputBuses.getReference(1);
        if (! master.isDisabled() && master != juce::AudioChannelSet::stereo())
            return false;
    }

    return true;
}

// =============================================================================
// processBlock — audio thread, RT-safe ABSOLU (CLAUDE.md §1.1)
//   Aucune allocation / lock / I/O / exception. Setters moteur = stores
//   scalaires. setTimes uniquement sur changement réel d'attack/release.
// =============================================================================
void ConsoleAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                         juce::MidiBuffer& /*midi*/)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();

    // Contrat JUCE : numSamples <= samplesPerBlock annoncé. Documenté en debug ;
    // le moteur borne lui-même son traitement à maxBlockSize -> pas d'UB en release.
    jassert(numSamples <= m_maxBlockSize);

    // Buffer du bus d'entrée principal "Channels" (in-place = sortie par canal).
    auto mainBus = getBusBuffer(buffer, true, 0);
    const int busCh = mainBus.getNumChannels();

    // numCh = min(canaux du bus principal, voies préparées dans le moteur).
    const int numCh = juce::jmin(busCh, m_engine.getNumChannels());

    // ── Pousser les paramètres au moteur (stores scalaires, RT-safe) ─────────
    // automixOn=false -> forcer toutes les voies Auto en mode Man (gain automix
    // unité, exclues des sommes), sans toucher aux modes Mute explicites.
    const bool automixOn = (m_pAutomixOn->load() > 0.5f);

    // Pousse l'EQ de la SOURCE `s` vers la voie moteur `dst` (sert au push normal
    // ET au miroir stéréo : la voie partenaire hérite de l'EQ de la voie maître).
    auto pushEq = [this](int dst, std::size_t s)
    {
        m_engine.setEqOn (dst, m_pEqOn[s]->load() > 0.5f);
        m_engine.setEqHpf(dst, m_pEqHpfFreq[s]->load(), juce::roundToInt(m_pEqHpfSlope[s]->load()));
        m_engine.setEqLF (dst, m_pEqLfFreq[s]->load(), m_pEqLfGain[s]->load(),
                          m_pEqLfQ[s]->load(), m_pEqLfShelf[s]->load() > 0.5f);
        m_engine.setEqLMF(dst, m_pEqLmfFreq[s]->load(), m_pEqLmfGain[s]->load(), m_pEqLmfQ[s]->load());
        m_engine.setEqHMF(dst, m_pEqHmfFreq[s]->load(), m_pEqHmfGain[s]->load(), m_pEqHmfQ[s]->load());
        m_engine.setEqHF (dst, m_pEqHfFreq[s]->load(), m_pEqHfGain[s]->load(),
                          m_pEqHfQ[s]->load(), m_pEqHfShelf[s]->load() > 0.5f);
        m_engine.setEqLpf(dst, m_pEqLpfFreq[s]->load(), juce::roundToInt(m_pEqLpfSlope[s]->load()));
    };

    for (int ch = 0; ch < numCh; ++ch)
    {
        const auto i = static_cast<std::size_t>(ch);

        m_engine.setTrimDb (ch, m_pTrim[i]->load());

        // Mode utilisateur (0=Auto,1=Man,2=Mute). Si automix global OFF, une voie
        // Auto devient Man (pas d'automix) ; Mute reste Mute.
        int modeIdx = juce::roundToInt(m_pMode[i]->load());
        if (! automixOn && modeIdx == 0)
            modeIdx = 1;  // Auto -> Man
        m_engine.setMode(ch, static_cast<mixme::dsp::ConsoleEngine::ChannelMode>(modeIdx));

        m_engine.setGroup   (ch, mapGroupChoiceToEngine(juce::roundToInt(m_pGroup[i]->load())));
        m_engine.setWeightDb(ch, m_pWeight[i]->load());
        m_engine.setOverride(ch, m_pOverride[i]->load() > 0.5f);
        m_engine.setFaderDb (ch, m_pFader[i]->load());
        m_engine.setPan     (ch, m_pPan[i]->load());
        m_engine.setMute    (ch, m_pMute[i]->load() > 0.5f);
        m_engine.setSolo    (ch, m_pSolo[i]->load() > 0.5f);
        // nomLimit n'est pas exposé en Phase 2 : le moteur garde son défaut (auto).

        // EQ PRO par canal (6 étages, PHASE 4b-3). Stores scalaires : les setters du
        // moteur font leur propre détection de changement (flag dirty) -> aucun
        // recalcul de coeffs si inchangé, aucune alloc/lock -> RT-safe (CLAUDE.md §1.1).
        // Les gains sont bornés ±18 dB par l'APVTS (le moteur clampe ±24 défensivement).
        // L'index du Choice de slope (0=Off,1=12,2=24) est passé tel quel au moteur.
        pushEq(ch, i);

        // GATE + COMP (PHASE 4c). Stores scalaires + détection de changement des
        // temps côté moteur -> RT-safe. Hystérésis du gate fixée (3 dB).
        m_engine.setGateOn(ch, m_pGateOn[i]->load() > 0.5f);
        m_engine.setGate(ch, m_pGateThresh[i]->load(), m_pGateRange[i]->load(),
                         m_pGateRatio[i]->load(), m_pGateAttack[i]->load(),
                         m_pGateHold[i]->load(), m_pGateRelease[i]->load(),
                         /*hysteresisDb*/ 3.0f);
        m_engine.setCompOn(ch, m_pCompOn[i]->load() > 0.5f);
        m_engine.setComp(ch, m_pCompThresh[i]->load(), m_pCompRatio[i]->load(),
                         m_pCompAttack[i]->load(), m_pCompRelease[i]->load(),
                         m_pCompKnee[i]->load(), m_pCompMakeup[i]->load());

        // VOICE DE-NOISE (PHASE 4d). Estimation de bruit automatique (pas de Learn).
        m_engine.setVoiceOn(ch, m_pDnOn[i]->load() > 0.5f);
        m_engine.setVoiceParams(ch, m_pDnThreshold[i]->load(),
                                m_pDnReduction[i]->load(), m_pDnSmoothing[i]->load());
        m_engine.setVoiceLink(ch, m_pDnStereoLink[i]->load() > 0.5f);
    }

    // ── PAIRE STÉRÉO LIÉE : la voie partenaire (droite) est pilotée par la voie
    // maître (gauche) -> les deux bougent comme UNE seule voie stéréo. On recopie
    // sur la partenaire l'EQ + tous les réglages de mix de la maître (trim, mode,
    // group, weight, override, fader, mute, solo), et on PANORAMISE la paire en dur
    // L/R (maître = gauche, partenaire = droite) pour préserver l'image stéréo.
    // (Gate/comp/denoise sont déjà mutualisés par le moteur.) Appairage glouton.
    {
        int c = 0;
        while (c < numCh)
        {
            if (m_pDnStereoLink[static_cast<std::size_t>(c)]->load() > 0.5f && c + 1 < numCh)
            {
                const auto s = static_cast<std::size_t>(c);
                const int  d = c + 1;
                pushEq(d, s);   // EQ identique

                m_engine.setTrimDb (d, m_pTrim[s]->load());
                int modeIdx = juce::roundToInt(m_pMode[s]->load());
                if (! automixOn && modeIdx == 0) modeIdx = 1;
                m_engine.setMode(d, static_cast<mixme::dsp::ConsoleEngine::ChannelMode>(modeIdx));
                m_engine.setGroup   (d, mapGroupChoiceToEngine(juce::roundToInt(m_pGroup[s]->load())));
                m_engine.setWeightDb(d, m_pWeight[s]->load());
                m_engine.setOverride(d, m_pOverride[s]->load() > 0.5f);
                m_engine.setFaderDb (d, m_pFader[s]->load());
                m_engine.setMute    (d, m_pMute[s]->load() > 0.5f);
                m_engine.setSolo    (d, m_pSolo[s]->load() > 0.5f);
                // Panoramique en dur : maître = full L, partenaire = full R.
                m_engine.setPan(c, -1.0f);
                m_engine.setPan(d, +1.0f);

                c += 2;
            }
            else
                c += 1;
        }
    }

    // ── Globaux ──────────────────────────────────────────────────────────────
    m_engine.setMasterDb  (m_pMasterGain->load());
    m_engine.setMasterMute(m_pMasterMute->load() > 0.5f);

    // Masters de groupe (PHASE 4a) : stores scalaires bool -> RT-safe.
    m_engine.setGroupMute(0, m_pGroupMuteA->load() > 0.5f);
    m_engine.setGroupMute(1, m_pGroupMuteB->load() > 0.5f);
    m_engine.setGroupMute(2, m_pGroupMuteC->load() > 0.5f);
    m_engine.setGroupOverride(0, m_pGroupOverrideA->load() > 0.5f);
    m_engine.setGroupOverride(1, m_pGroupOverrideB->load() > 0.5f);
    m_engine.setGroupOverride(2, m_pGroupOverrideC->load() > 0.5f);

    // Moteur voice de-noise global (ON/OFF). Le changement de latence est déclaré
    // à l'hôte par parameterChanged (message thread) ; ici on aligne le moteur.
    m_engine.setDenoiseEnabled(m_pDnEnable->load() > 0.5f);

    // setTimes uniquement si attack/release a changé (évite recalcul exp inutile).
    const float atk = m_pAttackMs->load();
    const float rel = m_pReleaseMs->load();
    if (atk != m_lastAttackMs || rel != m_lastReleaseMs)
    {
        m_engine.setTimes(atk, rel);
        m_lastAttackMs  = atk;
        m_lastReleaseMs = rel;
    }

    // ── Construire le tableau de pointeurs canaux (garde nullptr) ────────────
    // ConsoleEngine exige channelData[c] != nullptr pour c < numCh. getWritePointer
    // d'un canal valide est toujours non-nul ; on garde quand même par sécurité.
    int validCh = 0;
    for (int ch = 0; ch < numCh; ++ch)
    {
        float* wp = mainBus.getWritePointer(ch);
        if (wp == nullptr)
            break;  // canal invalide -> on s'arrête (pointeurs contigus garantis)
        m_chanPtrs[static_cast<std::size_t>(ch)] = wp;
        ++validCh;
    }

    // ── Master stéréo optionnel ──────────────────────────────────────────────
    float* masterL = nullptr;
    float* masterR = nullptr;
    if (auto* masterBus = getBus(false, 1); masterBus != nullptr && masterBus->isEnabled())
    {
        auto masterBuf = getBusBuffer(buffer, false, 1);
        if (masterBuf.getNumChannels() >= 1 && masterBuf.getNumSamples() >= numSamples)
            masterL = masterBuf.getWritePointer(0);
        if (masterBuf.getNumChannels() >= 2 && masterBuf.getNumSamples() >= numSamples)
            masterR = masterBuf.getWritePointer(1);
    }

    // ── Traitement moteur (le moteur écrit les canaux in-place + le master) ──
    if (validCh > 0 && numSamples > 0)
    {
        m_engine.processBlock(m_chanPtrs.data(), validCh, numSamples, masterL, masterR);

        // ── Publier les mirrors de visualisation (RT-safe, stores RELAXED) ───
        // Snapshot des getters non-atomiques du moteur APRÈS traitement, vers les
        // atomics lus par l'UI. Stores scalaires bornés (≤ kMaxCh + kNumGroups),
        // aucune alloc/lock/IO -> conforme CLAUDE.md §1.1.
        publishVisualisation();

        // ── Pousser la SORTIE de la voie analysée dans le FIFO spectre ───────
        // Voie sélectionnée par l'UI (hors RT). Si valide, on écrit les numSamples
        // échantillons de sortie (m_chanPtrs[ch], déjà traité in-place) dans le FIFO
        // lock-free. AbstractFifo borne l'écriture à l'espace libre -> si plein, on
        // écrit ce qui rentre et on skippe le reste (pas de blocage, pas d'alloc).
        pushSpectrumSamples(numSamples, validCh);
    }
    else
    {
        if (masterL != nullptr || masterR != nullptr)
        {
            // Aucun canal valide mais master actif : éviter un master non initialisé.
            if (masterL != nullptr) juce::FloatVectorOperations::clear(masterL, numSamples);
            if (masterR != nullptr) juce::FloatVectorOperations::clear(masterR, numSamples);
        }

        // Cas dégénéré (aucun canal valide) : publier des valeurs neutres pour que
        // l'UI ne fige pas de vieilles valeurs.
        publishNeutralVisualisation();
    }
}

// =============================================================================
// publishVisualisation — audio thread, RT-safe (stores atomiques RELAXED)
//   Copie les getters du moteur vers les mirrors atomiques lus par l'UI. Les
//   canaux inactifs [numEngineCh, kMaxCh) reçoivent des valeurs neutres pour ne
//   pas afficher de résidus. Bornes statiques -> aucune alloc/lock/IO.
// =============================================================================
void ConsoleAudioProcessor::publishVisualisation() noexcept
{
    const int numCh = m_engine.getNumChannels();   // déjà clampé à [0, kMaxCh]

    for (int ch = 0; ch < numCh; ++ch)
    {
        const auto i = static_cast<std::size_t>(ch);
        m_chMeterDb[i].store(m_engine.getChannelLevelDb(ch), std::memory_order_relaxed);
        m_chAutomixGainDb[i].store(m_engine.getAutomixGainDb(ch), std::memory_order_relaxed);
        m_gateGrDb[i].store(m_engine.getGateReductionDb(ch), std::memory_order_relaxed);
        m_compGrDb[i].store(m_engine.getCompReductionDb(ch), std::memory_order_relaxed);
        m_dnGrDb[i].store(m_engine.getDenoiseReductionDb(ch), std::memory_order_relaxed);
    }

    // Canaux inactifs : valeurs neutres (-100 dB mètre, 0 dB gain).
    for (int ch = numCh; ch < kMaxCh; ++ch)
    {
        const auto i = static_cast<std::size_t>(ch);
        m_chMeterDb[i].store(-100.0f, std::memory_order_relaxed);
        m_chAutomixGainDb[i].store(0.0f, std::memory_order_relaxed);
        m_gateGrDb[i].store(0.0f, std::memory_order_relaxed);
        m_compGrDb[i].store(0.0f, std::memory_order_relaxed);
        m_dnGrDb[i].store(0.0f, std::memory_order_relaxed);
    }

    for (int g = 0; g < kNumGroups; ++g)
        m_nomCount[static_cast<std::size_t>(g)].store(m_engine.getNomCount(g),
                                                      std::memory_order_relaxed);

    m_masterMeterDb.store(m_engine.getMasterLevelDb(), std::memory_order_relaxed);
    m_anySolo.store(m_engine.isAnySolo(), std::memory_order_relaxed);
}

// =============================================================================
// publishNeutralVisualisation — audio thread, RT-safe
//   Remet tous les mirrors à leurs valeurs neutres (cas dégénéré / aucun canal).
// =============================================================================
void ConsoleAudioProcessor::publishNeutralVisualisation() noexcept
{
    for (int ch = 0; ch < kMaxCh; ++ch)
    {
        const auto i = static_cast<std::size_t>(ch);
        m_chMeterDb[i].store(-100.0f, std::memory_order_relaxed);
        m_chAutomixGainDb[i].store(0.0f, std::memory_order_relaxed);
        m_gateGrDb[i].store(0.0f, std::memory_order_relaxed);
        m_compGrDb[i].store(0.0f, std::memory_order_relaxed);
        m_dnGrDb[i].store(0.0f, std::memory_order_relaxed);
    }

    for (int g = 0; g < kNumGroups; ++g)
        m_nomCount[static_cast<std::size_t>(g)].store(0, std::memory_order_relaxed);

    m_masterMeterDb.store(-100.0f, std::memory_order_relaxed);
    m_anySolo.store(false, std::memory_order_relaxed);
}

// =============================================================================
// pushSpectrumSamples — audio thread, RT-safe (lock-free, sans alloc)
//   Écrit la SORTIE de la voie analysée (m_analyzerChannel) dans m_specFifo via
//   AbstractFifo::prepareToWrite/finishedWrite. Si le FIFO est plein, AbstractFifo
//   renvoie moins de place que demandé : on écrit ce qui rentre et on skippe le
//   reste (pas de blocage). Aucune allocation, aucun lock, aucune I/O.
// =============================================================================
void ConsoleAudioProcessor::pushSpectrumSamples(int numSamples, int validCh) noexcept
{
    const int ch = m_analyzerChannel.load(std::memory_order_relaxed);
    if (ch < 0 || ch >= validCh || numSamples <= 0)
        return;

    const float* src = m_chanPtrs[static_cast<std::size_t>(ch)];
    if (src == nullptr)
        return;

    // Place disponible bornée à numSamples : si le FIFO est presque plein, on écrit
    // seulement ce qui rentre (skip du surplus -> jamais de blocage).
    const int toWrite = juce::jmin(numSamples, m_specFifo.getFreeSpace());
    if (toWrite <= 0)
        return;

    int start1, size1, start2, size2;
    m_specFifo.prepareToWrite(toWrite, start1, size1, start2, size2);

    if (size1 > 0)
        juce::FloatVectorOperations::copy(m_specBuf.data() + start1, src, size1);
    if (size2 > 0)
        juce::FloatVectorOperations::copy(m_specBuf.data() + start2, src + size1, size2);

    m_specFifo.finishedWrite(size1 + size2);
}

// =============================================================================
// pullSpectrumSamples — HORS audio thread (UI), lock-free, sans alloc
//   Retire jusqu'à maxSamples échantillons disponibles vers dest. Retourne le
//   nombre réellement copié. L'UI fait ensuite sa propre FFT.
// =============================================================================
int ConsoleAudioProcessor::pullSpectrumSamples(float* dest, int maxSamples) noexcept
{
    if (dest == nullptr || maxSamples <= 0)
        return 0;

    const int toRead = juce::jmin(maxSamples, m_specFifo.getNumReady());
    if (toRead <= 0)
        return 0;

    int start1, size1, start2, size2;
    m_specFifo.prepareToRead(toRead, start1, size1, start2, size2);

    if (size1 > 0)
        juce::FloatVectorOperations::copy(dest, m_specBuf.data() + start1, size1);
    if (size2 > 0)
        juce::FloatVectorOperations::copy(dest + size1, m_specBuf.data() + start2, size2);

    m_specFifo.finishedRead(size1 + size2);
    return size1 + size2;
}

// ── Éditeur (UI native PHASE 3 — ConsoleEditor) ─────────────────────────────
juce::AudioProcessorEditor* ConsoleAudioProcessor::createEditor()
{
    return new mixme::console::ConsoleEditor(*this);
}

// ── État (sérialisation APVTS, XML) ──────────────────────────────────────────
void ConsoleAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = m_apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void ConsoleAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
    {
        if (xml->hasTagName(m_apvts.state.getType()))
            m_apvts.replaceState(juce::ValueTree::fromXml(*xml));
    }
}

} // namespace mixme::console

// =============================================================================
// Point d'entrée JUCE — createPluginFilter() : instancie ConsoleAudioProcessor.
//   ATTENTION : ce createPluginFilter() est COMPILÉ UNIQUEMENT dans le target
//   MixMeConsole (sources source/console/*). Le target MixMe a le sien
//   (source/plugin/PluginProcessor.cpp). Jamais les deux dans le même binaire.
// =============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new mixme::console::ConsoleAudioProcessor();
}
