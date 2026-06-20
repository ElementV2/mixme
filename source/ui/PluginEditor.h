#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include "MixMeLookAndFeel.h"
#include "LevelMeter.h"
#include "RiderFaderView.h"

#include <memory>
#include <array>

// Forward declaration pour éviter l'include circulaire.
namespace mixme { class PluginProcessor; }

// =============================================================================
// MixMeAudioProcessorEditor — éditeur principal du plugin MixMe.
//
// RÈGLE D'OR (ARCHITECTURE.md §Couche UI) :
//   - Aucun traitement audio ici.
//   - Communication UI -> DSP via APVTS attachments uniquement.
//   - Communication DSP -> UI via std::atomic<float> lus par le Timer à 30 Hz.
//   - Jamais de lock vers l'audio thread.
//
// Organisation visuelle :
//   ┌──────────────────────────────────────────────────────┐
//   │  [MixMe]   Mode: [Rider ▼]   [BYPASS]               │  ← Header
//   ├──────────────────────────────────────────────────────┤
//   │  IN  ║  RiderFaderView  ║  OUT     ← Mètres + fader  │  ← Section centrale
//   ├──────────────────────────────────────────────────────┤
//   │  Panneau Rider          OU  Panneau Automix           │  ← Contrôles mode
//   │  (visible selon mode)       (visible selon mode)     │
//   ├──────────────────────────────────────────────────────┤
//   │  Attack | Release                                    │  ← Communs aux 2 modes
//   └──────────────────────────────────────────────────────┘
//
// Taille fenêtre : 520 x 560 px (fixe, mais redimensionnable entre 400..700 px).
// =============================================================================

namespace mixme {

class MixMeAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                        private juce::Timer
{
public:
    explicit MixMeAudioProcessorEditor(PluginProcessor& processor);
    ~MixMeAudioProcessorEditor() override;

    // ── juce::Component ──────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    // ── Timer (message thread) ────────────────────────────────────────────────
    // Lit les atomics de visualisation du Processor et met à jour les composants.
    // Fréquence : 30 Hz (timerCallback toutes les ~33 ms).
    void timerCallback() override;

    // Helpers layout
    void layoutHeader(juce::Rectangle<int>& area);
    void layoutMetersAndFader(juce::Rectangle<int>& area);
    void layoutRiderPanel(juce::Rectangle<int>& area);
    void layoutAutomixPanel(juce::Rectangle<int>& area);
    void layoutCommonPanel(juce::Rectangle<int>& area);

    // Met à jour la visibilité Rider vs Automix selon le combo mode.
    void updateModeVisibility();

    // Helper : crée un Slider + Label + attachment et les ajoute au composant.
    // Retourne l'index dans les tableaux (pour setBounds dans resized).
    void setupSliderWithLabel(juce::Slider& slider,
                              juce::Label&  label,
                              const juce::String& labelText,
                              juce::Slider::SliderStyle style = juce::Slider::RotaryVerticalDrag);

    // Dessine le bargraph du gain automix dans paint() si le panneau Automix est visible.
    // Échelle : -24..+12 dB. Repère blanc à 0 dB (gain neutre).
    // @param g         contexte graphique de paint()
    // @param bounds    rectangle cible (calculé dans resized / stocké dans m_automixGainBarBounds)
    // @param gainDb    valeur courante à afficher
    void paintAutomixGainBar(juce::Graphics& g,
                             juce::Rectangle<int> bounds,
                             float gainDb) const;

    // ── Référence Processor ───────────────────────────────────────────────────
    PluginProcessor& m_processor;

    // ── LookAndFeel ───────────────────────────────────────────────────────────
    MixMeLookAndFeel m_lookAndFeel;

    // ── Vu-mètres (lecture des atomics via Timer) ─────────────────────────────
    LevelMeter m_inputMeter;   ///< niveau entrée (m_inputLevelDb du Processor)
    LevelMeter m_outputMeter;  ///< niveau sortie (m_outputLevelDb du Processor)

    // ── Fader animé ───────────────────────────────────────────────────────────
    RiderFaderView m_riderFader; ///< fader riderGain (mirror atomic + attachment)

