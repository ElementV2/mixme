#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ConsoleLookAndFeel.h"
#include "ChannelStripComponent.h"
#include "EqEditorComponent.h"
#include "DynamicsEditorComponent.h"
#include "DenoiseEditorComponent.h"
#include "UpdateBanner.h"
#include "../ConsoleProcessor.h"

// =============================================================================
// ConsoleEditor — éditeur principal de MixMe.
//
// Layout simplifié (remaniement Phase 5) :
//   ┌──────────────────────────────────────────────────────────────┐
//   │  TOP BAR : PRESET · CLR SOLO · [ Mixme | Dyn/EQ ] · MIXME  │
//   ├─────────────────────────────────────────────┬───────┬───────┤
//   │ 16 ChannelStrip (zone maximale)             │ MAST. │ RIGHT │
//   │                                             │       │ PANEL │
//   └─────────────────────────────────────────────┴───────┴───────┘
//
//   RIGHT PANEL = MUTE OVERRIDE a/b/c + LAYERS (4 banques CH seulement).
//   Panneau gauche supprimé ; les 16 tranches récupèrent toute la largeur.
//
// Règles RT :
//   - timerCallback() lit UNIQUEMENT les mirrors atomiques du Processor via
//     ses getters (getChMeterDb, getChAutomixGainDb, getMasterMeterDb).
//   - JAMAIS d'accès au moteur DSP, JAMAIS de lock.
//   - Les paramètres sont écrits UNIQUEMENT via APVTS (attachments ou
//     setValueNotifyingHost sur le message thread).
//
// Cycle de vie :
//   - stopTimer() + setLookAndFeel(nullptr) au destructeur.
//   - Les attachments dans ChannelStripComponent sont détruits avec les strips.
//   - Les strips sont dans un tableau de unique_ptr : détruits proprement.
// =============================================================================

