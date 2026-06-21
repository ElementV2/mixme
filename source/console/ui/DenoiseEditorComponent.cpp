#include "DenoiseEditorComponent.h"
#include "../ConsoleProcessor.h"

// =============================================================================
// DenoiseEditorComponent.cpp — page Voice De-noise (PHASE 4d).
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

namespace {
const char* const kKnobSuffix[3] = { kChDnThreshold, kChDnReduction, kChDnSmoothing };
const char* const kKnobLabel [3] = { "THRESHOLD", "REDUCTION", "SMOOTHING" };
const char* const kKnobUnit  [3] = { " dB", " dB", "" };
} // namespace

// =============================================================================
DenoiseEditorComponent::DenoiseEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                                               ConsoleAudioProcessor& processor)
    : m_apvts(apvts), m_processor(processor)
{
    buildUI();
    setChannel(0);
}

DenoiseEditorComponent::~DenoiseEditorComponent()
{
    releaseAttachments();
}

void DenoiseEditorComponent::styleKnob(juce::Slider& s)
{
    s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 72, 16);
    s.setColour(juce::Slider::textBoxTextColourId, juce::Colour(ConsoleLookAndFeel::kColorCream));
    s.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(s);
}

void DenoiseEditorComponent::buildUI()
{
    m_onBtn.setButtonText("ON");
    m_onBtn.setComponentID("automixon");
    m_onBtn.setClickingTogglesState(true);
    // Activer ON par voie allume également le moteur global (dnEnable) si au moins
    // une voie est active ; le désactiver l'éteint si plus aucune voie n'est ON.
    m_onBtn.onClick = [this]()
    {
        // L'attachment a déjà mis à jour dnOn de la voie courante.
        // On recalcule dnEnable = « au moins une voie a dnOn actif ».
        bool any = m_onBtn.getToggleState();
        for (int ch = 0; ch < mixme::dsp::ConsoleEngine::kMaxConsoleChannels && !any; ++ch)
        {
            if (ch == m_channelIndex) continue;
            if (auto* p = m_apvts.getRawParameterValue(chParam(ch, kChDnOn)))
                if (p->load() > 0.5f) any = true;
        }
        if (auto* pe = m_apvts.getParameter(kDnEnable))
            pe->setValueNotifyingHost(any ? 1.0f : 0.0f);
    };
    addAndMakeVisible(m_onBtn);

    for (int i = 0; i < kNumKnobs; ++i)
    {
        styleKnob(m_knobs[static_cast<size_t>(i)]);
        m_knobs[static_cast<size_t>(i)].setTextValueSuffix(kKnobUnit[i]);
        auto& l = m_labels[static_cast<size_t>(i)];
        l.setText(kKnobLabel[i], juce::dontSendNotification);
        l.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 10.0f, juce::Font::plain));
        l.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        l.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(l);
    }
}

// =============================================================================
void DenoiseEditorComponent::releaseAttachments()
{
    m_onAttach.reset();
    for (auto& a : m_knobAttach) a.reset();
}

void DenoiseEditorComponent::rebuildAttachments()
{
    const int ch = m_channelIndex;
    m_onAttach = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChDnOn), m_onBtn);
    for (int i = 0; i < kNumKnobs; ++i)
        m_knobAttach[static_cast<size_t>(i)] = std::make_unique<SliderAttach>(
            m_apvts, chParam(ch, kKnobSuffix[i]), m_knobs[static_cast<size_t>(i)]);
}

void DenoiseEditorComponent::setChannel(int ch)
{
    m_channelIndex = ch;
    m_channelName  = "CH " + juce::String(ch + 1);
    releaseAttachments();
    rebuildAttachments();
    repaint();
}

void DenoiseEditorComponent::refresh()
{
    m_grDb = m_processor.getDenoiseReductionDb(m_channelIndex);
    repaint(m_meterArea);
    repaint(m_infoArea);
}

