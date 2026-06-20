#include "DynamicsEditorComponent.h"
#include "../ConsoleProcessor.h"

#include <cmath>

// =============================================================================
// DynamicsEditorComponent.cpp — page GATE + COMPRESSEUR (PHASE 4c).
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

namespace {

// Suffixes APVTS des 6 knobs de gate / comp (ordre = ordre d'affichage).
const char* const kGateSuffix[6] = {
    kChGateThresh, kChGateRange, kChGateRatio, kChGateAttack, kChGateHold, kChGateRelease
};
const char* const kGateLabel[6] = { "THRESH", "RANGE", "RATIO", "ATTACK", "HOLD", "REL" };
const char* const kGateUnit [6] = { " dB", " dB", "", " ms", " ms", " ms" };

const char* const kCompSuffix[6] = {
    kChCompThresh, kChCompRatio, kChCompAttack, kChCompRelease, kChCompKnee, kChCompMakeup
};
const char* const kCompLabel[6] = { "THRESH", "RATIO", "ATTACK", "REL", "KNEE", "MAKEUP" };
const char* const kCompUnit [6] = { " dB", "", " ms", " ms", " dB", " dB" };

} // namespace

// =============================================================================
DynamicsEditorComponent::DynamicsEditorComponent(juce::AudioProcessorValueTreeState& apvts,
                                                 ConsoleAudioProcessor& processor)
    : m_apvts(apvts), m_processor(processor)
{
    buildUI();
    setChannel(0);
}

DynamicsEditorComponent::~DynamicsEditorComponent()
{
    releaseAttachments();
}

// =============================================================================
void DynamicsEditorComponent::styleKnob(juce::Slider& s)
{
    s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 64, 16);
    s.setColour(juce::Slider::textBoxTextColourId, juce::Colour(ConsoleLookAndFeel::kColorCream));
    s.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(s);
}

void DynamicsEditorComponent::styleSectionBtn(juce::TextButton& b)
{
    b.setButtonText("ON");
    b.setComponentID("automixon");      // pilule verte ON/OFF
    b.setClickingTogglesState(true);
    addAndMakeVisible(b);
}

void DynamicsEditorComponent::buildUI()
{
    styleSectionBtn(m_gateOnBtn);
    styleSectionBtn(m_compOnBtn);

    auto setupLabel = [this](juce::Label& l, const juce::String& txt)
    {
        l.setText(txt, juce::dontSendNotification);
        l.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 10.0f, juce::Font::plain));
        l.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        l.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(l);
    };

    for (int i = 0; i < kNumGateKnobs; ++i)
    {
        styleKnob(m_gateKnobs[static_cast<size_t>(i)]);
        m_gateKnobs[static_cast<size_t>(i)].setTextValueSuffix(kGateUnit[i]);
        setupLabel(m_gateLabels[static_cast<size_t>(i)], kGateLabel[i]);
    }
    for (int i = 0; i < kNumCompKnobs; ++i)
    {
        styleKnob(m_compKnobs[static_cast<size_t>(i)]);
        m_compKnobs[static_cast<size_t>(i)].setTextValueSuffix(kCompUnit[i]);
        setupLabel(m_compLabels[static_cast<size_t>(i)], kCompLabel[i]);
    }
}

// =============================================================================
void DynamicsEditorComponent::releaseAttachments()
{
    m_gateOnAttach.reset();
    m_compOnAttach.reset();
    for (auto& a : m_gateAttach) a.reset();
    for (auto& a : m_compAttach) a.reset();
}

void DynamicsEditorComponent::rebuildAttachments()
{
    const int ch = m_channelIndex;
    m_gateOnAttach = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChGateOn), m_gateOnBtn);
    m_compOnAttach = std::make_unique<ButtonAttach>(m_apvts, chParam(ch, kChCompOn), m_compOnBtn);

    for (int i = 0; i < kNumGateKnobs; ++i)
        m_gateAttach[static_cast<size_t>(i)] = std::make_unique<SliderAttach>(
            m_apvts, chParam(ch, kGateSuffix[i]), m_gateKnobs[static_cast<size_t>(i)]);
    for (int i = 0; i < kNumCompKnobs; ++i)
        m_compAttach[static_cast<size_t>(i)] = std::make_unique<SliderAttach>(
            m_apvts, chParam(ch, kCompSuffix[i]), m_compKnobs[static_cast<size_t>(i)]);
}

