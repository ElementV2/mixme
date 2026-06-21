#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "../dsp/ConsoleEngine.h"

#include <array>
#include <atomic>
#include <vector>

// =============================================================================
// ConsoleProcessor — AudioProcessor JUCE de MixMe (PHASE 2).
//
// NOUVEAU plugin VST3 à côté de MixMe (qu'on ne casse pas). Console multi-canal :
// jusqu'à kMaxConsoleChannels (64) voies traitées dans UNE instance via le moteur
// DSP mixme::dsp::ConsoleEngine (gain-sharing synchrone, déjà testé).
//
// Bus (modèle standard d'automixeur) :
//   - Entrée  "Channels" : N voies discrètes (déf 16, 1..64 négociable).
//   - Sortie  "Channels" : même N (sorties par canal traitées in-place).
//   PAS de bus "Master" séparé : le MIX = somme faite par l'HÔTE (repli stéréo de
//   la piste). Le mètre master de l'UI vient du scratch interne du moteur
//   (getMasterLevelDb()) ; le master gain/mute s'applique aux sorties par-voie.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : processBlock() ne fait AUCUNE allocation,
// AUCUN lock, AUCUNE I/O, AUCUNE exception. Les pointeurs de paramètres sont
// cachés (std::atomic<float>*) -> pas de lookup string en RT. m_chanPtrs est
// pré-alloué dans prepareToPlay().
// =============================================================================

