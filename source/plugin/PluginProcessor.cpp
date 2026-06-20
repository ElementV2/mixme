#include "PluginProcessor.h"
#include "ParameterLayout.h"
#include "ParameterIDs.h"
#include "../ui/PluginEditor.h"
#include "../dsp/DspTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace mixme {

// =============================================================================
// Propriétés des bus (CLAUDE.md §6)
//   Main : stéréo in -> stéréo out (l'hôte peut négocier mono->mono via
//          isBusesLayoutSupported). Sidechain : entrée optionnelle (false), mono
//          par défaut, peut être activée mono ou stéréo par l'hôte.
// =============================================================================
PluginProcessor::BusesProperties PluginProcessor::buildBusesProperties()
{
    return BusesProperties()
        .withInput ("Input",     juce::AudioChannelSet::stereo(), true)
        .withOutput("Output",    juce::AudioChannelSet::stereo(), true)
        .withInput ("Sidechain", juce::AudioChannelSet::mono(),   false);
}

// ── Constructeur ─────────────────────────────────────────────────────────────
PluginProcessor::PluginProcessor()
    : AudioProcessor(buildBusesProperties())
    , m_apvts(*this, nullptr, "MixMeState", createParameterLayout())
{
    cacheParameterPointers();

    // État initial du cycle de vie Automix : aligné sur le mode courant de l'APVTS.
    // L'enregistrement effectif au bus a lieu dans prepareToPlay (hors RT).
    m_currentGroupId = juce::roundToInt(m_pGroupId->load());

    // Écouter le riderGain pour détecter les écritures HÔTE (automation Read).
    m_apvts.addParameterListener(params::kRiderGain, this);

    // Timer hors-RT : publication du riderGain + transitions mode/group.
    // 60 Hz : assez fin pour une automation Write fluide du fader, négligeable CPU.
    startTimerHz(60);
}

// ── Destructeur ──────────────────────────────────────────────────────────────
PluginProcessor::~PluginProcessor()
{
    stopTimer();
    m_apvts.removeParameterListener(params::kRiderGain, this);
    // RAII : l'AutomixEngine se désenregistre du bus dans son propre destructeur
    // (release()). On le fait explicitement ici aussi pour libérer le slot avant
    // la destruction des membres, hors audio thread.
    m_automixEngine.release();
    m_automixRegistered = false;
}

// ── Cache des pointeurs de paramètres (lecture RT-safe) ──────────────────────
void PluginProcessor::cacheParameterPointers()
{
    using namespace mixme::params;

    m_pMode        = m_apvts.getRawParameterValue(kMode);
    m_pBypass      = m_apvts.getRawParameterValue(kBypass);
    m_pTarget      = m_apvts.getRawParameterValue(kTarget);
    m_pSensitivity = m_apvts.getRawParameterValue(kSensitivity);
    m_pAttackMs    = m_apvts.getRawParameterValue(kAttackMs);
    m_pReleaseMs   = m_apvts.getRawParameterValue(kReleaseMs);
    m_pRangeMin    = m_apvts.getRawParameterValue(kRangeMin);
    m_pRangeMax    = m_apvts.getRawParameterValue(kRangeMax);
    m_pIdleDb      = m_apvts.getRawParameterValue(kIdleDb);
    m_pMusicSens   = m_apvts.getRawParameterValue(kMusicSens);
    m_pGroupId     = m_apvts.getRawParameterValue(kGroupId);
    m_pWeightDb    = m_apvts.getRawParameterValue(kWeightDb);
    m_pNomLimit    = m_apvts.getRawParameterValue(kNomLimit);
    m_pChannelMode = m_apvts.getRawParameterValue(kChannelMode);
    m_pOverride    = m_apvts.getRawParameterValue(kOverride);
    m_pRiderGain   = m_apvts.getRawParameterValue(kRiderGain);

    m_bypassParam    = m_apvts.getParameter(kBypass);
    m_riderGainParam = m_apvts.getParameter(kRiderGain);
}