void DynamicsEditorComponent::setChannel(int ch)
{
    m_channelIndex = ch;
    m_channelName  = "CH " + juce::String(ch + 1);
    releaseAttachments();
    rebuildAttachments();
    repaint();
}

// =============================================================================
void DynamicsEditorComponent::refresh()
{
    m_gateGrDb = m_processor.getGateReductionDb(m_channelIndex);
    m_compGrDb = m_processor.getCompReductionDb(m_channelIndex);
    // Repaint des seules zones de mètres (les knobs se redessinent seuls).
    repaint(m_gateMeterArea);
    repaint(m_compMeterArea);
    repaint(m_compCurveArea);
}

// =============================================================================
void DynamicsEditorComponent::resized()
{
    auto b = getLocalBounds().reduced(8);
    b.removeFromTop(26);   // bandeau de titre (peint dans paint())

    const int gap = 8;
    const int halfW = (b.getWidth() - gap) / 2;
    m_gateArea = b.removeFromLeft(halfW);
    b.removeFromLeft(gap);
    m_compArea = b;

    // ── Layout interne d'une section : titre+On (haut), grille de knobs, mètre.
    auto layoutSection = [](juce::Rectangle<int> area, juce::TextButton& onBtn,
                            std::array<juce::Slider, 6>& knobs,
                            std::array<juce::Label, 6>& labels,
                            juce::Rectangle<int>& extraTop,   // courbe (comp) ou vide
                            juce::Rectangle<int>& meterOut,
                            int extraTopH)
    {
        auto a = area.reduced(10);
        auto header = a.removeFromTop(28);
        onBtn.setBounds(header.removeFromRight(56).reduced(0, 4));
        a.removeFromTop(6);

        if (extraTopH > 0)
        {
            extraTop = a.removeFromTop(extraTopH);
            a.removeFromTop(8);
        }
        else
            extraTop = {};

        // Mètre de GR en bas.
        meterOut = a.removeFromBottom(26);
        a.removeFromBottom(6);

        // Grille de 6 knobs : 2 rangées x 3 colonnes.
        const int rows = 2, cols = 3;
        const int cw = a.getWidth() / cols;
        const int rh = a.getHeight() / rows;
        for (int i = 0; i < 6; ++i)
        {
            const int r = i / cols, c = i % cols;
            juce::Rectangle<int> cell(a.getX() + c * cw, a.getY() + r * rh, cw, rh);
            cell.reduce(6, 4);
            labels[static_cast<size_t>(i)].setBounds(cell.removeFromTop(14));
            knobs[static_cast<size_t>(i)].setBounds(cell);
        }
    };

    juce::Rectangle<int> gateExtra;
    layoutSection(m_gateArea, m_gateOnBtn, m_gateKnobs, m_gateLabels,
                  gateExtra, m_gateMeterArea, 0);
    layoutSection(m_compArea, m_compOnBtn, m_compKnobs, m_compLabels,
                  m_compCurveArea, m_compMeterArea, 120);
}

// =============================================================================
void DynamicsEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(ConsoleLookAndFeel::kColorBg));

    // Bandeau de titre.
    auto top = getLocalBounds().reduced(8).removeFromTop(22);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 14.0f, juce::Font::bold));
    g.drawText("DYNAMICS — " + m_channelName, top, juce::Justification::centredLeft);

    paintSection(g, m_gateArea, "GATE / EXPANDER",
                 juce::Colour(ConsoleLookAndFeel::kColorGreenBright));
    paintSection(g, m_compArea, "COMPRESSOR",
                 juce::Colour(ConsoleLookAndFeel::kColorAmber));

    paintCompCurve(g, m_compCurveArea);

    paintGrMeter(g, m_gateMeterArea, m_gateGrDb, 60.0f,
                 juce::Colour(ConsoleLookAndFeel::kColorGreenBright), "GATE GR");
    paintGrMeter(g, m_compMeterArea, m_compGrDb, 24.0f,
                 juce::Colour(ConsoleLookAndFeel::kColorAmber), "COMP GR");
}

