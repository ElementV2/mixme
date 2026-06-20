#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// =============================================================================
// ConsoleLookAndFeel — identité visuelle MIXME Console
//
// Thème broadcast vert : fond olive très sombre, panneaux crème-vert clair,
// accents vert vif / rouge / orange.  Dessin 100 % code, aucune image.
// Palette centralisée (constantes kColor*) pour cohérence.
//
// Usage : instancier UNE fois dans ConsoleEditor (unique_ptr), appliquer via
// setLookAndFeel sur l'éditeur, retirer au destructeur (setLookAndFeel(nullptr)).
// =============================================================================

namespace mixme::console {

class ConsoleLookAndFeel : public juce::LookAndFeel_V4
{
public:
    // ── Palette MIXME Console ────────────────────────────────────────────────
    // Fond général / chrome
    static constexpr uint32_t kColorBg          = 0xFF0B0F0B; // fond très sombre
    static constexpr uint32_t kColorBg2         = 0xFF0E140E;
    static constexpr uint32_t kColorFrame        = 0xFF10180F;
    static constexpr uint32_t kColorFrameLine    = 0xFF26331F;

    // Panneaux clairs (tranches, panneaux gauche/droit)
    static constexpr uint32_t kColorStrip        = 0xFFEEF2E3; // crème-vert pâle
    static constexpr uint32_t kColorStripEdge    = 0xFFCDD6BD;
    static constexpr uint32_t kColorStripDark    = 0xFFE4EBD6;

    // Texte
    static constexpr uint32_t kColorInk          = 0xFF1C2616; // texte sombre sur clair
    static constexpr uint32_t kColorInkSoft      = 0xFF5D6B50;
    static constexpr uint32_t kColorCream        = 0xFFF4F7EC;

    // Accents
    static constexpr uint32_t kColorGreen        = 0xFF4AA63E;
    static constexpr uint32_t kColorGreenBright  = 0xFF5CC24A;
    static constexpr uint32_t kColorGreenDeep    = 0xFF2F7A28;
    static constexpr uint32_t kColorGreenDk      = 0xFF1D3A18;
    static constexpr uint32_t kColorRed          = 0xFFD83C2C;
    static constexpr uint32_t kColorRedDk        = 0xFF7D2018;
    static constexpr uint32_t kColorOrange       = 0xFFE07A00;
    static constexpr uint32_t kColorAmber        = 0xFFF0A92A;
    static constexpr uint32_t kColorBlue         = 0xFF5B6FD6; // groupe C

    // Vu-mètre dégradé
    static constexpr uint32_t kColorMtrLo        = 0xFF62C24A;
    static constexpr uint32_t kColorMtrMid       = 0xFFBCD23A;
    static constexpr uint32_t kColorMtrHi        = 0xFFE8A01E;
    static constexpr uint32_t kColorMtrPk        = 0xFFE23B2B;
    static constexpr uint32_t kColorMtrBg        = 0xFF0E1A0C;

    // Boutons/contrôles neutres
    static constexpr uint32_t kColorBtnNeutral   = 0xFFF8FBF0;
    static constexpr uint32_t kColorBtnBorder    = 0xFFC7D2B4;
    static constexpr uint32_t kColorBtnText      = 0xFF26331C;
    static constexpr uint32_t kColorBtnOff       = 0xFFE6EBD8;
    static constexpr uint32_t kColorBtnOffText   = 0xFF8A987A;

    ConsoleLookAndFeel();
    ~ConsoleLookAndFeel() override = default;

    // ── Sliders ──────────────────────────────────────────────────────────────
    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle style,
                          juce::Slider& slider) override;

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPosProportional, float rotaryStartAngle,
                          float rotaryEndAngle, juce::Slider& slider) override;

    // ── Boutons ──────────────────────────────────────────────────────────────
    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override;

    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                        bool shouldDrawButtonAsHighlighted,
                        bool shouldDrawButtonAsDown) override;

    // ── ComboBox ─────────────────────────────────────────────────────────────
    void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                      int buttonX, int buttonY, int buttonW, int buttonH,
                      juce::ComboBox& box) override;

    juce::Font getComboBoxFont(juce::ComboBox&) override;

    // ── Labels ───────────────────────────────────────────────────────────────
    juce::Font getLabelFont(juce::Label&) override;

    // ── Helper de dessin vu-mètre (réutilisé par LevelMeter + ChannelStrip) ──
    // Dessine un vu-mètre vertical dans le rectangle donné.
    // levelDb : niveau actuel en dB (-80 = silencieux).
    // peakDb  : niveau peak-hold en dB (-200 = pas de peak).
    static void drawVerticalMeter(juce::Graphics& g, juce::Rectangle<int> bounds,
                                  float levelDb, float peakDb = -200.0f);

    // Couleur de la pastille groupe (None=gris, A=vert, B=orange, C=bleu)
    static juce::Colour groupColour(int groupChoiceIndex); // 0=None,1=A,2=B,3=C

private:
    juce::Font m_fontCondensed;
    juce::Font m_fontMono;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ConsoleLookAndFeel)
};

} // namespace mixme::console
