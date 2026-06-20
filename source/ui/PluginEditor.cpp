#include "PluginEditor.h"
#include "../plugin/PluginProcessor.h"
#include "../plugin/ParameterIDs.h"

#include <algorithm>  // std::clamp (utilisé dans paintAutomixGainBar)

namespace mixme {

// =============================================================================
// Constantes de layout
// =============================================================================
namespace {
    constexpr int kDefaultWidth  = 520;
    constexpr int kDefaultHeight = 600;  // agrandi pour loger le panneau Automix étendu
    constexpr int kMinWidth      = 400;
    constexpr int kMinHeight     = 480;
    constexpr int kMaxWidth      = 700;
    constexpr int kMaxHeight     = 800;

    constexpr int kHeaderH       = 40;   ///< hauteur du bandeau titre/mode
    constexpr int kMeterFaderH   = 180;  ///< hauteur zone mètres + fader
    constexpr int kRiderPanelH   = 180;  ///< hauteur panneau Rider
    // Panneau Automix étendu : 3 knobs (row 1) + Channel/Override (row 2) + NOM/Gain (row 3).
    // 16 px titre groupe + 3 rangées × ~55 px + marges ≈ 195 px
    constexpr int kAutomixPanelH = 200;  ///< hauteur panneau Automix (étendu)
    constexpr int kCommonPanelH  = 80;   ///< hauteur panneau commun (attack/release)
    constexpr int kMargin        = 8;
    constexpr int kItemMargin    = 4;

