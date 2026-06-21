#include "ConsoleEditor.h"
#include "EqEditorComponent.h"
#include "../ConsoleParameterIDs.h"

// =============================================================================
// ConsoleEditor.cpp — éditeur principal de MixMe (Phase 5 — remaniement).
//
// Layout simplifié :
//   Top bar épurée : PRESET · CLR SOLO · [ Mixme | Dyn/EQ ] · MIXME
//   Pas de panneau gauche (supprimé) — les 16 tranches récupèrent toute la largeur.
//   Panneau droit : MUTE OVERRIDE a/b/c + 4 banques LAYERS.
//   Master : inchangé.
//
// AUCUN accès DSP depuis cette classe. AUCUN lock.
// =============================================================================

namespace mixme::console {

using namespace mixme::console::params;

// ── Helpers locaux ────────────────────────────────────────────────────────────
namespace {
    // Calcule la taille initiale bornée à ~95 % de l'aire utile de l'écran.
    static juce::Rectangle<int> computeInitialSize(int targetW, int targetH)
    {
        const auto& displays = juce::Desktop::getInstance().getDisplays();
        const auto* primary  = displays.getPrimaryDisplay();
        if (primary == nullptr)
            return { targetW, targetH };

        const auto area = primary->userArea;
        const int maxW  = juce::roundToInt(area.getWidth()  * 0.95f);
        const int maxH  = juce::roundToInt(area.getHeight() * 0.95f);
        return { juce::jmin(targetW, maxW), juce::jmin(targetH, maxH) };
    }

    void styleLayerBtn(juce::TextButton& btn, const juce::String& text,
                       bool isActive)
    {
        btn.setButtonText(text);
        btn.setComponentID("layer");
        btn.setClickingTogglesState(true);
        btn.setToggleState(isActive, juce::dontSendNotification);
        btn.setEnabled(true);
        btn.setAlpha(1.0f);
    }
} // namespace anon

// =============================================================================
// Constructeur
// =============================================================================
ConsoleEditor::ConsoleEditor(ConsoleAudioProcessor& processor)
    : juce::AudioProcessorEditor(processor)
    , m_processor(processor)
{
    setLookAndFeel(&m_laf);
    setResizable(true, true);
    // minW = 900 : sans panneau gauche, 16 strips + master + panneau droit tiennent.
    // minH = 560 : hauteur minimale acceptable pour les strips.
    setResizeLimits(900, 560, 3840, 2160);

    const auto initSize = computeInitialSize(kDefaultWidth, kDefaultHeight);
    setSize(initSize.getWidth(), initSize.getHeight());

    buildTopBar();
    buildStrips();
    buildMasterPanel();
    buildRightPanel();

    // Attachments master
    m_masterFaderAttach = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
                              processor.getAPVTS(), kMasterGain, m_masterFaderSlider);
    m_masterMuteAttach  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                              processor.getAPVTS(), kMasterMute, m_masterMuteBtn);

    // MODE DE SORTIE MIX / STEMS : toggle attaché à kMixOut. Le texte du bouton est
    // mis à jour sur changement d'état (et au timer) pour rester lisible.
    m_outModeAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                          processor.getAPVTS(), kMixOut, m_outModeBtn);

    // Attachments groupe MUTE OVERRIDE (déplacés depuis l'ex-panneau gauche,
    // toujours attachés aux mêmes paramètres APVTS kGroupMuteA/B/C, kGroupOverrideA/B/C)
    m_groupMuteAAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupMuteA, m_ovrMuteA);
    m_groupMuteBAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupMuteB, m_ovrMuteB);
    m_groupMuteCAttach = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupMuteC, m_ovrMuteC);
    m_groupOvrAAttach  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupOverrideA, m_ovrOvrA);
    m_groupOvrBAttach  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupOverrideB, m_ovrOvrB);
    m_groupOvrCAttach  = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                             processor.getAPVTS(), kGroupOverrideC, m_ovrOvrC);

    startTimerHz(30);
}

// =============================================================================
// Destructeur
// =============================================================================
ConsoleEditor::~ConsoleEditor()
{
    stopTimer();

    // Détruire les attachments avant leurs composants cibles (ordre inverse de création)
    m_groupOvrCAttach.reset();
    m_groupOvrBAttach.reset();
    m_groupOvrAAttach.reset();
    m_groupMuteCAttach.reset();
    m_groupMuteBAttach.reset();
    m_groupMuteAAttach.reset();

    m_outModeAttach.reset();

    m_masterMuteAttach.reset();
    m_masterFaderAttach.reset();

    // Éditeurs alternatifs : détruits proprement (attachments internes inclus).
    m_denoiseEditor.reset();
    m_dynEditor.reset();
    m_eqEditor.reset();

    for (auto& s : m_strips) s.reset();

    setLookAndFeel(nullptr);
}

