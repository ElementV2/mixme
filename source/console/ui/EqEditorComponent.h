#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ConsoleLookAndFeel.h"
#include "../ConsoleParameterIDs.h"
#include "../../dsp/Biquad.h"

#include <array>

// =============================================================================
// EqEditorComponent — éditeur EQ PRO 6 étages + analyseur de spectre.
//
// Architecture :
//   - Graphe (zone haute) :
//       . Analyseur de spectre semi-transparent DERRIÈRE la courbe.
//         Les échantillons sont pulls depuis ConsoleProcessor::pullSpectrumSamples()
//         au timer (~30 Hz), accumulés dans un buffer FFT pré-alloué (juce::dsp::FFT
//         taille 2048), fenêtre de Hann, amplitude en dB avec lissage temporel 0.5.
//         Zone remplie vert-gris translucide sous la courbe de spectre.
//       . Courbe EQ combinée (6 étages) en vert vif PAR-DESSUS le spectre.
//         Calculée dans computeCurve() via des Biquad locaux (instances UI only).
//       . 6 noeuds draggables (un par bande), couleurs distinctes, readout flottant.
//   - Bande de contrôles (zone basse) :
//       . 6 colonnes (HPF / LF / LMF / HMF / HF / LPF).
//       . Sliders boule style "eqslider" pour freq/gain/Q.
//       . Slope selector (Off/12/24) pour HPF et LPF (ComboBox compact).
//       . Toggle Shelf (bell/shelf) pour LF et HF (TextButton toggle).
//       . Tous via APVTS attachments (SliderAttachment / ComboBoxAttachment /
//         ButtonAttachment).
//   - Entête compact (nom voie + toggle EQ ON).
//
// RT-safety :
//   - La FFT est calculée dans updateSpectrum() appelé depuis refresh() (timer,
//     message thread). JAMAIS dans paint().
//   - Le buffer FFT est pré-alloué dans le constructeur. Aucune alloc dans refresh().
//   - Les Biquad pour la courbe sont des instances locales à EqEditorComponent,
//     pas les Biquads DSP. AUCUN accès au DSP thread.
//   - pullSpectrumSamples() est lock-free (AbstractFifo).
//
// Cycle de vie des attachments :
//   setChannel(ch) -> releaseAttachments() -> rebuildAttachments() -> computeCurve().
//   Attachments détruits avant modification du composant (ordre JUCE obligatoire).
// =============================================================================

namespace mixme::console {

// Pointeur vers le ConsoleProcessor pour pull spectre. On évite l'include
// complet ici (déclaration forward + référence passée au constructeur).
class ConsoleAudioProcessor;

class EqEditorComponent final : public juce::Component
{
public:
    // Le processor est requis pour pullSpectrumSamples + setAnalyzerChannel.
    EqEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                      ConsoleAudioProcessor& processor);
    ~EqEditorComponent() override;

    // Rebind vers le canal `ch` (0..63). Recrée tous les attachments,
    // appelle processor.setAnalyzerChannel(ch), redessine.
    void setChannel(int ch);

    // Appelé par le timer ConsoleEditor (~30 Hz).
    // Pulls le spectre, fait la FFT (buffer pré-alloué), recalcule la courbe, repaint.
    void refresh();

    // ── Component ──────────────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;

    // ── Souris (noeuds draggables) ──────────────────────────────────────────────
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& wheel) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

