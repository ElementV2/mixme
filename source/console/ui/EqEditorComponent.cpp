#include "EqEditorComponent.h"
#include "../ConsoleProcessor.h"

// =============================================================================
// EqEditorComponent.cpp — EQ PRO 6 étages + analyseur de spectre.
//
// FFT : juce::dsp::FFT taille 2048, fenêtre de Hann, magnitude en dB,
//       lissage temporel 0.5. Calcul dans updateSpectrum() (timer, message
//       thread), JAMAIS dans paint(). Buffer pré-alloué. Lock-free.
//
// Courbe EQ : 6 Biquad locaux (instances UI) configurés identiquement au DSP.
//   HPF : 0 (off), 1 section (12dB/oct, Q=0.707), ou 2 sections cascadées
//         (24dB/oct, Q Butterworth kButterQ1=0.5412, kButterQ2=1.3066).
//   LF  : setPeaking (bell) ou setLowShelf (shelf) selon toggle kChEqLfShelf.
//   LMF : setPeaking toujours.
//   HMF : setPeaking toujours.
//   HF  : setPeaking (bell) ou setHighShelf (shelf) selon toggle kChEqHfShelf.
//   LPF : symétrique HPF avec setLowpass.
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

// ── Helpers locaux ─────────────────────────────────────────────────────────────
namespace {

    juce::String fmtFreq(float hz)
    {
        if (hz >= 1000.0f)
            return juce::String(hz / 1000.0f, 2) + " kHz";
        return juce::String(static_cast<int>(hz)) + " Hz";
    }

    juce::String fmtGain(float db)
    {
        return (db >= 0.0f ? "+" : "") + juce::String(db, 1) + " dB";
    }

    // Configure un slider "boule EQ" (style "eqslider", pas de textbox).
    void setupEqSlider(juce::Slider& s, juce::Colour bandColour,
                       double rMin, double rMax, double step,
                       std::function<void()> onChange)
    {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        s.setRange(rMin, rMax, step);
        s.setComponentID("eqslider");
        s.setColour(juce::Slider::thumbColourId,      bandColour);
        s.setColour(juce::Slider::trackColourId,      juce::Colour(0xFF2A3A25));
        s.setColour(juce::Slider::backgroundColourId, juce::Colour(0xFF141B12));
        s.onValueChange = std::move(onChange);
    }

    // Configure un label de bande (texte coloré, fond transparent, police 9.5 bold).
    void setupBandLabel(juce::Label& lbl, const char* text, juce::Colour col,
                        juce::Component& parent)
    {
        lbl.setText(text, juce::dontSendNotification);
        lbl.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 9.5f,
                               juce::Font::bold));
        lbl.setColour(juce::Label::textColourId,       col.brighter(0.15f));
        lbl.setColour(juce::Label::backgroundColourId, juce::Colour(0x00000000));
        lbl.setJustificationType(juce::Justification::centredLeft);
        parent.addAndMakeVisible(lbl);
    }

    // Style compact d'un ComboBox slope (Off / 12 / 24)
    void setupSlopeCombo(juce::ComboBox& cb, juce::Colour bandColour,
                         std::function<void()> onChange)
    {
        cb.addItem("Off", 1);
        cb.addItem("12dB", 2);
        cb.addItem("24dB", 3);
        cb.setSelectedId(1, juce::dontSendNotification);
        cb.setComponentID("eqslope");
        cb.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xFF141B12));
        cb.setColour(juce::ComboBox::textColourId,       bandColour.brighter(0.15f));
        cb.setColour(juce::ComboBox::outlineColourId,    juce::Colour(0xFF26331F));
        cb.setColour(juce::ComboBox::arrowColourId,      bandColour);
        cb.onChange = std::move(onChange);
    }

    // Style d'un toggle Shelf (bell/shelf)
    void setupShelfToggle(juce::TextButton& btn, juce::Colour bandColour,
                          juce::Component& parent,
                          std::function<void()> onChange)
    {
        btn.setButtonText("shelf");
        btn.setComponentID("eqshelf");
        btn.setClickingTogglesState(true);
        btn.setColour(juce::TextButton::buttonColourId,
                      juce::Colour(0xFF141B12));
        btn.setColour(juce::TextButton::buttonOnColourId,
                      bandColour.withAlpha(0.6f));
        btn.setColour(juce::TextButton::textColourOffId,
                      bandColour.withAlpha(0.7f));
        btn.setColour(juce::TextButton::textColourOnId,
                      juce::Colour(0xFFFFFFFF));
        btn.onClick = std::move(onChange);
        parent.addAndMakeVisible(btn);
    }

} // namespace anon

// =============================================================================
// Constructeur
// =============================================================================
EqEditorComponent::EqEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                                     ConsoleAudioProcessor& processor)
    : m_apvts(apvts)
    , m_processor(processor)
    , m_fft(kFftOrder)
{
    // Initialise les descripteurs de noeuds (ordre = étages gauche -> droite)
    m_nodes[0] = { BandId::Hpf, juce::Colour(kColorHpf), false, false, true,  false };
    m_nodes[1] = { BandId::Lf,  juce::Colour(kColorLf),  true,  true,  false, true  };
    m_nodes[2] = { BandId::Lmf, juce::Colour(kColorLmf), true,  true,  false, false };
    m_nodes[3] = { BandId::Hmf, juce::Colour(kColorHmf), true,  true,  false, false };
    m_nodes[4] = { BandId::Hf,  juce::Colour(kColorHf),  true,  true,  false, true  };
    m_nodes[5] = { BandId::Lpf, juce::Colour(kColorLpf), false, false, true,  false };

    initHannWindow();
    m_spectrumDb.fill(kSpecDbMin);

    buildUI();
    rebuildAttachments();
}

// =============================================================================
// Destructeur
// =============================================================================
EqEditorComponent::~EqEditorComponent()
{
    releaseAttachments();
}

// =============================================================================
// initHannWindow — précalcule la fenêtre de Hann (appelé une fois)
// =============================================================================
void EqEditorComponent::initHannWindow()
{
    for (int i = 0; i < kFftSize; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(kFftSize - 1);
        m_hannWindow[static_cast<std::size_t>(i)] = 0.5f * (1.0f - std::cos(2.0f * 3.14159265f * t));
    }
}

