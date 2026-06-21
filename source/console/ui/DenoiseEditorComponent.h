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
// minimum statistics + gain de Wiener decision-directed). Aucun « Learn ».
//
// Paramètres par voie (alignés sur le cœur d'iZotope RX Spectral De-noise) :
//   On · Threshold (sensibilité) · Reduction (atténuation max) · Smoothing.
// Le LINK stéréo est sur la TRANCHE (page Mixme), car il appaire aussi gate/comp/EQ.
//
// Retour visuel (style NS1 / Acon) : graphe d'ATTÉNUATION défilant (réduction de
// gain dans le temps) alimenté par le mirror getDenoiseReductionDb (~30 Hz).
//
// AUCUN accès DSP direct, AUCUN lock. (UI uniquement, message thread.)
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
    static constexpr int kNumKnobs    = 3;    // threshold, reduction, smoothing
    static constexpr int kHistorySize = 256;  // historique d'atténuation (~8 s @30 Hz)

    using SliderAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;

    void buildUI();
    void releaseAttachments();
    void rebuildAttachments();
    void styleKnob(juce::Slider& s);

    void paintPanel(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paintAttenuationGraph(juce::Graphics& g, juce::Rectangle<int> r) const;

    juce::AudioProcessorValueTreeState& m_apvts;
    ConsoleAudioProcessor&              m_processor;
    int          m_channelIndex { 0 };
    juce::String m_channelName  { "CH 1" };

    juce::TextButton m_onBtn;       // par voie (active aussi dnEnable global)
    std::array<juce::Slider, kNumKnobs> m_knobs;
    std::array<juce::Label,  kNumKnobs> m_labels;

    std::unique_ptr<ButtonAttach> m_onAttach;
    std::array<std::unique_ptr<SliderAttach>, kNumKnobs> m_knobAttach;

    // Réduction de gain courante + historique défilant (UI only, message thread).
    float m_grDb { 0.0f };
    std::array<float, kHistorySize> m_grHistory {};  // dB de réduction
    int   m_grHistoryHead { 0 };                     // prochaine case à écrire

    // Zones calculées dans resized().
    juce::Rectangle<int> m_panelArea, m_graphArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DenoiseEditorComponent)
};

} // namespace mixme::console