    // Échelle du bargraph de gain automix : -24..+12 dB.
    // -24 dB = silence quasi-total sur un canal (tous les autres parlent)
    // +12 dB = gain maximum réservé (théorique avec 1 mic actif parmi N)
    // 0 dB   = gain neutre (matérialisé par un repère blanc au milieu du bargraph)
    constexpr float kAutomixGainMinDb = -24.0f;
    constexpr float kAutomixGainMaxDb = +12.0f;
} // namespace

// =============================================================================
// Constructeur
// =============================================================================
MixMeAudioProcessorEditor::MixMeAudioProcessorEditor(PluginProcessor& processor)
    : AudioProcessorEditor(&processor)
    , m_processor(processor)
    , m_inputMeter (processor.getInputLevelDb(),  "IN")
    , m_outputMeter(processor.getOutputLevelDb(), "OUT")
    , m_riderFader (processor.getRiderGainDb(),   processor.getAPVTS())
{
    // ── LookAndFeel ───────────────────────────────────────────────────────────
    // Appliqué en premier pour que tous les composants enfants héritent du style.
    setLookAndFeel(&m_lookAndFeel);

    // ── ComboBox Mode ─────────────────────────────────────────────────────────
    m_modeCombo.addItem("Rider",   1);
    m_modeCombo.addItem("Automix", 2);
    m_modeCombo.setJustificationType(juce::Justification::centred);
    m_modeLabel.setText("Mode", juce::dontSendNotification);
    m_modeLabel.setFont(juce::Font(11.0f));
    m_modeLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(m_modeCombo);
    addAndMakeVisible(m_modeLabel);

    // ── Bouton Bypass ─────────────────────────────────────────────────────────
    m_bypassButton.setButtonText("BYPASS");
    addAndMakeVisible(m_bypassButton);

    // ── Vu-mètres ─────────────────────────────────────────────────────────────
    addAndMakeVisible(m_inputMeter);
    addAndMakeVisible(m_outputMeter);

    // ── Fader Rider animé ─────────────────────────────────────────────────────
    addAndMakeVisible(m_riderFader);

    // ── GroupComponents ───────────────────────────────────────────────────────
    m_riderGroup.setText("Rider");
    m_automixGroup.setText("Automix");
    addAndMakeVisible(m_riderGroup);
    addAndMakeVisible(m_automixGroup);

    // ── Sliders Rider ─────────────────────────────────────────────────────────
    setupSliderWithLabel(m_targetSlider,      m_targetLabel,      "Target");
    setupSliderWithLabel(m_sensitivitySlider, m_sensitivityLabel, "Sensitivity");
    setupSliderWithLabel(m_rangeMinSlider,    m_rangeMinLabel,    "Min");
    setupSliderWithLabel(m_rangeMaxSlider,    m_rangeMaxLabel,    "Max");
    setupSliderWithLabel(m_idleDbSlider,      m_idleDbLabel,      "Idle");
    setupSliderWithLabel(m_musicSensSlider,   m_musicSensLabel,   "Music");

    // ── Sliders Automix ───────────────────────────────────────────────────────
    // groupId : entier 1..8, affichage avec snap
    setupSliderWithLabel(m_groupIdSlider,  m_groupIdLabel,  "Group");
    m_groupIdSlider.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    m_groupIdSlider.setNumDecimalPlacesToDisplay(0);

    setupSliderWithLabel(m_weightDbSlider, m_weightDbLabel, "Weight");
    setupSliderWithLabel(m_nomLimitSlider, m_nomLimitLabel, "NOM Limit");
    m_nomLimitSlider.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    m_nomLimitSlider.setNumDecimalPlacesToDisplay(0);

    // ── Automix : ComboBox Channel Mode (Auto / Man / Mute) ──────────────────
    // Mode par canal : Auto = le moteur gère le gain-sharing,
    // Man = canal à gain fixe unité (pas dans la somme de gain-sharing), Mute = coupé.
    m_channelModeCombo.addItem("Auto", 1);
    m_channelModeCombo.addItem("Man",  2);
    m_channelModeCombo.addItem("Mute", 3);
    m_channelModeCombo.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(m_channelModeCombo);

    m_channelModeLabel.setText("Channel", juce::dontSendNotification);
    m_channelModeLabel.setFont(juce::Font(10.0f));
    m_channelModeLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(m_channelModeLabel);

    // ── Automix : Override (priorité présentateur) ────────────────────────────
    // Quand actif, ce canal reçoit la priorité (override gain-sharing). Le bouton
    // s'affiche en orange (kColorAccentSecond) pour être immédiatement repérable.
    // On surcharge la couleur tickColourId sur ce bouton précis : drawToggleButton
    // utilisera findColour(tickColourId) comme couleur d'accent quand le bouton
    // est actif, laissant le bypass (cyan) inchangé.
    m_overrideButton.setButtonText("OVERRIDE");
    m_overrideButton.setClickingTogglesState(true);
    m_overrideButton.setColour(juce::ToggleButton::tickColourId,
                               juce::Colour(MixMeLookAndFeel::kColorAccentSecond));
    addAndMakeVisible(m_overrideButton);

    // ── Automix : NOM (Number of Open Mics) ──────────────────────────────────
    // Mis à jour par le Timer via getNomCount() — atomic, pas de lock.
    m_nomCountCaption.setText("NOM", juce::dontSendNotification);
    m_nomCountCaption.setFont(juce::Font(10.0f));
    m_nomCountCaption.setJustificationType(juce::Justification::centredRight);
    m_nomCountCaption.setColour(juce::Label::textColourId,
                                juce::Colour(MixMeLookAndFeel::kColorTextSecondary));
    addAndMakeVisible(m_nomCountCaption);

    m_nomCountLabel.setText("-", juce::dontSendNotification);
    m_nomCountLabel.setFont(juce::Font(14.0f, juce::Font::bold));
    m_nomCountLabel.setJustificationType(juce::Justification::centredLeft);
    m_nomCountLabel.setColour(juce::Label::textColourId,
                               juce::Colour(MixMeLookAndFeel::kColorAccent));
    addAndMakeVisible(m_nomCountLabel);

    // ── Automix : Gain automix du canal ──────────────────────────────────────
    // Légende et valeur numérique (le bargraph est dessiné dans paint()).
    m_automixGainCaption.setText("Gain", juce::dontSendNotification);
    m_automixGainCaption.setFont(juce::Font(10.0f));
    m_automixGainCaption.setJustificationType(juce::Justification::centredRight);
    m_automixGainCaption.setColour(juce::Label::textColourId,
                                   juce::Colour(MixMeLookAndFeel::kColorTextSecondary));
    addAndMakeVisible(m_automixGainCaption);

    m_automixGainLabel.setText("0.0 dB", juce::dontSendNotification);
    m_automixGainLabel.setFont(juce::Font(11.0f));
    m_automixGainLabel.setJustificationType(juce::Justification::centredLeft);
    m_automixGainLabel.setColour(juce::Label::textColourId,
                                  juce::Colour(MixMeLookAndFeel::kColorTextPrimary));
    addAndMakeVisible(m_automixGainLabel);

    // ── Sliders communs ───────────────────────────────────────────────────────
    setupSliderWithLabel(m_attackSlider,  m_attackLabel,  "Attack");
    setupSliderWithLabel(m_releaseSlider, m_releaseLabel, "Release");

    // ── APVTS Attachments ─────────────────────────────────────────────────────
    auto& apvts = processor.getAPVTS();

    m_modeAttachment   = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
                            apvts, params::kMode, m_modeCombo);
    m_bypassAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                            apvts, params::kBypass, m_bypassButton);

    // Communs
    m_attackAttachment  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                            apvts, params::kAttackMs,  m_attackSlider);
    m_releaseAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                            apvts, params::kReleaseMs, m_releaseSlider);

    // Rider
    m_targetAttachment      = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kTarget,      m_targetSlider);
    m_sensitivityAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kSensitivity, m_sensitivitySlider);
    m_rangeMinAttachment    = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kRangeMin,    m_rangeMinSlider);
    m_rangeMaxAttachment    = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kRangeMax,    m_rangeMaxSlider);
    m_idleDbAttachment      = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kIdleDb,      m_idleDbSlider);
    m_musicSensAttachment   = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                                apvts, params::kMusicSens,   m_musicSensSlider);

    // Automix
    m_groupIdAttachment  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                            apvts, params::kGroupId,   m_groupIdSlider);
    m_weightDbAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                            apvts, params::kWeightDb,  m_weightDbSlider);
    m_nomLimitAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                            apvts, params::kNomLimit,  m_nomLimitSlider);
    m_channelModeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
                                apvts, params::kChannelMode, m_channelModeCombo);
    m_overrideAttachment    = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                                apvts, params::kOverride,    m_overrideButton);

    // ── Taille / redimensionnement ────────────────────────────────────────────
    setResizable(true, true);
    setResizeLimits(kMinWidth, kMinHeight, kMaxWidth, kMaxHeight);
    setSize(kDefaultWidth, kDefaultHeight);

    // ── Mettre à jour la visibilité initiale selon le mode ───────────────────
    updateModeVisibility();

    // ── Abonnement aux changements de mode (pour basculer les panneaux) ───────
    // Le ComboBox notifiera resized/updateModeVisibility via son listener.
    m_modeCombo.onChange = [this] { updateModeVisibility(); repaint(); };

    // ── Timer UI à 30 Hz (lecture atomics) ───────────────────────────────────
    startTimerHz(30);
}