// =============================================================================
// buildUI — crée tous les sous-composants (une seule fois dans le constructeur)
// =============================================================================
void EqEditorComponent::buildUI()
{
    const juce::Colour colHpf { kColorHpf };
    const juce::Colour colLf  { kColorLf  };
    const juce::Colour colLmf { kColorLmf };
    const juce::Colour colHmf { kColorHmf };
    const juce::Colour colHf  { kColorHf  };
    const juce::Colour colLpf { kColorLpf };

    auto onChange = [this]() { computeCurve(); repaint(); };

    // ── HPF ──────────────────────────────────────────────────────────────────
    setupEqSlider(m_hpfFreqSlider, colHpf, 20.0, 20000.0, 1.0, onChange);
    addAndMakeVisible(m_hpfFreqSlider);
    setupSlopeCombo(m_hpfSlopeCombo, colHpf, onChange);
    addAndMakeVisible(m_hpfSlopeCombo);

    // ── LF ───────────────────────────────────────────────────────────────────
    setupEqSlider(m_lfFreqSlider, colLf,  20.0,  20000.0, 1.0, onChange);
    addAndMakeVisible(m_lfFreqSlider);
    setupEqSlider(m_lfGainSlider, colLf, -18.0,  18.0,   0.1, onChange);
    addAndMakeVisible(m_lfGainSlider);
    setupEqSlider(m_lfQSlider,    colLf,   0.3,   8.0,  0.01, onChange);
    addAndMakeVisible(m_lfQSlider);
    setupShelfToggle(m_lfShelfBtn, colLf, *this, onChange);

    // ── LMF ──────────────────────────────────────────────────────────────────
    setupEqSlider(m_lmfFreqSlider, colLmf, 20.0,  20000.0, 1.0, onChange);
    addAndMakeVisible(m_lmfFreqSlider);
    setupEqSlider(m_lmfGainSlider, colLmf, -18.0,   18.0,  0.1, onChange);
    addAndMakeVisible(m_lmfGainSlider);
    setupEqSlider(m_lmfQSlider,    colLmf,   0.3,    8.0, 0.01, onChange);
    addAndMakeVisible(m_lmfQSlider);

    // ── HMF ──────────────────────────────────────────────────────────────────
    setupEqSlider(m_hmfFreqSlider, colHmf,  20.0, 20000.0, 1.0, onChange);
    addAndMakeVisible(m_hmfFreqSlider);
    setupEqSlider(m_hmfGainSlider, colHmf,  -18.0,   18.0,  0.1, onChange);
    addAndMakeVisible(m_hmfGainSlider);
    setupEqSlider(m_hmfQSlider,    colHmf,    0.3,    8.0, 0.01, onChange);
    addAndMakeVisible(m_hmfQSlider);

    // ── HF ───────────────────────────────────────────────────────────────────
    setupEqSlider(m_hfFreqSlider, colHf, 20.0, 20000.0, 1.0, onChange);
    addAndMakeVisible(m_hfFreqSlider);
    setupEqSlider(m_hfGainSlider, colHf,  -18.0,   18.0,  0.1, onChange);
    addAndMakeVisible(m_hfGainSlider);
    setupEqSlider(m_hfQSlider,    colHf,    0.3,    8.0, 0.01, onChange);
    addAndMakeVisible(m_hfQSlider);
    setupShelfToggle(m_hfShelfBtn, colHf, *this, onChange);

    // ── LPF ──────────────────────────────────────────────────────────────────
    setupEqSlider(m_lpfFreqSlider, colLpf, 20.0, 20000.0, 1.0, onChange);
    addAndMakeVisible(m_lpfFreqSlider);
    setupSlopeCombo(m_lpfSlopeCombo, colLpf, onChange);
    addAndMakeVisible(m_lpfSlopeCombo);

    // ── Labels de bande ───────────────────────────────────────────────────────
    setupBandLabel(m_lblHpf,  "HPF",  colHpf, *this);
    setupBandLabel(m_lblLf,   "LF",   colLf,  *this);
    setupBandLabel(m_lblLmf,  "LMF",  colLmf, *this);
    setupBandLabel(m_lblHmf,  "HMF",  colHmf, *this);
    setupBandLabel(m_lblHf,   "HF",   colHf,  *this);
    setupBandLabel(m_lblLpf,  "LPF",  colLpf, *this);

    // ── EQ ON ────────────────────────────────────────────────────────────────
    m_eqOnButton.setButtonText("EQ ON");
    m_eqOnButton.setComponentID("automixon");
    m_eqOnButton.setClickingTogglesState(true);
    addAndMakeVisible(m_eqOnButton);
}

// =============================================================================
// setChannel — rebind vers le canal ch
// =============================================================================
void EqEditorComponent::setChannel(int ch)
{
    m_channelIndex = ch;
    m_channelName  = "CH " + juce::String(ch + 1) + "  —  EQ";

    // Signale au processor de pousser les échantillons du nouveau canal
    m_processor.setAnalyzerChannel(ch);

    // Remet le spectre à zéro (ancienne voie)
    m_spectrumDb.fill(kSpecDbMin);
    m_fftInputFill = 0;

    releaseAttachments();
    rebuildAttachments();
    computeCurve();
    updateNodePositions();
    repaint();
}

// =============================================================================
// refresh — appelé par le timer ~30 Hz
// =============================================================================
void EqEditorComponent::refresh()
{
    updateSpectrum(); // pulls FIFO + FFT si assez de données
    computeCurve();   // recalcule la courbe EQ
    updateNodePositions();
    repaint();
}

// =============================================================================
// releaseAttachments
// =============================================================================
void EqEditorComponent::releaseAttachments()
{
    m_eqOnAttach.reset();
    m_hpfFreqAttach.reset();
    m_hpfSlopeAttach.reset();
    m_lfFreqAttach.reset();
    m_lfGainAttach.reset();
    m_lfQAttach.reset();
    m_lfShelfAttach.reset();
    m_lmfFreqAttach.reset();
    m_lmfGainAttach.reset();
    m_lmfQAttach.reset();
    m_hmfFreqAttach.reset();
    m_hmfGainAttach.reset();
    m_hmfQAttach.reset();
    m_hfFreqAttach.reset();
    m_hfGainAttach.reset();
    m_hfQAttach.reset();
    m_hfShelfAttach.reset();
    m_lpfFreqAttach.reset();
    m_lpfSlopeAttach.reset();
}

// =============================================================================
// rebuildAttachments — crée les attachments pour m_channelIndex
// =============================================================================
void EqEditorComponent::rebuildAttachments()
{
    const int ch = m_channelIndex;

    m_eqOnAttach      = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChEqOn),       m_eqOnButton);

    m_hpfFreqAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHpfFreq),  m_hpfFreqSlider);
    m_hpfSlopeAttach  = std::make_unique<ComboAttach> (m_apvts, chParam(ch, kChEqHpfSlope), m_hpfSlopeCombo);

    m_lfFreqAttach    = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLfFreq),   m_lfFreqSlider);
    m_lfGainAttach    = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLfGain),   m_lfGainSlider);
    m_lfQAttach       = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLfQ),      m_lfQSlider);
    m_lfShelfAttach   = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChEqLfShelf),  m_lfShelfBtn);

    m_lmfFreqAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLmfFreq),  m_lmfFreqSlider);
    m_lmfGainAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLmfGain),  m_lmfGainSlider);
    m_lmfQAttach      = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLmfQ),     m_lmfQSlider);

    m_hmfFreqAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHmfFreq),  m_hmfFreqSlider);
    m_hmfGainAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHmfGain),  m_hmfGainSlider);
    m_hmfQAttach      = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHmfQ),     m_hmfQSlider);

    m_hfFreqAttach    = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHfFreq),   m_hfFreqSlider);
    m_hfGainAttach    = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHfGain),   m_hfGainSlider);
    m_hfQAttach       = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqHfQ),      m_hfQSlider);
    m_hfShelfAttach   = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChEqHfShelf),  m_hfShelfBtn);

    m_lpfFreqAttach   = std::make_unique<SliderAttach>(m_apvts, chParam(ch, kChEqLpfFreq),  m_lpfFreqSlider);
    m_lpfSlopeAttach  = std::make_unique<ComboAttach> (m_apvts, chParam(ch, kChEqLpfSlope), m_lpfSlopeCombo);
}