// ── Cycle de vie audio ───────────────────────────────────────────────────────
void PluginProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const float sr = static_cast<float>(sampleRate);
    m_sampleRate   = sampleRate;
    m_maxBlockSize = samplesPerBlock;

    // Scratch mono pour la détection d'une entrée stéréo (mono-sum). Pré-alloué :
    // jamais réalloué dans processBlock (CONTRAINTE RT §1.1).
    m_monoScratch.assign(static_cast<std::size_t>(juce::jmax(1, samplesPerBlock)), 0.0f);

    // Latence zéro par défaut (CLAUDE.md §1.2 ; pas de lookahead en v1).
    setLatencySamples(0);

    // ── Cache attack/release (BUG 1) ──────────────────────────────────────────
    // prepare()/registration appliquent déjà ces times aux moteurs ci-dessous ;
    // on aligne le cache pour qu'aucun push superflu n'ait lieu au 1er bloc. On
    // mémorise aussi le mode courant pour forcer un push au changement de mode.
    m_lastAttackMs  = m_pAttackMs->load();
    m_lastReleaseMs = m_pReleaseMs->load();
    m_lastMode      = juce::roundToInt(m_pMode->load());

    // ── Préparer RiderEngine depuis l'état courant de l'APVTS ─────────────────
    dsp::RiderEngine::Params riderParams;
    riderParams.sampleRate    = sr;
    riderParams.maxBlockSize  = samplesPerBlock;
    riderParams.attackMs      = m_pAttackMs->load();
    riderParams.releaseMs     = m_pReleaseMs->load();
    riderParams.targetDbFS    = m_pTarget->load();
    riderParams.rangeMinDb    = m_pRangeMin->load();
    riderParams.rangeMaxDb    = m_pRangeMax->load();
    riderParams.idleDb        = m_pIdleDb->load();
    riderParams.sensitivityDb = m_pSensitivity->load();
    riderParams.musicSens01   = m_pMusicSens->load() * 0.01f;
    m_riderEngine.prepare(riderParams);

    // ── Préparer AutomixEngine ────────────────────────────────────────────────
    // IMPORTANT (note étape 4) : une instance en mode Rider NE doit PAS occuper de
    // slot AutomixBus. On enregistre uniquement si le mode courant est Automix.
    const int  mode      = juce::roundToInt(m_pMode->load());
    const bool isAutomix = (mode == 1);
    m_currentGroupId     = juce::roundToInt(m_pGroupId->load());

    if (isAutomix)
    {
        dsp::AutomixEngine::Params automixParams;
        automixParams.sampleRate = sr;
        automixParams.maxBlock   = samplesPerBlock;
        automixParams.attackMs   = m_pAttackMs->load();
        automixParams.releaseMs  = m_pReleaseMs->load();
        automixParams.groupId    = m_currentGroupId;
        automixParams.weightDb   = m_pWeightDb->load();
        automixParams.nomLimit   = juce::roundToInt(m_pNomLimit->load());
        m_automixEngine.prepare(automixParams);   // (ré)enregistre le canal au bus
        m_automixRegistered = true;
    }
    else
    {
        // Préparer les sous-modules SANS enregistrer au bus : on release d'abord
        // (idempotent), puis on configure les coefficients via les setters (qui ne
        // touchent pas au registre). prepare() ré-enregistrerait -> on l'évite.
        m_automixEngine.release();
        m_automixRegistered = false;
        m_automixEngine.setAttack(m_pAttackMs->load());
        m_automixEngine.setRelease(m_pReleaseMs->load());
        m_automixEngine.setWeightDb(m_pWeightDb->load());
        m_automixEngine.setNomLimit(juce::roundToInt(m_pNomLimit->load()));
        m_automixEngine.reset();
    }

    m_prepared.store(true, std::memory_order_release);
}

void PluginProcessor::releaseResources()
{
    m_prepared.store(false, std::memory_order_release);
    // Le scratch reste alloué (réutilisé au prochain prepare) ; pas d'I/O ici.
}