// =============================================================================
// buildTopBar — épurée : PRESET · CLR SOLO · [ Mixme | Dyn/EQ ] · MIXME
// =============================================================================
void ConsoleEditor::buildTopBar()
{
    // PRESET (cosmétique)
    m_presetBtn.setButtonText("PRESET");
    m_presetBtn.setComponentID("topbar");
    m_presetBtn.setClickingTogglesState(false);
    addAndMakeVisible(m_presetBtn);

    // CLR SOLO (fonctionnel)
    m_clearSoloBtn.setButtonText("CLR SOLO");
    m_clearSoloBtn.setComponentID("clearsolo");
    m_clearSoloBtn.setClickingTogglesState(false);
    m_clearSoloBtn.onClick = [this]()
    {
        const int numCh = m_processor.getConsoleNumChannels();
        for (int ch = 0; ch < numCh; ++ch)
        {
            if (auto* param = m_processor.getAPVTS().getParameter(chParam(ch, kChSolo)))
                param->setValueNotifyingHost(0.0f);
        }
    };
    addAndMakeVisible(m_clearSoloBtn);

    // MODE DE SORTIE MIX / STEMS (toggle attaché à kMixOut). ON = MIX (somme stéréo
    // sur 1/2), OFF = STEMS (par-voie). Le texte reflète l'état d'un coup d'œil.
    m_outModeBtn.setComponentID("topbar");
    m_outModeBtn.setClickingTogglesState(true);
    m_outModeBtn.onStateChange = [this]()
    {
        m_outModeBtn.setButtonText(m_outModeBtn.getToggleState() ? "OUT: MIX"
                                                                 : "OUT: STEMS");
    };
    // Texte initial cohérent avec l'état courant (réglé par l'attachment ensuite).
    m_outModeBtn.setButtonText(m_outModeBtn.getToggleState() ? "OUT: MIX" : "OUT: STEMS");
    addAndMakeVisible(m_outModeBtn);

    // Bascule de vue : Mixme (strips) / Dyn/EQ
    // Bouton Mixme : actif par défaut, componentID "modeselector" pour le style LAF
    m_viewMixmeBtn.setButtonText("Mixme");
    m_viewMixmeBtn.setComponentID("modeselector");
    m_viewMixmeBtn.setClickingTogglesState(false);
    m_viewMixmeBtn.setToggleState(true, juce::dontSendNotification);
    m_viewMixmeBtn.onClick = [this]() { switchMode(0); };
    addAndMakeVisible(m_viewMixmeBtn);

    m_viewDynEQBtn.setButtonText("EQ");
    m_viewDynEQBtn.setComponentID("modeselector");
    m_viewDynEQBtn.setClickingTogglesState(false);
    m_viewDynEQBtn.setToggleState(false, juce::dontSendNotification);
    m_viewDynEQBtn.onClick = [this]() { switchMode(1); };
    addAndMakeVisible(m_viewDynEQBtn);

    m_viewDynBtn.setButtonText("Gate/Comp");
    m_viewDynBtn.setComponentID("modeselector");
    m_viewDynBtn.setClickingTogglesState(false);
    m_viewDynBtn.setToggleState(false, juce::dontSendNotification);
    m_viewDynBtn.onClick = [this]() { switchMode(2); };
    addAndMakeVisible(m_viewDynBtn);

    m_viewDenoiseBtn.setButtonText("Denoise");
    m_viewDenoiseBtn.setComponentID("modeselector");
    m_viewDenoiseBtn.setClickingTogglesState(false);
    m_viewDenoiseBtn.setToggleState(false, juce::dontSendNotification);
    m_viewDenoiseBtn.onClick = [this]() { switchMode(3); };
    addAndMakeVisible(m_viewDenoiseBtn);

    // Wordmark MIXME (label sobre, vert pâle)
    m_logoLabel.setText("MIXME", juce::dontSendNotification);
    m_logoLabel.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 13.0f, juce::Font::bold));
    m_logoLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFEAF6DD));
    m_logoLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(m_logoLabel);
}

// =============================================================================
// buildStrips + EqEditor
// =============================================================================
void ConsoleEditor::buildStrips()
{
    addAndMakeVisible(m_stripsArea);
    rebuildStripsForLayer(0);

    // EqEditor : créé une fois, visible seulement en mode Dyn/EQ.
    m_eqEditor = std::make_unique<EqEditorComponent>(m_processor.getAPVTS(),
                                                     m_processor);
    m_processor.setAnalyzerChannel(m_selectedChannel);
    m_eqEditor->setChannel(m_selectedChannel);
    addChildComponent(*m_eqEditor); // addChildComponent = invisible par défaut

    // DynamicsEditor (Gate/Comp) + DenoiseEditor : créés une fois, masqués.
    m_dynEditor = std::make_unique<DynamicsEditorComponent>(m_processor.getAPVTS(),
                                                            m_processor);
    m_dynEditor->setChannel(m_selectedChannel);
    addChildComponent(*m_dynEditor);

    m_denoiseEditor = std::make_unique<DenoiseEditorComponent>(m_processor.getAPVTS(),
                                                               m_processor);
    m_denoiseEditor->setChannel(m_selectedChannel);
    addChildComponent(*m_denoiseEditor);
}

void ConsoleEditor::rebuildStripsForLayer(int layerOffset)
{
    m_layerOffset = layerOffset;
    const int numActive = m_processor.getConsoleNumChannels();

    for (int i = 0; i < kNumStrips; ++i)
    {
        if (m_strips[i])
        {
            m_stripsArea.removeChildComponent(m_strips[i].get());
            m_strips[i].reset();
        }

        const int globalCh  = layerOffset + i;
        const bool inactive = (globalCh >= numActive);

        m_strips[i] = std::make_unique<ChannelStripComponent>(m_processor.getAPVTS());
        m_strips[i]->setChannelIndex(globalCh, inactive);
        // Callback de sélection : clic en-tête → selectChannel
        m_strips[i]->onSelect = [this](int ch) { selectChannel(ch); };
        // Highlight si c'est la voie sélectionnée
        m_strips[i]->setSelected(globalCh == m_selectedChannel);
        m_stripsArea.addAndMakeVisible(*m_strips[i]);
    }

    resized();
}

