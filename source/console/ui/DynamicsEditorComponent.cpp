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
const char* const kGateUnit [6] = { " dB", " dB", " : 1", " ms", " ms", " ms" };

const char* const kCompSuffix[6] = {
    kChCompThresh, kChCompRatio, kChCompAttack, kChCompRelease, kChCompKnee, kChCompMakeup
};
const char* const kCompLabel[6] = { "THRESH", "RATIO", "ATTACK", "REL", "KNEE", "MAKEUP" };
const char* const kCompUnit [6] = { " dB", " : 1", " ms", " ms", " dB", " dB" };

// Nombre de décimales affichées par knob (sinon le slider affiche la valeur
// flottante brute du paramètre continu : « 4.0221348 », « 119.999... »).
// dB / ratio / attack court : 1 décimale ; durées hold/rel : entier.
const int kGateDecimals[6] = { 1, 1, 1, 1, 0, 0 };  // thr,range,ratio,atk,hold,rel
const int kCompDecimals[6] = { 1, 1, 0, 0, 1, 1 };  // thr,ratio,atk,rel,knee,makeup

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
    // Pilule ON du compresseur en AMBRE (le gate reste vert), comme le design.
    m_compOnBtn.setComponentID("automixon_amber");

    auto setupLabel = [this](juce::Label& l, const juce::String& txt)
    {
        l.setText(txt, juce::dontSendNotification);
        l.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 10.0f, juce::Font::plain));
        l.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        l.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(l);
    };

    // IMPORTANT : on impose le formatage via textFromValueFunction (et NON via
    // setNumDecimalPlacesToDisplay). Raison : le SliderAttachment appelle
    // setRange() avec l'intervalle du paramètre ; setRange() recalcule le nombre
    // de décimales (7 si l'intervalle est continu) et écraserait notre réglage.
    // textFromValueFunction, lui, n'est jamais touché par l'attachment.
    auto applyFormat = [](juce::Slider& k, int decimals)
    {
        k.textFromValueFunction = [decimals](double v)
        {
            return juce::String(v, decimals);   // « . » comme séparateur, N décimales
        };
        k.updateText();
    };

    for (int i = 0; i < kNumGateKnobs; ++i)
    {
        styleKnob(m_gateKnobs[static_cast<size_t>(i)]);
        m_gateKnobs[static_cast<size_t>(i)].setTextValueSuffix(kGateUnit[i]);
        applyFormat(m_gateKnobs[static_cast<size_t>(i)], kGateDecimals[i]);
        setupLabel(m_gateLabels[static_cast<size_t>(i)], kGateLabel[i]);
    }
    for (int i = 0; i < kNumCompKnobs; ++i)
    {
        styleKnob(m_compKnobs[static_cast<size_t>(i)]);
        m_compKnobs[static_cast<size_t>(i)].setTextValueSuffix(kCompUnit[i]);
        applyFormat(m_compKnobs[static_cast<size_t>(i)], kCompDecimals[i]);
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

    // CLÉ : le SliderAttachment de JUCE remplace lui-même textFromValueFunction
    // par le getText() du paramètre (qui, pour un param continu, sort 7 décimales
    // « 4.0221348 »). On RÉIMPOSE donc NOTRE formatage APRÈS la création des
    // attachments, puis on rafraîchit l'affichage. C'est le seul endroit où ça
    // tient (le faire dans buildUI ne sert à rien : l'attachment l'écrase ensuite).
    auto fmt = [](juce::Slider& k, int dp)
    {
        k.textFromValueFunction = [dp](double v) { return juce::String(v, dp); };
        k.updateText();
    };
    for (int i = 0; i < kNumGateKnobs; ++i) fmt(m_gateKnobs[static_cast<size_t>(i)], kGateDecimals[i]);
    for (int i = 0; i < kNumCompKnobs; ++i) fmt(m_compKnobs[static_cast<size_t>(i)], kCompDecimals[i]);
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
    // Le compresseur est plus large que le gate (il porte la courbe de transfert),
    // comme sur le design : ~44 % pour le gate, ~56 % pour le compresseur.
    const int gateW = juce::roundToInt((b.getWidth() - gap) * 0.44f);
    m_gateArea = b.removeFromLeft(gateW);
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
        const int kTextH    = 16;   // hauteur de la valeur sous le knob
        const int kMaxDiam  = 78;   // diamètre max d'un knob (sinon trop gros)
        for (int i = 0; i < 6; ++i)
        {
            const int r = i / cols, c = i % cols;
            juce::Rectangle<int> cell(a.getX() + c * cw, a.getY() + r * rh, cw, rh);
            cell.reduce(6, 4);
            labels[static_cast<size_t>(i)].setBounds(cell.removeFromTop(14));
            cell.removeFromTop(4);

            // Knob carré centré + valeur dessous, taille bornée (kMaxDiam).
            const int diam = juce::jmin(juce::jmin(cell.getWidth(), cell.getHeight() - kTextH), kMaxDiam);
            juce::Rectangle<int> slot(0, 0, juce::jmax(diam, 56), diam + kTextH);
            slot.setCentre(cell.getCentreX(), cell.getCentreY());
            knobs[static_cast<size_t>(i)].setBounds(slot);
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
    static const juce::Font fontTitle (juce::Font::getDefaultSansSerifFontName(), 14.0f, juce::Font::bold);
    g.setFont(fontTitle);
    // Point médian construit explicitement en UTF-8 (\xC2\xB7) pour éviter tout
    // problème d'encodage du littéral source (sinon « Â· » s'affiche).
    g.drawText("DYNAMICS  " + juce::String::fromUTF8("\xC2\xB7") + "  " + m_channelName,
               top, juce::Justification::centredLeft);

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
    static const juce::Font fontSection (juce::Font::getDefaultSansSerifFontName(), 12.0f, juce::Font::bold);
    g.setFont(fontSection);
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
    static const juce::Font fontGrCaption (juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain);
    g.setFont(fontGrCaption);
    g.drawText(caption, cap, juce::Justification::centredLeft);

    // Zone valeur dB à DROITE, séparée de la barre (sinon le texte est collé au
    // bord droit de la barre). On réserve une colonne + un petit écart.
    auto valRect = r.removeFromRight(64);
    r.removeFromRight(8);   // écart barre ↔ valeur

    g.setColour(juce::Colour(0xFF0B110A));
    g.fillRoundedRectangle(r.toFloat(), 3.0f);

    const float frac = juce::jlimit(0.0f, 1.0f, grDb / maxDb);
    auto fill = r.toFloat().reduced(2.0f);
    fill = fill.withWidth(fill.getWidth() * frac);
    g.setColour(accent.withAlpha(0.85f));
    g.fillRoundedRectangle(fill, 2.0f);

    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 3.0f, 1.0f);

    // Valeur alignée à droite dans sa zone, avec une légère marge interne.
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorCream));
    static const juce::Font fontGrValue (juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::plain);
    g.setFont(fontGrValue);
    g.drawText("-" + juce::String(grDb, 1) + " dB",
               valRect.withTrimmedRight(4), juce::Justification::centredRight);
}

} // namespace mixme::console
