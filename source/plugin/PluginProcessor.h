#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "../dsp/RiderEngine.h"
#include "../dsp/AutomixEngine.h"
#include "../dsp/AutomixBus.h"

#include <atomic>
#include <vector>

// =============================================================================
// PluginProcessor — AudioProcessor JUCE de MixMe (ARCHITECTURE.md §Couche plugin).
//
// Détient l'APVTS, une instance RiderEngine, une instance AutomixEngine, le
// layout de bus (main + sidechain optionnel) et route processBlock() vers le
// moteur selon `mode`.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : processBlock() ne fait AUCUNE allocation,
// AUCUN lock, AUCUNE I/O, AUCUNE exception. Tous les buffers sont pré-alloués
// dans prepareToPlay(). Les paramètres sont lus via des pointeurs atomiques
// cachés (pas de lookup par string dans l'audio thread).
//
// Cycle de vie hors-RT via un Timer (juce::Timer) interne au Processor :
//   - publication du riderGain automatisable (mirror atomic -> setValueNotifyingHost),
//   - transitions de mode (enregistrement/désenregistrement AutomixBus),
//   - transitions de groupId (ré-enregistrement AutomixBus).
// Aucune de ces opérations ne doit avoir lieu dans l'audio thread.
// =============================================================================

namespace mixme {

class PluginProcessor final : public juce::AudioProcessor,
                              private juce::Timer,
                              private juce::AudioProcessorValueTreeState::Listener
{
public:
    PluginProcessor();
    ~PluginProcessor() override;

    // ── Identification ───────────────────────────────────────────────────────
    const juce::String getName() const override { return "MixMe"; }
    bool   hasEditor()           const override { return true;     }
    bool   acceptsMidi()         const override { return false;    }
    bool   producesMidi()        const override { return false;    }
    bool   isMidiEffect()        const override { return false;    }
    double getTailLengthSeconds()const override { return 0.0;      }

    // ── Programmes (1 program "Default") ─────────────────────────────────────
    int  getNumPrograms()       override { return 1; }
    int  getCurrentProgram()    override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    // ── Bypass propre VST3 ───────────────────────────────────────────────────
    // Expose le paramètre `bypass` de l'APVTS comme bypass parameter de l'hôte.
    juce::AudioProcessorParameter* getBypassParameter() const override { return m_bypassParam; }

    // ── Cycle de vie audio ──────────────────────────────────────────────────
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    // ── Éditeur ─────────────────────────────────────────────────────────────
    juce::AudioProcessorEditor* createEditor() override;

    // ── État (sérialisation APVTS) ───────────────────────────────────────────
    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ── Accès APVTS ─────────────────────────────────────────────────────────
    juce::AudioProcessorValueTreeState& getAPVTS() { return m_apvts; }

    // ── Métriques temps réel (lecture depuis l'UI via Timer, lock-free) ──────
    std::atomic<float>& getInputLevelDb()  { return m_inputLevelDb;  }
    std::atomic<float>& getOutputLevelDb() { return m_outputLevelDb; }
    std::atomic<float>& getRiderGainDb()   { return m_riderGainMirrorDb; }

    // Mirrors Automix pour l'UI (NOM + gain automix appliqué). RT-safe : simples
    // lectures atomiques relaxed, alimentées par processBlock (branche Automix).
    float getAutomixGainDb() const noexcept { return m_automixGainDb.load(std::memory_order_relaxed); }
    int   getNomCount()      const noexcept { return m_nomCount.load(std::memory_order_relaxed); }

    // État Read réel exposé à l'UI (badge RIDE/READ du fader). true = l'hôte pilote
    // le riderGain (automation Read) ; false = le moteur Rider pilote (RIDE). Voir
    // m_hostReadActive et parameterChanged() (BUG 2).
    bool isHostReadActive() const noexcept
    {
        return m_hostReadActive.load(std::memory_order_relaxed);
    }

private:
    // ── Timer (hors audio thread) ────────────────────────────────────────────
    void timerCallback() override;

    // ── APVTS Listener (message thread) ──────────────────────────────────────
    // Sert à détecter les changements de riderGain INITIÉS PAR L'HÔTE (automation
    // Read / geste utilisateur), par opposition à nos propres publications.
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    // (Dé)enregistrement de l'AutomixEngine au bus selon le mode — HORS RT.
    void applyModeAndGroupTransitions();

    // Publication du riderGain dans le paramètre automatisable — HORS RT.
    void publishRiderGain();

    // ── APVTS ───────────────────────────────────────────────────────────────
    juce::AudioProcessorValueTreeState m_apvts;

    // ── Pointeurs de paramètres cachés (lecture RT-safe, pas de lookup string) ─
    // getRawParameterValue : std::atomic<float>* — lu directement dans processBlock.
    std::atomic<float>* m_pMode        { nullptr };
    std::atomic<float>* m_pBypass      { nullptr };
    std::atomic<float>* m_pTarget      { nullptr };
    std::atomic<float>* m_pSensitivity { nullptr };
    std::atomic<float>* m_pAttackMs    { nullptr };
    std::atomic<float>* m_pReleaseMs   { nullptr };
    std::atomic<float>* m_pRangeMin    { nullptr };
    std::atomic<float>* m_pRangeMax    { nullptr };
    std::atomic<float>* m_pIdleDb      { nullptr };
    std::atomic<float>* m_pMusicSens   { nullptr };
    std::atomic<float>* m_pGroupId     { nullptr };
    std::atomic<float>* m_pWeightDb    { nullptr };
    std::atomic<float>* m_pNomLimit    { nullptr };
    std::atomic<float>* m_pChannelMode { nullptr };
    std::atomic<float>* m_pOverride    { nullptr };
    std::atomic<float>* m_pRiderGain   { nullptr };

    // Paramètres typés (accès message thread : automation/bypass).
    juce::AudioProcessorParameter* m_bypassParam   { nullptr };
    juce::RangedAudioParameter*    m_riderGainParam { nullptr };

    // ── Moteurs DSP ─────────────────────────────────────────────────────────
    dsp::RiderEngine   m_riderEngine;
    dsp::AutomixEngine m_automixEngine;

    // État du cycle de vie Automix (manipulé HORS RT seulement).
    bool m_automixRegistered { false };  ///< l'AutomixEngine occupe-t-il un slot ?
    int  m_currentGroupId    { 1 };      ///< groupId actuellement enregistré

    // ── Cache attack/release pour la détection de changement (BUG 1) ──────────
    // Touchés UNIQUEMENT par l'audio thread (processBlock) -> pas besoin d'atomic.
    // Permet de n'appeler setTimes/setAttack/setRelease (recalcul de coefs std::exp)
    // QUE lorsque la valeur du paramètre a réellement changé. Initialisés dans
    // prepareToPlay aux valeurs courantes (déjà appliquées aux moteurs) pour éviter
    // un push superflu au 1er bloc. m_lastMode force un push au changement de mode
    // pour que le moteur nouvellement actif reçoive bien les times courants.
    float m_lastAttackMs  { 30.0f };
    float m_lastReleaseMs { 250.0f };
    int   m_lastMode      { 0 };

    double m_sampleRate   { 44100.0 };
    int    m_maxBlockSize { 512      };
    // Partagé entre le host-callback (prepareToPlay/releaseResources) et le Timer
    // -> atomic pour la propreté TSan (pas de data race, même si bénin en pratique).
    std::atomic<bool> m_prepared { false };

    // ── Publication riderGain (mirror atomic, écrit en RT, lu par le Timer) ──
    // L'audio thread écrit ici le riderGain courant calculé par RiderEngine.
    // Le Timer (hors RT) le lit et appelle setValueNotifyingHost (pas RT-safe).
    std::atomic<float> m_riderGainMirrorDb { 0.0f };
    // Vrai quand le mode Rider tourne et pilote son fader (autorise la publication).
    std::atomic<bool>  m_riderGainPublishable { false };

    // ── Détection automation Read du riderGain (heuristique portable) ─────────
    // JUCE n'expose pas l'état Read/Write/Off d'une piste d'automation de façon
    // portable. Heuristique : si l'hôte ÉCRIT le riderGain (automation Read qui
    // rejoue, ou geste utilisateur), le listener APVTS le détecte et active
    // m_hostReadActive. L'audio thread lit cet atomic pour passer le RiderEngine
    // en mode Read (DSP_SPEC §3/§6). Le flag se désarme tout seul après un délai
    // sans changement hôte (compteur décrémenté par le Timer).
    std::atomic<bool> m_hostReadActive { false };
    // Garde : vrai pendant NOTRE setValueNotifyingHost, pour que le listener ne
    // confonde pas notre publication (Write) avec une écriture hôte (Read).
    std::atomic<bool> m_publishingRiderGain { false };
    // Dernière valeur normalisée 0..1 publiée par publishRiderGain (filtrage par
    // comparaison de valeur dans parameterChanged : un callback dont la valeur ≈
    // m_lastPublishedNorm est NOTRE écriture, pas l'hôte). Renforce la garde
    // m_publishingRiderGain contre l'auto-déclenchement du mode Read. Touché sur le
    // message thread uniquement (Timer + listener) -> atomic par prudence TSan.
    std::atomic<float> m_lastPublishedNorm { -1.0f };
    // Compteur de ticks Timer restants avant désarmement du mode Read.
    int m_hostReadHoldTicks { 0 };

    // ── Métriques UI (atomic, RT-safe) ─────────────────────────────────────
    std::atomic<float> m_inputLevelDb  { -100.0f };
    std::atomic<float> m_outputLevelDb { -100.0f };

    // ── Mirrors Automix (atomic, RT-safe) ───────────────────────────────────
    // Alimentés par processBlock en mode Automix (store relaxed) ; lus par l'UI.
    // En mode Rider ou bypass, remis à des valeurs neutres pour que l'UI
    // n'affiche pas de NOM/gain Automix obsolètes.
    std::atomic<float> m_automixGainDb { -120.0f };
    std::atomic<int>   m_nomCount      { 0       };

    // Plancher des vu-mètres (dBFS) publié sur silence / cas dégénérés.
    static constexpr float kMeterFloorDb = -100.0f;

    // Mesure RT-safe du peak absolu (max |x|) sur les `numMainCh` premiers canaux
    // du buffer, sur [0, numSamples), convertie en dBFS et clampée au plancher.
    // Boucle scalaire bornée + aucune allocation : appelable depuis l'audio thread.
    static float measurePeakDb(const juce::AudioBuffer<float>& buffer,
                               int numMainCh, int numSamples) noexcept;

    // ── Buffer scratch mono (alloué dans prepareToPlay, jamais réalloué en RT) ─
    // Pour la détection mono d'une entrée stéréo (mono-sum). Taille = maxBlock.
    std::vector<float> m_monoScratch;

    // ── Utilitaires ─────────────────────────────────────────────────────────
    static BusesProperties buildBusesProperties();
    void cacheParameterPointers();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginProcessor)
};

} // namespace mixme