namespace mixme::console {

class ConsoleEditor final : public juce::AudioProcessorEditor,
                             public juce::Timer
{
public:
    static constexpr int kNumStrips     = 16; // tranches affichées par layer
    static constexpr int kDefaultWidth  = 1500;
    static constexpr int kDefaultHeight = 760;

    explicit ConsoleEditor(ConsoleAudioProcessor& processor);
    ~ConsoleEditor() override;

    // ── Component ────────────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;

    // ── Timer (30 Hz) ────────────────────────────────────────────────────────
    void timerCallback() override;

private:
    // ── Helpers de construction ───────────────────────────────────────────────
    void buildTopBar();
    void buildStrips();
    void buildMasterPanel();
    void buildRightPanel();

    // Recrée les 16 strips pour le layerOffset courant.
    void rebuildStripsForLayer(int layerOffset);

    // Met à jour le bouton CLEAR SOLO (rouge si anySolo).
    void updateClearSoloButton();

    // true si le LINK stéréo de la voie globale est actif (lecture APVTS).
    [[nodiscard]] bool channelLinkOn(int globalChannel) const;

    // Calcule le rôle de lien d'une voie globale g sur l'ensemble [0, numActive).
    // Appairage glouton gauche→droite : une voie est MAÎTRE si channelLinkOn(g) est
    // actif ET qu'elle n'est pas déjà la partenaire de g-1.
    // Retourne le rôle et, via partnerOut, la voie partenaire/maître correspondante.
    [[nodiscard]] ChannelStripComponent::CrossLayerRole
        computeGlobalLinkRole(int globalChannel, int numActive, int& partnerOut) const;

    // Change le canal sélectionné et met à jour le highlight des strips + EqEditor.
    void selectChannel(int globalChannel);

    // Bascule entre la vue strips (mode 0) et la vue EQ (mode 1).
    // Met à jour setVisible et appelle resized().
    void switchMode(int modeIdx);

    // ── Données ──────────────────────────────────────────────────────────────
    ConsoleAudioProcessor& m_processor;
    int m_layerOffset    { 0 };          // 0=CH1-16, 16=CH17-32, etc.
    int m_selectedChannel{ 0 };          // canal sélectionné (0..63), défaut 0

    // Mode de vue courante (0=Mixme/strips, 1=Dyn/EQ, 2=Gate/Comp, 3=Denoise)
    int m_currentMode { 0 };

    // Masque des états LINK du layer courant (re-layout de fusion sur changement).
    // On inclut aussi les voies de frontière : lastVoiceOfBanc (layerOffset + 15 - 1)
    // et firstVoiceOfNextBanc (layerOffset + 16) pour détecter les liens inter-banc.
    int m_lastLinkMask { -1 };
    // Lien de la dernière voie du banc précédent (frontière haute) et du premier du
    // banc suivant (frontière basse), pour détecter les changements inter-banc.
    bool m_lastBoundaryLinkPrev { false };   // link de layerOffset-1 (banc précédent)
    bool m_lastBoundaryLinkNext { false };   // link de layerOffset+15 (fin du banc)
    // Nombre de canaux actifs au dernier tick : si l'hôte ajoute/retire des pistes,
    // on rafraîchit la grise/dégrise des tranches sans attendre un changement de layer.
    int m_lastNumActive { -1 };

    ConsoleLookAndFeel m_laf;

    // ── TOP BAR (épurée) ──────────────────────────────────────────────────────
    // PRESET (cosmétique) · CLR SOLO (fonctionnel)
    // [ Mixme | Dyn/EQ ] (bascule de vue, ex-panneau MODES)
    // Wordmark MIXME (optionnel, label simple)
    juce::TextButton m_presetBtn;
    juce::TextButton m_clearSoloBtn;
    juce::TextButton m_outModeBtn;     // bascule MODE DE SORTIE MIX / STEMS (kMixOut)
    juce::TextButton m_viewMixmeBtn;   // bascule vers vue strips
    juce::TextButton m_viewDynEQBtn;   // bascule vers vue EQ
    juce::TextButton m_viewDynBtn;     // bascule vers vue Gate/Comp
    juce::TextButton m_viewDenoiseBtn; // bascule vers vue Denoise
    juce::TextButton m_menuBtn;        // bouton « … » (overflow) à droite de la top bar
    juce::Label      m_logoLabel;      // (obsolète, conservé masqué)
    UpdateBanner     m_updateBanner;   // pastille « MAJ vX.Y.Z » (masquée si à jour)

    // ── STRIPS ────────────────────────────────────────────────────────────────
    juce::Component  m_stripsArea;
    std::array<std::unique_ptr<ChannelStripComponent>, kNumStrips> m_strips;

    // ── EQ / DYN / DENOISE EDITORS (vues alternatives) ───────────────────────
    std::unique_ptr<EqEditorComponent>       m_eqEditor;
    std::unique_ptr<DynamicsEditorComponent> m_dynEditor;
    std::unique_ptr<DenoiseEditorComponent>  m_denoiseEditor;

    // ── Boîtes peintes de la colonne droite (calculées dans resized) ──────────
    // La colonne droite est UNE seule colonne empilée : MASTER (haute) au-dessus,
    // MUTE OVERRIDE puis LAYERS dessous. Ces rectangles sont peints en fond dans
    // paint() pour donner l'aspect « boîtes arrondies » du design.
    juce::Rectangle<int> m_masterBoxBounds;
    juce::Rectangle<int> m_ovrBoxBounds;
    juce::Rectangle<int> m_layersBoxBounds;

    // ── MASTER ────────────────────────────────────────────────────────────────
    juce::Component  m_masterPanel;
    juce::Label      m_masterTitle;
    juce::TextButton m_masterMuteBtn;
    juce::Label      m_masterValueLabel;   // valeur du FADER (consigne)
    juce::Label      m_masterMeterLabel;   // niveau de SORTIE temps réel (dB)
    juce::Slider     m_masterFaderSlider;
    // Vu-mètre master (L et R, dessiné dans paint() du masterPanel)
    float m_masterMeterDb { -100.0f };

    // Attachments master
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_masterFaderAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_masterMuteAttach;

    // Attachment MODE DE SORTIE MIX / STEMS (top bar).
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_outModeAttach;

    // ── RIGHT PANEL ────────────────────────────────────────────────────────────
    // Contient : MUTE OVERRIDE a/b/c (déplacé depuis l'ex-panneau gauche)
    //            + LAYERS (4 banques CH seulement)
    juce::Component  m_rightPanel;

    // MUTE OVERRIDE a/b/c
    juce::Label      m_ovrTitle;
    // Groupe A
    juce::Label      m_ovrLabelA;
    juce::TextButton m_ovrMuteA;
    juce::TextButton m_ovrOvrA;
    // Groupe B
    juce::Label      m_ovrLabelB;
    juce::TextButton m_ovrMuteB;
    juce::TextButton m_ovrOvrB;
    // Groupe C
    juce::Label      m_ovrLabelC;
    juce::TextButton m_ovrMuteC;
    juce::TextButton m_ovrOvrC;

    // LAYERS (4 banques CH uniquement)
    juce::Label      m_layersTitle;
    juce::TextButton m_layerCH1;      // CH 1-16
    juce::TextButton m_layerCH17;     // CH 17-32
    juce::TextButton m_layerCH33;     // CH 33-48
    juce::TextButton m_layerCH49;     // CH 49-64

    // Attachments groupe MUTE OVERRIDE
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupMuteAAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupMuteBAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupMuteCAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupOvrAAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupOvrBAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> m_groupOvrCAttach;

    // ── Sous-composant pour peindre le master avec le vu-mètre ───────────────
    struct MasterPainter : public juce::Component
    {
        float* pMeterDb { nullptr };
        void paint(juce::Graphics& g) override;
    };
    MasterPainter m_masterMeterPainter;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ConsoleEditor)
};

} // namespace mixme::console