// =============================================================================
// isBusesLayoutSupported (CLAUDE.md §6)
//   Accepte : main mono->mono OU stéréo->stéréo. Sidechain optionnel : désactivé,
//             mono ou stéréo. Refuse tout le reste (in != out, surround, etc.).
//   Pro Tools (via wrapper) rejette les layouts asymétriques -> on est strict.
// =============================================================================
bool PluginProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto& mainIn  = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();

    // Le bus main ne doit pas être désactivé.
    if (mainIn.isDisabled() || mainOut.isDisabled())
        return false;

    // Entrée == sortie (mono->mono ou stéréo->stéréo).
    if (mainIn != mainOut)
        return false;

    if (mainIn != juce::AudioChannelSet::mono() &&
        mainIn != juce::AudioChannelSet::stereo())
        return false;

    // Sidechain (bus d'entrée index 1) : optionnel. S'il est présent et actif,
    // il doit être mono ou stéréo.
    if (layouts.inputBuses.size() > 1)
    {
        const auto& sc = layouts.inputBuses.getReference(1);
        if (!sc.isDisabled() &&
            sc != juce::AudioChannelSet::mono() &&
            sc != juce::AudioChannelSet::stereo())
            return false;
    }

    return true;
}

// =============================================================================
// measurePeakDb — mesure de niveau RT-safe (audit étape : vu-mètres IN/OUT)
//   CHOIX : peak absolu (max |x|) par bloc, sur les canaux MAIN, converti en
//   dBFS. Le peak est retenu plutôt que la RMS car (1) c'est une seule passe
//   scalaire min/abs/max sans accumulation ni sqrt, (2) le LevelMeter de l'UI
//   applique déjà une ballistique cosmétique (attack/release visuel) qui lisse
//   la valeur affichée -> une mesure de crête brute par bloc est suffisante et
//   la plus économe. Mono ET stéréo gérés : on prend le max |x| ACROSS tous les
//   canaux main (image cohérente, le mètre reflète le canal le plus chaud).
//   Cas limites : numSamples<=0 ou numMainCh<=0 -> plancher (pas de crash).
//   linToDb intègre déjà kEpsilon (fini sur silence) ; on clampe au plancher.
//   100% RT-safe : boucle bornée, aucune alloc/lock/I/O, aucune exception.
// =============================================================================
float PluginProcessor::measurePeakDb(const juce::AudioBuffer<float>& buffer,
                                     int numMainCh, int numSamples) noexcept
{
    if (numSamples <= 0 || numMainCh <= 0)
        return kMeterFloorDb;

    const int chCount = juce::jmin(numMainCh, buffer.getNumChannels());
    if (chCount <= 0)
        return kMeterFloorDb;

    float peak = 0.0f;
    for (int ch = 0; ch < chCount; ++ch)
    {
        const float* data = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i)
        {
            const float a = std::abs(data[i]);
            if (a > peak)
                peak = a;
        }
    }

    const float db = dsp::linToDb(peak);
    return (db < kMeterFloorDb) ? kMeterFloorDb : db;
}