// =============================================================================
// updateSpectrum — pulls FIFO, accumule, FFT si assez de données.
//   Appelé depuis refresh() (timer, message thread). Jamais depuis paint().
//   Entièrement sur buffer pré-alloués. Pas d'alloc, pas de lock.
// =============================================================================
void EqEditorComponent::updateSpectrum()
{
    // Pull des échantillons du FIFO du processor
    const int maxPull = static_cast<int>(m_pullBuf.size());
    const int pulled = m_processor.pullSpectrumSamples(m_pullBuf.data(), maxPull);
    if (pulled <= 0) return;

    // Accumule dans le buffer FFT d'entrée
    int srcPos = 0;
    while (srcPos < pulled)
    {
        const int remaining = kFftSize - m_fftInputFill;
        const int toCopy    = juce::jmin(remaining, pulled - srcPos);
        for (int i = 0; i < toCopy; ++i)
            m_fftInputBuf[static_cast<std::size_t>(m_fftInputFill + i)] = m_pullBuf[static_cast<std::size_t>(srcPos + i)];
        m_fftInputFill += toCopy;
        srcPos += toCopy;

        if (m_fftInputFill >= kFftSize)
        {
            // Buffer plein : applique la fenêtre + FFT
            for (int i = 0; i < kFftSize; ++i)
            {
                const auto idx = static_cast<std::size_t>(i);
                m_fftWorkBuf[idx * 2]     = m_fftInputBuf[idx] * m_hannWindow[idx];
                m_fftWorkBuf[idx * 2 + 1] = 0.0f;
            }
            m_fft.performFrequencyOnlyForwardTransform(m_fftWorkBuf.data(), true);

            // Magnitude en dB + lissage temporel
            const float normFactor = 1.0f / static_cast<float>(kFftSize);
            for (int i = 0; i < kFftSize / 2; ++i)
            {
                const auto idx = static_cast<std::size_t>(i);
                const float mag = m_fftWorkBuf[idx] * normFactor;
                const float db  = (mag > 1e-6f)
                                  ? 20.0f * std::log10(mag)
                                  : kSpecDbMin;
                const float clamped = juce::jlimit(kSpecDbMin, kSpecDbMax, db);
                // Lissage exponentiel
                m_spectrumDb[idx] = m_spectrumDb[idx] * kSpecSmooth
                                  + clamped * (1.0f - kSpecSmooth);
            }

            // Décalage de 50 % (overlap) : les derniers kFftSize/2 samples restent
            const int half = kFftSize / 2;
            for (int i = 0; i < half; ++i)
                m_fftInputBuf[static_cast<std::size_t>(i)] = m_fftInputBuf[static_cast<std::size_t>(half + i)];
            m_fftInputFill = half;
        }
    }
}

// =============================================================================
// computeCurve — calcule m_curveDb[] depuis les valeurs courantes des sliders.
//   Instancie 8 Biquad locaux (UI uniquement, pas les DSP), sans alloc.
// =============================================================================
void EqEditorComponent::computeCurve()
{
    if (m_plotBounds.isEmpty()) return;

    const float sr = kDisplayRate;

    // Lit les valeurs courantes (synchronisées via attachments)
    const float hpfFreq  = static_cast<float>(m_hpfFreqSlider.getValue());
    const int   hpfSlope = m_hpfSlopeCombo.getSelectedId() - 1; // 0=off,1=12,2=24

    const float lfFreq  = static_cast<float>(m_lfFreqSlider.getValue());
    const float lfGain  = static_cast<float>(m_lfGainSlider.getValue());
    const float lfQ     = static_cast<float>(m_lfQSlider.getValue());
    const bool  lfShelf = m_lfShelfBtn.getToggleState();

    const float lmfFreq = static_cast<float>(m_lmfFreqSlider.getValue());
    const float lmfGain = static_cast<float>(m_lmfGainSlider.getValue());
    const float lmfQ    = static_cast<float>(m_lmfQSlider.getValue());

    const float hmfFreq = static_cast<float>(m_hmfFreqSlider.getValue());
    const float hmfGain = static_cast<float>(m_hmfGainSlider.getValue());
    const float hmfQ    = static_cast<float>(m_hmfQSlider.getValue());

    const float hfFreq  = static_cast<float>(m_hfFreqSlider.getValue());
    const float hfGain  = static_cast<float>(m_hfGainSlider.getValue());
    const float hfQ     = static_cast<float>(m_hfQSlider.getValue());
    const bool  hfShelf = m_hfShelfBtn.getToggleState();

    const float lpfFreq  = static_cast<float>(m_lpfFreqSlider.getValue());
    const int   lpfSlope = m_lpfSlopeCombo.getSelectedId() - 1; // 0=off,1=12,2=24

    // Instancie jusqu'à 8 Biquad locaux (stack, pas de heap)
    // HPF : 0, 1 ou 2 biquads cascadés
    dsp::Biquad bHpf1, bHpf2;
    if (hpfSlope == 1)
        bHpf1.setHighpass(juce::jlimit(kFreqMin, kFreqMax, hpfFreq), 0.707f, sr);
    else if (hpfSlope == 2)
    {
        bHpf1.setHighpass(juce::jlimit(kFreqMin, kFreqMax, hpfFreq), kButterQ1, sr);
        bHpf2.setHighpass(juce::jlimit(kFreqMin, kFreqMax, hpfFreq), kButterQ2, sr);
    }

    // LF
    dsp::Biquad bLf;
    const float lfFreqC = juce::jlimit(kFreqMin, kFreqMax, lfFreq);
    const float lfQc    = juce::jlimit(0.3f,   8.0f,    lfQ);
    if (lfShelf)
        bLf.setLowShelf(lfFreqC,  lfGain,  kShelfQ, sr);
    else
        bLf.setPeaking(lfFreqC,   lfGain,  lfQc,    sr);

    // LMF
    dsp::Biquad bLmf;
    bLmf.setPeaking(juce::jlimit(kFreqMin, kFreqMax, lmfFreq),
                    lmfGain,
                    juce::jlimit(0.3f, 8.0f, lmfQ), sr);

    // HMF
    dsp::Biquad bHmf;
    bHmf.setPeaking(juce::jlimit(kFreqMin, kFreqMax, hmfFreq),
                    hmfGain,
                    juce::jlimit(0.3f, 8.0f, hmfQ), sr);

    // HF
    dsp::Biquad bHf;
    const float hfFreqC = juce::jlimit(kFreqMin, kFreqMax, hfFreq);
    const float hfQc    = juce::jlimit(0.3f,    8.0f,     hfQ);
    if (hfShelf)
        bHf.setHighShelf(hfFreqC, hfGain, kShelfQ, sr);
    else
        bHf.setPeaking  (hfFreqC, hfGain, hfQc,    sr);

    // LPF : 0, 1 ou 2 biquads cascadés
    dsp::Biquad bLpf1, bLpf2;
    if (lpfSlope == 1)
        bLpf1.setLowpass(juce::jlimit(kFreqMin, kFreqMax, lpfFreq), 0.707f, sr);
    else if (lpfSlope == 2)
    {
        bLpf1.setLowpass(juce::jlimit(kFreqMin, kFreqMax, lpfFreq), kButterQ1, sr);
        bLpf2.setLowpass(juce::jlimit(kFreqMin, kFreqMax, lpfFreq), kButterQ2, sr);
    }

    // Calcule la magnitude combinée sur kNumCurvePoints points log
    for (int i = 0; i < kNumCurvePoints; ++i)
    {
        const float t    = static_cast<float>(i) / static_cast<float>(kNumCurvePoints - 1);
        const float freq = kFreqMin * static_cast<float>(std::pow(static_cast<double>(kFreqMax / kFreqMin), static_cast<double>(t)));
        const double fHz = static_cast<double>(freq);
        const double srD = static_cast<double>(sr);

        double db = 0.0;

        // HPF (somme en dB = cascade des biquads)
        if (hpfSlope >= 1)
        {
            db += bHpf1.magnitudeDb(fHz, srD);
            if (hpfSlope == 2)
                db += bHpf2.magnitudeDb(fHz, srD);
        }

        db += bLf.magnitudeDb(fHz, srD);
        db += bLmf.magnitudeDb(fHz, srD);
        db += bHmf.magnitudeDb(fHz, srD);
        db += bHf.magnitudeDb(fHz, srD);

        // LPF
        if (lpfSlope >= 1)
        {
            db += bLpf1.magnitudeDb(fHz, srD);
            if (lpfSlope == 2)
                db += bLpf2.magnitudeDb(fHz, srD);
        }

        m_curveDb[static_cast<std::size_t>(i)] = static_cast<float>(juce::jlimit(-60.0, 40.0, db));
    }
}

