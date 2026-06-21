#include "DenoiseEditorComponent.h"
#include "../ConsoleProcessor.h"

// =============================================================================
// DenoiseEditorComponent.cpp — page VOICE DE-NOISE (PHASE 4d, redesign).
//
// Design aligné sur la page Gate/Comp : un panneau arrondi, pilule ON, 3 knobs
// (THRESHOLD / REDUCTION / SMOOTHING — le cœur d'iZotope RX Spectral De-noise),
// puis un graphe d'ATTÉNUATION défilant (style Waves NS1 / Acon DeNoise) qui
// remplace l'ancien pavé de texte. Aucun paramètre superflu : l'estimation de
// bruit est automatique (pas de Learn), comme NS1.
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

namespace {
const char* const kKnobSuffix[3] = { kChDnThreshold, kChDnReduction, kChDnSmoothing };
const char* const kKnobLabel [3] = { "THRESHOLD", "REDUCTION", "SMOOTHING" };
const char* const kKnobUnit  [3] = { " dB", " dB", "" };

constexpr float kGrMaxDb = 48.0f;   // pleine échelle du graphe d'atténuation
} // namespace

// =============================================================================
DenoiseEditorComponent::DenoiseEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                                               ConsoleAudioProcessor& processor)
    : m_apvts(apvts), m_processor(processor)
{
    m_grHistory.fill(0.0f);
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
    m_onBtn.setComponentID("automixon");     // pilule verte ON/OFF
    m_onBtn.setClickingTogglesState(true);
    // Activer ON par voie allume aussi le moteur global (dnEnable) si au moins une
    // voie est active ; le désactiver l'éteint si plus aucune voie n'est ON.
    m_onBtn.onClick = [this]()
    {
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
    m_grHistory.fill(0.0f);     // repart d'un historique vierge sur la nouvelle voie
    m_grHistoryHead = 0;
    releaseAttachments();
    rebuildAttachments();
    repaint();
}

void DenoiseEditorComponent::refresh()
{
    m_grDb = m_processor.getDenoiseReductionDb(m_channelIndex);
    // Pousse la valeur dans l'historique défilant (anneau).
    m_grHistory[static_cast<size_t>(m_grHistoryHead)] = m_grDb;
    m_grHistoryHead = (m_grHistoryHead + 1) % kHistorySize;
    repaint(m_graphArea);
}

// =============================================================================
void DenoiseEditorComponent::resized()
{
    auto b = getLocalBounds().reduced(8);
    b.removeFromTop(26);   // bandeau de titre (peint)

    // Un seul panneau (le de-noise est un module unique).
    m_panelArea = b;

    auto a = m_panelArea.reduced(14);
    auto header = a.removeFromTop(28);
    m_onBtn.setBounds(header.removeFromRight(56).reduced(0, 4));
    a.removeFromTop(10);

    // ── 3 knobs centrés (taille bornée, identique à Gate/Comp) ───────────────
    auto knobRow = a.removeFromTop(120);
    const int kTextH   = 16;
    const int kMaxDiam = 84;
    const int kw = knobRow.getWidth() / kNumKnobs;
    for (int i = 0; i < kNumKnobs; ++i)
    {
        juce::Rectangle<int> cell(knobRow.getX() + i * kw, knobRow.getY(), kw, knobRow.getHeight());
        cell.reduce(10, 2);
        m_labels[static_cast<size_t>(i)].setBounds(cell.removeFromTop(14));
        cell.removeFromTop(4);
        const int diam = juce::jmin(juce::jmin(cell.getWidth(), cell.getHeight() - kTextH), kMaxDiam);
        juce::Rectangle<int> slot(0, 0, juce::jmax(diam, 56), diam + kTextH);
        slot.setCentre(cell.getCentreX(), cell.getCentreY());
        m_knobs[static_cast<size_t>(i)].setBounds(slot);
    }

    a.removeFromTop(12);

    // ── Graphe d'atténuation : occupe tout le reste, moins une ligne de légende.
    a.removeFromBottom(20);          // place pour la légende (peinte)
    m_graphArea = a;
}

// =============================================================================
void DenoiseEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(ConsoleLookAndFeel::kColorBg));

    // Bandeau de titre.
    auto top = getLocalBounds().reduced(8).removeFromTop(22);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    static const juce::Font fontTitle (juce::Font::getDefaultSansSerifFontName(), 14.0f, juce::Font::bold);
    g.setFont(fontTitle);
    g.drawText("DE-NOISE  " + juce::String::fromUTF8("\xC2\xB7") + "  " + m_channelName,
               top, juce::Justification::centredLeft);

    // Panneau + en-tête de section.
    paintPanel(g, m_panelArea);

    // Graphe d'atténuation.
    paintAttenuationGraph(g, m_graphArea);

    // Légende sous le graphe (1 ligne, sobre).
    auto legend = m_panelArea.reduced(14);
    legend = legend.removeFromBottom(18);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    static const juce::Font fontLegend (juce::Font::getDefaultSansSerifFontName(), 9.5f, juce::Font::plain);
    g.setFont(fontLegend);
    g.drawText("Estimation de bruit automatique (minimum statistics) — pas de Learn."
               "   Stereo : LINK sur la tranche (page Mixme).",
               legend, juce::Justification::centredLeft);
}