// =============================================================================
// buildMasterPanel
// =============================================================================
void ConsoleEditor::buildMasterPanel()
{
    addAndMakeVisible(m_masterPanel);

    m_masterTitle.setText("MASTER", juce::dontSendNotification);
    m_masterTitle.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 14.0f, juce::Font::bold));
    m_masterTitle.setColour(juce::Label::textColourId, juce::Colour(0xFFEAF6DD));
    m_masterTitle.setJustificationType(juce::Justification::centred);
    m_masterPanel.addAndMakeVisible(m_masterTitle);

    // LR / C / M (cosmétique)
    m_lrBtn.setButtonText("LR");
    m_lrBtn.setComponentID("automixon");
    m_lrBtn.setClickingTogglesState(true);
    m_lrBtn.setToggleState(true, juce::dontSendNotification);
    m_masterPanel.addAndMakeVisible(m_lrBtn);

    m_cBtn.setButtonText("C");
    m_cBtn.setComponentID("layer");
    m_cBtn.setClickingTogglesState(true);
    m_masterPanel.addAndMakeVisible(m_cBtn);

    m_mBtn.setButtonText("M");
    m_mBtn.setComponentID("layer");
    m_mBtn.setClickingTogglesState(true);
    m_masterPanel.addAndMakeVisible(m_mBtn);

    m_masterMuteBtn.setButtonText("MUTE");
    m_masterMuteBtn.setComponentID("mastermute");
    m_masterMuteBtn.setClickingTogglesState(true);
    m_masterPanel.addAndMakeVisible(m_masterMuteBtn);

    m_masterValueLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 22.0f, juce::Font::plain));
    m_masterValueLabel.setColour(juce::Label::textColourId, juce::Colour(0xFFCFE9BF));
    m_masterValueLabel.setJustificationType(juce::Justification::centred);
    m_masterValueLabel.setComponentID("mono");
    m_masterValueLabel.setText("0.0", juce::dontSendNotification);
    m_masterPanel.addAndMakeVisible(m_masterValueLabel);

    // Niveau de SORTIE master temps réel (dB), sous la valeur du fader.
    m_masterMeterLabel.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain));
    m_masterMeterLabel.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorAmber));
    m_masterMeterLabel.setJustificationType(juce::Justification::centred);
    m_masterMeterLabel.setComponentID("mono");
    m_masterMeterLabel.setText("-oo dB", juce::dontSendNotification);
    m_masterPanel.addAndMakeVisible(m_masterMeterLabel);

    m_masterFaderSlider.setSliderStyle(juce::Slider::LinearVertical);
    m_masterFaderSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_masterFaderSlider.setRange(-60.0, 10.0, 0.1);
    m_masterFaderSlider.setValue(0.0);
    m_masterFaderSlider.onValueChange = [this]()
    {
        m_masterValueLabel.setText(juce::String(m_masterFaderSlider.getValue(), 1),
                                   juce::dontSendNotification);
    };
    m_masterPanel.addAndMakeVisible(m_masterFaderSlider);

    m_masterMeterPainter.pMeterDb = &m_masterMeterDb;
    m_masterPanel.addAndMakeVisible(m_masterMeterPainter);
}

