#include "ChannelStripComponent.h"
#include "../ConsoleParameterIDs.h"

// =============================================================================
// ChannelStripComponent.cpp — tranche de console MIXME.
//
// Lifecycle des attachments :
//   1. releaseAttachments() détruit les unique_ptr dans l'ordre inverse (smart ptr)
//      avant tout changement de canal.
//   2. rebuildAttachments() recrée les attachments pour m_channelIndex courant.
//   Les sous-composants (sliders, boutons) sont créés UNE FOIS dans buildUI()
//   et réutilisés : seuls les attachments changent au changement de layer.
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

// ── Constructeur ─────────────────────────────────────────────────────────────
ChannelStripComponent::ChannelStripComponent(juce::AudioProcessorValueTreeState& apvts)
    : m_apvts(apvts)
{
    buildUI();
}

ChannelStripComponent::~ChannelStripComponent()
{
    // Détruire les attachments AVANT les composants (ordre JUCE requis).
    releaseAttachments();
}

// ── buildUI() : crée les sous-composants une fois ───────────────────────────
void ChannelStripComponent::buildUI()
{
    // ── En-tête ──────────────────────────────────────────────────────────────
    m_nameLabel.setJustificationType(juce::Justification::topLeft);
    m_nameLabel.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 11.5f, juce::Font::bold));
    m_nameLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInk));
    addAndMakeVisible(m_nameLabel);

    m_numLabel.setJustificationType(juce::Justification::topRight);
    m_numLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain));
    m_numLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFAAB79A));
    addAndMakeVisible(m_numLabel);

    // ── TRIM slider compact vertical ─────────────────────────────────────────
    m_trimSlider.setSliderStyle(juce::Slider::LinearVertical);
    m_trimSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_trimSlider.setRange(-24.0, 12.0, 0.1);
    m_trimSlider.setValue(0.0);
    m_trimSlider.addListener(this);
    addAndMakeVisible(m_trimSlider);

    m_trimValueLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.0f, juce::Font::plain));
    m_trimValueLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF2C3A22));
    m_trimValueLabel.setJustificationType(juce::Justification::centred);
    m_trimValueLabel.setComponentID("mono");
    addAndMakeVisible(m_trimValueLabel);

    // ── Pastille groupe ───────────────────────────────────────────────────────
    m_groupBadge.setButtonText("-");
    m_groupBadge.setComponentID("grpbadge"); // style spécial dans paint()
    m_groupBadge.addListener(this);
    addAndMakeVisible(m_groupBadge);

    // ── OVR ──────────────────────────────────────────────────────────────────
    m_ovrButton.setButtonText("OVR");
    m_ovrButton.setComponentID("ovr");
    m_ovrButton.setClickingTogglesState(true);
    addAndMakeVisible(m_ovrButton);

    // ── AUTO ─────────────────────────────────────────────────────────────────
    m_autoButton.setButtonText("AUTO");
    m_autoButton.setComponentID("auto");
    m_autoButton.setClickingTogglesState(false); // géré manuellement (param Choice)
    m_autoButton.addListener(this);
    addAndMakeVisible(m_autoButton);

    // ── LINK (stéréo lié avec la voie suivante) ──────────────────────────────
    m_linkButton.setButtonText("LINK");
    m_linkButton.setComponentID("automixon");   // pastille verte = lié
    m_linkButton.setClickingTogglesState(true);
    addAndMakeVisible(m_linkButton);

    // ── PAN knob ──────────────────────────────────────────────────────────────
    m_panSlider.setSliderStyle(juce::Slider::Rotary);
    m_panSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_panSlider.setRange(-1.0, 1.0, 0.01);
    m_panSlider.setValue(0.0);
    m_panSlider.addListener(this);
    addAndMakeVisible(m_panSlider);

    m_panLabel.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain));
    m_panLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    m_panLabel.setJustificationType(juce::Justification::centredLeft);
    m_panLabel.setText("C", juce::dontSendNotification);
    addAndMakeVisible(m_panLabel);

    // ── MUTE ─────────────────────────────────────────────────────────────────
    m_muteButton.setButtonText("MUTE");
    m_muteButton.setComponentID("mute");
    m_muteButton.setClickingTogglesState(true);
    addAndMakeVisible(m_muteButton);

    // ── Valeur dB fader ───────────────────────────────────────────────────────
    m_faderValueLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 18.0f, juce::Font::plain));
    m_faderValueLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInk));
    m_faderValueLabel.setJustificationType(juce::Justification::centred);
    m_faderValueLabel.setComponentID("mono");
    m_faderValueLabel.setText("0.0", juce::dontSendNotification);
    addAndMakeVisible(m_faderValueLabel);

    // ── Niveau de sortie temps réel (dB) ─────────────────────────────────────
    m_levelLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.5f, juce::Font::plain));
    m_levelLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF3A6E2A));
    m_levelLabel.setJustificationType(juce::Justification::centred);
    m_levelLabel.setComponentID("mono");
    m_levelLabel.setText("-oo", juce::dontSendNotification);
    addAndMakeVisible(m_levelLabel);

    // ── Grand fader ───────────────────────────────────────────────────────────
    m_faderSlider.setSliderStyle(juce::Slider::LinearVertical);
    m_faderSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_faderSlider.setRange(-60.0, 10.0, 0.1);
    m_faderSlider.setValue(0.0);
    m_faderSlider.addListener(this);
    addAndMakeVisible(m_faderSlider);

    // ── SOLO ─────────────────────────────────────────────────────────────────
    m_soloButton.setButtonText("SOLO");
    m_soloButton.setComponentID("solo");
    m_soloButton.setClickingTogglesState(true);
    addAndMakeVisible(m_soloButton);
}

