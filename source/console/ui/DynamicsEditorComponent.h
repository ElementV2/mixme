#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ConsoleLookAndFeel.h"
#include "../ConsoleParameterIDs.h"

#include <array>
#include <memory>

// =============================================================================
// DynamicsEditorComponent — page GATE + COMPRESSEUR de la voie sélectionnée.
//
// Deux sections côte à côte :
//   • GATE (expandeur vers le bas)  : On, Threshold, Range, Ratio, Attack, Hold,
//     Release + vu-mètre de réduction de gain (gate).
//   • COMPRESSEUR (feed-forward)    : On, Threshold, Ratio, Attack, Release,
//     Knee, Makeup + COURBE DE TRANSFERT (entrée→sortie) live + vu-mètre de GR.
//
// Tous les contrôles sont attachés à l'APVTS de la voie courante (rebind dans
// setChannel, comme EqEditorComponent). refresh() (timer ~30 Hz) lit les mirrors
// de réduction de gain du Processor et repeint les vu-mètres + le point de courbe.
//
// AUCUN accès DSP direct, AUCUN lock. (CLAUDE.md : l'UI ne traite pas d'audio.)
// =============================================================================

namespace mixme::console {

class ConsoleAudioProcessor;

class DynamicsEditorComponent final : public juce::Component
{
public:
    DynamicsEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                            ConsoleAudioProcessor& processor);
    ~DynamicsEditorComponent() override;

    /// Rebind tous les attachments vers la voie `ch` (0..63).
    void setChannel(int ch);

    /// Appelé par le timer de ConsoleEditor (~30 Hz) : lit les GR + repaint.
    void refresh();

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    static constexpr int kNumGateKnobs = 6;  // thr, range, ratio, atk, hold, rel
    static constexpr int kNumCompKnobs = 6;  // thr, ratio, atk, rel, knee, makeup

    using SliderAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;

    void buildUI();
    void releaseAttachments();
    void rebuildAttachments();
    void styleKnob(juce::Slider& s);
    void styleSectionBtn(juce::TextButton& b);

    // Dessin des sous-zones.
    void paintSection(juce::Graphics& g, juce::Rectangle<int> r,
                      const juce::String& title, juce::Colour accent) const;
    void paintCompCurve(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paintGrMeter(juce::Graphics& g, juce::Rectangle<int> r,
                      float grDb, float maxDb, juce::Colour accent,
                      const juce::String& caption) const;

    juce::AudioProcessorValueTreeState& m_apvts;
    ConsoleAudioProcessor&              m_processor;
    int          m_channelIndex { 0 };
    juce::String m_channelName  { "CH 1" };

    // ── GATE ──────────────────────────────────────────────────────────────────
    juce::TextButton m_gateOnBtn;
    std::array<juce::Slider, kNumGateKnobs> m_gateKnobs;
    std::array<juce::Label,  kNumGateKnobs> m_gateLabels;
    std::unique_ptr<ButtonAttach>                          m_gateOnAttach;
    std::array<std::unique_ptr<SliderAttach>, kNumGateKnobs> m_gateAttach;

    // ── COMPRESSEUR ───────────────────────────────────────────────────────────
    juce::TextButton m_compOnBtn;
    std::array<juce::Slider, kNumCompKnobs> m_compKnobs;
    std::array<juce::Label,  kNumCompKnobs> m_compLabels;
    std::unique_ptr<ButtonAttach>                          m_compOnAttach;
    std::array<std::unique_ptr<SliderAttach>, kNumCompKnobs> m_compAttach;

    // Valeurs de réduction de gain courantes (lues au timer pour les mètres).
    float m_gateGrDb { 0.0f };
    float m_compGrDb { 0.0f };

    // Zones calculées dans resized().
    juce::Rectangle<int> m_gateArea, m_compArea;
    juce::Rectangle<int> m_compCurveArea, m_gateMeterArea, m_compMeterArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DynamicsEditorComponent)
};

} // namespace mixme::console