// =============================================================================
// updateNodePositions — met à jour les coordonnées écran des 6 noeuds
// =============================================================================
void EqEditorComponent::updateNodePositions()
{
    if (m_plotBounds.isEmpty()) return;

    // HPF : positionné à (hpfFreq, 0 dB)
    m_nodes[0].posScreen = { freqToX(static_cast<float>(m_hpfFreqSlider.getValue())), gainToY(0.0f) };

    // LF
    m_nodes[1].posScreen = { freqToX(static_cast<float>(m_lfFreqSlider.getValue())),
                              gainToY(static_cast<float>(m_lfGainSlider.getValue())) };

    // LMF
    m_nodes[2].posScreen = { freqToX(static_cast<float>(m_lmfFreqSlider.getValue())),
                              gainToY(static_cast<float>(m_lmfGainSlider.getValue())) };

    // HMF
    m_nodes[3].posScreen = { freqToX(static_cast<float>(m_hmfFreqSlider.getValue())),
                              gainToY(static_cast<float>(m_hmfGainSlider.getValue())) };

    // HF
    m_nodes[4].posScreen = { freqToX(static_cast<float>(m_hfFreqSlider.getValue())),
                              gainToY(static_cast<float>(m_hfGainSlider.getValue())) };

    // LPF : positionné à (lpfFreq, 0 dB)
    m_nodes[5].posScreen = { freqToX(static_cast<float>(m_lpfFreqSlider.getValue())), gainToY(0.0f) };
}

// =============================================================================
// Conversions coordonnées ↔ valeurs
// =============================================================================
float EqEditorComponent::freqToX(float freqHz) const noexcept
{
    if (m_plotBounds.isEmpty()) return 0.0f;
    const float logMin = std::log10(kFreqMin);
    const float logMax = std::log10(kFreqMax);
    const float logF   = std::log10(juce::jlimit(kFreqMin, kFreqMax, freqHz));
    const float t = (logF - logMin) / (logMax - logMin);
    return static_cast<float>(m_plotBounds.getX()) + t * static_cast<float>(m_plotBounds.getWidth());
}

float EqEditorComponent::xToFreq(float x) const noexcept
{
    if (m_plotBounds.isEmpty()) return kFreqMin;
    const float logMin = std::log10(kFreqMin);
    const float logMax = std::log10(kFreqMax);
    const float t = (x - static_cast<float>(m_plotBounds.getX())) / static_cast<float>(m_plotBounds.getWidth());
    const float logF = logMin + juce::jlimit(0.0f, 1.0f, t) * (logMax - logMin);
    return std::pow(10.0f, logF);
}

float EqEditorComponent::gainToY(float gainDb) const noexcept
{
    if (m_plotBounds.isEmpty()) return 0.0f;
    const float t = (gainDb - kGainMin) / (kGainMax - kGainMin);
    return static_cast<float>(m_plotBounds.getBottom()) - t * static_cast<float>(m_plotBounds.getHeight());
}

float EqEditorComponent::yToGain(float y) const noexcept
{
    if (m_plotBounds.isEmpty()) return 0.0f;
    const float t = (static_cast<float>(m_plotBounds.getBottom()) - y) / static_cast<float>(m_plotBounds.getHeight());
    return kGainMin + juce::jlimit(0.0f, 1.0f, t) * (kGainMax - kGainMin);
}

float EqEditorComponent::binToX(int bin) const noexcept
{
    // Fréquence du bin FFT : bin * sampleRate / kFftSize
    // On utilise SR fictif 48000 pour la cohérence avec le spectre
    const float freq = static_cast<float>(bin) * kDisplayRate / static_cast<float>(kFftSize);
    return freqToX(freq);
}

// =============================================================================
// findNodeAt
// =============================================================================
int EqEditorComponent::findNodeAt(juce::Point<int> pos, int radius) const noexcept
{
    for (int i = kNumBands - 1; i >= 0; --i)
    {
        const auto& n = m_nodes[static_cast<std::size_t>(i)];
        const float dx = static_cast<float>(pos.x) - n.posScreen.x;
        const float dy = static_cast<float>(pos.y) - n.posScreen.y;
        if (dx * dx + dy * dy <= static_cast<float>(radius * radius))
            return i;
    }
    return -1;
}

// =============================================================================
// writeParam — écrit une valeur (dans la plage paramètre) via setValueNotifyingHost
// =============================================================================
void EqEditorComponent::writeParam(const juce::String& paramId, float valueInRange) const
{
    if (auto* param = m_apvts.getParameter(paramId))
    {
        const float norm = param->convertTo0to1(valueInRange);
        param->setValueNotifyingHost(norm);
    }
}

