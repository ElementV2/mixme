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

    // ── TRIM slider compact horizontal (juste au-dessus du MUTE) ────────────
    m_trimSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    m_trimSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_trimSlider.setRange(-24.0, 12.0, 0.1);
    m_trimSlider.setValue(0.0);
    m_trimSlider.addListener(this);
    addAndMakeVisible(m_trimSlider);

    // Label valeur TRIM (avec signe, ex. « +2.0 »)
    m_trimValueLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 9.5f, juce::Font::plain));
    m_trimValueLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInk));
    m_trimValueLabel.setJustificationType(juce::Justification::centred);
    m_trimValueLabel.setComponentID("mono");
    m_trimValueLabel.setText("+0.0", juce::dontSendNotification);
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

    // ── Overlay repère fantôme automix ────────────────────────────────────────
    // Couvre toute la tranche en transparent ; peint par-dessus le fader.
    addAndMakeVisible(m_ghostOverlay);
    m_ghostOverlay.toFront(false); // doit rester devant le fader mais derrière rien

    // ── Label AUTOMIX (gain d'automix de la voie) ─────────────────────────────
    m_automixLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 8.5f, juce::Font::bold));
    m_automixLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorAmber));
    m_automixLabel.setJustificationType(juce::Justification::centred);
    m_automixLabel.setComponentID("mono");
    m_automixLabel.setText("0.0 dB", juce::dontSendNotification);
    addAndMakeVisible(m_automixLabel);

    // ── SOLO ─────────────────────────────────────────────────────────────────
    m_soloButton.setButtonText("SOLO");
    m_soloButton.setComponentID("solo");
    m_soloButton.setClickingTogglesState(true);
    addAndMakeVisible(m_soloButton);

    // ── Sélection fiable : tous les labels d'AFFICHAGE sont rendus transparents
    // à la souris pour que le clic « tombe » jusqu'au mouseDown de la tranche.
    // Un juce::Label intercepte la souris par défaut : sans ça, cliquer SUR le
    // texte (nom, numéro, niveau…) avalait le clic et la sélection ne partait
    // pas — d'où l'impression de sélection « qui ne marche pas ». Les contrôles
    // interactifs (sliders, boutons) gardent évidemment leurs clics.
    for (juce::Label* lbl : { &m_nameLabel, &m_numLabel, &m_trimValueLabel,
                              &m_panLabel, &m_faderValueLabel, &m_levelLabel,
                              &m_automixLabel })
        lbl->setInterceptsMouseClicks(false, false);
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