// =============================================================================
void DenoiseEditorComponent::resized()
{
    auto b = getLocalBounds().reduced(8);
    b.removeFromTop(26);   // titre (peint)

    // En-tête : ON (voie) à gauche.
    // (Le LINK stéréo est sur la TRANCHE — page Mixme — car il pilote aussi gate/comp/EQ.)
    auto header = b.removeFromTop(28);
    m_onBtn.setBounds(header.removeFromLeft(70).reduced(0, 3));
    b.removeFromTop(8);

    // 3 knobs.
    auto knobRow = b.removeFromTop(110);
    const int kw = knobRow.getWidth() / kNumKnobs;
    for (int i = 0; i < kNumKnobs; ++i)
    {
        juce::Rectangle<int> cell(knobRow.getX() + i * kw, knobRow.getY(), kw, knobRow.getHeight());
        cell.reduce(10, 2);
        m_labels[static_cast<size_t>(i)].setBounds(cell.removeFromTop(14));
        m_knobs[static_cast<size_t>(i)].setBounds(cell);
    }
    b.removeFromTop(8);

    m_meterArea = b.removeFromBottom(26);
    b.removeFromBottom(6);
    m_infoArea = b;
}

// =============================================================================
void DenoiseEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(ConsoleLookAndFeel::kColorBg));

    auto top = getLocalBounds().reduced(8).removeFromTop(22);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 14.0f, juce::Font::bold));
    g.drawText("VOICE DE-NOISE — " + m_channelName, top, juce::Justification::centredLeft);

    paintInfoPanel(g, m_infoArea);
    paintGrMeter(g, m_meterArea);
}

void DenoiseEditorComponent::paintInfoPanel(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (r.isEmpty()) return;
    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(r.toFloat(), 6.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);

    auto a = r.reduced(16);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 12.0f, juce::Font::bold));
    g.drawText("VOICE DE-NOISE (STFT, estimation auto)", a.removeFromTop(20),
               juce::Justification::centredLeft);
    a.removeFromTop(6);

    const bool engineOn  = (m_apvts.getRawParameterValue(kDnEnable)->load() > 0.5f);
    const bool chanOn    = (m_apvts.getRawParameterValue(chParam(m_channelIndex, kChDnOn))->load() > 0.5f);
    const double latMs   = 1000.0 * mixme::dsp::VoiceDenoiser::kLatencySamples / 48000.0;

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 11.0f, juce::Font::plain));
    const juce::String body =
        "Le bruit (souffle, ronflette, bruit de salle, parasites stationnaires) est estime\n"
        "AUTOMATIQUEMENT et en continu (minimum statistics) : aucun apprentissage.\n\n"
        "REDUCTION = attenuation max appliquee au bruit.   THRESHOLD = sensibilite\n"
        "(plus haut = plus agressif).   SMOOTHING = reduit le bruit musical.\n"
        "Pour une source STEREO : bouton LINK sur la TRANCHE (page Mixme) -> apparie la\n"
        "voie avec la suivante (denoise, GATE, COMP, EQ communs L/R, zero pompage).\n\n"
        + juce::String(engineOn ? "Moteur GLOBAL : ON" : "Moteur GLOBAL : OFF (activez ON sur une voie)")
        + juce::String(chanOn ? "   |   Voie : ON" : "   |   Voie : OFF (activez ON)")
        + juce::String::formatted(
            "\nLatence declaree a l'hote quand le moteur est ON : %d ech. (~%.0f ms @48k).",
            mixme::dsp::VoiceDenoiser::kLatencySamples, latMs);
    g.drawFittedText(body, a, juce::Justification::topLeft, 10);
}

void DenoiseEditorComponent::paintGrMeter(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (r.isEmpty()) return;
    auto cap = r.removeFromLeft(84);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain));
    g.drawText("DENOISE GR", cap, juce::Justification::centredLeft);

    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(r.toFloat(), 3.0f);
    const float frac = juce::jlimit(0.0f, 1.0f, m_grDb / 48.0f);
    auto fill = r.toFloat().reduced(2.0f);
    fill = fill.withWidth(fill.getWidth() * frac);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright).withAlpha(0.85f));
    g.fillRoundedRectangle(fill, 2.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 3.0f, 1.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::plain));
    g.drawText("-" + juce::String(m_grDb, 1) + " dB", r, juce::Justification::centredRight);
}

} // namespace mixme::console