// =============================================================================
// formatReadout — texte du readout flottant pendant le drag
// =============================================================================
juce::String EqEditorComponent::formatReadout(int nodeIdx) const
{
    if (nodeIdx < 0 || nodeIdx >= kNumBands) return {};
    switch (m_nodes[static_cast<std::size_t>(nodeIdx)].id)
    {
        case BandId::Hpf:
            return "HPF  " + fmtFreq(static_cast<float>(m_hpfFreqSlider.getValue()));
        case BandId::Lf:
            return "LF  " + fmtFreq(static_cast<float>(m_lfFreqSlider.getValue()))
                   + "  " + fmtGain(static_cast<float>(m_lfGainSlider.getValue()))
                   + "  Q " + juce::String(static_cast<float>(m_lfQSlider.getValue()), 2);
        case BandId::Lmf:
            return "LMF  " + fmtFreq(static_cast<float>(m_lmfFreqSlider.getValue()))
                   + "  " + fmtGain(static_cast<float>(m_lmfGainSlider.getValue()))
                   + "  Q " + juce::String(static_cast<float>(m_lmfQSlider.getValue()), 2);
        case BandId::Hmf:
            return "HMF  " + fmtFreq(static_cast<float>(m_hmfFreqSlider.getValue()))
                   + "  " + fmtGain(static_cast<float>(m_hmfGainSlider.getValue()))
                   + "  Q " + juce::String(static_cast<float>(m_hmfQSlider.getValue()), 2);
        case BandId::Hf:
            return "HF  " + fmtFreq(static_cast<float>(m_hfFreqSlider.getValue()))
                   + "  " + fmtGain(static_cast<float>(m_hfGainSlider.getValue()))
                   + "  Q " + juce::String(static_cast<float>(m_hfQSlider.getValue()), 2);
        case BandId::Lpf:
            return "LPF  " + fmtFreq(static_cast<float>(m_lpfFreqSlider.getValue()));
        default: return {};
    }
}

// =============================================================================
// Interactions souris
// =============================================================================
void EqEditorComponent::mouseDown(const juce::MouseEvent& e)
{
    m_dragNodeIdx = findNodeAt(e.getPosition());
    if (m_dragNodeIdx >= 0)
    {
        m_dragStartPos  = e.getPosition();
        const auto& n   = m_nodes[static_cast<std::size_t>(m_dragNodeIdx)];
        m_dragStartFreq = xToFreq(n.posScreen.x);
        m_dragStartGain = n.hasGain ? yToGain(n.posScreen.y) : 0.0f;
    }
}

void EqEditorComponent::mouseDrag(const juce::MouseEvent& e)
{
    if (m_dragNodeIdx < 0) return;

    const int ch = m_channelIndex;
    const auto& node = m_nodes[static_cast<std::size_t>(m_dragNodeIdx)];
    const juce::Point<float> pt = e.position;
    const float newFreq = juce::jlimit(kFreqMin, kFreqMax, xToFreq(pt.x));

    switch (node.id)
    {
        case BandId::Hpf:
            writeParam(chParam(ch, kChEqHpfFreq), newFreq);
            break;
        case BandId::Lf:
            writeParam(chParam(ch, kChEqLfFreq), newFreq);
            writeParam(chParam(ch, kChEqLfGain),
                       juce::jlimit(-18.0f, 18.0f, yToGain(pt.y)));
            break;
        case BandId::Lmf:
            writeParam(chParam(ch, kChEqLmfFreq), newFreq);
            writeParam(chParam(ch, kChEqLmfGain),
                       juce::jlimit(-18.0f, 18.0f, yToGain(pt.y)));
            break;
        case BandId::Hmf:
            writeParam(chParam(ch, kChEqHmfFreq), newFreq);
            writeParam(chParam(ch, kChEqHmfGain),
                       juce::jlimit(-18.0f, 18.0f, yToGain(pt.y)));
            break;
        case BandId::Hf:
            writeParam(chParam(ch, kChEqHfFreq), newFreq);
            writeParam(chParam(ch, kChEqHfGain),
                       juce::jlimit(-18.0f, 18.0f, yToGain(pt.y)));
            break;
        case BandId::Lpf:
            writeParam(chParam(ch, kChEqLpfFreq), newFreq);
            break;
        default: break;
    }
}

void EqEditorComponent::mouseUp(const juce::MouseEvent&)
{
    m_dragNodeIdx = -1;
    repaint();
}

void EqEditorComponent::mouseWheelMove(const juce::MouseEvent& e,
                                        const juce::MouseWheelDetails& wheel)
{
    const int idx = findNodeAt(e.getPosition(), 16);
    if (idx < 0) return;

    const int ch = m_channelIndex;
    const auto& node = m_nodes[static_cast<std::size_t>(idx)];
    if (!node.hasQ) return;

    const float delta = wheel.deltaY * 0.3f;
    const int ch_int = ch;

    switch (node.id)
    {
        case BandId::Lf:
            writeParam(chParam(ch_int, kChEqLfQ),
                       juce::jlimit(0.3f, 8.0f, static_cast<float>(m_lfQSlider.getValue()) + delta));
            break;
        case BandId::Lmf:
            writeParam(chParam(ch_int, kChEqLmfQ),
                       juce::jlimit(0.3f, 8.0f, static_cast<float>(m_lmfQSlider.getValue()) + delta));
            break;
        case BandId::Hmf:
            writeParam(chParam(ch_int, kChEqHmfQ),
                       juce::jlimit(0.3f, 8.0f, static_cast<float>(m_hmfQSlider.getValue()) + delta));
            break;
        case BandId::Hf:
            writeParam(chParam(ch_int, kChEqHfQ),
                       juce::jlimit(0.3f, 8.0f, static_cast<float>(m_hfQSlider.getValue()) + delta));
            break;
        default: break;
    }
}

void EqEditorComponent::mouseDoubleClick(const juce::MouseEvent& e)
{
    // Double-clic sur un noeud HPF ou LPF : cycle du slope (Off->12->24->Off)
    const int idx = findNodeAt(e.getPosition());
    if (idx < 0) return;

    const int ch = m_channelIndex;
    const auto& node = m_nodes[static_cast<std::size_t>(idx)];
    if (!node.hasSlopeSel) return;

    if (node.id == BandId::Hpf)
    {
        const int cur = m_hpfSlopeCombo.getSelectedId() - 1; // 0/1/2
        const int next = (cur + 1) % 3;
        writeParam(chParam(ch, kChEqHpfSlope), static_cast<float>(next));
    }
    else if (node.id == BandId::Lpf)
    {
        const int cur = m_lpfSlopeCombo.getSelectedId() - 1;
        const int next = (cur + 1) % 3;
        writeParam(chParam(ch, kChEqLpfSlope), static_cast<float>(next));
    }
}