// ── setChannelIndex — rebind vers un nouveau canal ────────────────────────────
void ChannelStripComponent::setChannelIndex(int channelIndex, bool inactive)
{
    m_channelIndex = channelIndex;
    m_inactive     = inactive;

    // Labels d'en-tête (selon l'état fusionné/normal)
    updateNameLabel();

    // Reconstruire les attachments pour ce canal
    releaseAttachments();
    if (!inactive)
        rebuildAttachments();

    updateGroupBadge();
    updateFaderLabel();
    setInactive(inactive);
    repaint();
}

// ── releaseAttachments — détruit les attachments (safe order) ────────────────
void ChannelStripComponent::releaseAttachments()
{
    // Ordre : attachments détruits avant de modifier les composants.
    m_trimAttach.reset();
    m_panAttach.reset();
    m_faderAttach.reset();
    m_muteAttach.reset();
    m_soloAttach.reset();
    m_ovrAttach.reset();
    m_linkAttach.reset();
    m_pMode  = nullptr;
    m_pGroup = nullptr;
}

// ── rebuildAttachments — crée les attachments pour m_channelIndex ────────────
void ChannelStripComponent::rebuildAttachments()
{
    const int ch = m_channelIndex;

    m_trimAttach  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                        m_apvts, chParam(ch, kChTrim),  m_trimSlider);
    m_panAttach   = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                        m_apvts, chParam(ch, kChPan),   m_panSlider);
    m_faderAttach = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                        m_apvts, chParam(ch, kChFader), m_faderSlider);

    // mute / solo / ovr — ButtonAttachment (params bool)
    m_muteAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                        m_apvts, chParam(ch, kChMute), m_muteButton);
    m_soloAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                        m_apvts, chParam(ch, kChSolo), m_soloButton);
    m_ovrAttach  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                        m_apvts, chParam(ch, kChOverride), m_ovrButton);
    m_linkAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                        m_apvts, chParam(ch, kChDnStereoLink), m_linkButton);

    // mode et group : accès direct au raw parameter (params Choice)
    m_pMode  = m_apvts.getRawParameterValue(chParam(ch, kChMode));
    m_pGroup = m_apvts.getRawParameterValue(chParam(ch, kChGroup));

    // Sync état AUTO depuis le param
    if (m_pMode)
        m_autoButton.setToggleState(m_pMode->load() < 0.5f, juce::dontSendNotification);

    // Sync mute label
    m_muteButton.setButtonText(m_muteButton.getToggleState() ? "MUTED" : "MUTE");
}