// =============================================================================
// processBlock — audio thread, RT-safe ABSOLU (CLAUDE.md §1.1)
//   Aucune allocation, aucun lock, aucune I/O, aucune exception. Les setters de
//   moteur appelés ici sont de simples stores scalaires (RT-safe). Les
//   transitions de mode/group et la publication du riderGain sont DÉPORTÉES au
//   Timer (hors RT).
// =============================================================================
void PluginProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                   juce::MidiBuffer& /*midiMessages*/)
{
    juce::ScopedNoDenormals noDenormals;  // flush-to-zero des dénormaux (audit étape 3)

    const int numSamples   = buffer.getNumSamples();
    const int numMainInCh  = getMainBusNumInputChannels();
    const int numMainOutCh = getMainBusNumOutputChannels();
    const int totalOutCh   = getTotalNumOutputChannels();

    // Contrat JUCE : numSamples <= samplesPerBlock annoncé à prepareToPlay. Cet
    // assert (debug only) documente le contrat. En RELEASE, si un hôte/test viole
    // ce contrat, la boucle de sous-blocs ci-dessous garde le traitement borné par
    // la capacité de m_monoScratch -> aucune écriture hors borne (pas d'UB).
    jassert(numSamples <= m_maxBlockSize);

    // Nettoyer les canaux de sortie non alimentés par une entrée (ex. sidechain
    // mappé en sortie selon l'hôte) -> pas de bruit résiduel.
    for (int ch = juce::jmax(numMainInCh, numMainOutCh); ch < totalOutCh; ++ch)
        buffer.clear(ch, 0, numSamples);

    // ── Mètre d'ENTRÉE (AVANT traitement) ─────────────────────────────────────
    // Le traitement Rider/Automix est IN-PLACE : on mesure le signal main brut
    // ici, sur les canaux d'entrée main, avant toute modification du buffer.
    // (RT-safe : peak scalaire borné + store relaxed, voir measurePeakDb.)
    m_inputLevelDb.store(measurePeakDb(buffer, numMainInCh, numSamples),
                         std::memory_order_relaxed);

    // ── Bypass propre ─────────────────────────────────────────────────────────
    // Latence 0 -> bypass trivial : on ne traite pas, le signal main passe tel
    // quel (la sortie main == l'entrée main, déjà dans le buffer). On marque le
    // riderGain non-publiable pour ne pas écrire d'automation parasite. En bypass
    // OUT == IN (le buffer est inchangé) -> on republie la même mesure pour OUT,
    // cohérent (le signal traverse sans gain).
    if (m_pBypass->load() > 0.5f)
    {
        m_riderGainPublishable.store(false, std::memory_order_relaxed);
        m_outputLevelDb.store(measurePeakDb(buffer, numMainOutCh, numSamples),
                              std::memory_order_relaxed);
        // Neutraliser les mirrors Automix (pas de NOM/gain affiché en bypass).
        m_automixGainDb.store(-120.0f, std::memory_order_relaxed);
        m_nomCount.store(0, std::memory_order_relaxed);
        return;
    }

    if (numSamples <= 0 || numMainInCh <= 0 || numMainOutCh <= 0)
    {
        m_riderGainPublishable.store(false, std::memory_order_relaxed);
        m_inputLevelDb.store(kMeterFloorDb, std::memory_order_relaxed);
        m_outputLevelDb.store(kMeterFloorDb, std::memory_order_relaxed);
        m_automixGainDb.store(-120.0f, std::memory_order_relaxed);
        m_nomCount.store(0, std::memory_order_relaxed);
        return;
    }

    const int mode = juce::roundToInt(m_pMode->load());

    // ── Attack/Release LIVE avec détection de changement (BUG 1) ──────────────
    // Sans ceci, tourner Attack/Release en lecture n'a aucun effet (les times
    // n'étaient appliqués qu'à prepareToPlay/registration). On lit les params,
    // et on ne pousse au moteur actif (recalcul des coefs std::exp) QUE si la
    // valeur a changé OU si le mode vient de changer (le moteur nouvellement actif
    // doit recevoir les times courants même si attack/release n'ont pas bougé
    // depuis). RT-safe : stores scalaires + setTimes conditionnel (exp seulement
    // sur changement réel), aucune alloc/lock/IO.
    const float atk = m_pAttackMs->load();
    const float rel = m_pReleaseMs->load();
    const bool  modeChanged = (mode != m_lastMode);
    if (atk != m_lastAttackMs || rel != m_lastReleaseMs || modeChanged)
    {
        if (mode == 0)
            m_riderEngine.setTimes(atk, rel);
        else
        {
            m_automixEngine.setAttack(atk);
            m_automixEngine.setRelease(rel);
        }
        m_lastAttackMs  = atk;
        m_lastReleaseMs = rel;
        m_lastMode      = mode;
    }

    // ── Localiser le sidechain (bus d'entrée index 1), si actif ──────────────
    const float* sidechain = nullptr;
    if (auto* scBus = getBus(true, 1); scBus != nullptr && scBus->isEnabled())
    {
        auto scBuffer = getBusBuffer(buffer, true, 1);
        if (scBuffer.getNumChannels() > 0 && scBuffer.getNumSamples() >= numSamples)
            sidechain = scBuffer.getReadPointer(0);  // mono ou canal gauche du sidechain
    }

    if (mode == 0)
    {
        // ════════════════════════════════ MODE RIDER ════════════════════════════
        // Pousser les paramètres (stores scalaires = RT-safe).
        m_riderEngine.setTargetDb     (m_pTarget->load());
        m_riderEngine.setRangeMin     (m_pRangeMin->load());
        m_riderEngine.setRangeMax     (m_pRangeMax->load());
        m_riderEngine.setIdleDb       (m_pIdleDb->load());
        m_riderEngine.setSensitivityDb(m_pSensitivity->load());
        m_riderEngine.setMusicSens    (m_pMusicSens->load() * 0.01f);  // %->0..1

        // ── Détection automation Read (DSP_SPEC §3/§6) ────────────────────────
        // Heuristique portable (voir rapport) : m_hostReadActive est armé par le
        // listener APVTS (message thread) quand l'HÔTE écrit le riderGain
        // (automation Read qui rejoue, ou geste utilisateur), et désarmé après un
        // délai sans changement hôte. Ici (audio thread) on ne fait QUE lire
        // l'atomic -> RT-safe. La valeur lue vient du cache atomique du paramètre.
        const bool hostDrivingFader =
            m_hostReadActive.load(std::memory_order_relaxed);

        m_riderEngine.setAutomationRead(hostDrivingFader);
        if (hostDrivingFader)
            m_riderEngine.setReadModeGainDb(m_pRiderGain->load());

        if (numMainInCh == 1)
        {
            // Mono : traitement direct in-place (détection + application sur le canal).
            float* ch0 = buffer.getWritePointer(0);
            m_riderEngine.processBlock(ch0, numSamples, sidechain);
        }
        else
        {
            // ── Stéréo (CHOIX documenté, voir rapport) ────────────────────────
            // Le RiderEngine est MONO (1 piste, riding de volume sur la voix). Pour une
            // entrée stéréo on détecte sur le MONO-SUM (cohérent : un rider de
            // voix réagit au niveau global de la voix, pas par canal) et on
            // applique le MÊME gain aux deux canaux -> image stéréo préservée.
            //
            // Mise en oeuvre RT-safe sans buffer de sortie supplémentaire, et
            // BORNÉE par la capacité de m_monoScratch (pré-alloué à maxBlockSize) :
            // on découpe le bloc en SOUS-BLOCS de taille <= scratchCap. Pour chaque
            // tranche [offset, offset+chunk) :
            //  1) construire le mono-sum (0.5*(L+R)) dans m_monoScratch,
            //  2) faire tourner le moteur SUR la tranche (détection + smoothing ->
            //     l'état du fader avance ; la continuité inter-tranches est garantie
            //     car l'état du moteur PERSISTE entre les appels processBlock),
            //  3) appliquer dbToLin(gainDb de la tranche) aux canaux RÉELS sur la
            //     même tranche.
            // Ainsi, même si un hôte fournit numSamples > maxBlockSize, aucune
            // écriture hors borne n'a lieu et tout l'audio est traité (pas de
            // troncature). Cas dominant (numSamples <= maxBlockSize) : une seule
            // tranche -> comportement strictement identique à l'ancien code.
            //
            // Le moteur applique en interne un gain rampé par échantillon sur le
            // scratch ; on récupère le gainDb final de la tranche et on l'applique
            // de façon constante sur la tranche aux canaux réels. Le smoothing
            // inter-blocs du moteur évite les sauts ; le résidu de zipper intra-bloc
            // est négligeable aux time constants utilisées (attack >= 1 ms). Pour
            // une version 100% sample-accurate sur stéréo, exposer un mode
            // multi-canal dans le DSP core (hors scope : ne pas toucher au DSP).
            const float* L = buffer.getReadPointer(0);
            const float* R = buffer.getReadPointer(1);

            const int scratchCap = static_cast<int>(m_monoScratch.size());

            for (int offset = 0; offset < numSamples; offset += scratchCap)
            {
                const int chunk = juce::jmin(scratchCap, numSamples - offset);

                for (int i = 0; i < chunk; ++i)
                    m_monoScratch[static_cast<std::size_t>(i)] =
                        0.5f * (L[offset + i] + R[offset + i]);

                // Le sidechain (s'il existe) est aligné sur le bloc : on l'avance
                // du même offset pour rester sample-aligné avec la tranche.
                const float* scChunk = (sidechain != nullptr) ? (sidechain + offset)
                                                              : nullptr;

                const auto result = m_riderEngine.processBlock(
                    m_monoScratch.data(), chunk, scChunk);

                const float gainLin = dsp::dbToLin(result.gainDb);
                buffer.applyGain(0, offset, chunk, gainLin);
                buffer.applyGain(1, offset, chunk, gainLin);

                // Canaux main au-delà de 2 (ne devrait pas arriver vu le layout) :
                // appliquer le même gain pour rester cohérent.
                for (int ch = 2; ch < numMainOutCh; ++ch)
                    buffer.applyGain(ch, offset, chunk, gainLin);
            }
        }

        // Publier le riderGain courant dans le mirror atomic (lu par le Timer).
        m_riderGainMirrorDb.store(m_riderEngine.getRiderGainDb(),
                                  std::memory_order_relaxed);
        // Publiable seulement si le moteur PILOTE (Write/Off) : en Read l'hôte
        // est maître, on ne réécrit pas l'automation.
        m_riderGainPublishable.store(!hostDrivingFader, std::memory_order_relaxed);

        // Mirrors Automix neutralisés en mode Rider (l'UI ne doit pas afficher de
        // NOM/gain Automix obsolètes). Stores relaxed = RT-safe.
        m_automixGainDb.store(-120.0f, std::memory_order_relaxed);
        m_nomCount.store(0, std::memory_order_relaxed);
    }
    else
    {
        // ════════════════════════════════ MODE AUTOMIX ══════════════════════════
        // Pousser les paramètres RT-safe (groupId est géré HORS RT par le Timer).
        // setWeightDb/setNomLimit/setChannelMode/setOverride sont de simples stores
        // scalaires (membres lus par bloc) -> RT-safe.
        m_automixEngine.setWeightDb(m_pWeightDb->load());
        m_automixEngine.setNomLimit(juce::roundToInt(m_pNomLimit->load()));
        m_automixEngine.setChannelMode(
            static_cast<dsp::AutomixEngine::ChannelMode>(juce::roundToInt(m_pChannelMode->load())));
        m_automixEngine.setOverride(m_pOverride->load() > 0.5f);

        // Le moteur traite SON micro. Si l'instance n'est pas (encore) enregistrée
        // au bus (transition Rider->Automix pas encore appliquée par le Timer),
        // processBlock du moteur fait un bypass transparent (slot invalide).
        if (numMainInCh == 1)
        {
            float* ch0 = buffer.getWritePointer(0);
            m_automixEngine.processBlock(ch0, numSamples);
        }
        else
        {
            // Stéréo : détection + gain-sharing sur le mono-sum, même gain appliqué
            // aux 2 canaux (cohérent avec un micro stéréo traité comme une source).
            // Sous-blocage borné par la capacité de m_monoScratch (cf. mode Rider) :
            // continuité de l'état moteur (détecteur + smoother) garantie entre
            // tranches car il persiste entre les appels processBlock. Cas dominant
            // (numSamples <= maxBlockSize) : une seule tranche -> identique à avant.
            const float* L = buffer.getReadPointer(0);
            const float* R = buffer.getReadPointer(1);

            const int scratchCap = static_cast<int>(m_monoScratch.size());

            for (int offset = 0; offset < numSamples; offset += scratchCap)
            {
                const int chunk = juce::jmin(scratchCap, numSamples - offset);

                for (int i = 0; i < chunk; ++i)
                    m_monoScratch[static_cast<std::size_t>(i)] =
                        0.5f * (L[offset + i] + R[offset + i]);

                const auto result = m_automixEngine.processBlock(
                    m_monoScratch.data(), chunk);

                const float gainLin = dsp::dbToLin(result.gainDb);
                buffer.applyGain(0, offset, chunk, gainLin);
                buffer.applyGain(1, offset, chunk, gainLin);
                for (int ch = 2; ch < numMainOutCh; ++ch)
                    buffer.applyGain(ch, offset, chunk, gainLin);
            }
        }

        // En Automix, le fader Rider ne bouge pas -> ne pas publier d'automation.
        m_riderGainPublishable.store(false, std::memory_order_relaxed);
        m_riderGainMirrorDb.store(0.0f, std::memory_order_relaxed);

        // Mirrors de visualisation Automix (NOM + gain appliqué) pour l'UI.
        // Stores relaxed (scalaires) = RT-safe. getGainDb()/getNomCount() sont des
        // lectures const sans alloc/lock.
        m_automixGainDb.store(m_automixEngine.getGainDb(), std::memory_order_relaxed);
        m_nomCount.store(m_automixEngine.getNomCount(), std::memory_order_relaxed);
    }

    // ── Mètre de SORTIE (APRÈS traitement) ────────────────────────────────────
    // Le buffer main contient maintenant le signal traité (gain Rider/Automix
    // appliqué in-place). On mesure le peak du signal de sortie main sur le bloc
    // entier. (RT-safe : peak scalaire borné + store relaxed.)
    m_outputLevelDb.store(measurePeakDb(buffer, numMainOutCh, numSamples),
                          std::memory_order_relaxed);
}

