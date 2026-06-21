#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ConsoleLookAndFeel.h"

// =============================================================================
// ChannelStripComponent — une tranche de console (canal unique).
//
// Contient (de haut en bas, cf. maquette) :
//   - En-tête : nom CH N + numéro 2 chiffres
//   - Mini-bloc TRIM : petit slider vertical (chN_trim) + valeur dB trim
//   - Ligne groupe : pastille a/b/c cyclable (chN_group) + bouton OVR (chN_override)
//   - Bouton AUTO  (chN_mode : 0=Auto ↔ 1=Man)
//   - Pan          (knob rotary, chN_pan)
//   - MUTE         (chN_mute)
//   - Valeur dB fader (label, mis à jour live)
//   - Grand fader vertical (chN_fader -60..+10) + vu-mètre niveau entrée
//     + repère fantôme (GhostMarkerOverlay) = fader + automixGain
//   - Label AUTOMIX (valeur automixGainDb avec signe, en dB)
//   - SOLO         (chN_solo)
//
// L'éditeur appelle updateMeters(meterDb, automixGainDb) depuis son timerCallback.
// setChannelIndex() reconstruit tous les attachments APVTS pour le nouveau canal.
//
// Règle RT : JAMAIS de DSP ici. Lecture des atomics uniquement via les valeurs
// passées à updateMeters(). Les attachments pilotent l'APVTS sur le message thread.
// =============================================================================