// ── updateNameLabel — « CH n » ou « CH n/n+1 » si fusionné ───────────────────
void ChannelStripComponent::updateNameLabel()
{
    if (m_merged)
    {
        m_nameLabel.setText("CH " + juce::String(m_channelIndex + 1) + "/"
                                  + juce::String(m_channelIndex + 2),
                            juce::dontSendNotification);
        m_numLabel.setText("LR", juce::dontSendNotification);
    }
    else
    {
        m_nameLabel.setText("CH " + juce::String(m_channelIndex + 1),
                            juce::dontSendNotification);
        m_numLabel.setText(juce::String(m_channelIndex + 1).paddedLeft('0', 2),
                           juce::dontSendNotification);
    }
}

// ── setMergedPair — fusion visuelle d'une paire stéréo liée ──────────────────
void ChannelStripComponent::setMergedPair(bool merged)
{
    if (m_merged == merged) return;
    m_merged = merged;
    updateNameLabel();
    // Paire L/R en dur -> le pan n'a pas de sens sur la tranche fusionnée.
    m_panSlider.setVisible(!merged);
    m_panLabel.setVisible(!merged);
    repaint();
}

// ── setSelected — marque/démarque la sélection visuelle ──────────────────────
void ChannelStripComponent::setSelected(bool selected)
{
    if (m_selected == selected) return;
    m_selected = selected;
    repaint();
}

// ── setInactive — grise la tranche si hors-portée ────────────────────────────
void ChannelStripComponent::setInactive(bool inactive)
{
    m_inactive = inactive;
    const float alpha = inactive ? 0.35f : 1.0f;
    setAlpha(alpha);
    m_trimSlider.setEnabled(!inactive);
    m_panSlider.setEnabled(!inactive);
    m_faderSlider.setEnabled(!inactive);
    m_muteButton.setEnabled(!inactive);
    m_soloButton.setEnabled(!inactive);
    m_ovrButton.setEnabled(!inactive);
    m_autoButton.setEnabled(!inactive);
    m_linkButton.setEnabled(!inactive);
    m_groupBadge.setEnabled(!inactive);
}

// ── updateMeters — appelé ~30 Hz par le timer ────────────────────────────────
void ChannelStripComponent::updateMeters(float meterDb, float automixGainDb)
{
    m_meterDb       = meterDb;
    m_automixGainDb = automixGainDb;

    // Niveau de sortie temps réel (dB) — « -oo » sous le plancher.
    m_levelLabel.setText(meterDb <= -99.0f ? juce::String("-oo")
                                           : juce::String(meterDb, 1),
                         juce::dontSendNotification);

    // Sync de l'état AUTO depuis le param (change peut venir de l'hôte/automation)
    if (m_pMode)
        m_autoButton.setToggleState(m_pMode->load() < 0.5f, juce::dontSendNotification);

    // Sync mute texte
    const bool muted = m_muteButton.getToggleState();
    m_muteButton.setButtonText(muted ? "MUTED" : "MUTE");

    updateGroupBadge();
    updateFaderLabel();
    repaint();
}

// ── updateGroupBadge — pastille groupe ───────────────────────────────────────
void ChannelStripComponent::updateGroupBadge()
{
    if (!m_pGroup) { m_groupBadge.setButtonText("-"); return; }

    const int g = juce::roundToInt(m_pGroup->load());
    // 0=None,1=A,2=B,3=C
    static const char* labels[] = { "-", "A", "B", "C" };
    m_groupBadge.setButtonText(g >= 0 && g <= 3 ? labels[g] : "-");
    repaint();
}