// =============================================================================
// Timer (HORS audio thread)
//   - applique les transitions de mode / groupId (registre AutomixBus),
//   - publie le riderGain automatisable (setValueNotifyingHost, pas RT-safe ->
//     ICI uniquement, jamais dans processBlock).
// =============================================================================
void PluginProcessor::timerCallback()
{
    applyModeAndGroupTransitions();

    // Désarmement temporisé du mode Read : si l'hôte n'a plus écrit le riderGain
    // depuis ~150 ms, on rend la main au moteur (Write/Off).
    if (m_hostReadHoldTicks > 0)
    {
        if (--m_hostReadHoldTicks == 0)
            m_hostReadActive.store(false, std::memory_order_relaxed);
    }

    publishRiderGain();
}

void PluginProcessor::applyModeAndGroupTransitions()
{
    if (! m_prepared.load(std::memory_order_acquire))
        return;

    const int  mode      = juce::roundToInt(m_pMode->load());
    const bool isAutomix = (mode == 1);
    const int  groupId   = juce::roundToInt(m_pGroupId->load());

    if (isAutomix)
    {
        if (! m_automixRegistered)
        {
            // Transition Rider -> Automix : (ré)enregistrer au bus (hors RT).
            dsp::AutomixEngine::Params p;
            p.sampleRate = static_cast<float>(m_sampleRate);
            p.maxBlock   = m_maxBlockSize;
            p.attackMs   = m_pAttackMs->load();
            p.releaseMs  = m_pReleaseMs->load();
            p.groupId    = groupId;
            p.weightDb   = m_pWeightDb->load();
            p.nomLimit   = juce::roundToInt(m_pNomLimit->load());
            m_automixEngine.prepare(p);     // enregistre le slot
            m_automixRegistered = true;
            m_currentGroupId    = groupId;
        }
        else if (groupId != m_currentGroupId)
        {
            // Changement de groupId : ré-enregistrement au bus (hors RT).
            m_automixEngine.setGroupId(groupId);
            m_currentGroupId = groupId;
        }
    }
    else
    {
        if (m_automixRegistered)
        {
            // Transition Automix -> Rider : libérer le slot (hors RT).
            m_automixEngine.release();
            m_automixRegistered = false;
        }
    }
}