void DenoiseEditorComponent::paintPanel(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (r.isEmpty()) return;

    g.setColour(juce::Colour(0xFF101810));
    g.fillRoundedRectangle(r.toFloat(), 7.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 7.0f, 1.0f);

    auto title = r.reduced(14, 10).removeFromTop(20);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright));
    static const juce::Font fontPanelTitle (juce::Font::getDefaultSansSerifFontName(), 12.0f, juce::Font::bold);
    g.setFont(fontPanelTitle);
    g.drawText("VOICE DE-NOISE", title, juce::Justification::centredLeft);
}

// =============================================================================
// paintAttenuationGraph — historique défilant de la réduction de gain.
//   X = temps (gauche = ancien, droite = récent), Y = atténuation dB (0..kGrMaxDb).
//   Remplissage vert translucide + trait. Affiche aussi la valeur courante.
// =============================================================================
void DenoiseEditorComponent::paintAttenuationGraph(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (r.isEmpty()) return;

    const auto rf = r.toFloat();

    // Fond du graphe.
    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(rf, 5.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(rf.reduced(0.5f), 5.0f, 1.0f);

    const auto plot = rf.reduced(8.0f);

    // Lignes de repère horizontales (0 / 12 / 24 / 36 / 48 dB).
    static const juce::Font fontGridLabel (juce::Font::getDefaultSansSerifFontName(), 8.0f, juce::Font::plain);
    g.setFont(fontGridLabel);
    for (int db = 0; db <= static_cast<int>(kGrMaxDb); db += 12)
    {
        const float t = static_cast<float>(db) / kGrMaxDb;
        const float y = plot.getY() + t * plot.getHeight();
        g.setColour(juce::Colour(0xFF1A2618).withAlpha(0.8f));
        g.drawHorizontalLine(juce::roundToInt(y), plot.getX(), plot.getRight());
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        g.drawText("-" + juce::String(db), juce::Rectangle<float>(rf.getX() + 2.0f, y - 6.0f, 22.0f, 12.0f),
                   juce::Justification::centredLeft);
    }

    // Construction du path de l'historique (du plus ancien au plus récent).
    juce::Path curve;
    bool first = true;
    for (int i = 0; i < kHistorySize; ++i)
    {
        const int idx = (m_grHistoryHead + i) % kHistorySize;   // i=0 -> plus ancien
        const float gr = juce::jlimit(0.0f, kGrMaxDb, m_grHistory[static_cast<size_t>(idx)]);
        const float tx = static_cast<float>(i) / static_cast<float>(kHistorySize - 1);
        const float ty = gr / kGrMaxDb;
        const float x  = plot.getX() + tx * plot.getWidth();
        const float y  = plot.getY() + ty * plot.getHeight();   // 0 dB en haut, 48 en bas
        if (first) { curve.startNewSubPath(x, y); first = false; }
        else        curve.lineTo(x, y);
    }

    // Remplissage sous la courbe.
    juce::Path filled = curve;
    filled.lineTo(plot.getRight(), plot.getBottom());
    filled.lineTo(plot.getX(),     plot.getBottom());
    filled.closeSubPath();
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright).withAlpha(0.16f));
    g.fillPath(filled);

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright).withAlpha(0.9f));
    g.strokePath(curve, juce::PathStrokeType(1.6f));

    // Libellé + valeur courante (coin haut).
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    static const juce::Font fontGraphLabel (juce::Font::getDefaultSansSerifFontName(), 9.5f, juce::Font::plain);
    g.setFont(fontGraphLabel);
    g.drawText("ATTENUATION", r.reduced(10, 6).removeFromTop(14),
               juce::Justification::topLeft);

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright));
    static const juce::Font fontGrValue (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::bold);
    g.setFont(fontGrValue);
    g.drawText("-" + juce::String(m_grDb, 1) + " dB",
               r.reduced(12, 6).removeFromTop(16), juce::Justification::topRight);
}

} // namespace mixme::console