// =============================================================================
// paint — composition : fond + grille + spectre + courbe + noeuds + readout
// =============================================================================
void EqEditorComponent::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds();

    // Fond général : vert-noir très sombre
    g.setColour(juce::Colour(0xFF0D1310));
    g.fillRoundedRectangle(bounds.toFloat(), 6.0f);

    // ── Entête compact ────────────────────────────────────────────────────────
    {
        const auto hb = m_headerBounds.toFloat();
        g.setColour(juce::Colour(0xFF121A16));
        g.fillRoundedRectangle(hb, 5.0f);
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
        g.drawLine(hb.getX() + 6.0f, hb.getBottom(),
                   hb.getRight() - 6.0f, hb.getBottom(), 1.0f);
        static const juce::Font fontHeader (juce::Font::getDefaultSansSerifFontName(), 15.0f, juce::Font::bold);
        g.setFont(fontHeader);
        g.setColour(juce::Colour(0xFFCFE9BF));
        g.drawText(m_channelName,
                   m_headerBounds.getX() + 10, m_headerBounds.getY(),
                   m_headerBounds.getWidth() - 80, m_headerBounds.getHeight(),
                   juce::Justification::centredLeft, true);
    }

    if (m_plotBounds.isEmpty()) return;

    // ── Zone graphe : fond ────────────────────────────────────────────────────
    const auto pb = m_plotBounds.toFloat();
    {
        juce::ColourGradient plotBg(juce::Colour(0xFF0B140A), pb.getX(), pb.getY(),
                                    juce::Colour(0xFF070E07), pb.getX(), pb.getBottom(), false);
        g.setGradientFill(plotBg);
        g.fillRect(pb);
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
        g.drawRect(pb, 1.0f);
    }

    // ── Grille + axes ─────────────────────────────────────────────────────────
    paintGridAndAxes(g);

    // ── Analyseur de spectre (semi-transparent, DERRIÈRE la courbe EQ) ────────
    paintSpectrumOverlay(g);

    // ── Courbe EQ (par-dessus le spectre) ─────────────────────────────────────
    paintEqCurve(g);

    // ── Noeuds draggables ─────────────────────────────────────────────────────
    paintNodes(g);

    // ── Zone sliders basse : fond + séparateurs + readouts ───────────────────
    paintSlidersZone(g);

    // ── Readout flottant pendant le drag ──────────────────────────────────────
    paintReadout(g);
}

// =============================================================================
// paintGridAndAxes — grille fréquence + gain + labels
// =============================================================================
void EqEditorComponent::paintGridAndAxes(juce::Graphics& g) const
{
    const auto pb = m_plotBounds.toFloat();
    static const juce::Font fontAxis (juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain);
    g.setFont(fontAxis);

    // Grille fréquences
    static const float kFreqMarkers[] = { 20.0f, 50.0f, 100.0f, 200.0f, 500.0f,
                                          1000.0f, 2000.0f, 5000.0f, 10000.0f, 20000.0f };
    static const char* kFreqLabels[]  = { "20", "50", "100", "200", "500",
                                          "1k", "2k", "5k", "10k", "20k" };
    static const int kNumFreqMarkers = 10;

    for (int i = 0; i < kNumFreqMarkers; ++i)
    {
        const float x = freqToX(kFreqMarkers[i]);
        g.setColour(juce::Colour(0xFF1A2618).withAlpha(0.9f));
        g.drawVerticalLine(static_cast<int>(x), pb.getY(), pb.getBottom());
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        g.drawText(kFreqLabels[i],
                   static_cast<int>(x) - 16, static_cast<int>(pb.getBottom()) + 2, 32, 12,
                   juce::Justification::centred, false);
    }

    // Grille gain
    static const float kGainMarkers[] = { -18.0f, -12.0f, -6.0f, 0.0f, 6.0f, 12.0f, 18.0f };
    static const int kNumGainMarkers = 7;

    for (int i = 0; i < kNumGainMarkers; ++i)
    {
        const float gdb = kGainMarkers[i];
        const float y = gainToY(gdb);
        if (gdb == 0.0f)
        {
            g.setColour(juce::Colour(0xFF253420));
            g.drawHorizontalLine(static_cast<int>(y), pb.getX(), pb.getRight());
        }
        else
        {
            g.setColour(juce::Colour(0xFF182216).withAlpha(0.75f));
            g.drawHorizontalLine(static_cast<int>(y), pb.getX(), pb.getRight());
        }

        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        const juce::String lbl = (gdb > 0 ? "+" : "") + juce::String(static_cast<int>(gdb));
        g.drawText(lbl,
                   m_plotBounds.getX() - kMarginLeft + 2, static_cast<int>(y) - 6,
                   kMarginLeft - 6, 12, juce::Justification::centredRight, false);
    }
}

// =============================================================================
// paintSpectrumOverlay — zone remplie semi-transparente du spectre FFT
// =============================================================================
void EqEditorComponent::paintSpectrumOverlay(juce::Graphics& g) const
{
    if (m_plotBounds.isEmpty()) return;

    const auto pb = m_plotBounds.toFloat();
    // On mappe kSpecDbMin..kSpecDbMax sur la hauteur du graphe.
    // -90 dBFS -> bas du graphe, 0 dBFS -> haut du graphe.
    const float specRangeDb = kSpecDbMax - kSpecDbMin; // 90 dB
    const float graphH = static_cast<float>(m_plotBounds.getHeight());

    // Construction du path du spectre
    juce::Path specPath;
    bool first = true;
    const int numBins = kFftSize / 2;

    for (int bin = 1; bin < numBins; ++bin)
    {
        const float x = binToX(bin);
        if (x < pb.getX() || x > pb.getRight()) continue;

        // Mappe le dB du spectre en Y dans l'espace du graphe EQ.
        // 0 dBFS -> y0dB (ligne 0 dB de l'EQ), -90 dBFS -> bas du graphe.
        const float specDb = m_spectrumDb[static_cast<std::size_t>(bin)];
        const float t = (specDb - kSpecDbMin) / specRangeDb; // 0..1
        const float y = static_cast<float>(m_plotBounds.getBottom()) - t * graphH;

        if (first)
        {
            specPath.startNewSubPath(x, y);
            first = false;
        }
        else
        {
            specPath.lineTo(x, y);
        }
    }

    if (first) return; // aucun bin valide

    // Ferme le path vers le bas pour le remplissage
    juce::Path filled = specPath;
    filled.lineTo(pb.getRight(), pb.getBottom());
    filled.lineTo(pb.getX(), pb.getBottom());
    filled.closeSubPath();

    // Fond semi-transparent vert-gris
    g.setColour(juce::Colour(0x18AACCAA));
    g.fillPath(filled);

    // Contour du spectre : vert-gris translucide
    g.setColour(juce::Colour(0x40AACCAA));
    g.strokePath(specPath, juce::PathStrokeType(1.0f));
}

