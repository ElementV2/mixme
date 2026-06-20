#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// =============================================================================
// MixMeLookAndFeel — identité visuelle MixMe (UI Engineer, ARCHITECTURE.md §Couche UI).
//
// Palette sobre et lisible, conçue pour un contexte broadcast/live (grand plateau) :
// contraste élevé, couleurs fonctionnelles (pas de décorations inutiles).
// Hérite de LookAndFeel_V4 ; surcharge uniquement les éléments pertinents.
//
// Palette (nommée ici, constantes kColor*) :
//   - Fond principal  : gris très sombre (#1A1A1A)
//   - Fond panneaux   : gris sombre (#252525)
//   - Fond contrôles  : gris moyen-sombre (#303030)
//   - Accent principal: cyan/teal (#00C8C8) — identifiable à distance
//   - Accent secondaire: orange (#E07000) — état actif/ride
//   - Texte principal : blanc cassé (#E8E8E8)
//   - Texte secondaire: gris clair (#8C8C8C)
//   - Danger/clip     : rouge (#E03040)
//   - OK/nominal      : vert (#38A838)
// =============================================================================

namespace mixme {

class MixMeLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    // ── Palette nommée (accessible depuis les composants) ─────────────────────
    // Couleurs fonctionnelles nommées pour l'identité MixMe.
    static constexpr juce::uint32 kColorBackground     = 0xFF1A1A1A; ///< fond principal
    static constexpr juce::uint32 kColorPanel          = 0xFF252525; ///< fond des panneaux
    static constexpr juce::uint32 kColorControl        = 0xFF303030; ///< fond des contrôles
    static constexpr juce::uint32 kColorAccent         = 0xFF00C8C8; ///< cyan/teal — identité
    static constexpr juce::uint32 kColorAccentSecond   = 0xFFE07000; ///< orange — ride actif
    static constexpr juce::uint32 kColorTextPrimary    = 0xFFE8E8E8; ///< texte principal
    static constexpr juce::uint32 kColorTextSecondary  = 0xFF8C8C8C; ///< texte secondaire
    static constexpr juce::uint32 kColorDanger         = 0xFFE03040; ///< rouge — clip
    static constexpr juce::uint32 kColorNominal        = 0xFF38A838; ///< vert — niveau OK
    static constexpr juce::uint32 kColorWarn           = 0xFFD4A010; ///< jaune — avertissement
    static constexpr juce::uint32 kColorBorder         = 0xFF404040; ///< bordures subtiles

    MixMeLookAndFeel();
    ~MixMeLookAndFeel() override = default;

    // ── Sliders ──────────────────────────────────────────────────────────────
    void drawLinearSlider(juce::Graphics& g,
                          int x, int y, int width, int height,
                          float sliderPos,
                          float minSliderPos,
                          float maxSliderPos,
                          juce::Slider::SliderStyle style,
                          juce::Slider& slider) override;

    void drawRotarySlider(juce::Graphics& g,
                          int x, int y, int width, int height,
                          float sliderPosProportional,
                          float rotaryStartAngle,
                          float rotaryEndAngle,
                          juce::Slider& slider) override;

    int getSliderThumbRadius(juce::Slider& slider) override;

    // ── Labels ───────────────────────────────────────────────────────────────
    void drawLabel(juce::Graphics& g, juce::Label& label) override;

    // ── Boutons toggle ────────────────────────────────────────────────────────
    void drawToggleButton(juce::Graphics& g,
                          juce::ToggleButton& button,
                          bool shouldDrawButtonAsHighlighted,
                          bool shouldDrawButtonAsDown) override;

    // ── ComboBox ─────────────────────────────────────────────────────────────
    void drawComboBox(juce::Graphics& g,
                      int width, int height,
                      bool isButtonDown,
                      int buttonX, int buttonY,
                      int buttonW, int buttonH,
                      juce::ComboBox& box) override;

    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override;

    // ── GroupBox (rectangles de section) ─────────────────────────────────────
    void drawGroupComponentOutline(juce::Graphics& g,
                                   int width, int height,
                                   const juce::String& text,
                                   const juce::Justification& position,
                                   juce::GroupComponent& group) override;

private:
    // Helpers internes de dessin.
    void drawThumb(juce::Graphics& g, float cx, float cy, float radius,
                   bool highlighted) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixMeLookAndFeel)
};

} // namespace mixme