void PluginProcessor::publishRiderGain()
{
    if (m_riderGainParam == nullptr)
        return;

    // Ne publier que si le moteur Rider pilote effectivement son fader (mode
    // Rider actif, pas en Read, pas en bypass). Sinon on laisserait fuiter une
    // valeur figée dans l'automation.
    if (! m_riderGainPublishable.load(std::memory_order_relaxed))
        return;

    const float gainDb = m_riderGainMirrorDb.load(std::memory_order_relaxed);

    // Convertir en valeur normalisée 0..1 pour setValueNotifyingHost.
    const float normalised = m_riderGainParam->convertTo0to1(gainDb);

    // Évite le spam d'automation si la valeur n'a pas bougé (économise l'hôte).
    if (std::abs(m_riderGainParam->getValue() - normalised) > 1.0e-4f)
    {
        // Mémoriser la valeur publiée AVANT de notifier : parameterChanged peut
        // être appelé de façon synchrone par setValueNotifyingHost, et il compare
        // la valeur entrante à m_lastPublishedNorm pour reconnaître NOTRE écriture.
        m_lastPublishedNorm.store(normalised, std::memory_order_relaxed);
        // Garde : marquer que la prochaine notification de changement vient de
        // NOUS (Write), pas de l'hôte (Read) -> le listener l'ignore.
        m_publishingRiderGain.store(true, std::memory_order_relaxed);
        m_riderGainParam->setValueNotifyingHost(normalised);
        m_publishingRiderGain.store(false, std::memory_order_relaxed);
    }
}