// =============================================================================
// Destructeur
// =============================================================================
MixMeAudioProcessorEditor::~MixMeAudioProcessorEditor()
{
    // Ordre important pour éviter les dangling references :
    // 1. Arrêter le timer (plus aucun timerCallback après cette ligne).
    stopTimer();

    // 2. Détruire les attachments AVANT les sliders/composants (ordre RAII).
    //    Les unique_ptr membres sont détruits dans l'ordre inverse de déclaration
    //    par le compilateur -> l'attachment est déclaré APRÈS le composant ->
    //    il est détruit EN PREMIER : c'est l'ordre correct.
    //    (Voir Scott Meyers "Effective C++" Item 8 : membre destructor order).

    // 3. Retirer le LookAndFeel AVANT la destruction des composants enfants.
    //    JUCE exige que le LookAndFeel soit retiré avant d'être détruit.
    setLookAndFeel(nullptr);
}

// =============================================================================
// Helper : configuration d'un Slider rotatif + Label
// =============================================================================
void MixMeAudioProcessorEditor::setupSliderWithLabel(juce::Slider& slider,
                                                      juce::Label&  label,
                                                      const juce::String& labelText,
                                                      juce::Slider::SliderStyle style)
{
    slider.setSliderStyle(style);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 60, 14);
    slider.setDoubleClickReturnValue(true, 0.0);  // double-clic = reset
    addAndMakeVisible(slider);

    label.setText(labelText, juce::dontSendNotification);
    label.setFont(juce::Font(10.0f));
    label.setJustificationType(juce::Justification::centred);
    label.attachToComponent(&slider, false);  // label au-dessus du slider
    addAndMakeVisible(label);
}