// =============================================================================
// buildRightPanel — MUTE OVERRIDE a/b/c + LAYERS (4 banques CH seulement)
// =============================================================================
void ConsoleEditor::buildRightPanel()
{
    addAndMakeVisible(m_rightPanel);

    // ── MUTE OVERRIDE ────────────────────────────────────────────────────────
    // Déplacé depuis l'ex-panneau gauche. Attachments inchangés (même params APVTS).
    m_ovrTitle.setText("MUTE OVERRIDE", juce::dontSendNotification);
    m_ovrTitle.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 9.0f, juce::Font::plain));
    m_ovrTitle.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    m_rightPanel.addAndMakeVisible(m_ovrTitle);

    // Helper pour les lignes M/O des groupes
    auto setupOvrRow = [this](juce::Label& lbl, const juce::String& text,
                              juce::TextButton& mBtn, juce::TextButton& oBtn,
                              uint32_t bgColor)
    {
        lbl.setText(text, juce::dontSendNotification);
        lbl.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 11.0f, juce::Font::bold));
        lbl.setColour(juce::Label::textColourId, juce::Colour(0xFFFFFFFF));
        lbl.setColour(juce::Label::backgroundColourId, juce::Colour(bgColor));
        lbl.setJustificationType(juce::Justification::centred);
        m_rightPanel.addAndMakeVisible(lbl);

        // Bouton M : rouge quand muté
        mBtn.setButtonText("M");
        mBtn.setComponentID("groupmute");
        mBtn.setClickingTogglesState(true);
        m_rightPanel.addAndMakeVisible(mBtn);

        // Bouton O : orange quand override actif
        oBtn.setButtonText("O");
        oBtn.setComponentID("groupoverride");
        oBtn.setClickingTogglesState(true);
        m_rightPanel.addAndMakeVisible(oBtn);
    };

    setupOvrRow(m_ovrLabelA, "a", m_ovrMuteA, m_ovrOvrA, ConsoleLookAndFeel::kColorGreen);
    setupOvrRow(m_ovrLabelB, "b", m_ovrMuteB, m_ovrOvrB, ConsoleLookAndFeel::kColorOrange);
    setupOvrRow(m_ovrLabelC, "c", m_ovrMuteC, m_ovrOvrC, ConsoleLookAndFeel::kColorBlue);

    // ── LAYERS (4 banques CH seulement) ──────────────────────────────────────
    m_layersTitle.setText("LAYERS", juce::dontSendNotification);
    m_layersTitle.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 10.0f, juce::Font::plain));
    m_layersTitle.setColour(juce::Label::textColourId, juce::Colour(ConsoleLookAndFeel::kColorInkSoft));
    m_rightPanel.addAndMakeVisible(m_layersTitle);

    styleLayerBtn(m_layerCH1,  "CH 1-16",  true);
    styleLayerBtn(m_layerCH17, "CH 17-32", false);
    styleLayerBtn(m_layerCH33, "CH 33-48", false);
    styleLayerBtn(m_layerCH49, "CH 49-64", false);

    // Callbacks de changement de layer
    auto makeLayerClick = [this](juce::TextButton& btn, int offset)
    {
        btn.onClick = [this, offset]()
        {
            m_layerCH1.setToggleState(offset == 0,   juce::dontSendNotification);
            m_layerCH17.setToggleState(offset == 16, juce::dontSendNotification);
            m_layerCH33.setToggleState(offset == 32, juce::dontSendNotification);
            m_layerCH49.setToggleState(offset == 48, juce::dontSendNotification);
            rebuildStripsForLayer(offset);
        };
    };

    makeLayerClick(m_layerCH1,  0);
    makeLayerClick(m_layerCH17, 16);
    makeLayerClick(m_layerCH33, 32);
    makeLayerClick(m_layerCH49, 48);

    m_rightPanel.addAndMakeVisible(m_layerCH1);
    m_rightPanel.addAndMakeVisible(m_layerCH17);
    m_rightPanel.addAndMakeVisible(m_layerCH33);
    m_rightPanel.addAndMakeVisible(m_layerCH49);
}

// =============================================================================
// paint
// =============================================================================
void ConsoleEditor::paint(juce::Graphics& g)
{
    juce::ColourGradient bg(juce::Colour(0xFF0F150D), (float)getWidth() * 0.5f, 0.0f,
                            juce::Colour(0xFF080B08), (float)getWidth() * 0.5f, (float)getHeight(),
                            false);
    g.setGradientFill(bg);
    g.fillAll();

    // Top bar background
    const auto b = getLocalBounds().reduced(6);
    juce::Rectangle<int> topBarR(b.getX(), b.getY(), b.getWidth(), 48);
    juce::ColourGradient tbGrad(juce::Colour(0xFF10160E), 0, (float)topBarR.getY(),
                                juce::Colour(0xFF0C110B), 0, (float)topBarR.getBottom(), false);
    g.setGradientFill(tbGrad);
    g.fillRoundedRectangle(topBarR.toFloat(), 7.0f);
    g.setColour(juce::Colour(ConsoleLookAndFeel::kColorFrameLine));
    g.drawRoundedRectangle(topBarR.toFloat().reduced(0.5f), 7.0f, 1.0f);
}