// =============================================================================
// paintEqCurve — courbe EQ verte vive par-dessus le spectre
// =============================================================================
void EqEditorComponent::paintEqCurve(juce::Graphics& g) const
{
    if (m_plotBounds.isEmpty()) return;
    const auto pb = m_plotBounds.toFloat();

    juce::Path curve;
    bool first = true;
    for (int i = 0; i < kNumCurvePoints; ++i)
    {
        const float t    = static_cast<float>(i) / static_cast<float>(kNumCurvePoints - 1);
        const float freq = kFreqMin * static_cast<float>(std::pow(static_cast<double>(kFreqMax / kFreqMin), static_cast<double>(t)));
        const float x    = freqToX(freq);
        const float y    = gainToY(m_curveDb[static_cast<std::size_t>(i)]);
        if (first) { curve.startNewSubPath(x, y); first = false; }
        else        curve.lineTo(x, y);
    }

    // Remplissage léger sous la courbe
    juce::Path fill = curve;
    fill.lineTo(pb.getRight(), gainToY(0.0f));
    fill.lineTo(pb.getX(),     gainToY(0.0f));
    fill.closeSubPath();
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreen).withAlpha(0.07f));
    g.fillPath(fill);

    // Trait de la courbe : vert vif épais
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright).withAlpha(0.90f));
    g.strokePath(curve, juce::PathStrokeType(2.0f,
                                              juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
}

// =============================================================================
// paintNodes — 6 boules draggables avec labels, halo sur drag
// =============================================================================
void EqEditorComponent::paintNodes(juce::Graphics& g) const
{
    const auto pb = m_plotBounds.toFloat();
    static const char* kLabels[] = { "H", "L", "LM", "HM", "H", "L" };
    // Labels plus descriptifs pour les 6 bandes
    static const char* kBandLabels[] = { "HP", "LF", "LM", "HM", "HF", "LP" };

    for (int i = 0; i < kNumBands; ++i)
    {
        const auto& node = m_nodes[static_cast<std::size_t>(i)];
        const float nx = node.posScreen.x;
        const float ny = node.posScreen.y;

        // Clip léger
        if (nx < pb.getX() - 14.0f || nx > pb.getRight() + 14.0f) continue;
        if (ny < pb.getY() - 14.0f || ny > pb.getBottom() + 14.0f) continue;

        const bool isDragging = (i == m_dragNodeIdx);
        const float r = isDragging ? 11.0f : 9.0f;

        // Halo
        if (isDragging)
        {
            g.setColour(node.colour.withAlpha(0.22f));
            g.fillEllipse(nx - r - 5.0f, ny - r - 5.0f, (r + 5.0f) * 2.0f, (r + 5.0f) * 2.0f);
        }

        // Cercle rempli
        g.setColour(node.colour.withAlpha(isDragging ? 0.95f : 0.80f));
        g.fillEllipse(nx - r, ny - r, r * 2.0f, r * 2.0f);

        // Bord blanc
        g.setColour(juce::Colour(0xFFFFFFFF).withAlpha(isDragging ? 0.90f : 0.55f));
        g.drawEllipse(nx - r, ny - r, r * 2.0f, r * 2.0f, 1.5f);

        // Label dans la boule
        g.setColour(juce::Colour(0xFFFFFFFF));
        static const juce::Font fontNodeNormal (juce::Font::getDefaultSansSerifFontName(), 7.5f, juce::Font::bold);
        static const juce::Font fontNodeDrag   (juce::Font::getDefaultSansSerifFontName(), 8.0f, juce::Font::bold);
        g.setFont(isDragging ? fontNodeDrag : fontNodeNormal);
        g.drawText(kBandLabels[i],
                   static_cast<int>(nx - r), static_cast<int>(ny - r),
                   static_cast<int>(r * 2.0f), static_cast<int>(r * 2.0f),
                   juce::Justification::centred, false);

        juce::ignoreUnused(kLabels[i]);
    }
}

// =============================================================================
// paintSlidersZone — fond sombre de la zone sliders + séparateurs + readouts
// =============================================================================
void EqEditorComponent::paintSlidersZone(juce::Graphics& g) const
{
    if (m_slidersBounds.isEmpty()) return;
    const auto sb = m_slidersBounds.toFloat();

    g.setColour(juce::Colour(0xFF141B12));
    g.fillRoundedRectangle(sb.reduced(1.0f), 4.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(sb.reduced(0.5f), 4.0f, 1.0f);

    // Séparateurs verticaux entre les 6 groupes
    const float sepH = sb.getHeight() * 0.65f;
    const float sepY = sb.getY() + (sb.getHeight() - sepH) * 0.5f;
    g.setColour(juce::Colour(0xFF1E2B18));

    // Position X des séparateurs : entre chaque label de bande consécutif
    const auto drawSep = [&](const juce::Component& lbl)
    {
        const float sx = static_cast<float>(lbl.getX()) - 3.0f;
        g.fillRect(sx, sepY, 1.0f, sepH);
    };
    drawSep(m_lblLf);
    drawSep(m_lblLmf);
    drawSep(m_lblHmf);
    drawSep(m_lblHf);
    drawSep(m_lblLpf);

    // Petits readouts de valeur sous chaque slider
    static const juce::Font fontSliderVal (juce::Font::getDefaultMonospacedFontName(), 8.0f, juce::Font::plain);
    g.setFont(fontSliderVal);
    g.setColour(juce::Colour(0xFF7A9A68));

    auto drawVal = [&](const juce::Slider& s, bool isFreq, bool isQ)
    {
        juce::String val;
        const float v = static_cast<float>(s.getValue());
        if (isFreq)
            val = v >= 1000.0f ? juce::String(v / 1000.0f, 1) + "k" : juce::String(static_cast<int>(v));
        else if (isQ)
            val = "Q" + juce::String(v, 1);
        else
            val = (v >= 0.0f ? "+" : "") + juce::String(v, 1);

        const auto& b = s.getBounds();
        g.drawText(val, b.getRight() - 28, b.getY(), 28, b.getHeight(),
                   juce::Justification::centredRight, false);
    };

    drawVal(m_hpfFreqSlider,  true,  false);
    drawVal(m_lfFreqSlider,   true,  false);
    drawVal(m_lfGainSlider,   false, false);
    drawVal(m_lfQSlider,      false, true);
    drawVal(m_lmfFreqSlider,  true,  false);
    drawVal(m_lmfGainSlider,  false, false);
    drawVal(m_lmfQSlider,     false, true);
    drawVal(m_hmfFreqSlider,  true,  false);
    drawVal(m_hmfGainSlider,  false, false);
    drawVal(m_hmfQSlider,     false, true);
    drawVal(m_hfFreqSlider,   true,  false);
    drawVal(m_hfGainSlider,   false, false);
    drawVal(m_hfQSlider,      false, true);
    drawVal(m_lpfFreqSlider,  true,  false);
}

// =============================================================================
// paintReadout — readout flottant pendant le drag (au-dessus du noeud)
// =============================================================================
void EqEditorComponent::paintReadout(juce::Graphics& g) const
{
    if (m_dragNodeIdx < 0) return;

    const auto& node = m_nodes[static_cast<std::size_t>(m_dragNodeIdx)];
    const float nx = node.posScreen.x;
    const float ny = node.posScreen.y;
    const juce::String readout = formatReadout(m_dragNodeIdx);
    if (readout.isEmpty()) return;

    constexpr int rw = 220, rh = 20;
    int rx = static_cast<int>(nx - rw / 2);
    int ry = static_cast<int>(ny - 34);
    // Défensif : si le graphe est plus étroit que rw (ou plus court que rh),
    // la borne haute pourrait être inférieure à la borne basse → jmax protège.
    const int hiX = juce::jmax(m_plotBounds.getX(), m_plotBounds.getRight() - rw);
    rx = juce::jlimit(m_plotBounds.getX(), hiX, rx);
    const int hiY = juce::jmax(m_plotBounds.getY() + 2, m_plotBounds.getBottom() - rh - 2);
    ry = juce::jlimit(m_plotBounds.getY() + 2, hiY, ry);

    g.setColour(juce::Colour(0xCC0D1A0D));
    g.fillRoundedRectangle(static_cast<float>(rx), static_cast<float>(ry),
                           static_cast<float>(rw), static_cast<float>(rh), 4.0f);
    g.setColour(node.colour.withAlpha(0.65f));
    g.drawRoundedRectangle(static_cast<float>(rx), static_cast<float>(ry),
                           static_cast<float>(rw), static_cast<float>(rh), 4.0f, 1.0f);
    g.setColour(juce::Colour(0xFFE8F5D8));
    static const juce::Font fontReadout (juce::Font::getDefaultMonospacedFontName(), 11.0f, juce::Font::plain);
    g.setFont(fontReadout);
    g.drawText(readout, rx + 6, ry, rw - 8, rh, juce::Justification::centredLeft, false);
}

// =============================================================================
// resized — layout : entête + graphe + zone sliders 6 étages
// =============================================================================
void EqEditorComponent::resized()
{
    const auto b = getLocalBounds().reduced(4);
    const int totalH = b.getHeight();

    // ── Entête ───────────────────────────────────────────────────────────────
    m_headerBounds = b.withHeight(kHeaderH);

    const int btnW = 56, btnH = 18;
    m_eqOnButton.setBounds(m_headerBounds.getRight() - btnW - 4,
                           m_headerBounds.getY() + (kHeaderH - btnH) / 2,
                           btnW, btnH);

    // ── Partage graphe / zone sliders ─────────────────────────────────────────
    // Zone sliders : hauteur proportionnelle, min 120 px pour 4 rangées de sliders.
    const int remainH = totalH - kHeaderH - 4;
    const int slidersH = juce::jlimit(120, 175, static_cast<int>(remainH * 0.42f));
    const int graphH   = remainH - slidersH - 4;

    auto graphArea  = b.withTrimmedTop(kHeaderH + 4).withHeight(graphH);
    m_plotBounds    = graphArea
                          .withTrimmedLeft(kMarginLeft)
                          .withTrimmedBottom(kMarginBot)
                          .withTrimmedTop(kMarginTop)
                          .withTrimmedRight(kMarginRight);

    m_slidersBounds = b.withTrimmedTop(kHeaderH + 4 + graphH + 4).withHeight(slidersH);

    // ── Layout interne zone sliders : 6 colonnes ─────────────────────────────
    // Largeurs relatives des colonnes (en unités) :
    //   HPF=2 / LF=3 / LMF=3 / HMF=3 / HF=3 / LPF=2  → 16 unités
    // HPF et LPF ont moins de sliders (freq + comboBox slope).
    // LF/HF ont 3 sliders + toggle shelf.
    // LMF/HMF ont 3 sliders.
    {
        constexpr int kUnits[6] = { 2, 3, 3, 3, 3, 2 };
        constexpr int kTotalUnits = 2+3+3+3+3+2; // 16
        const int sb   = m_slidersBounds.getX();
        const int sy   = m_slidersBounds.getY();
        const int sw   = m_slidersBounds.getWidth();
        const int bandGap  = 5;
        const int numGaps  = 5; // 5 gaps entre 6 colonnes
        const int totalGap = numGaps * bandGap;
        const float unitW  = static_cast<float>(sw - totalGap) / static_cast<float>(kTotalUnits);

        const int labelH  = 14;
        const int sliderH = 18;
        const int comboH  = 18;
        const int shelfH  = 16;

        // Calcule les X et largeurs des 6 colonnes
        int colX[6], colW[6];
        int x = sb;
        for (int i = 0; i < 6; ++i)
        {
            colX[i] = x;
            colW[i] = static_cast<int>(static_cast<float>(kUnits[i]) * unitW);
            x += colW[i] + bandGap;
        }
        // Ajuste le dernier pour prendre le reste
        colW[5] = juce::jmax(1, sb + sw - colX[5]);

        const int sliderY0 = sy + labelH + 2;

        // Helpers de placement
        auto placeLabel = [&](juce::Label& lbl, int col)
        {
            lbl.setBounds(colX[col], sy, colW[col], labelH);
        };
        auto placeSlider = [&](juce::Slider& s, int col, int row)
        {
            s.setBounds(colX[col], sliderY0 + row * (sliderH + 2), colW[col], sliderH);
        };
        auto placeCombo = [&](juce::ComboBox& cb, int col, int row)
        {
            cb.setBounds(colX[col], sliderY0 + row * (sliderH + 2), colW[col], comboH);
        };
        auto placeShelf = [&](juce::TextButton& btn, int col, int row)
        {
            btn.setBounds(colX[col], sliderY0 + row * (sliderH + 2), colW[col], shelfH);
        };

        // Colonne 0 : HPF (freq + slope)
        placeLabel(m_lblHpf, 0);
        placeSlider(m_hpfFreqSlider, 0, 0);
        placeCombo(m_hpfSlopeCombo,  0, 1);

        // Colonne 1 : LF (freq + gain + Q + shelf toggle)
        placeLabel(m_lblLf, 1);
        placeSlider(m_lfFreqSlider,  1, 0);
        placeSlider(m_lfGainSlider,  1, 1);
        placeSlider(m_lfQSlider,     1, 2);
        placeShelf (m_lfShelfBtn,    1, 3);

        // Colonne 2 : LMF (freq + gain + Q)
        placeLabel(m_lblLmf, 2);
        placeSlider(m_lmfFreqSlider, 2, 0);
        placeSlider(m_lmfGainSlider, 2, 1);
        placeSlider(m_lmfQSlider,    2, 2);

        // Colonne 3 : HMF (freq + gain + Q)
        placeLabel(m_lblHmf, 3);
        placeSlider(m_hmfFreqSlider, 3, 0);
        placeSlider(m_hmfGainSlider, 3, 1);
        placeSlider(m_hmfQSlider,    3, 2);

        // Colonne 4 : HF (freq + gain + Q + shelf toggle)
        placeLabel(m_lblHf, 4);
        placeSlider(m_hfFreqSlider,  4, 0);
        placeSlider(m_hfGainSlider,  4, 1);
        placeSlider(m_hfQSlider,     4, 2);
        placeShelf (m_hfShelfBtn,    4, 3);

        // Colonne 5 : LPF (freq + slope)
        placeLabel(m_lblLpf, 5);
        placeSlider(m_lpfFreqSlider, 5, 0);
        placeCombo(m_lpfSlopeCombo,  5, 1);
    }

    computeCurve();
    updateNodePositions();
}

} // namespace mixme::console