// ── APVTS Listener (message thread) ──────────────────────────────────────────
void PluginProcessor::parameterChanged(const juce::String& parameterID, float newValue)
{
    if (parameterID != params::kRiderGain)
        return;

    // Ignorer nos propres publications (Write) : seules les écritures HÔTE
    // (automation Read / geste) doivent armer le mode Read. Double filtrage :
    //  1) la garde m_publishingRiderGain (posée pendant setValueNotifyingHost),
    //  2) comparaison de valeur à m_lastPublishedNorm (robustesse) : si la valeur
    //     entrante est ≈ celle que NOUS venons de publier, c'est notre écriture
    //     (utile si la notification est asynchrone/différée et arrive après que la
    //     garde est retombée). newValue de l'APVTS listener est la valeur RÉELLE
    //     du paramètre (dénormalisée en dB ici car kRiderGain est un float param) ;
    //     on compare donc en normalisé pour rester homogène avec m_lastPublishedNorm.
    if (m_publishingRiderGain.load(std::memory_order_relaxed))
        return;

    if (m_riderGainParam != nullptr)
    {
        const float incomingNorm = m_riderGainParam->convertTo0to1(newValue);
        if (std::abs(incomingNorm - m_lastPublishedNorm.load(std::memory_order_relaxed)) < 1.0e-3f)
            return;  // c'est NOTRE dernière écriture qui revient -> pas l'hôte.
    }

    // L'hôte pilote le fader -> armer le mode Read et (ré)amorcer la temporisation
    // de maintien (~150 ms à 60 Hz = 9 ticks). Désarmé par le Timer s'il n'y a
    // plus de changement hôte.
    m_hostReadActive.store(true, std::memory_order_relaxed);
    m_hostReadHoldTicks = 9;
}