// =============================================================================
// updateModeVisibility — bascule Rider / Automix
// =============================================================================
void MixMeAudioProcessorEditor::updateModeVisibility()
{
    const bool isRider = (m_modeCombo.getSelectedId() == 1);

    // Panneau Rider
    m_riderGroup.setVisible(isRider);
    m_targetSlider.setVisible(isRider);
    m_targetLabel.setVisible(isRider);
    m_sensitivitySlider.setVisible(isRider);
    m_sensitivityLabel.setVisible(isRider);
    m_rangeMinSlider.setVisible(isRider);
    m_rangeMinLabel.setVisible(isRider);
    m_rangeMaxSlider.setVisible(isRider);
    m_rangeMaxLabel.setVisible(isRider);
    m_idleDbSlider.setVisible(isRider);
    m_idleDbLabel.setVisible(isRider);
    m_musicSensSlider.setVisible(isRider);
    m_musicSensLabel.setVisible(isRider);

    // Le fader animé n'a de sens qu'en mode Rider
    m_riderFader.setVisible(isRider);

    // Panneau Automix (contrôles visibles uniquement en mode Automix)
    const bool isAutomix = !isRider;
    m_automixGroup.setVisible(isAutomix);
    m_groupIdSlider.setVisible(isAutomix);
    m_groupIdLabel.setVisible(isAutomix);
    m_weightDbSlider.setVisible(isAutomix);
    m_weightDbLabel.setVisible(isAutomix);
    m_nomLimitSlider.setVisible(isAutomix);
    m_nomLimitLabel.setVisible(isAutomix);
    // Nouveaux contrôles Automix
    m_channelModeCombo.setVisible(isAutomix);
    m_channelModeLabel.setVisible(isAutomix);
    m_overrideButton.setVisible(isAutomix);
    m_nomCountCaption.setVisible(isAutomix);
    m_nomCountLabel.setVisible(isAutomix);
    m_automixGainCaption.setVisible(isAutomix);
    m_automixGainLabel.setVisible(isAutomix);
    // Le bargraph de gain automix est dessiné dans paint() ; on déclenche un repaint
    // pour qu'il apparaisse/disparaisse avec le panneau.
    repaint();

    // Les vu-mètres sont toujours visibles dans les 2 modes.
}

// =============================================================================
// timerCallback — 30 Hz, lecture des atomics, mise à jour UI
// =============================================================================
void MixMeAudioProcessorEditor::timerCallback()
{
    // Lecture lock-free des atomics de visualisation du Processor.
    // Les métriques sont publiées par l'audio thread avec memory_order_relaxed.
    // On lit ici avec relaxed aussi (pas de synchronisation stricte requise).
    // AUCUN lock, AUCUN accès DSP direct — uniquement getters atomiques du Processor.

    m_inputMeter.update();
    m_outputMeter.update();

    // Mise à jour du fader animé (lecture du mirror atomic riderGain).
    m_riderFader.update();

    // Mettre à jour l'indicateur RIDE/READ du fader (BUG 2).
    // L'ancienne heuristique comparait le mirror (moteur) au paramètre APVTS
    // (hôte) : non distinctive (en Read le mirror reflète AUSSI la valeur hôte ->
    // écart nul -> toujours "RIDE"). On lit désormais l'état Read RÉEL exposé par
    // le Processor : isHostReadActive() est true quand l'hôte pilote (automation
    // Read), false quand le moteur Rider pilote. setRideActive(true) = badge RIDE,
    // donc RIDE = !isHostReadActive().
    m_riderFader.setRideActive(! m_processor.isHostReadActive());

    // ── Afficheurs Automix (mis à jour uniquement si le panneau est visible) ──
    // On évite le travail inutile en mode Rider. La lecture atomique est
    // négligeable, mais on évite de modifier des Labels invisibles sans raison.
    const bool isAutomix = (m_modeCombo.getSelectedId() == 2);
    if (isAutomix)
    {
        // NOM — nombre de micros ouverts dans le groupe (entier).
        // Getter atomic relaxed : RT-safe, pas de lock.
        const int nom = m_processor.getNomCount();
        m_nomCountLabel.setText(juce::String(nom), juce::dontSendNotification);

        // Gain automix du canal (dB flottant).
        // Lissage UI cosmétique : coefficient 0.7 pour un affichage lisible
        // à 30 Hz sans sauts brusques (purement visuel, pas du DSP).
        const float rawGainDb = m_processor.getAutomixGainDb();
        constexpr float kGainSmooth = 0.7f;
        m_automixGainDisplay = kGainSmooth * m_automixGainDisplay
                             + (1.0f - kGainSmooth) * rawGainDb;

        // Label numérique
        m_automixGainLabel.setText(juce::String(m_automixGainDisplay, 1) + " dB",
                                   juce::dontSendNotification);

        // Déclenche le repaint du bargraph (dessiné dans paint())
        repaint(m_automixGainBarBounds);
    }
}