// ── updateFaderLabel ─────────────────────────────────────────────────────────
void ChannelStripComponent::updateFaderLabel()
{
    const double val = m_faderSlider.getValue();
    m_faderValueLabel.setText(juce::String(val, 1), juce::dontSendNotification);
}

// ── mouseDown — clic sur l'en-tête déclenche la sélection ────────────────────
void ChannelStripComponent::mouseDown(const juce::MouseEvent& e)
{
    // Clic sur la zone en-tête (les 24 premiers pixels en hauteur) → sélection
    const auto l = computeLayout();
    if (e.y < l.headerH && onSelect)
        onSelect(m_channelIndex);
    // Sinon : comportement par défaut (les enfants reçoivent leurs propres événements)
}

// ── Listeners ────────────────────────────────────────────────────────────────
void ChannelStripComponent::sliderValueChanged(juce::Slider* slider)
{
    if (slider == &m_faderSlider)
        updateFaderLabel();
    else if (slider == &m_trimSlider)
    {
        const double v = m_trimSlider.getValue();
        m_trimValueLabel.setText((v >= 0 ? "+" : "") + juce::String(v, 1),
                                 juce::dontSendNotification);
    }
    else if (slider == &m_panSlider)
    {
        const double v = m_panSlider.getValue();
        juce::String txt;
        if (std::abs(v) < 0.01) txt = "C";
        else if (v < 0) txt = "L" + juce::String((int)(-v * 100));
        else            txt = "R" + juce::String((int)(v * 100));
        m_panLabel.setText(txt, juce::dontSendNotification);
    }
}

void ChannelStripComponent::buttonClicked(juce::Button* button)
{
    if (button == &m_autoButton)
    {
        // Bascule mode Auto(0) / Man(1)
        if (!m_pMode || m_inactive) return;
        const int current = juce::roundToInt(m_pMode->load());
        // 0=Auto, 1=Man, 2=Mute — on bascule uniquement 0 <-> 1
        const int next = (current == 0) ? 1 : 0;
        if (auto* param = m_apvts.getParameter(chParam(m_channelIndex, kChMode)))
        {
            const float normalised = param->convertTo0to1((float)next);
            param->setValueNotifyingHost(normalised);
        }
        m_autoButton.setToggleState(next == 0, juce::dontSendNotification);
    }
    else if (button == &m_groupBadge)
    {
        // Cycle None(0)->A(1)->B(2)->C(3)->None(0)
        if (!m_pGroup || m_inactive) return;
        const int current = juce::roundToInt(m_pGroup->load());
        const int next = (current + 1) % 4;
        if (auto* param = m_apvts.getParameter(chParam(m_channelIndex, kChGroup)))
        {
            const float normalised = param->convertTo0to1((float)next);
            param->setValueNotifyingHost(normalised);
        }
        updateGroupBadge();
    }
}