private:
    // ── Constantes d'affichage ─────────────────────────────────────────────────
    static constexpr float kFreqMin      =    20.0f;
    static constexpr float kFreqMax      = 20000.0f;
    static constexpr float kGainMin      =   -18.0f;
    static constexpr float kGainMax      =   +18.0f;
    static constexpr float kDisplayRate  = 48000.0f; // SR fictif pour la courbe
    static constexpr int   kNumCurvePoints = 300;     // résolution courbe EQ

    // Entête
    static constexpr int kHeaderH   = 28;
    // Marges internes du graphe
    static constexpr int kMarginLeft  = 46;
    static constexpr int kMarginBot   = 16;
    static constexpr int kMarginTop   =  6;
    static constexpr int kMarginRight =  6;

    // ── FFT spectre (buffer pré-alloué, calcul hors paint) ────────────────────
    // Taille de la FFT (puissance de 2). 2048 = ~43 ms @ 48 kHz, suffisant.
    static constexpr int kFftOrder = 11; // 2^11 = 2048
    static constexpr int kFftSize  = 1 << kFftOrder;

    // Buffer d'accumulation des échantillons (taille 2 * kFftSize pour overlap 50%)
    std::array<float, kFftSize * 2> m_fftInputBuf {};
    int m_fftInputFill { 0 }; // nb d'échantillons déjà dans le buffer d'entrée

    // Buffer de travail FFT (2*kFftSize pour données complexes)
    std::array<float, kFftSize * 2> m_fftWorkBuf {};

    // Fenêtre de Hann pré-calculée (taille kFftSize)
    std::array<float, kFftSize> m_hannWindow {};

    // Spectre résultant (magnitude en dB, kFftSize/2 bins)
    // Lissage temporel appliqué in-place.
    std::array<float, kFftSize / 2> m_spectrumDb {};

    // Buffer de pull depuis le FIFO (pré-alloué, jamais réalloué)
    std::array<float, kFftSize * 4> m_pullBuf {};

    // Objet FFT JUCE (alloué une fois dans le constructeur, taille kFftSize)
    juce::dsp::FFT m_fft;

    // Constantes de spectre
    static constexpr float kSpecDbMin  = -90.0f; // plancher du spectre visible
    static constexpr float kSpecDbMax  =   0.0f; // plafond du spectre visible
    static constexpr float kSpecSmooth = 0.5f;   // coefficient de lissage temporel

    // ── 6 bandes EQ ──────────────────────────────────────────────────────────
    enum class BandId { Hpf = 0, Lf, Lmf, Hmf, Hf, Lpf, Count };
    static constexpr int kNumBands = 6;

    // Couleurs des bandes
    static constexpr juce::uint32 kColorHpf  = 0xFF5B9BD5; // bleu
    static constexpr juce::uint32 kColorLf   = 0xFF5CC24A; // vert
    static constexpr juce::uint32 kColorLmf  = 0xFFB5CC2A; // jaune-lime
    static constexpr juce::uint32 kColorHmf  = 0xFFE07A00; // orange
    static constexpr juce::uint32 kColorHf   = 0xFFD83C2C; // rouge
    static constexpr juce::uint32 kColorLpf  = 0xFF9B4FCC; // violet-magenta

    struct BandNode
    {
        BandId id;
        juce::Colour colour;
        bool hasGain;       // false = noeud X seulement (HPF, LPF)
        bool hasQ;          // true = molette Q disponible
        bool hasSlopeSel;   // true = a un sélecteur de slope (HPF, LPF)
        bool hasShelfToggle;// true = a un toggle bell/shelf (LF, HF)
        bool dragging { false };
        juce::Point<float> posScreen;
    };

    std::array<BandNode, kNumBands> m_nodes;

    int m_dragNodeIdx { -1 };
    juce::Point<int> m_dragStartPos;
    float m_dragStartFreq { 0.0f };
    float m_dragStartGain { 0.0f };

    // ── Sliders (cachés ou visibles selon la zone sliders) ────────────────────
    // HPF
    juce::Slider    m_hpfFreqSlider;
    juce::ComboBox  m_hpfSlopeCombo;

    // LF
    juce::Slider    m_lfFreqSlider;
    juce::Slider    m_lfGainSlider;
    juce::Slider    m_lfQSlider;
    juce::TextButton m_lfShelfBtn;

    // LMF
    juce::Slider    m_lmfFreqSlider;
    juce::Slider    m_lmfGainSlider;
    juce::Slider    m_lmfQSlider;

    // HMF
    juce::Slider    m_hmfFreqSlider;
    juce::Slider    m_hmfGainSlider;
    juce::Slider    m_hmfQSlider;

    // HF
    juce::Slider    m_hfFreqSlider;
    juce::Slider    m_hfGainSlider;
    juce::Slider    m_hfQSlider;
    juce::TextButton m_hfShelfBtn;

    // LPF
    juce::Slider    m_lpfFreqSlider;
    juce::ComboBox  m_lpfSlopeCombo;

    // EQ ON (entête)
    juce::TextButton m_eqOnButton;

    // Labels de bande (dans la zone sliders basse)
    juce::Label m_lblHpf, m_lblLf, m_lblLmf, m_lblHmf, m_lblHf, m_lblLpf;

    // ── Attachments APVTS ─────────────────────────────────────────────────────
    using SliderAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using ComboAttach  = juce::AudioProcessorValueTreeState::ComboBoxAttachment;

    std::unique_ptr<ButtonAttach> m_eqOnAttach;

    std::unique_ptr<SliderAttach> m_hpfFreqAttach;
    std::unique_ptr<ComboAttach>  m_hpfSlopeAttach;

    std::unique_ptr<SliderAttach> m_lfFreqAttach;
    std::unique_ptr<SliderAttach> m_lfGainAttach;
    std::unique_ptr<SliderAttach> m_lfQAttach;
    std::unique_ptr<ButtonAttach> m_lfShelfAttach;

    std::unique_ptr<SliderAttach> m_lmfFreqAttach;
    std::unique_ptr<SliderAttach> m_lmfGainAttach;
    std::unique_ptr<SliderAttach> m_lmfQAttach;

    std::unique_ptr<SliderAttach> m_hmfFreqAttach;
    std::unique_ptr<SliderAttach> m_hmfGainAttach;
    std::unique_ptr<SliderAttach> m_hmfQAttach;

    std::unique_ptr<SliderAttach> m_hfFreqAttach;
    std::unique_ptr<SliderAttach> m_hfGainAttach;
    std::unique_ptr<SliderAttach> m_hfQAttach;
    std::unique_ptr<ButtonAttach> m_hfShelfAttach;

    std::unique_ptr<SliderAttach> m_lpfFreqAttach;
    std::unique_ptr<ComboAttach>  m_lpfSlopeAttach;

    // ── Données ───────────────────────────────────────────────────────────────
    juce::AudioProcessorValueTreeState& m_apvts;
    ConsoleAudioProcessor&              m_processor;
    int    m_channelIndex { 0 };
    juce::String m_channelName { "CH 1" };

    // Courbe EQ calculée (magnitude en dB par point)
    std::array<float, kNumCurvePoints> m_curveDb {};

    // Zones calculées dans resized()
    juce::Rectangle<int> m_headerBounds;
    juce::Rectangle<int> m_plotBounds;
    juce::Rectangle<int> m_slidersBounds;

    // ── Helpers ───────────────────────────────────────────────────────────────
    void buildUI();
    void releaseAttachments();
    void rebuildAttachments();

    // Initialise la fenêtre de Hann (appelé une fois dans le constructeur)
    void initHannWindow();

    // Pulls les échantillons du FIFO, fait la FFT si assez de données.
    // Appelé depuis refresh() uniquement (timer, message thread).
    void updateSpectrum();

    // Calcule m_curveDb[] depuis les valeurs des sliders (purement UI).
    void computeCurve();

    // Positions écran des noeuds
    void updateNodePositions();

    // Noeud sous un point (ou -1)
    [[nodiscard]] int findNodeAt(juce::Point<int> pos, int radius = 12) const noexcept;

    // Écrit une valeur dans l'APVTS (message thread)
    void writeParam(const juce::String& paramId, float valueInRange) const;

    // Readout flottant pendant le drag
    [[nodiscard]] juce::String formatReadout(int nodeIdx) const;

    // Conversion coord/freq/gain
    [[nodiscard]] float freqToX(float freqHz) const noexcept;
    [[nodiscard]] float xToFreq(float x) const noexcept;
    [[nodiscard]] float gainToY(float gainDb) const noexcept;
    [[nodiscard]] float yToGain(float y) const noexcept;

    // Conversion freq bin FFT -> X écran (pour le dessin du spectre)
    [[nodiscard]] float binToX(int bin) const noexcept;

    // Butterworth Q pour HPF/LPF 24dB (2 sections cascadées Butterworth 4e ordre)
    static constexpr float kButterQ1 = 0.5412f; // 1er biquad
    static constexpr float kButterQ2 = 1.3066f; // 2ème biquad

    // Q par défaut pour les shelves (pente -3dB/oct RBJ)
    static constexpr float kShelfQ = 0.707f;

    // Dessin des sous-zones
    void paintSpectrumOverlay(juce::Graphics& g) const;
    void paintEqCurve(juce::Graphics& g) const;
    void paintNodes(juce::Graphics& g) const;
    void paintGridAndAxes(juce::Graphics& g) const;
    void paintSlidersZone(juce::Graphics& g) const;
    void paintReadout(juce::Graphics& g) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EqEditorComponent)
};

} // namespace mixme::console