void DynamicsEditorComponent::paintSection(juce::Graphics& g, juce::Rectangle<int> r,
                                           const juce::String& title,
                                           juce::Colour accent) const
{
    g.setColour(juce::Colour(0xFF101810));
    g.fillRoundedRectangle(r.toFloat(), 7.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 7.0f, 1.0f);

    auto title2 = r.reduced(12, 8).removeFromTop(20);
    g.setColour(accent);
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 12.0f, juce::Font::bold));
    g.drawText(title, title2, juce::Justification::centredLeft);
}

void DynamicsEditorComponent::paintCompCurve(juce::Graphics& g, juce::Rectangle<int> r) const
{
    if (r.isEmpty()) return;

    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(r.toFloat(), 4.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 4.0f, 1.0f);

    const auto rf = r.toFloat().reduced(6.0f);
    const float dbMin = -60.0f, dbMax = 0.0f;
    auto xOf = [&](float db) { return juce::jmap(db, dbMin, dbMax, rf.getX(), rf.getRight()); };
    auto yOf = [&](float db) { return juce::jmap(db, dbMin, dbMax, rf.getBottom(), rf.getY()); };

    // Diagonale unité (référence).
    g.setColour(juce::Colour(0xFF2A3A22));
    g.drawLine(xOf(dbMin), yOf(dbMin), xOf(dbMax), yOf(dbMax), 1.0f);

    // Paramètres comp courants (depuis les sliders).
    const float T = static_cast<float>(m_compKnobs[0].getValue());
    const float R = juce::jmax(1.0f, static_cast<float>(m_compKnobs[1].getValue()));
    const float W = static_cast<float>(m_compKnobs[4].getValue());
    const float M = static_cast<float>(m_compKnobs[5].getValue());
    const float slope = (1.0f / R) - 1.0f;

    juce::Path p;
    bool first = true;
    for (float x = dbMin; x <= dbMax; x += 1.0f)
    {
        const float over = x - T;
        float gr;
        if (W > 0.0f)
        {
            if (over <= -0.5f * W)       gr = 0.0f;
            else if (over >= 0.5f * W)   gr = slope * over;
            else { const float t = over + 0.5f * W; gr = slope * (t * t) / (2.0f * W); }
        }
        else gr = (over > 0.0f) ? slope * over : 0.0f;

        const float y = juce::jlimit(dbMin, dbMax, x + gr + M);
        if (first) { p.startNewSubPath(xOf(x), yOf(y)); first = false; }
        else        p.lineTo(xOf(x), yOf(y));
    }
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorAmber));
    g.strokePath(p, juce::PathStrokeType(1.8f));

    // Marqueur de seuil.
    g.setColour(juce::Colour(0xFF6A5A20));
    g.drawVerticalLine(juce::roundToInt(xOf(T)), rf.getY(), rf.getBottom());
}

void DynamicsEditorComponent::paintGrMeter(juce::Graphics& g, juce::Rectangle<int> r,
                                           float grDb, float maxDb, juce::Colour accent,
                                           const juce::String& caption) const
{
    if (r.isEmpty()) return;

    auto cap = r.removeFromLeft(64);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain));
    g.drawText(caption, cap, juce::Justification::centredLeft);

    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(r.toFloat(), 3.0f);

    const float frac = juce::jlimit(0.0f, 1.0f, grDb / maxDb);
    auto fill = r.toFloat().reduced(2.0f);
    fill = fill.withWidth(fill.getWidth() * frac);
    g.setColour(accent.withAlpha(0.85f));
    g.fillRoundedRectangle(fill, 2.0f);

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 3.0f, 1.0f);

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::plain));
    g.drawText("-" + juce::String(grDb, 1) + " dB", r, juce::Justification::centredRight);
}

} // namespace mixme::console