    // ── Contrôles Header ─────────────────────────────────────────────────────
    juce::ComboBox  m_modeCombo;       ///< sélecteur Rider / Automix
    juce::Label     m_modeLabel;
    juce::ToggleButton m_bypassButton; ///< bypass on/off

    // ── Contrôles communs (Attack / Release) ─────────────────────────────────
    juce::Slider m_attackSlider;
    juce::Label  m_attackLabel;
    juce::Slider m_releaseSlider;
    juce::Label  m_releaseLabel;

    // ── Contrôles mode Rider ─────────────────────────────────────────────────
    juce::GroupComponent m_riderGroup;
    juce::Slider m_targetSlider;
    juce::Label  m_targetLabel;
    juce::Slider m_sensitivitySlider;
    juce::Label  m_sensitivityLabel;
    juce::Slider m_rangeMinSlider;
    juce::Label  m_rangeMinLabel;
    juce::Slider m_rangeMaxSlider;
    juce::Label  m_rangeMaxLabel;
    juce::Slider m_idleDbSlider;
    juce::Label  m_idleDbLabel;
    juce::Slider m_musicSensSlider;
    juce::Label  m_musicSensLabel;

    // ── Contrôles mode Automix ────────────────────────────────────────────────
    juce::GroupComponent m_automixGroup;
    juce::Slider m_groupIdSlider;      ///< groupId (1..8) — affiché comme int
    juce::Label  m_groupIdLabel;
    juce::Slider m_weightDbSlider;
    juce::Label  m_weightDbLabel;
    juce::Slider m_nomLimitSlider;     ///< nomLimit (1..kMaxChannels) — int
    juce::Label  m_nomLimitLabel;

    // ── Automix : Channel Mode (Auto / Man / Mute) ───────────────────────────
    // ComboBox de mode par canal. Chaque valeur mappe sur l'enum APVTS channelMode.
    juce::ComboBox m_channelModeCombo;
    juce::Label    m_channelModeLabel;

    // ── Automix : Override (priorité présentateur) ───────────────────────────
    // ToggleButton : quand actif, met ce canal en priorité (style Override).
    // Visuellement orange quand engagé pour identification immédiate sur plateau.
    juce::ToggleButton m_overrideButton;

    // ── Automix : NOM display (Number of Open Mics) ──────────────────────────
    // Label mis à jour par le Timer depuis getNomCount(). Lecture atomic, pas de lock.
    juce::Label m_nomCountLabel;    ///< valeur numérique lue via getNomCount()
    juce::Label m_nomCountCaption;  ///< légende fixe "NOM"

    // ── Automix : Gain automix du canal ──────────────────────────────────────
    // Bargraph horizontal montrant getAutomixGainDb() [-24..+12 dB].
    // Mis à jour par le Timer ; implémenté comme composant dessiné inline dans paint().
    // Échelle choisie : -24 dB (silence total) à +12 dB (canal boosté seul).
    // Un gain de 0 dB correspond au milieu du bargraph, matérialisé par un repère.
    juce::Label m_automixGainLabel;    ///< valeur numérique "X.X dB"
    juce::Label m_automixGainCaption;  ///< légende fixe "Gain"
    float       m_automixGainDisplay { 0.0f }; ///< valeur lissée pour l'affichage
    juce::Rectangle<int> m_automixGainBarBounds; ///< zone du bargraph (calculée dans resized)

    // ── APVTS Attachments ─────────────────────────────────────────────────────
    // Chaque attachment lie un composant JUCE à un paramètre APVTS.
    // Durée de vie : liée à cet éditeur.
    // NOTE : RiderFaderView porte lui-même son attachment pour riderGain.

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> m_modeAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>   m_bypassAttachment;

    // Communs
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_attackAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_releaseAttachment;

    // Rider
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_targetAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_sensitivityAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_rangeMinAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_rangeMaxAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_idleDbAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_musicSensAttachment;

    // Automix
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_groupIdAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_weightDbAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>   m_nomLimitAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> m_channelModeAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>   m_overrideAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixMeAudioProcessorEditor)
};

// ── Alias de compatibilité VST3 ──────────────────────────────────────────────
// PluginProcessor::createEditor() utilise "PluginEditor" dans le stub existant.
// On conserve l'alias pour ne pas modifier PluginProcessor.cpp.
using PluginEditor = MixMeAudioProcessorEditor;

} // namespace mixme