// ── updateNameLabel — « CH n » ou « CH n/n+1 » selon le mode d'appairage ───────
void ChannelStripComponent::updateNameLabel()
{
    if (m_merged)
    {
        // Cas intra-banc fusionné : maître double largeur, partenaire masquée.
        m_nameLabel.setText("CH " + juce::String(m_channelIndex + 1) + "/"
                                  + juce::String(m_channelIndex + 2),
                            juce::dontSendNotification);
        m_numLabel.setText("LR", juce::dontSendNotification);
    }
    else if (m_crossLayerRole == CrossLayerRole::CrossLayerMaster)
    {
        // Maître inter-banc : sa partenaire est sur le banc suivant.
        // m_partnerChannel = voie globale de la partenaire (0-based).
        const int partnerDisp = (m_partnerChannel >= 0) ? (m_partnerChannel + 1)
                                                        : (m_channelIndex + 2);
        m_nameLabel.setText("CH " + juce::String(m_channelIndex + 1) + "/"
                                  + juce::String(partnerDisp),
                            juce::dontSendNotification);
        m_numLabel.setText("LR", juce::dontSendNotification);
    }
    else if (m_crossLayerRole == CrossLayerRole::CrossLayerPartner)
    {
        // Partenaire inter-banc : son maître est sur le banc précédent.
        const int masterDisp = (m_partnerChannel >= 0) ? (m_partnerChannel + 1)
                                                       : (m_channelIndex);   // ch-1+1=ch
        m_nameLabel.setText("CH " + juce::String(masterDisp) + "/"
                                  + juce::String(m_channelIndex + 1),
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
    // Quand on entre dans le mode merged intra-banc, on efface l'état inter-banc
    // pour ne pas avoir deux états contradictoires.
    if (merged && m_crossLayerRole != CrossLayerRole::None)
    {
        m_crossLayerRole  = CrossLayerRole::None;
        m_partnerChannel  = -1;
    }
    updateNameLabel();
    // Paire L/R en dur -> le pan n'a pas de sens sur la tranche fusionnée.
    m_panSlider.setVisible(!merged);
    m_panLabel.setVisible(!merged);
    // Réactiver les contrôles si on sort du mode partner désactivé.
    if (!merged && !m_inactive)
        setInactive(false);
    repaint();
}

// ── setCrossLayerRole — état de lien inter-banc (maître ou partenaire) ────────
// role = CrossLayerMaster  : tranche maître visible, partenaire hors banc.
//        CrossLayerPartner : tranche partenaire visible, maître hors banc.
//        None              : pas de lien inter-banc (remet l'état normal).
// partnerChannel : indice global (0-based) de la voie partenaire/maître.
void ChannelStripComponent::setCrossLayerRole(CrossLayerRole role, int partnerChannel)
{
    const bool changed = (m_crossLayerRole != role) || (m_partnerChannel != partnerChannel);
    if (!changed) return;

    m_crossLayerRole  = role;
    m_partnerChannel  = partnerChannel;

    // Effacer le mode merged si on entre dans un mode inter-banc.
    if (role != CrossLayerRole::None && m_merged)
    {
        m_merged = false;
    }

    updateNameLabel();

    if (role == CrossLayerRole::CrossLayerMaster)
    {
        // Maître inter-banc : tranche normale mais PAN masqué (paire L/R) + contrôles actifs.
        m_panSlider.setVisible(false);
        m_panLabel.setVisible(false);
        if (!m_inactive)
        {
            // Réactiver tous les contrôles de mix (le maître pilote la paire)
            m_trimSlider.setEnabled(true);
            m_faderSlider.setEnabled(true);
            m_muteButton.setEnabled(true);
            m_soloButton.setEnabled(true);
            m_ovrButton.setEnabled(true);
            m_autoButton.setEnabled(true);
            m_linkButton.setEnabled(true);
            m_groupBadge.setEnabled(true);
        }
        setAlpha(1.0f);
    }
    else if (role == CrossLayerRole::CrossLayerPartner)
    {
        // Partenaire inter-banc : contrôles de mix désactivés (écrasés par le maître).
        // Choix : le bouton LINK reste actif pour permettre de délier.
        // Justification : l'utilisateur doit pouvoir délier sans aller sur l'autre banc ;
        // les autres contrôles sont désactivés car tout changement serait écrasé au prochain
        // processBlock (le maître miroir ses réglages sur la partenaire).
        m_panSlider.setVisible(false);
        m_panLabel.setVisible(false);
        m_trimSlider.setEnabled(false);
        m_faderSlider.setEnabled(false);
        m_muteButton.setEnabled(false);
        m_soloButton.setEnabled(false);
        m_ovrButton.setEnabled(false);
        m_autoButton.setEnabled(false);
        m_groupBadge.setEnabled(false);
        m_linkButton.setEnabled(true);   // délier possible depuis la partenaire
        setAlpha(0.55f);                 // grisée pour signaler l'état esclave
    }
    else // None
    {
        // Retour à l'état normal
        m_panSlider.setVisible(true);
        m_panLabel.setVisible(true);
        if (!m_inactive)
            setInactive(false);   // réactive les contrôles + remet alpha=1
        else
            setInactive(true);
    }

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
    const bool autoMode = m_pMode ? (m_pMode->load() < 0.5f) : true;
    if (m_pMode)
        m_autoButton.setToggleState(autoMode, juce::dontSendNotification);

    // Sync mute texte
    const bool muted = m_muteButton.getToggleState();
    m_muteButton.setButtonText(muted ? "MUTED" : "MUTE");

    // ── Repère fantôme : update de l'overlay ─────────────────────────────────
    m_ghostOverlay.update(m_faderSlider, automixGainDb, autoMode);

    // ── Label AUTOMIX : valeur automixGainDb avec signe ──────────────────────
    // Visible seulement en mode Auto ; grisé en Man/Mute.
    if (autoMode)
    {
        juce::String automixText;
        if (automixGainDb <= -60.0f)
            automixText = "-oo";
        else
            automixText = (automixGainDb >= 0.0f ? "+" : "")
                          + juce::String(automixGainDb, 1) + " dB";

        m_automixLabel.setText(automixText, juce::dontSendNotification);
        m_automixLabel.setColour(juce::Label::textColourId,
                                 juce::Colour(ConsoleLookAndFeel::kColorAmber));
    }
    else
    {
        m_automixLabel.setText("MAN", juce::dontSendNotification);
        m_automixLabel.setColour(juce::Label::textColourId,
                                 juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    }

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

// ── mouseDown — un clic n'importe où sur le corps de la tranche sélectionne ───
void ChannelStripComponent::mouseDown(const juce::MouseEvent&)
{
    // Tout clic qui atteint la tranche (donc PAS capté par un slider/bouton
    // enfant) déclenche la sélection : en-tête, fond, ou n'importe quel label
    // d'affichage (désormais transparents à la souris). Plus aucune zone morte,
    // la sélection part à chaque clic sans dépendre de la position ni du timing.
    if (onSelect)
        onSelect(m_channelIndex);
}

// ── Listeners ────────────────────────────────────────────────────────────────
void ChannelStripComponent::sliderValueChanged(juce::Slider* slider)
{
    if (slider == &m_faderSlider)
    {
        updateFaderLabel();
        // L'utilisateur a bougé le fader : recalculer la position du repère fantôme.
        const bool autoMode = m_pMode ? (m_pMode->load() < 0.5f) : true;
        m_ghostOverlay.update(m_faderSlider, m_automixGainDb, autoMode);
    }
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
// Ordre vertical : en-tête → GRP/OVR → AUTO/LINK → PAN → TRIM (horiz) → MUTE
//                          → valeur fader → niveau → fader → label AUTOMIX → SOLO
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

    // Ligne groupe (remonte directement après l'en-tête)
    l.grpRowY = l.headerH + l.margin;
    l.grpRowH = 18;
    // OVR bouton : largeur max 32, adaptée
    l.ovrBtnW = juce::jmin(32, juce::jmax(16, (l.w - l.margin * 2 - 22)));
    l.ovrBtnX = l.w - l.margin - l.ovrBtnW;

    // AUTO + LINK
    l.autoY = l.grpRowY + l.grpRowH + l.margin;
    l.autoH = 20;

    // PAN : knob adapté à la largeur
    l.panY      = l.autoY + l.autoH + l.margin;
    l.panH      = 28;
    l.knobSize  = juce::jmin(26, l.w - l.margin * 2);

    // Bloc TRIM horizontal : juste au-dessus du MUTE.
    // miniBlockY/miniBlockH réutilisés pour la zone du trim (label+slider+valeur).
    // Layout interne : ligne 1 = "TRIM" (8px) + valeur (à droite) ; ligne 2 = slider.
    l.miniBlockH = 28;   // hauteur totale du bloc TRIM compact
    l.miniBlockY = l.panY + l.panH + l.margin;

    // gaugeY = Y du slider horizontal, gaugeH = hauteur du slider (10px)
    l.gaugeY  = l.miniBlockY + 10;   // sous la ligne "TRIM | +0.0"
    l.gaugeH  = 14;                  // hauteur raisonnable pour LinearHorizontal

    // trimX/trimW ne servent plus à centrer verticalement (slider maintenant horizontal)
    // On les garde dans la struct pour ne pas casser les déclarations.
    // trimX = margin gauche du slider, trimW = largeur totale disponible.
    l.trimX = l.margin;
    l.trimW = l.w - l.margin * 2;

    // MUTE
    l.muteY = l.miniBlockY + l.miniBlockH + l.margin;
    l.muteH = 20;

    // Valeur fader (consigne) + niveau de sortie live (dB)
    l.valY   = l.muteY + l.muteH + 2;
    l.valH   = 16;
    l.levelY = l.valY + l.valH;
    l.levelH = 12;

    // Grand fader + vu-mètre
    l.soloH  = 20;
    l.soloY  = l.h - l.soloH - 2;

    // Label AUTOMIX : juste au-dessus du SOLO, hauteur 13 px
    l.automixLabelH = 13;
    l.automixLabelY = l.soloY - l.automixLabelH - 2;

    l.faderY = l.levelY + l.levelH + 2;
    l.faderH = juce::jmax(0, l.automixLabelY - l.faderY - l.margin);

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

    // ── Bloc TRIM horizontal : label "TRIM" à gauche sur la ligne du haut ──────
    // Layout : "TRIM" (gauche) | valeur dB via m_trimValueLabel (droite) sur ligne 1
    //          slider horizontal pleine largeur sur ligne 2
    {
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        static const juce::Font fontTrimLabel (juce::Font::getDefaultSansSerifFontName(), 7.5f, juce::Font::bold);
        g.setFont(fontTrimLabel);
        // Label "TRIM" aligné à gauche sur la première ligne du mini-bloc
        g.drawText("TRIM", l.margin, l.miniBlockY, 28, 10,
                   juce::Justification::centredLeft, false);

        // Mini-repères aux extrémités du slider (sous le slider, côtés gauche/droit)
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        static const juce::Font fontTrimTick (juce::Font::getDefaultMonospacedFontName(), 6.0f, juce::Font::plain);
        g.setFont(fontTrimTick);
        const int sliderBottom = l.gaugeY + l.gaugeH + 1;
        if (sliderBottom + 7 <= l.miniBlockY + l.miniBlockH)
        {
            // Repère gauche = minimum (-24), repère droit = maximum (+12)
            g.drawText("-24", l.margin, sliderBottom, 20, 7,
                       juce::Justification::centredLeft, false);
            g.drawText("+12", l.w - l.margin - 20, sliderBottom, 20, 7,
                       juce::Justification::centredRight, false);
        }
    }

    // ── Label « AUTO » sous le label automixGainDb ────────────────────────────
    // On dessine un petit en-tête "AUTO" au-dessus du label m_automixLabel
    if (l.automixLabelH > 0)
    {
        g.setColour(juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
        static const juce::Font fontAutomix (juce::Font::getDefaultSansSerifFontName(), 6.5f, juce::Font::plain);
        g.setFont(fontAutomix);
        g.drawText("AUTOMIX", l.margin, l.automixLabelY - 8,
                   l.w - l.margin * 2, 8,
                   juce::Justification::centred, false);
    }
}

// ── resized — disposition des composants ─────────────────────────────────────
// Ordre : en-tête → GRP/OVR → AUTO/LINK → PAN → TRIM (horiz) → MUTE → fader → SOLO
void ChannelStripComponent::resized()
{
    const auto l = computeLayout();

    // En-tête : nom CH et numéro à droite
    m_nameLabel.setBounds(l.margin, 2, l.numLabelX - l.margin - 2, 13);
    m_numLabel.setBounds(l.numLabelX, 2, l.numLabelW, 13);

    // Ligne groupe : pastille (dessinée dans paint), bouton OVR
    m_groupBadge.setBounds(l.margin, l.grpRowY, 18, l.grpRowH);
    m_ovrButton.setBounds(l.ovrBtnX, l.grpRowY, l.ovrBtnW, l.grpRowH);

    // AUTO + LINK (côte à côte sur la même ligne)
    {
        const int rowW = l.w - l.margin * 2;
        const int gap  = 3;
        const int autoW = (rowW - gap) * 55 / 100;   // AUTO ~55 %
        const int linkW = rowW - gap - autoW;         // LINK le reste
        m_autoButton.setBounds(l.margin, l.autoY, autoW, l.autoH);
        m_linkButton.setBounds(l.margin + autoW + gap, l.autoY, linkW, l.autoH);
    }

    // PAN
    m_panSlider.setBounds(l.margin, l.panY, l.knobSize, l.panH);
    const int panLabelX = l.margin + l.knobSize + 2;
    const int panLabelW = juce::jmax(1, l.w - panLabelX - l.margin);
    m_panLabel.setBounds(panLabelX, l.panY + 5, panLabelW, 18);

    // Bloc TRIM horizontal : slider pleine largeur, valeur dB intégrée dans la ligne du haut.
    // Ligne du haut (l.miniBlockY) : "TRIM" à gauche, valeur dB à droite (pas de label séparé).
    // m_trimValueLabel est positionné à droite sur la ligne du haut.
    {
        const int rowW     = l.w - l.margin * 2;
        const int labelW   = 28;   // largeur du label "TRIM"
        const int valueW   = rowW - labelW - 2;
        // trimValueLabel à droite sur la ligne du haut (hauteur 10 px)
        m_trimValueLabel.setBounds(l.margin + labelW + 2, l.miniBlockY,
                                   valueW, 10);
        // Slider horizontal : occupe toute la largeur sur la 2e ligne
        m_trimSlider.setBounds(l.trimX, l.gaugeY, l.trimW, l.gaugeH);
    }

    // MUTE
    m_muteButton.setBounds(l.margin, l.muteY, l.w - l.margin * 2, l.muteH);

    // Valeur dB fader (consigne) + niveau de sortie live
    m_faderValueLabel.setBounds(l.margin, l.valY, l.w - l.margin * 2, l.valH);
    m_levelLabel.setBounds(l.margin, l.levelY, l.w - l.margin * 2, l.levelH);

    // Grand fader (le vu-mètre est dessiné dans paint())
    if (l.faderH > 10)
        m_faderSlider.setBounds(l.margin, l.faderY, l.faderW, l.faderH);

    // Overlay repère fantôme : couvre toute la tranche (transparent, non-interactif)
    m_ghostOverlay.setBounds(getLocalBounds());

    // Label AUTOMIX (gain automix de la voie, avec signe) — au-dessus du SOLO
    m_automixLabel.setBounds(l.margin, l.automixLabelY, l.w - l.margin * 2, l.automixLabelH);

    // SOLO
    m_soloButton.setBounds(l.margin, l.soloY, l.w - l.margin * 2, l.soloH);
}

} // namespace mixme::console