// =============================================================================
// resized — layout entièrement dérivé de getLocalBounds().
//
// Disposition :
//   [ top bar 48 px ]
//   [ strips (max) | master 128 px | right panel 130 px ]
//
// Le panneau gauche n'existe plus : les strips s'étendent de la gauche jusqu'au master.
// =============================================================================
void ConsoleEditor::resized()
{
    auto b   = getLocalBounds().reduced(6);
    const int gap = 6;

    // ── Top bar ────────────────────────────────────────────────────────────
    const int topBarH = 48;
    auto topBar = b.removeFromTop(topBarH);
    b.removeFromTop(gap);

    {
        auto tb = topBar.reduced(4, 2);

        // Droite : wordmark MIXME (~56 px)
        m_logoLabel.setBounds(tb.removeFromRight(56).reduced(0, 1));
        tb.removeFromRight(8);

        // Gauche : PRESET + CLR SOLO
        // "PRESET" 6 chars bold ~48 px → 58 px
        m_presetBtn.setBounds(tb.removeFromLeft(58).reduced(0, 1));
        tb.removeFromLeft(4);
        // "CLR SOLO" 8 chars bold ~62 px → 70 px
        m_clearSoloBtn.setBounds(tb.removeFromLeft(70).reduced(0, 1));
        tb.removeFromLeft(6);

        // MODE DE SORTIE : "OUT: STEMS" (le plus long) ~78 px → 86 px
        m_outModeBtn.setBounds(tb.removeFromLeft(86).reduced(0, 1));
        tb.removeFromLeft(8);

        // Bascule de vue [ Mixme | EQ | Gate/Comp | Denoise ] côte à côte.
        const int viewBtnGap = 2;
        auto addViewBtn = [&](juce::TextButton& btn, int w)
        {
            btn.setBounds(tb.removeFromLeft(w).reduced(0, 1));
            tb.removeFromLeft(viewBtnGap);
        };
        addViewBtn(m_viewMixmeBtn,   64);
        addViewBtn(m_viewDynEQBtn,   44);
        addViewBtn(m_viewDynBtn,     84);
        addViewBtn(m_viewDenoiseBtn, 72);
        // Le reste de tb est vide (espace entre les contrôles gauche et le logo)
    }

    // ── Panneaux latéraux : largeurs fixes, écrêtées si la fenêtre est très étroite.
    const int totalW    = b.getWidth();
    const int targetR   = 130;  // panneau droit (MUTE OVERRIDE + 4 LAYERS)
    const int targetM   = 128;  // master
    const int minStrips = 300;  // plancher absolu pour la zone strips
    const int panelsW   = targetR + targetM + gap * 2;
    const int available = totalW - panelsW;

    int rightW, masterW;
    if (available >= minStrips)
    {
        rightW = targetR; masterW = targetM;
    }
    else
    {
        const float ratio = (float)(totalW - minStrips - gap * 2) / (float)(targetR + targetM);
        rightW  = juce::jmax(80, (int)(targetR * ratio));
        masterW = juce::jmax(80, (int)(targetM * ratio));
    }

    auto rightCol  = b.removeFromRight(rightW);
    b.removeFromRight(gap);
    auto masterCol = b.removeFromRight(masterW);
    b.removeFromRight(gap);
    auto stripsCol = b; // toute la largeur restante pour les 16 strips

    // ── ZONE CENTRALE (strips OU EqEditor selon le mode) ────────────────────
    m_stripsArea.setBounds(stripsCol);

    if (m_eqEditor)      m_eqEditor->setBounds(stripsCol);
    if (m_dynEditor)     m_dynEditor->setBounds(stripsCol);
    if (m_denoiseEditor) m_denoiseEditor->setBounds(stripsCol);

    // Layout interne des strips, avec FUSION des paires stéréo liées.
    //
    // Trois cas distingués selon le rôle de la voie globale :
    //   a) MAÎTRE INTRA-BANC  : partenaire visible dans ce banc
    //                          → fusion double largeur "CH n/n+1", partenaire masquée.
    //   b) MAÎTRE INTER-BANC  : partenaire sur le banc suivant (hors vue)
    //                          → tranche simple largeur, nom "CH n/n+1", PAN masqué,
    //                            badge LINK allumé, contrôles de mix actifs.
    //   c) PARTENAIRE INTER-BANC : maître sur le banc précédent (hors vue)
    //                          → tranche simple largeur, nom "CH n-1/n", grisée,
    //                            contrôles de mix désactivés (pilotés par le maître).
    //
    // Appairage glouton gauche→droite sur l'ensemble [0, numActive).
    {
        const int n         = kNumStrips;
        const int gap4      = 4;
        const int sw        = juce::jmax(1, (m_stripsArea.getWidth() - (n - 1) * gap4) / n);
        const int sh        = m_stripsArea.getHeight();
        const int numActive = m_processor.getConsoleNumChannels();

        // Pré-calculer le rôle global de chaque voie visible dans ce banc.
        // On stocke : role + partenaire + si la partenaire est DANS ce banc.
        struct StripRole
        {
            ChannelStripComponent::CrossLayerRole crossRole { ChannelStripComponent::CrossLayerRole::None };
            int  partnerGlobal { -1 };
            bool intraPartnerVisible { false };  // true si partenaire intra-banc
        };
        std::array<StripRole, kNumStrips> roles;

        // Simulation appairage glouton sur l'ensemble des voies, en filtrant sur le banc.
        // On doit simuler depuis la voie 0 pour respecter l'appairage glouton global.
        // On collecte les rôles pour [layerOffset .. layerOffset+n-1].
        {
            bool skipNext = false;
            for (int g = 0; g < numActive + 1; ++g)
            {
                if (skipNext) { skipNext = false; continue; }
                // Voie visible dans ce banc ?
                const int i = g - m_layerOffset;

                if (g < numActive && channelLinkOn(g) && (g + 1) < numActive)
                {
                    // g est un maître.
                    const int partner = g + 1;
                    const int pi      = partner - m_layerOffset;   // indice banc du partenaire

                    if (i >= 0 && i < n)
                    {
                        // Maître visible dans ce banc.
                        if (pi >= 0 && pi < n)
                        {
                            // Partenaire aussi visible → fusion intra-banc.
                            roles[i].crossRole            = ChannelStripComponent::CrossLayerRole::None;
                            roles[i].partnerGlobal        = partner;
                            roles[i].intraPartnerVisible  = true;

                            roles[pi].crossRole           = ChannelStripComponent::CrossLayerRole::None;
                            roles[pi].partnerGlobal       = g;
                            roles[pi].intraPartnerVisible = false; // sera masquée
                        }
                        else
                        {
                            // Partenaire hors banc → CrossLayerMaster.
                            roles[i].crossRole            = ChannelStripComponent::CrossLayerRole::CrossLayerMaster;
                            roles[i].partnerGlobal        = partner;
                            roles[i].intraPartnerVisible  = false;
                        }
                    }
                    else if (pi >= 0 && pi < n)
                    {
                        // Partenaire visible mais maître hors banc → CrossLayerPartner.
                        roles[pi].crossRole            = ChannelStripComponent::CrossLayerRole::CrossLayerPartner;
                        roles[pi].partnerGlobal        = g;
                        roles[pi].intraPartnerVisible  = false;
                    }

                    skipNext = true;  // sauter la partenaire dans la boucle principale
                }
                // Les voies sans LINK gardent le rôle None par défaut.
            }
        }

        // Maintenant appliquer les rôles calculés aux strips, en passant intra-banc
        // en priorité car prevMaster gère la partenaire masquée.
        bool prevMaster = false;
        for (int i = 0; i < n; ++i)
        {
            if (!m_strips[i]) { prevMaster = false; continue; }

            if (prevMaster)
            {
                // Partenaire intra-banc : masquée (comportement existant préservé).
                m_strips[i]->setCrossLayerRole(ChannelStripComponent::CrossLayerRole::None);
                m_strips[i]->setMergedPair(false);
                m_strips[i]->setVisible(false);
                prevMaster = false;
                continue;
            }

            m_strips[i]->setVisible(true);

            const auto& role = roles[i];

            if (role.intraPartnerVisible)
            {
                // Cas (a) : maître intra-banc → fusion double largeur.
                m_strips[i]->setCrossLayerRole(ChannelStripComponent::CrossLayerRole::None);
                m_strips[i]->setMergedPair(true);
                m_strips[i]->setBounds(i * (sw + gap4), 0, 2 * sw + gap4, sh);
                prevMaster = true;
            }
            else if (role.crossRole == ChannelStripComponent::CrossLayerRole::CrossLayerMaster)
            {
                // Cas (b) : maître inter-banc → simple largeur, nom "CH n/n+1", PAN masqué.
                m_strips[i]->setMergedPair(false);
                m_strips[i]->setCrossLayerRole(ChannelStripComponent::CrossLayerRole::CrossLayerMaster,
                                               role.partnerGlobal);
                m_strips[i]->setBounds(i * (sw + gap4), 0, sw, sh);
                prevMaster = false;
            }
            else if (role.crossRole == ChannelStripComponent::CrossLayerRole::CrossLayerPartner)
            {
                // Cas (c) : partenaire inter-banc → simple largeur, grisée, contrôles désactivés.
                m_strips[i]->setMergedPair(false);
                m_strips[i]->setCrossLayerRole(ChannelStripComponent::CrossLayerRole::CrossLayerPartner,
                                               role.partnerGlobal);
                m_strips[i]->setBounds(i * (sw + gap4), 0, sw, sh);
                prevMaster = false;
            }
            else
            {
                // Cas normal : pas de lien.
                m_strips[i]->setCrossLayerRole(ChannelStripComponent::CrossLayerRole::None);
                m_strips[i]->setMergedPair(false);
                m_strips[i]->setBounds(i * (sw + gap4), 0, sw, sh);
                prevMaster = false;
            }
        }
    }

    // ── MASTER ─────────────────────────────────────────────────────────────
    m_masterPanel.setBounds(masterCol);
    {
        auto mb = m_masterPanel.getLocalBounds().reduced(4);

        m_masterTitle.setBounds(mb.removeFromTop(20));
        mb.removeFromTop(4);

        auto lrcm = mb.removeFromTop(24);
        const int lrcmW = juce::jmax(1, lrcm.getWidth() / 3);
        m_lrBtn.setBounds(lrcm.removeFromLeft(lrcmW).reduced(1));
        m_cBtn.setBounds(lrcm.removeFromLeft(lrcmW).reduced(1));
        m_mBtn.setBounds(lrcm.reduced(1));
        mb.removeFromTop(4);

        m_masterMuteBtn.setBounds(mb.removeFromTop(28));
        mb.removeFromTop(4);
        m_masterValueLabel.setBounds(mb.removeFromTop(22));
        m_masterMeterLabel.setBounds(mb.removeFromTop(15));   // niveau de sortie live
        mb.removeFromTop(4);

        const int faderW = juce::jmax(10, juce::jmin(34, mb.getWidth() / 2));
        m_masterFaderSlider.setBounds(mb.getX(), mb.getY(), faderW, mb.getHeight());
        const int meterX = mb.getX() + faderW + 4;
        const int meterW = juce::jmax(1, mb.getWidth() - faderW - 4);
        m_masterMeterPainter.setBounds(meterX, mb.getY(), meterW, mb.getHeight());
    }

    // ── RIGHT PANEL (MUTE OVERRIDE + LAYERS) ─────────────────────────────────
    m_rightPanel.setBounds(rightCol);
    {
        auto rb = m_rightPanel.getLocalBounds().reduced(4);

        // ── MUTE OVERRIDE ────────────────────────────────────────────────────
        m_ovrTitle.setBounds(rb.removeFromTop(12));
        rb.removeFromTop(3);

        const int ovrRowH = 20;
        // Largeur disponible après pastille (20 px) + gap (2 px)
        // Deux boutons M et O côte à côte dans le reste
        auto layoutOvrRow = [&](juce::Label& lbl, juce::TextButton& mb2, juce::TextButton& ob)
        {
            auto row = rb.removeFromTop(ovrRowH);
            lbl.setBounds(row.removeFromLeft(20));
            row.removeFromLeft(2);
            const int halfW = juce::jmax(1, (row.getWidth() - 2) / 2);
            mb2.setBounds(row.removeFromLeft(halfW));
            row.removeFromLeft(2);
            ob.setBounds(row);
            rb.removeFromTop(3);
        };

        layoutOvrRow(m_ovrLabelA, m_ovrMuteA, m_ovrOvrA);
        layoutOvrRow(m_ovrLabelB, m_ovrMuteB, m_ovrOvrB);
        layoutOvrRow(m_ovrLabelC, m_ovrMuteC, m_ovrOvrC);

        rb.removeFromTop(8);

        // ── LAYERS (4 banques CH) ─────────────────────────────────────────────
        m_layersTitle.setBounds(rb.removeFromTop(14));
        rb.removeFromTop(2);

        const int layerBtnH = 24;
        auto layoutLayer = [&](juce::TextButton& btn)
        {
            btn.setBounds(rb.removeFromTop(layerBtnH));
            rb.removeFromTop(3);
        };

        layoutLayer(m_layerCH1);
        layoutLayer(m_layerCH17);
        layoutLayer(m_layerCH33);
        layoutLayer(m_layerCH49);
    }
}