// =============================================================================
// paint()
// =============================================================================
void MixMeAudioProcessorEditor::paint(juce::Graphics& g)
{
    // Fond principal
    g.fillAll(juce::Colour(MixMeLookAndFeel::kColorBackground));

    // Titre en haut à gauche
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorAccent));
    g.setFont(juce::Font(18.0f, juce::Font::bold));
    g.drawText("MixMe",
               kMargin, 0, 120, kHeaderH,
               juce::Justification::centredLeft, false);

    // Ligne de séparation sous le header
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorBorder));
    g.drawHorizontalLine(kHeaderH, static_cast<float>(kMargin),
                         static_cast<float>(getWidth() - kMargin));

    // Fond des sections (panneaux légèrement surélevés)
    const int meterFaderY = kHeaderH + kMargin;
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorPanel));
    g.fillRoundedRectangle(static_cast<float>(kMargin),
                           static_cast<float>(meterFaderY),
                           static_cast<float>(getWidth() - kMargin * 2),
                           static_cast<float>(kMeterFaderH),
                           4.0f);

    // ── Bargraph gain automix (dessiné seulement si le panneau Automix est affiché) ──
    // Les Labels composants sont cachés/affichés par updateModeVisibility ; le
    // bargraph est un dessin custom dans paint() qui suit la même visibilité.
    if (m_automixGroup.isVisible() && !m_automixGainBarBounds.isEmpty())
        paintAutomixGainBar(g, m_automixGainBarBounds, m_automixGainDisplay);
}

// =============================================================================
// paintAutomixGainBar — bargraph horizontal du gain automix [-24..+12 dB]
// =============================================================================
void MixMeAudioProcessorEditor::paintAutomixGainBar(juce::Graphics& g,
                                                     juce::Rectangle<int> bounds,
                                                     float gainDb) const
{
    // Clamp dans la plage de l'échelle choisie
    const float clamped = std::clamp(gainDb, kAutomixGainMinDb, kAutomixGainMaxDb);
    const float range   = kAutomixGainMaxDb - kAutomixGainMinDb; // 36 dB

    // Position normalisée 0..1 (0 = min, 1 = max)
    const float norm = (clamped - kAutomixGainMinDb) / range;

    // Position de 0 dB dans le bargraph (repère neutre)
    const float normZero = (0.0f - kAutomixGainMinDb) / range;

    const auto b        = bounds.toFloat();
    const float barX    = b.getX();
    const float barY    = b.getY();
    const float barW    = b.getWidth();
    const float barH    = b.getHeight();
    const float zeroX   = barX + normZero * barW;  // position du 0 dB
    const float curX    = barX + norm * barW;       // position courante

    // ── Fond du bargraph ─────────────────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorControl));
    g.fillRoundedRectangle(barX, barY, barW, barH, 2.0f);

    // ── Remplissage selon la valeur ───────────────────────────────────────────
    // Gain négatif (canal atténué) : rouge/orange, de 0 dB vers la gauche.
    // Gain positif (canal favorisé) : cyan/teal, de 0 dB vers la droite.
    if (gainDb < 0.0f)
    {
        // Atténuation : barre allant de curX à zeroX (vers la droite depuis la gauche)
        const float fillX = curX;
        const float fillW = zeroX - curX;
        if (fillW > 0.0f)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorAccentSecond).withAlpha(0.8f));
            g.fillRoundedRectangle(fillX, barY + 1.0f, fillW, barH - 2.0f, 1.0f);
        }
    }
    else
    {
        // Gain positif : barre allant de zeroX à curX
        const float fillW = curX - zeroX;
        if (fillW > 0.0f)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorAccent).withAlpha(0.8f));
            g.fillRoundedRectangle(zeroX, barY + 1.0f, fillW, barH - 2.0f, 1.0f);
        }
    }

    // ── Repère 0 dB (gain neutre) ───────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextPrimary));
    g.fillRect(zeroX - 1.0f, barY, 2.0f, barH);

    // ── Bordure ──────────────────────────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorBorder));
    g.drawRoundedRectangle(barX, barY, barW, barH, 2.0f, 1.0f);
}