namespace mixme::console {

class ConsoleAudioProcessor final : public juce::AudioProcessor,
                                    private juce::AudioProcessorValueTreeState::Listener
{
public:
    ConsoleAudioProcessor();
    ~ConsoleAudioProcessor() override;

    // ── Identification ───────────────────────────────────────────────────────
    const juce::String getName() const override { return "MixMe"; }
    bool   hasEditor()           const override { return true;  }
    bool   acceptsMidi()         const override { return false; }
    bool   producesMidi()        const override { return false; }
    bool   isMidiEffect()        const override { return false; }
    double getTailLengthSeconds()const override { return 0.0;   }

    // ── Programmes (1 program "Default") ─────────────────────────────────────
    int  getNumPrograms()       override { return 1; }
    int  getCurrentProgram()    override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    // ── Cycle de vie audio ──────────────────────────────────────────────────
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    // ── Éditeur (UI réelle en Phase 3 -> éditeur générique pour l'instant) ───
    juce::AudioProcessorEditor* createEditor() override;

    // ── État (sérialisation APVTS) ───────────────────────────────────────────
    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ── Accès APVTS / moteur (UI Phase 3) ────────────────────────────────────
    juce::AudioProcessorValueTreeState& getAPVTS() { return m_apvts; }
    mixme::dsp::ConsoleEngine&          getEngine() { return m_engine; }

    // Alias court demandé pour l'UI (même objet que getAPVTS()).
    juce::AudioProcessorValueTreeState& apvts() noexcept { return m_apvts; }

    // ── Getters de visualisation RT-safe (UI Phase 3, lecture relaxed) ───────
    // L'UI lit ces mirrors atomiques au lieu d'appeler les getters non-atomiques
    // du moteur (écrits par l'audio thread -> data race). Publiés en fin de
    // processBlock par des stores RELAXED scalaires.
    [[nodiscard]] float getChMeterDb(int ch) const noexcept
    {
        if (ch < 0 || ch >= kMaxCh) return -100.0f;
        return m_chMeterDb[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    }

    [[nodiscard]] float getChAutomixGainDb(int ch) const noexcept
    {
        if (ch < 0 || ch >= kMaxCh) return 0.0f;
        return m_chAutomixGainDb[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    }

    // Réductions de gain courantes (dB ≥ 0) pour les vu-mètres dyn/denoise UI.
    [[nodiscard]] float getGateReductionDb(int ch) const noexcept
    {
        if (ch < 0 || ch >= kMaxCh) return 0.0f;
        return m_gateGrDb[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    }
    [[nodiscard]] float getCompReductionDb(int ch) const noexcept
    {
        if (ch < 0 || ch >= kMaxCh) return 0.0f;
        return m_compGrDb[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    }
    [[nodiscard]] float getDenoiseReductionDb(int ch) const noexcept
    {
        if (ch < 0 || ch >= kMaxCh) return 0.0f;
        return m_dnGrDb[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    }

    [[nodiscard]] int getNomCount(int group) const noexcept
    {
        if (group < 0 || group >= kNumGroups) return 0;
        return m_nomCount[static_cast<std::size_t>(group)].load(std::memory_order_relaxed);
    }

    [[nodiscard]] float getMasterMeterDb() const noexcept
    {
        return m_masterMeterDb.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool getAnySolo() const noexcept
    {
        return m_anySolo.load(std::memory_order_relaxed);
    }

    // Nombre de voies préparées dans le moteur (= bus principal clampé).
    // Lit le MIRROR ATOMIQUE (publié en fin de prepareToPlay, hors RT) au lieu
    // d'appeler m_engine.getNumChannels() (int NON atomique écrit par prepareToPlay)
    // -> plus de data race UI/audio-prepare (P3.2). Signature inchangée.
    [[nodiscard]] int getConsoleNumChannels() const noexcept
    {
        return m_numChannelsMirror.load(std::memory_order_relaxed);
    }

    // ── Analyseur de spectre de la VOIE SÉLECTIONNÉE (UI Phase 4b-3) ─────────
    // L'UI choisit une seule voie à analyser (léger). En RT, processBlock pousse
    // les échantillons de SORTIE de cette voie dans un FIFO lock-free pré-alloué.
    // L'UI les retire hors RT et fait sa propre FFT.

    /// Sélectionne la voie analysée (appelé par l'UI, HORS audio thread). Borné
    /// [0, kMaxCh). Un simple store atomique -> pas de lock, pas d'alloc.
    void setAnalyzerChannel(int ch) noexcept
    {
        m_analyzerChannel.store(juce::jlimit(0, kMaxCh - 1, ch),
                                std::memory_order_relaxed);
    }

    [[nodiscard]] int getAnalyzerChannel() const noexcept
    {
        return m_analyzerChannel.load(std::memory_order_relaxed);
    }

    /// Retire jusqu'à maxSamples échantillons disponibles du FIFO spectre vers dest
    /// (HORS audio thread : message thread / timer UI). Retourne le nombre réellement
    /// copié. Lock-free (AbstractFifo prepareToRead/finishedRead), pas d'alloc.
    [[nodiscard]] int pullSpectrumSamples(float* dest, int maxSamples) noexcept;

private:
    static constexpr int kMaxCh    = mixme::dsp::ConsoleEngine::kMaxConsoleChannels;
    static constexpr int kNumGroups = mixme::dsp::ConsoleEngine::kNumGroups;

    // Nombre de canaux d'entrée par défaut du bus principal "Channels".
    static constexpr int kDefaultChannels = 16;

    // ── Construction des bus + cache des pointeurs de paramètres ─────────────
    static BusesProperties buildBusesProperties();
    void cacheParameterPointers();

    // ── Latence du mode Studio (spectral) : déclarée à l'hôte sur changement du
    //   paramètre global dnStudio (message thread via APVTS listener). ──────────
    void parameterChanged(const juce::String& paramID, float newValue) override;

    // ── Publication des mirrors de visualisation (audio thread, RT-safe) ─────
    void publishVisualisation() noexcept;        // snapshot getters moteur -> atomics
    void publishNeutralVisualisation() noexcept; // valeurs neutres (cas dégénéré)

    // ── FIFO spectre : écriture de la voie analysée (audio thread, RT-safe) ──
    // Écrit numSamples échantillons de SORTIE de la voie m_analyzerChannel (si elle
    // est valide, < validCh) dans le FIFO lock-free. Lock-free, borné, sans alloc.
    void pushSpectrumSamples(int numSamples, int validCh) noexcept;

    // Mapping group choice (0=None,1=A,2=B,3=C) -> moteur (None->-1, A->0, ...).
    [[nodiscard]] static int mapGroupChoiceToEngine(int choiceIndex) noexcept
    {
        // None (0) -> kNoGroup (-1) ; A/B/C (1/2/3) -> 0/1/2.
        return (choiceIndex <= 0) ? mixme::dsp::ConsoleEngine::kNoGroup
                                  : (choiceIndex - 1);
    }

    // ── APVTS ───────────────────────────────────────────────────────────────
    juce::AudioProcessorValueTreeState m_apvts;

    // ── Moteur DSP ──────────────────────────────────────────────────────────
    mixme::dsp::ConsoleEngine m_engine;

    // ── Pointeurs de paramètres cachés (lecture RT-safe, pas de lookup string) ─
    // PAR CANAL : un tableau fixe (taille kMaxCh) par type de paramètre.
    std::array<std::atomic<float>*, kMaxCh> m_pTrim     {};
    std::array<std::atomic<float>*, kMaxCh> m_pMode     {};
    std::array<std::atomic<float>*, kMaxCh> m_pGroup    {};
    std::array<std::atomic<float>*, kMaxCh> m_pWeight   {};
    std::array<std::atomic<float>*, kMaxCh> m_pOverride {};
    std::array<std::atomic<float>*, kMaxCh> m_pFader    {};
    std::array<std::atomic<float>*, kMaxCh> m_pPan      {};
    std::array<std::atomic<float>*, kMaxCh> m_pMute     {};
    std::array<std::atomic<float>*, kMaxCh> m_pSolo     {};

    // EQ PRO par canal (6 étages, PHASE 4b-3). Lecture RT-safe (stores scalaires
    // côté moteur, setters à détection de changement interne).
    std::array<std::atomic<float>*, kMaxCh> m_pEqOn       {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHpfFreq  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHpfSlope {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLfFreq   {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLfGain   {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLfQ      {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLfShelf  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLmfFreq  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLmfGain  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLmfQ     {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHmfFreq  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHmfGain  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHmfQ     {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHfFreq   {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHfGain   {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHfQ      {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqHfShelf  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLpfFreq  {};
    std::array<std::atomic<float>*, kMaxCh> m_pEqLpfSlope {};

    // GATE + COMP par canal (PHASE 4c). Lecture RT-safe (stores scalaires moteur).
    std::array<std::atomic<float>*, kMaxCh> m_pGateOn      {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateThresh  {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateRange   {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateRatio   {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateAttack  {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateHold    {};
    std::array<std::atomic<float>*, kMaxCh> m_pGateRelease {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompOn      {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompThresh  {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompRatio   {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompAttack  {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompRelease {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompKnee    {};
    std::array<std::atomic<float>*, kMaxCh> m_pCompMakeup  {};

    // VOICE DE-NOISE par canal (PHASE 4d) : 4 params/canal + 1 global (enable).
    std::array<std::atomic<float>*, kMaxCh> m_pDnOn         {};
    std::array<std::atomic<float>*, kMaxCh> m_pDnThreshold  {};
    std::array<std::atomic<float>*, kMaxCh> m_pDnReduction  {};
    std::array<std::atomic<float>*, kMaxCh> m_pDnSmoothing  {};
    std::array<std::atomic<float>*, kMaxCh> m_pDnStereoLink {};
    std::atomic<float>* m_pDnEnable { nullptr };

    // GLOBAUX.
    std::atomic<float>* m_pMasterGain { nullptr };
    std::atomic<float>* m_pMasterMute { nullptr };
    std::atomic<float>* m_pAutomixOn  { nullptr };
    std::atomic<float>* m_pAttackMs   { nullptr };
    std::atomic<float>* m_pReleaseMs  { nullptr };

    // Masters de groupe (PHASE 4a) : mute + override par groupe (0=A,1=B,2=C).
    std::atomic<float>* m_pGroupMuteA     { nullptr };
    std::atomic<float>* m_pGroupMuteB     { nullptr };
    std::atomic<float>* m_pGroupMuteC     { nullptr };
    std::atomic<float>* m_pGroupOverrideA { nullptr };
    std::atomic<float>* m_pGroupOverrideB { nullptr };
    std::atomic<float>* m_pGroupOverrideC { nullptr };

    // MODE DE SORTIE MIX / STEMS (true = MIX sur sorties 1/2, false = par-voie).
    std::atomic<float>* m_pMixOut { nullptr };

    // ── Pré-allocation du tableau de pointeurs canaux pour le moteur ─────────
    // Alloué dans prepareToPlay (HORS RT). En RT on ne fait que remplir les
    // premières m_numEngineChannels entrées avec des getWritePointer du buffer.
    std::vector<float*> m_chanPtrs;

    // Nombre de voies actives préparées dans le moteur (clamp ≤ kMaxCh).
    int m_numEngineChannels { 0 };

    // ── Scratch du MIX STÉRÉO (mode MIX) ─────────────────────────────────────
    // Le moteur écrit toujours le mix stéréo (master gain/mute déjà appliqué) ici
    // pour alimenter le mètre master ET, en mode MIX, les sorties 1/2. Dimensionnés
    // à samplesPerBlock dans prepareToPlay (HORS RT) ; en RT on n'écrit que dedans.
    std::vector<float> m_mixScratchL;
    std::vector<float> m_mixScratchR;

    // ── Détection de changement attack/release (évite recalcul exp inutile) ──
    // Touchés UNIQUEMENT par l'audio thread -> pas besoin d'atomic.
    float m_lastAttackMs  { 30.0f };
    float m_lastReleaseMs { 250.0f };

    int    m_maxBlockSize { 512 };

    // ── Mirrors atomiques de visualisation (audio thread -> UI, RT-safe) ─────
    // Écrits UNIQUEMENT par l'audio thread (stores relaxed en fin de processBlock),
    // lus par l'UI via les getters const ci-dessus. Évite le data race signalé par
    // l'audit RT sur les getters non-atomiques de ConsoleEngine. Valeurs neutres
    // au repos : -100 dB (mètres), 0 dB (gain), 0 (NOM), false (solo).
    std::array<std::atomic<float>, kMaxCh> m_chMeterDb       {};
    std::array<std::atomic<float>, kMaxCh> m_chAutomixGainDb {};

    // Mirrors de réduction de gain (dB ≥ 0) pour les vu-mètres dyn/denoise UI.
    std::array<std::atomic<float>, kMaxCh> m_gateGrDb {};
    std::array<std::atomic<float>, kMaxCh> m_compGrDb {};
    std::array<std::atomic<float>, kMaxCh> m_dnGrDb   {};
    std::array<std::atomic<int>,   kNumGroups> m_nomCount    {};
    std::atomic<float> m_masterMeterDb { -100.0f };
    std::atomic<bool>  m_anySolo       { false };

    // Mirror atomique du nombre de voies actives du moteur (publié en fin de
    // prepareToPlay, HORS RT ; lu par getConsoleNumChannels() depuis l'UI). Évite
    // de lire le membre int non-atomique du moteur depuis le thread UI (P3.2).
    std::atomic<int>   m_numChannelsMirror { 0 };

    // ── Analyseur de spectre (voie sélectionnée -> FIFO lock-free) ───────────
    // Taille du FIFO (échantillons). Couvre largement une fenêtre FFT 8192 +
    // marge d'accumulation entre deux pulls UI. Pré-alloué (jamais réalloué en RT).
    static constexpr int kSpecFifoSize = 16384;

    // Voie analysée (écrite par l'UI hors RT, lue en RT). Défaut voie 0.
    std::atomic<int> m_analyzerChannel { 0 };

    // FIFO lock-free (indices) + buffer de stockage. Le buffer est dimensionné à
    // kSpecFifoSize dans le constructeur (HORS RT). En RT on n'écrit que dedans via
    // les indices fournis par AbstractFifo -> aucune alloc, aucun lock.
    juce::AbstractFifo m_specFifo { kSpecFifoSize };
    std::vector<float> m_specBuf;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ConsoleAudioProcessor)
};

} // namespace mixme::console