// =============================================================================
// selectChannel — change le canal sélectionné + met à jour le highlight + EqEditor
// =============================================================================
void ConsoleEditor::selectChannel(int globalChannel)
{
    if (m_selectedChannel == globalChannel) return;
    m_selectedChannel = globalChannel;

    // Halo de sélection : opération LÉGÈRE (juste un repaint par tranche).
    for (int i = 0; i < kNumStrips; ++i)
    {
        if (m_strips[i])
            m_strips[i]->setSelected((m_layerOffset + i) == globalChannel);
    }

    m_processor.setAnalyzerChannel(globalChannel);

    // Resynchroniser UNIQUEMENT l'éditeur visible. En vue Mixme (le seul endroit où
    // l'on peut cliquer pour sélectionner) AUCUN éditeur n'est visible -> zéro rebind.
    // Avant, on appelait setChannel() sur les 3 éditeurs à chaque clic : ~40
    // attachments APVTS détruits/recréés en synchrone, ce qui saccadait le message
    // thread et faisait « perdre » les clics rapprochés (le halo ne bougeait pas).
    // Les éditeurs cachés se resynchronisent sur m_selectedChannel dans switchMode()
    // au moment où l'on bascule sur leur vue.
    if      (m_eqEditor      && m_eqEditor->isVisible())      m_eqEditor->setChannel(globalChannel);
    else if (m_dynEditor     && m_dynEditor->isVisible())     m_dynEditor->setChannel(globalChannel);
    else if (m_denoiseEditor && m_denoiseEditor->isVisible()) m_denoiseEditor->setChannel(globalChannel);
}

