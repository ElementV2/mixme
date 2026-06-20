#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ConsoleLookAndFeel.h"
#include "../ConsoleParameterIDs.h"
#include "../../dsp/VoiceDenoiser.h"    // kLatencySamples

#include <array>
#include <memory>

// =============================================================================
// DenoiseEditorComponent — page VOICE DE-NOISE de la voie sélectionnée.
//
// Moteur unique = VoiceDenoiser (STFT, estimation de bruit AUTOMATIQUE par
// minimum statistics + gain de Wiener decision-directed). Aucun « Learn » : on
// branche, ça nettoie. Le moteur est activé GLOBALEMENT par le toggle ENABLE
// (déclare la latence à l'hôte ; OFF par défaut = 0 latence). Réglages par voie :
//   On · Threshold (sensibilité) · Reduction (atténuation max) · Smoothing.
// + vu-mètre de réduction de gain (mirror getDenoiseReductionDb).
//
// AUCUN accès DSP direct, AUCUN lock.
// =============================================================================

namespace mixme::console {

class ConsoleAudioProcessor;

class DenoiseEditorComponent final : public juce::Component
{
public:
    DenoiseEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                           ConsoleAudioProcessor& processor);
    ~DenoiseEditorComponent() override;

    void setChannel(int ch);
    void refresh();

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    static constexpr int kNumKnobs = 3;  // threshold, reduction, smoothing

    using SliderAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;

    void buildUI();
    void releaseAttachments();
    void rebuildAttachments();
    void styleKnob(juce::Slider& s);

    void paintInfoPanel(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paintGrMeter(juce::Graphics& g, juce::Rectangle<int> r) const;

    juce::AudioProcessorValueTreeState& m_apvts;
    ConsoleAudioProcessor&              m_processor;
    int          m_channelIndex { 0 };
    juce::String m_channelName  { "CH 1" };

    juce::TextButton m_enableBtn;   // GLOBAL (latence)
    juce::TextButton m_onBtn;       // par voie
    std::array<juce::Slider, kNumKnobs> m_knobs;
    std::array<juce::Label,  kNumKnobs> m_labels;

    std::unique_ptr<ButtonAttach> m_enableAttach;   // global (créé une fois)
    std::unique_ptr<ButtonAttach> m_onAttach;
    std::array<std::unique_ptr<SliderAttach>, kNumKnobs> m_knobAttach;

    float m_grDb { 0.0f };
    juce::Rectangle<int> m_infoArea, m_meterArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DenoiseEditorComponent)
};

} // namespace mixme::console