// =============================================================================
// resized()
// =============================================================================
void MixMeAudioProcessorEditor::resized()
{
    auto area = getLocalBounds().reduced(kMargin);

    // ── Header ────────────────────────────────────────────────────────────────
    layoutHeader(area);

    area.removeFromTop(kItemMargin);

    // ── Zone mètres + fader ───────────────────────────────────────────────────
    {
        auto meterArea = area.removeFromTop(kMeterFaderH);
        layoutMetersAndFader(meterArea);
    }

    area.removeFromTop(kItemMargin * 2);

    // Les panneaux Rider et Automix occupent la même zone (superposés).
    // On utilise la hauteur du panneau le plus grand pour réserver l'espace,
    // puis on positionne les deux panneaux sur le même rectangle.
    // La visibilité (setVisible) détermine lequel est affiché à un instant donné.
    const int modePanelH = std::max(kRiderPanelH, kAutomixPanelH);
    const int modePanelY = area.getY();

    // ── Panneau Rider ─────────────────────────────────────────────────────────
    {
        auto riderArea = juce::Rectangle<int>(area.getX(), modePanelY,
                                              area.getWidth(), kRiderPanelH);
        layoutRiderPanel(riderArea);
    }

    // ── Panneau Automix (même origine X/Y, hauteur potentiellement différente) ──
    {
        auto automixArea = juce::Rectangle<int>(area.getX(), modePanelY,
                                                area.getWidth(), kAutomixPanelH);
        layoutAutomixPanel(automixArea);
    }

    // Avancer 'area' en dessous des deux panneaux superposés.
    area.removeFromTop(modePanelH + kItemMargin * 2);

    // ── Panneau commun (Attack / Release) ─────────────────────────────────────
    {
        auto commonArea = area.removeFromTop(kCommonPanelH);
        layoutCommonPanel(commonArea);
    }
}

// =============================================================================
// layoutHeader
// =============================================================================
void MixMeAudioProcessorEditor::layoutHeader(juce::Rectangle<int>& area)
{
    auto headerRow = area.removeFromTop(kHeaderH);

    // Titre (espace fixe à gauche, géré dans paint())
    headerRow.removeFromLeft(80);

    // Label "Mode"
    m_modeLabel.setBounds(headerRow.removeFromLeft(40));

    // ComboBox Mode
    auto modeBox = headerRow.removeFromLeft(100);
    modeBox.reduce(0, 6);
    m_modeCombo.setBounds(modeBox);

    // Bypass (à droite)
    auto bypassArea = headerRow.removeFromRight(70);
    bypassArea.reduce(0, 6);
    m_bypassButton.setBounds(bypassArea);
}

// =============================================================================
// layoutMetersAndFader
// =============================================================================
void MixMeAudioProcessorEditor::layoutMetersAndFader(juce::Rectangle<int>& area)
{
    area.reduce(kItemMargin, kItemMargin);

    // Vu-mètre IN (à gauche, largeur fixe)
    const int meterW = 36;
    m_inputMeter.setBounds(area.removeFromLeft(meterW));

    area.removeFromLeft(kItemMargin * 2);

    // Vu-mètre OUT (à droite, largeur fixe)
    m_outputMeter.setBounds(area.removeFromRight(meterW));

    area.removeFromRight(kItemMargin * 2);

    // Fader Rider animé (zone centrale restante)
    m_riderFader.setBounds(area);
}

// =============================================================================
// layoutRiderPanel
// =============================================================================
void MixMeAudioProcessorEditor::layoutRiderPanel(juce::Rectangle<int>& area)
{
    m_riderGroup.setBounds(area);
    area.reduce(kItemMargin * 2, 16); // laisser la place au titre du groupe

    // 6 knobs sur une rangée
    const int itemW = area.getWidth() / 6;

    auto rowAll = area;

    // Rangée unique de 6 knobs
    auto placeKnob = [&](juce::Slider& s, juce::Label& /*l*/) {
        auto cell = rowAll.removeFromLeft(itemW);
        cell.reduce(kItemMargin, 0);
        // Le label est attaché au slider (attachToComponent), on dimensionne juste le slider.
        // La Label prend 14 px au-dessus.
        s.setBounds(cell.withTrimmedTop(14));
    };

    placeKnob(m_targetSlider,      m_targetLabel);
    placeKnob(m_sensitivitySlider, m_sensitivityLabel);
    placeKnob(m_rangeMinSlider,    m_rangeMinLabel);
    placeKnob(m_rangeMaxSlider,    m_rangeMaxLabel);
    placeKnob(m_idleDbSlider,      m_idleDbLabel);
    placeKnob(m_musicSensSlider,   m_musicSensLabel);
}