// =============================================================================
// switchMode — bascule de vue (0=strips, 1=EQ, 2=Gate/Comp, 3=Denoise)
// =============================================================================
void ConsoleEditor::switchMode(int modeIdx)
{
    m_currentMode = modeIdx;

    // Mise à jour du toggle visuel des boutons de la top bar.
    m_viewMixmeBtn.setToggleState(modeIdx == 0, juce::dontSendNotification);
    m_viewDynEQBtn.setToggleState(modeIdx == 1, juce::dontSendNotification);
    m_viewDynBtn.setToggleState(modeIdx == 2, juce::dontSendNotification);
    m_viewDenoiseBtn.setToggleState(modeIdx == 3, juce::dontSendNotification);

    m_stripsArea.setVisible(modeIdx == 0);
    if (m_eqEditor)      m_eqEditor->setVisible(modeIdx == 1);
    if (m_dynEditor)     m_dynEditor->setVisible(modeIdx == 2);
    if (m_denoiseEditor) m_denoiseEditor->setVisible(modeIdx == 3);

    // Synchronise la voie affichée sur la vue active (et l'analyseur pour l'EQ).
    if (modeIdx == 1 && m_eqEditor)
    {
        m_processor.setAnalyzerChannel(m_selectedChannel);
        m_eqEditor->setChannel(m_selectedChannel);
    }
    else if (modeIdx == 2 && m_dynEditor)     m_dynEditor->setChannel(m_selectedChannel);
    else if (modeIdx == 3 && m_denoiseEditor) m_denoiseEditor->setChannel(m_selectedChannel);

    resized();
}