// ── computeLayout — géométrie interne centralisée (partagée par resized/paint) ─
ChannelStripComponent::Layout ChannelStripComponent::computeLayout() const
{
    Layout l{};
    const auto b = getLocalBounds();
    l.w      = b.getWidth();
    l.h      = b.getHeight();
    l.margin = 5;

    // En-tête
    l.headerH    = 24;
    // Le numéro de canal occupe 2 chars mono — on l'adapte à la largeur.
    l.numLabelW  = juce::jmin(20, l.w / 4);
    l.numLabelX  = l.w - l.numLabelW;

    // Bloc TRIM
    l.miniBlockY = l.headerH + l.margin;
    l.miniBlockH = 58;
    // Vu-mètre automix : largeur fixe 9 px sauf tranche très étroite
    l.meterW     = juce::jmax(4, juce::jmin(9, l.w / 10));
    l.meterX     = l.w - l.margin - l.meterW;
    // Slider TRIM : largeur fixe 14 px sauf tranche très étroite
    l.trimW      = juce::jmax(6, juce::jmin(14, (l.w - l.margin * 2 - l.meterW - 6)));
    l.trimX      = l.meterX - 3 - l.trimW;
    l.gaugeY     = l.miniBlockY + 16;
    l.gaugeH     = l.miniBlockH - 20;

    // Ligne groupe
    l.grpRowY = l.miniBlockY + l.miniBlockH + l.margin;
    l.grpRowH = 18;
    // OVR bouton : largeur max 32, adaptée
    l.ovrBtnW = juce::jmin(32, juce::jmax(16, (l.w - l.margin * 2 - 22)));
    l.ovrBtnX = l.w - l.margin - l.ovrBtnW;

    // AUTO
    l.autoY = l.grpRowY + l.grpRowH + l.margin;
    l.autoH = 20;

    // PAN : knob adapté à la largeur
    l.panY      = l.autoY + l.autoH + l.margin;
    l.panH      = 28;
    l.knobSize  = juce::jmin(26, l.w - l.margin * 2);

    // MUTE
    l.muteY = l.panY + l.panH + l.margin;
    l.muteH = 20;

    // Valeur fader (consigne) + niveau de sortie live (dB)
    l.valY = l.muteY + l.muteH + 2;
    l.valH = 16;
    l.levelY = l.valY + l.valH;
    l.levelH = 12;

    // Grand fader + vu-mètre
    l.faderY    = l.levelY + l.levelH + 2;
    l.soloH     = 20;
    l.soloY     = l.h - l.soloH - 2;
    l.faderH    = juce::jmax(0, l.soloY - l.faderY - l.margin);

    // Vu-mètre grand : largeur adaptée
    l.bigMeterW = juce::jmax(4, juce::jmin(11, l.w / 8));
    l.bigMeterX = l.w - l.margin - l.bigMeterW;
    l.faderW    = juce::jmax(1, l.bigMeterX - l.margin - 3);

    return l;
}

// ── paint — fond tranche + vu-mètres ─────────────────────────────────────────
void ChannelStripComponent::paint(juce::Graphics& g)
{
    const auto b = getLocalBounds();
    const auto l = computeLayout();

    // Fond de la tranche
    juce::ColourGradient stripGrad(juce::Colour(ConsoleLookAndFeel::kColorStrip),
                                   0, 0,
                                   juce::Colour(ConsoleLookAndFeel::kColorStripDark),
                                   0, (float)b.getHeight(), false);
    g.setGradientFill(stripGrad);
    g.fillRoundedRectangle(b.toFloat(), 5.0f);

    if (m_selected)
    {
        // Halo accent vert vif autour de la tranche sélectionnée
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorGreenBright).withAlpha(0.85f));
        g.drawRoundedRectangle(b.toFloat().reduced(0.5f), 5.0f, 2.0f);
    }
    else
    {
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorStripEdge));
        g.drawRoundedRectangle(b.toFloat().reduced(0.5f), 5.0f, 1.0f);
    }

    // ── Mini vu-mètre automix (à droite du trim slider) ──────────────────────
    if (l.gaugeH > 4 && l.meterW > 2)
    {
        const juce::Rectangle<int> meterBounds(l.meterX, l.gaugeY, l.meterW, l.gaugeH);
        ConsoleLookAndFeel::drawVerticalMeter(g, meterBounds, m_automixGainDb);
    }

    // ── Grand vu-mètre niveau entrée (à droite du fader) ─────────────────────
    if (l.faderH > 10 && l.bigMeterW > 2)
    {
        const juce::Rectangle<int> bigMeterBounds(l.bigMeterX, l.faderY, l.bigMeterW, l.faderH);
        ConsoleLookAndFeel::drawVerticalMeter(g, bigMeterBounds, m_meterDb);
    }

    // ── Pastille groupe (dessin coloré) ──────────────────────────────────────
    const juce::Rectangle<float> badgeBounds((float)l.margin, (float)l.grpRowY, 18.0f, (float)l.grpRowH);
    const int grpChoice = m_pGroup ? juce::roundToInt(m_pGroup->load()) : 0;
    g.setColour(ConsoleLookAndFeel::groupColour(grpChoice));
    g.fillRoundedRectangle(badgeBounds, 3.0f);

    // Scale TRIM (annotations — uniquement si la tranche est assez large)
    if (l.trimX > l.margin + 6)
    {
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 6.5f, juce::Font::plain));
        const int annotW = l.trimX - l.margin - 2;
        if (annotW > 4)
        {
            g.drawText("+12", l.margin, l.gaugeY,     annotW, 8, juce::Justification::centredRight, false);
            g.drawText("0",   l.margin, l.gaugeY + l.gaugeH / 2 - 4, annotW, 8, juce::Justification::centredRight, false);
            g.drawText("-24", l.margin, l.gaugeY + l.gaugeH - 8, annotW, 8, juce::Justification::centredRight, false);
        }
    }
}