// ── Éditeur ──────────────────────────────────────────────────────────────────
juce::AudioProcessorEditor* PluginProcessor::createEditor()
{
    return new PluginEditor(*this);
}

// ── État (sérialisation APVTS, XML) ──────────────────────────────────────────
void PluginProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = m_apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void PluginProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
    {
        if (xml->hasTagName(m_apvts.state.getType()))
            m_apvts.replaceState(juce::ValueTree::fromXml(*xml));
    }

    // BUG 3 : NE PAS écraser m_currentGroupId ici. m_currentGroupId reflète le
    // groupe AutomixBus RÉELLEMENT occupé par notre slot, pas le groupe demandé
    // par l'état chargé. Si on l'écrasait avec la valeur du preset (B) alors que le
    // slot est encore sur l'ancien groupe (A), la condition `groupId != m_currentGroupId`
    // du Timer (B != B) serait fausse et setGroupId(B) ne serait jamais appelé ->
    // l'instance contribuerait au mauvais groupe. En laissant m_currentGroupId
    // inchangé, applyModeAndGroupTransitions() (Timer) détecte l'écart (B != A) et
    // appelle setGroupId(B), réconciliant le slot au tick suivant. Idem pour les
    // transitions Rider<->Automix : le Timer (ou prepareToPlay s'il n'a pas encore
    // tourné, garde m_prepared) applique l'enregistrement/désenregistrement.
}

} // namespace mixme

// =============================================================================
// Point d'entrée JUCE — createPluginFilter() : instancie le Processor (VST3).
// =============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new mixme::PluginProcessor();
}