// =============================================================================
// layoutAutomixPanel
// =============================================================================
// Organisation du panneau Automix (200 px) :
//
//   ┌─────────────────────────── Automix ───────────────────────────────────┐
//   │  [Group ◎]        [Weight ◎]        [NOM Limit ◎]                    │  ← row 1 : knobs (55 px)
//   │  Channel [Auto ▼]                  [OVERRIDE]                        │  ← row 2 : combo + bouton (30 px)
//   │  NOM  3            Gain  -3.2 dB  [████░░░░░░░░░░│░░░░░░░░░░░]       │  ← row 3 : NOM + bargraph gain (30 px)
//   └───────────────────────────────────────────────────────────────────────┘
//
// =============================================================================
void MixMeAudioProcessorEditor::layoutAutomixPanel(juce::Rectangle<int>& area)
{
    m_automixGroup.setBounds(area);
    area.reduce(kItemMargin * 2, 16); // titre du groupe

    // ── Rangée 1 : 3 knobs (Group / Weight / NOM Limit) ──────────────────────
    {
        const int rowH  = 60;
        auto row1       = area.removeFromTop(rowH);
        const int itemW = row1.getWidth() / 3;

        auto placeKnob = [&](juce::Slider& s, juce::Label&) {
            auto cell = row1.removeFromLeft(itemW);
            cell.reduce(kItemMargin, 0);
            s.setBounds(cell.withTrimmedTop(14));
        };

        placeKnob(m_groupIdSlider,  m_groupIdLabel);
        placeKnob(m_weightDbSlider, m_weightDbLabel);
        placeKnob(m_nomLimitSlider, m_nomLimitLabel);
    }

    area.removeFromTop(kItemMargin);

    // ── Rangée 2 : Channel Mode + Override ───────────────────────────────────
    {
        const int rowH = 30;
        auto row2 = area.removeFromTop(rowH);

        // Label "Channel"
        auto labelArea = row2.removeFromLeft(52);
        m_channelModeLabel.setBounds(labelArea);

        // ComboBox (largeur fixe)
        auto comboArea = row2.removeFromLeft(80);
        comboArea.reduce(0, 4);
        m_channelModeCombo.setBounds(comboArea);

        row2.removeFromLeft(kItemMargin * 2);

        // Bouton Override (reste de la ligne, à droite)
        auto overrideArea = row2.removeFromRight(90);
        overrideArea.reduce(0, 3);
        m_overrideButton.setBounds(overrideArea);
    }

    area.removeFromTop(kItemMargin);

    // ── Rangée 3 : NOM count + Gain bargraph ─────────────────────────────────
    {
        const int rowH = 28;
        auto row3 = area.removeFromTop(rowH);

        // NOM : légende + valeur (côté gauche)
        auto nomCaptionArea = row3.removeFromLeft(34);
        m_nomCountCaption.setBounds(nomCaptionArea);

        auto nomValueArea = row3.removeFromLeft(24);
        m_nomCountLabel.setBounds(nomValueArea);

        row3.removeFromLeft(kItemMargin * 2);

        // Gain : légende + valeur numérique (texte), puis bargraph
        auto gainCaptionArea = row3.removeFromLeft(30);
        m_automixGainCaption.setBounds(gainCaptionArea);

        auto gainValueArea = row3.removeFromLeft(58);
        m_automixGainLabel.setBounds(gainValueArea);

        row3.removeFromLeft(kItemMargin);

        // Zone bargraph (le reste de la ligne)
        m_automixGainBarBounds = row3.reduced(0, 4);
    }
}

// =============================================================================
// layoutCommonPanel
// =============================================================================
void MixMeAudioProcessorEditor::layoutCommonPanel(juce::Rectangle<int>& area)
{
    area.reduce(kItemMargin, 0);

    const int itemW = area.getWidth() / 2;

    auto placeKnob = [&](juce::Slider& s, juce::Label& /*l*/) {
        auto cell = area.removeFromLeft(itemW);
        cell.reduce(kItemMargin, 0);
        s.setBounds(cell.withTrimmedTop(14));
    };

    placeKnob(m_attackSlider,  m_attackLabel);
    placeKnob(m_releaseSlider, m_releaseLabel);
}

} // namespace mixme