// ── resized — disposition des composants ─────────────────────────────────────
void ChannelStripComponent::resized()
{
    const auto l = computeLayout();

    // En-tête : nom CH et numéro à droite
    m_nameLabel.setBounds(l.margin, 2, l.numLabelX - l.margin - 2, 13);
    m_numLabel.setBounds(l.numLabelX, 2, l.numLabelW, 13);

    // Valeur TRIM
    m_trimValueLabel.setBounds(l.margin, l.miniBlockY, l.w - l.margin * 2, 12);

    // Slider TRIM vertical compact
    m_trimSlider.setBounds(l.trimX, l.gaugeY, l.trimW, l.gaugeH);
    // (mini vu-mètre automix dessiné dans paint())

    // Ligne groupe : pastille (dessinée dans paint), bouton OVR
    m_groupBadge.setBounds(l.margin, l.grpRowY, 18, l.grpRowH);
    m_ovrButton.setBounds(l.ovrBtnX, l.grpRowY, l.ovrBtnW, l.grpRowH);

    // AUTO + LINK (côte à côte sur la même ligne)
    {
        const int rowW = l.w - l.margin * 2;
        const int gap  = 3;
        const int autoW = (rowW - gap) * 55 / 100;   // AUTO ~55 %
        const int linkW = rowW - gap - autoW;        // LINK le reste
        m_autoButton.setBounds(l.margin, l.autoY, autoW, l.autoH);
        m_linkButton.setBounds(l.margin + autoW + gap, l.autoY, linkW, l.autoH);
    }

    // PAN
    m_panSlider.setBounds(l.margin, l.panY, l.knobSize, l.panH);
    const int panLabelX = l.margin + l.knobSize + 2;
    const int panLabelW = juce::jmax(1, l.w - panLabelX - l.margin);
    m_panLabel.setBounds(panLabelX, l.panY + 5, panLabelW, 18);

    // MUTE
    m_muteButton.setBounds(l.margin, l.muteY, l.w - l.margin * 2, l.muteH);

    // Valeur dB fader (consigne) + niveau de sortie live
    m_faderValueLabel.setBounds(l.margin, l.valY, l.w - l.margin * 2, l.valH);
    m_levelLabel.setBounds(l.margin, l.levelY, l.w - l.margin * 2, l.levelH);

    // Grand fader (le vu-mètre est dessiné dans paint())
    if (l.faderH > 10)
        m_faderSlider.setBounds(l.margin, l.faderY, l.faderW, l.faderH);

    // SOLO
    m_soloButton.setBounds(l.margin, l.soloY, l.w - l.margin * 2, l.soloH);
}

} // namespace mixme::console