// =============================================================================
// timerCallback — 30 Hz
// =============================================================================
void ConsoleEditor::timerCallback()
{
    if (m_currentMode == 0)
    {
        // Re-fusionne les tranches si un LINK a changé (clic sur un bouton LINK).
        // On surveille aussi les voies de FRONTIÈRE inter-banc :
        //   - layerOffset - 1  (dernière voie du banc précédent, si elle existe)
        //   - layerOffset + kNumStrips - 1  (dernière voie de ce banc)
        // Si l'une d'elles change, cela peut créer/détruire un lien inter-banc.
        const int numActive = m_processor.getConsoleNumChannels();

        // L'hôte a ajouté/retiré des pistes -> rafraîchir IMMÉDIATEMENT la grise/
        // dégrise des tranches (setInactive = léger, pas de rebind d'attachments),
        // sans attendre un changement de layer. resized() ré-applique ensuite la
        // fusion/visibilité (qui dépend du nombre de voies actives).
        if (numActive != m_lastNumActive)
        {
            m_lastNumActive = numActive;
            for (int i = 0; i < kNumStrips; ++i)
                if (m_strips[i])
                    m_strips[i]->setInactive((m_layerOffset + i) >= numActive);
            resized();
        }

        int mask = 0;
        for (int i = 0; i < kNumStrips; ++i)
            if (channelLinkOn(m_layerOffset + i)) mask |= (1 << i);

        // Voie précédant le banc (peut être maître d'une paire qui empiète sur ce banc).
        const bool boundaryPrev = (m_layerOffset > 0)
                                  ? channelLinkOn(m_layerOffset - 1)
                                  : false;
        // Dernière voie du banc (peut être maître dont la partenaire est sur le banc suivant).
        const bool boundaryNext = (m_layerOffset + kNumStrips - 1 < numActive)
                                  ? channelLinkOn(m_layerOffset + kNumStrips - 1)
                                  : false;

        if (mask != m_lastLinkMask
            || boundaryPrev != m_lastBoundaryLinkPrev
            || boundaryNext != m_lastBoundaryLinkNext)
        {
            m_lastLinkMask           = mask;
            m_lastBoundaryLinkPrev   = boundaryPrev;
            m_lastBoundaryLinkNext   = boundaryNext;
            resized();   // recalcule la fusion des paires (intra + inter-banc)
        }

        for (int i = 0; i < kNumStrips; ++i)
        {
            if (!m_strips[i]) continue;
            const int globalCh = m_layerOffset + i;

            float meterDb = m_processor.getChMeterDb(globalCh);

            // Pour une tranche maître (intra-banc fusionnée OU inter-banc CrossLayerMaster),
            // on prend le maximum des deux voies de la paire.
            const bool isMaster = m_strips[i]->isMergedPair()
                                  || (m_strips[i]->getCrossLayerRole()
                                      == ChannelStripComponent::CrossLayerRole::CrossLayerMaster);
            if (isMaster)
            {
                const int partnerCh = globalCh + 1;
                if (partnerCh < numActive)
                    meterDb = juce::jmax(meterDb, m_processor.getChMeterDb(partnerCh));
            }

            m_strips[i]->updateMeters(meterDb,
                                      m_processor.getChAutomixGainDb(globalCh));
        }
    }
    else if (m_currentMode == 1 && m_eqEditor && m_eqEditor->isVisible())
    {
        m_eqEditor->refresh();
    }
    else if (m_currentMode == 2 && m_dynEditor && m_dynEditor->isVisible())
    {
        m_dynEditor->refresh();
    }
    else if (m_currentMode == 3 && m_denoiseEditor && m_denoiseEditor->isVisible())
    {
        m_denoiseEditor->refresh();
    }

    m_masterMeterDb = m_processor.getMasterMeterDb();
    m_masterMeterPainter.repaint();

    m_masterValueLabel.setText(juce::String(m_masterFaderSlider.getValue(), 1),
                               juce::dontSendNotification);
    // Niveau de SORTIE master temps réel (dB) — « -oo » sous le plancher.
    m_masterMeterLabel.setText(m_masterMeterDb <= -99.0f
                                   ? juce::String("-oo dB")
                                   : juce::String(m_masterMeterDb, 1) + " dB",
                               juce::dontSendNotification);

    updateClearSoloButton();
}

bool ConsoleEditor::channelLinkOn(int globalChannel) const
{
    if (auto* p = m_processor.getAPVTS().getRawParameterValue(chParam(globalChannel, kChDnStereoLink)))
        return p->load() > 0.5f;
    return false;
}

// ── computeGlobalLinkRole ─────────────────────────────────────────────────────
// Appairage glouton gauche→droite sur [0, numActive).
// Une voie g est MAÎTRE si :
//   - channelLinkOn(g) est actif, ET
//   - g est pair dans l'appairage glouton (elle n'est pas déjà la partenaire de g-1).
// On simule l'appairage depuis 0 jusqu'à g pour déterminer le rôle exact.
ChannelStripComponent::CrossLayerRole
ConsoleEditor::computeGlobalLinkRole(int g, int numActive, int& partnerOut) const
{
    partnerOut = -1;
    if (g < 0 || g >= numActive) return ChannelStripComponent::CrossLayerRole::None;

    // Simulation de l'appairage glouton depuis la voie 0 jusqu'à g.
    // isMaster[i] = true si la voie i est un maître dans l'appairage glouton.
    bool prevWasMaster = false;
    for (int i = 0; i <= g; ++i)
    {
        if (prevWasMaster)
        {
            // La voie i est la partenaire de i-1.
            if (i == g)
            {
                partnerOut = i - 1;  // le maître
                return ChannelStripComponent::CrossLayerRole::CrossLayerPartner;
            }
            prevWasMaster = false;
        }
        else
        {
            const bool linked = (i < numActive) && channelLinkOn(i) && (i + 1 < numActive);
            if (linked)
            {
                if (i == g)
                {
                    partnerOut = i + 1;  // la partenaire
                    return ChannelStripComponent::CrossLayerRole::CrossLayerMaster;
                }
                prevWasMaster = true;
            }
            else
            {
                if (i == g) return ChannelStripComponent::CrossLayerRole::None;
            }
        }
    }
    return ChannelStripComponent::CrossLayerRole::None;
}

void ConsoleEditor::updateClearSoloButton()
{
    m_clearSoloBtn.setAlpha(m_processor.getAnySolo() ? 1.0f : 0.6f);
}

// =============================================================================
// MasterPainter::paint
// =============================================================================
void ConsoleEditor::MasterPainter::paint(juce::Graphics& g)
{
    g.setColour(juce::Colour(0xFF0B110A));
    g.fillAll();

    if (!pMeterDb) return;

    const float db = *pMeterDb;
    const int   w  = getWidth();
    const int   h  = getHeight();
    const int   mw = (w - 4) / 2;

    ConsoleLookAndFeel::drawVerticalMeter(g, juce::Rectangle<int>(0,       0, mw, h), db);
    ConsoleLookAndFeel::drawVerticalMeter(g, juce::Rectangle<int>(mw + 4, 0, mw, h), db);
}

} // namespace mixme::console