namespace mixme::console {

class ChannelStripComponent : public juce::Component,
                               private juce::Slider::Listener,
                               private juce::Button::Listener
{
public:
    explicit ChannelStripComponent(juce::AudioProcessorValueTreeState& apvts);
    ~ChannelStripComponent() override;

    // Assigne/réassigne ce strip à un canal global (0..63).
    // Recrée tous les attachments pour ce canal.
    // inactive=true : grise la tranche (canal hors plage).
    void setChannelIndex(int channelIndex, bool inactive = false);

    // Appelé par le timer de l'éditeur (~30 Hz) — message thread uniquement.
    void updateMeters(float meterDb, float automixGainDb);

    // Désactive toutes les interactions (canal hors portée du moteur).
    void setInactive(bool inactive);

    // Marque/démarque visuellement cette tranche comme sélectionnée.
    // Le halo accent est dessiné dans paint() quand m_selected == true.
    void setSelected(bool selected);

    // Mode PAIRE STÉRÉO FUSIONNÉE : quand `merged`, la tranche représente la voie
    // ch ET ch+1 (nom « CH n/n+1 »), le pan est masqué (paire L/R en dur). L'éditeur
    // l'appelle pour la voie MAÎTRE d'une paire liée (et masque la tranche partenaire).
    void setMergedPair(bool merged);
    [[nodiscard]] bool isMergedPair() const noexcept { return m_merged; }

    // Rôle de lien inter-banc (quand la paire chevauche la frontière de banc).
    // None           : pas de lien, ou lien intra-banc géré par setMergedPair.
    // CrossLayerMaster  : maître (voie n) dont la partenaire (n+1) est sur le banc
    //                     suivant. Affichage : simple largeur, nom "CH n/n+1",
    //                     badge LINK allumé, PAN masqué.
    // CrossLayerPartner : partenaire (voie n+1) dont le maître (n) est sur le banc
    //                     précédent. Affichage : simple largeur, nom "CH n-1/n",
    //                     grisée + contrôles de mix désactivés (écrasés par le maître).
    enum class CrossLayerRole { None, CrossLayerMaster, CrossLayerPartner };

    void setCrossLayerRole(CrossLayerRole role, int partnerChannel = -1);
    [[nodiscard]] CrossLayerRole getCrossLayerRole() const noexcept { return m_crossLayerRole; }

    // Callback déclenché lors d'un clic sur l'en-tête (nom/numéro) de la tranche.
    // L'éditeur assigne ce callback pour gérer la sélection de voie.
    // Signature : void(int globalChannel)
    std::function<void(int)> onSelect;

    // ── Component ────────────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    // ── Overlay repère fantôme (dessiné par-dessus le fader slider) ──────────
    // Component transparent placé exactement sur les bounds du fader.
    // Dessine une fine ligne ambre + zone de remplissage entre la poignée et
    // la position effective (fader + automixGain). N'intercepte pas la souris.
    class GhostMarkerOverlay : public juce::Component
    {
    public:
        GhostMarkerOverlay() { setInterceptsMouseClicks(false, false); }

        // Appelé depuis updateMeters() ou sliderValueChanged() — message thread.
        void update(juce::Slider& faderSlider, float automixGainDb, bool autoMode)
        {
            m_faderSlider   = &faderSlider;
            m_automixGainDb = automixGainDb;
            m_autoMode      = autoMode;
            repaint();
        }

        void paint(juce::Graphics& g) override
        {
            if (!m_faderSlider || !m_autoMode)
                return; // en mode Man, pas de repère

            const float faderVal      = (float)m_faderSlider->getValue();
            const float effectiveDb   = juce::jlimit(-60.0f, 10.0f,
                                                     faderVal + m_automixGainDb);

            // Position Y du thumb fader (coordonnées du slider)
            const float thumbY        = (float)m_faderSlider->getPositionOfValue(faderVal);
            // Position Y du repère effectif
            const float ghostY        = (float)m_faderSlider->getPositionOfValue(effectiveDb);

            // Convertir en coordonnées locales à cet overlay
            // (l'overlay est positionné sur les bounds du fader dans la tranche)
            const auto  faderBounds   = m_faderSlider->getBoundsInParent();
            const auto  myBounds      = getBoundsInParent();
            const float offsetX       = (float)(faderBounds.getX() - myBounds.getX());
            const float offsetY       = (float)(faderBounds.getY() - myBounds.getY());

            const float localThumbY   = thumbY   + offsetY;
            const float localGhostY   = ghostY   + offsetY;
            const float localLeft     = offsetX  + 2.0f;
            const float localRight    = offsetX  + (float)faderBounds.getWidth() - 2.0f;

            // Zone de remplissage entre poignée et repère (automix retire du gain)
            if (localGhostY > localThumbY + 2.0f)
            {
                g.setColour(juce::Colour(0xFFE07A00).withAlpha(0.18f)); // orange translucide
                g.fillRect(localLeft, localThumbY + 8.0f,
                           localRight - localLeft,
                           localGhostY - localThumbY - 8.0f);
            }

            // Ligne fine du repère fantôme (ambre vif)
            constexpr float lineH = 2.0f;
            g.setColour(juce::Colour(0xFFF0A92A)); // kColorAmber
            g.fillRect(localLeft, localGhostY - lineH * 0.5f,
                       localRight - localLeft, lineH);

            // Petite flèche/chevron à gauche du repère
            const float arrowSize = 5.0f;
            juce::Path arrow;
            arrow.addTriangle(localLeft - 1.0f, localGhostY - arrowSize,
                              localLeft - 1.0f, localGhostY + arrowSize,
                              localLeft + arrowSize, localGhostY);
            g.setColour(juce::Colour(0xFFF0A92A));
            g.fillPath(arrow);

            (void)effectiveDb; // valeur utilisée dans les calculs de position
        }

    private:
        juce::Slider* m_faderSlider  { nullptr };
        float         m_automixGainDb { 0.0f };
        bool          m_autoMode      { true };
    };

    // ── Géométrie interne centralisée (partagée entre resized() et paint()) ──
    // Toutes les positions/tailles en pixels locaux, calculées à partir de
    // getLocalBounds() uniquement.  Jamais de constante en dur hors de cette struct.
    struct Layout
    {
        int w, h, margin;
        int headerH, numLabelX, numLabelW;
        int miniBlockY, miniBlockH;
        int trimW, trimX, gaugeY, gaugeH;   // meterW/meterX supprimés (mini-mètre automix supprimé)
        int grpRowY, grpRowH, ovrBtnX, ovrBtnW;
        int autoY, autoH;
        int panY, panH, knobSize;
        int muteY, muteH;
        int valY, valH;
        int levelY, levelH;
        int automixLabelY, automixLabelH;   // label AUTOMIX dB sous le vu-mètre
        int faderY, faderH, bigMeterW, bigMeterX, faderW;
        int soloY, soloH;
    };

    Layout computeLayout() const;

    // ── Helpers ──────────────────────────────────────────────────────────────
    void buildUI();
    void rebuildAttachments();
    void releaseAttachments();
    void updateGroupBadge();
    void updateFaderLabel();
    void updateNameLabel();   // nom selon m_merged (CH n  ou  CH n/n+1)

    // ── Callbacks ────────────────────────────────────────────────────────────
    void sliderValueChanged(juce::Slider* slider) override;
    void buttonClicked(juce::Button* button) override;

    // ── Données ──────────────────────────────────────────────────────────────
    juce::AudioProcessorValueTreeState& m_apvts;
    int  m_channelIndex   { 0 };
    bool m_inactive       { false };
    bool m_selected       { false };
    bool m_merged         { false };   // paire stéréo fusionnée (CH n/n+1)
    CrossLayerRole m_crossLayerRole { CrossLayerRole::None };
    int  m_partnerChannel { -1 };      // voie partenaire inter-banc (-1 si aucune)

    // Niveau courant pour le repaint du vu-mètre (mis à jour par updateMeters).
    float m_meterDb       { -100.0f };
    float m_automixGainDb {    0.0f };

    // ── Sous-composants ───────────────────────────────────────────────────────
    // En-tête
    juce::Label m_nameLabel;
    juce::Label m_numLabel;

    // Bloc TRIM : slider compact + valeur dB
    juce::Slider m_trimSlider;   // LinearVertical compact
    juce::Label  m_trimValueLabel;

    // Ligne groupe
    juce::TextButton m_groupBadge;   // cycle None→A→B→C
    juce::TextButton m_ovrButton;    // OVR toggle

    // AUTO + LINK (stéréo : appaire la voie avec la suivante pour TOUT le
    // traitement — denoise, gate, comp, EQ — masque/gain/réglages communs L/R).
    juce::TextButton m_autoButton;   // bascule mode Auto/Man
    juce::TextButton m_linkButton;   // stéréo lié (chN_dnStereoLink)

    // Pan
    juce::Slider m_panSlider;    // Rotary
    juce::Label  m_panLabel;     // "L15" / "C" / "R20"

    // Mute
    juce::TextButton m_muteButton;

    // Valeur dB fader (consigne)
    juce::Label m_faderValueLabel;
    // Niveau de SORTIE de la piste temps réel (dB)
    juce::Label m_levelLabel;

    // Fader principal
    juce::Slider         m_faderSlider;      // LinearVertical grand
    GhostMarkerOverlay   m_ghostOverlay;     // repère fantôme automix (overlay transparent)

    // Label AUTOMIX (valeur automixGainDb avec signe)
    juce::Label  m_automixLabel;

    // Solo
    juce::TextButton m_soloButton;

    // ── Attachments APVTS (unique_ptr : détruits avant les composants) ────────
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_trimAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_panAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_faderAttach;
    // mode/group/override/mute/solo : ButtonAttachment sur des params Choice/Bool
    // group est géré manuellement (cycle par clic) car c'est un Choice 0..3.
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>  m_muteAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>  m_soloAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>  m_ovrAttach;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>  m_linkAttach;

    // Pour AUTO et GROUP : lecture/écriture manuelle (params Choice, pas bool).
    std::atomic<float>* m_pMode  { nullptr };
    std::atomic<float>* m_pGroup { nullptr };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChannelStripComponent)
};

} // namespace mixme::console
