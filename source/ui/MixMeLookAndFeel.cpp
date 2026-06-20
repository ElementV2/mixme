#include "MixMeLookAndFeel.h"

namespace mixme {

// =============================================================================
// MixMeLookAndFeel — implémentation du LookAndFeel personnalisé.
//
// Philosophie : sobre, fonctionnel, lisible sur grand plateau.
// Dessin entièrement en code (pas de ressources binaires externes).
// =============================================================================

MixMeLookAndFeel::MixMeLookAndFeel()
{
    // ── Configuration de la palette JUCE (ColorID standards) ─────────────────
    // On remplace uniquement les couleurs qui affectent les composants utilisés.

    // Fond global de fenêtre
    setColour(juce::ResizableWindow::backgroundColourId,
              juce::Colour(kColorBackground));

    // Labels
    setColour(juce::Label::textColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::Label::backgroundColourId,
              juce::Colours::transparentBlack);

    // Sliders
    setColour(juce::Slider::thumbColourId,
              juce::Colour(kColorAccent));
    setColour(juce::Slider::trackColourId,
              juce::Colour(kColorControl));
    setColour(juce::Slider::backgroundColourId,
              juce::Colour(kColorControl));
    setColour(juce::Slider::textBoxTextColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::Slider::textBoxBackgroundColourId,
              juce::Colour(kColorControl));
    setColour(juce::Slider::textBoxOutlineColourId,
              juce::Colour(kColorBorder));
    setColour(juce::Slider::textBoxHighlightColourId,
              juce::Colour(kColorAccent).withAlpha(0.4f));

    // ComboBox
    setColour(juce::ComboBox::backgroundColourId,
              juce::Colour(kColorControl));
    setColour(juce::ComboBox::textColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::ComboBox::outlineColourId,
              juce::Colour(kColorBorder));
    setColour(juce::ComboBox::buttonColourId,
              juce::Colour(kColorAccent));
    setColour(juce::ComboBox::arrowColourId,
              juce::Colour(kColorAccent));

    // PopupMenu (déroulant du ComboBox)
    setColour(juce::PopupMenu::backgroundColourId,
              juce::Colour(kColorPanel));
    setColour(juce::PopupMenu::textColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::PopupMenu::highlightedBackgroundColourId,
              juce::Colour(kColorAccent).withAlpha(0.6f));
    setColour(juce::PopupMenu::highlightedTextColourId,
              juce::Colour(kColorBackground));

    // ToggleButton
    setColour(juce::ToggleButton::textColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::ToggleButton::tickColourId,
              juce::Colour(kColorAccent));
    setColour(juce::ToggleButton::tickDisabledColourId,
              juce::Colour(kColorTextSecondary));

    // GroupComponent
    setColour(juce::GroupComponent::textColourId,
              juce::Colour(kColorTextSecondary));
    setColour(juce::GroupComponent::outlineColourId,
              juce::Colour(kColorBorder));

    // TextEditor (valueBox des sliders)
    setColour(juce::TextEditor::backgroundColourId,
              juce::Colour(kColorControl));
    setColour(juce::TextEditor::textColourId,
              juce::Colour(kColorTextPrimary));
    setColour(juce::TextEditor::outlineColourId,
              juce::Colour(kColorBorder));
    setColour(juce::TextEditor::highlightedTextColourId,
              juce::Colour(kColorAccent));
    setColour(juce::TextEditor::highlightColourId,
              juce::Colour(kColorAccent).withAlpha(0.3f));
}

// =============================================================================
// Slider linéaire — tracé horizontal/vertical sobre
// =============================================================================
void MixMeLookAndFeel::drawLinearSlider(juce::Graphics& g,
                                         int x, int y, int width, int height,
                                         float sliderPos,
                                         float /*minSliderPos*/,
                                         float /*maxSliderPos*/,
                                         juce::Slider::SliderStyle style,
                                         juce::Slider& slider)
{
    const bool isVertical = (style == juce::Slider::LinearVertical);
    const juce::Rectangle<float> trackRect(static_cast<float>(x),
                                            static_cast<float>(y),
                                            static_cast<float>(width),
                                            static_cast<float>(height));

    // Épaisseur de la piste et rayon du thumb.
    const float trackThick = isVertical ? 4.0f : 4.0f;
    const float thumbR     = 8.0f;

    if (isVertical)
    {
        // Piste centrée horizontalement
        const float cx = trackRect.getCentreX();
        const float trackX = cx - trackThick * 0.5f;

        // Partie inactive (dessous du thumb)
        g.setColour(juce::Colour(kColorControl));
        g.fillRoundedRectangle(trackX,
                               sliderPos,
                               trackThick,
                               trackRect.getBottom() - sliderPos,
                               2.0f);

        // Partie active (dessus du thumb, vers le haut)
        g.setColour(juce::Colour(kColorAccent).withAlpha(0.7f));
        g.fillRoundedRectangle(trackX,
                               trackRect.getY(),
                               trackThick,
                               sliderPos - trackRect.getY(),
                               2.0f);

        // Thumb
        const bool highlighted = slider.isMouseOverOrDragging();
        drawThumb(g, cx, sliderPos, thumbR, highlighted);
    }
    else
    {
        // Horizontal
        const float cy = trackRect.getCentreY();
        const float trackY = cy - trackThick * 0.5f;

        g.setColour(juce::Colour(kColorControl));
        g.fillRoundedRectangle(trackRect.getX(), trackY,
                               trackRect.getWidth(), trackThick, 2.0f);

        g.setColour(juce::Colour(kColorAccent).withAlpha(0.7f));
        g.fillRoundedRectangle(trackRect.getX(), trackY,
                               sliderPos - trackRect.getX(), trackThick, 2.0f);

        const bool highlighted = slider.isMouseOverOrDragging();
        drawThumb(g, sliderPos, cy, thumbR, highlighted);
    }
}

// =============================================================================
// Slider rotatif — knob sobre avec arc de progression
// =============================================================================
void MixMeLookAndFeel::drawRotarySlider(juce::Graphics& g,
                                         int x, int y, int width, int height,
                                         float sliderPosProportional,
                                         float rotaryStartAngle,
                                         float rotaryEndAngle,
                                         juce::Slider& slider)
{
    const float margin = 6.0f;
    const juce::Rectangle<float> bounds(
        static_cast<float>(x) + margin,
        static_cast<float>(y) + margin,
        static_cast<float>(width)  - margin * 2.0f,
        static_cast<float>(height) - margin * 2.0f);

    const float radius    = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.5f;
    const float centreX   = bounds.getCentreX();
    const float centreY   = bounds.getCentreY();
    const float angle     = rotaryStartAngle
                            + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);
    const float arcThick  = 3.5f;

    // Fond du knob
    g.setColour(juce::Colour(kColorControl));
    g.fillEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);

    // Bordure légère
    g.setColour(juce::Colour(kColorBorder));
    g.drawEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f, 1.0f);

    // Arc de progression
    juce::Path arc;
    arc.addArc(centreX - radius + arcThick,
               centreY - radius + arcThick,
               (radius - arcThick) * 2.0f,
               (radius - arcThick) * 2.0f,
               rotaryStartAngle,
               angle,
               true);

    const bool highlighted = slider.isMouseOverOrDragging();
    g.setColour(highlighted ? juce::Colour(kColorAccent)
                            : juce::Colour(kColorAccent).withAlpha(0.8f));
    g.strokePath(arc, juce::PathStrokeType(arcThick,
                                           juce::PathStrokeType::curved,
                                           juce::PathStrokeType::rounded));

    // Indicateur (ligne depuis le centre)
    const float needleLen = radius - arcThick - 3.0f;
    const float nx = centreX + std::sin(angle) * needleLen;
    const float ny = centreY - std::cos(angle) * needleLen;
    g.setColour(juce::Colour(kColorTextPrimary));
    g.drawLine(centreX, centreY, nx, ny, 2.0f);

    // Point central
    g.setColour(juce::Colour(kColorBackground));
    g.fillEllipse(centreX - 3.0f, centreY - 3.0f, 6.0f, 6.0f);
}

int MixMeLookAndFeel::getSliderThumbRadius(juce::Slider& /*slider*/)
{
    // Rayon thumb cohérent avec le dessin custom (8px).
    return 8;
}

// =============================================================================
// Label
// =============================================================================
void MixMeLookAndFeel::drawLabel(juce::Graphics& g, juce::Label& label)
{
    // Fond transparent par défaut, ou couleur de la propriété si définie.
    if (! label.isBeingEdited())
    {
        const juce::Colour bg = label.findColour(juce::Label::backgroundColourId);
        if (bg.getAlpha() > 0)
        {
            g.setColour(bg);
            g.fillRoundedRectangle(label.getLocalBounds().toFloat(), 2.0f);
        }

        const juce::Font font = label.getFont();
        g.setFont(font);
        g.setColour(label.findColour(juce::Label::textColourId));

        const juce::Rectangle<int> textArea = label.getLocalBounds().reduced(2);
        g.drawFittedText(label.getText(), textArea,
                         label.getJustificationType(), 1, 1.0f);
    }
    else
    {
        // Fond édition
        g.setColour(juce::Colour(kColorControl));
        g.fillRoundedRectangle(label.getLocalBounds().toFloat(), 2.0f);
    }
}

// =============================================================================
// ToggleButton (bypass, etc.)
// =============================================================================
void MixMeLookAndFeel::drawToggleButton(juce::Graphics& g,
                                         juce::ToggleButton& button,
                                         bool shouldDrawButtonAsHighlighted,
                                         bool shouldDrawButtonAsDown)
{
    const bool isOn = button.getToggleState();
    const float cornerSize = 4.0f;
    const auto bounds = button.getLocalBounds().toFloat().reduced(1.0f);

    // Couleur d'accent active : lue depuis la propriété tickColourId du bouton.
    // Par défaut (bypass) c'est le cyan kColorAccent défini dans le constructeur.
    // Le bouton Override surcharge avec kColorAccentSecond (orange) via setColour().
    const juce::Colour accentColor = button.findColour(juce::ToggleButton::tickColourId);

    // Fond
    if (isOn)
        g.setColour(accentColor.withAlpha(shouldDrawButtonAsDown ? 0.7f : 1.0f));
    else
        g.setColour(juce::Colour(kColorControl)
                        .brighter(shouldDrawButtonAsHighlighted ? 0.1f : 0.0f));

    g.fillRoundedRectangle(bounds, cornerSize);

    // Bordure
    g.setColour(isOn ? accentColor : juce::Colour(kColorBorder));
    g.drawRoundedRectangle(bounds, cornerSize, 1.0f);

    // Texte (fond sombre si actif pour contraste)
    g.setColour(isOn ? juce::Colour(kColorBackground)
                     : juce::Colour(kColorTextPrimary));
    g.setFont(juce::Font(12.0f, juce::Font::bold));
    g.drawFittedText(button.getButtonText(), button.getLocalBounds(),
                     juce::Justification::centred, 1);
}

// =============================================================================
// ComboBox
// =============================================================================
void MixMeLookAndFeel::drawComboBox(juce::Graphics& g,
                                     int width, int height,
                                     bool isButtonDown,
                                     int /*buttonX*/, int /*buttonY*/,
                                     int /*buttonW*/, int /*buttonH*/,
                                     juce::ComboBox& /*box*/)
{
    const float cornerSize = 4.0f;
    const juce::Rectangle<float> boxBounds(0.0f, 0.0f,
                                            static_cast<float>(width),
                                            static_cast<float>(height));

    g.setColour(isButtonDown ? juce::Colour(kColorAccent).withAlpha(0.2f)
                             : juce::Colour(kColorControl));
    g.fillRoundedRectangle(boxBounds, cornerSize);

    g.setColour(juce::Colour(kColorBorder));
    g.drawRoundedRectangle(boxBounds.reduced(0.5f), cornerSize, 1.0f);

    // Flèche déroulante
    const float arrowW = 8.0f;
    const float arrowH = 5.0f;
    const float arrowX = static_cast<float>(width) - arrowW - 8.0f;
    const float arrowY = (static_cast<float>(height) - arrowH) * 0.5f;

    juce::Path arrow;
    arrow.addTriangle(arrowX, arrowY,
                      arrowX + arrowW, arrowY,
                      arrowX + arrowW * 0.5f, arrowY + arrowH);

    g.setColour(juce::Colour(kColorAccent));
    g.fillPath(arrow);
}

void MixMeLookAndFeel::positionComboBoxText(juce::ComboBox& box, juce::Label& label)
{
    // Légère indentation à gauche, laisser la place à la flèche à droite.
    label.setBounds(4, 0, box.getWidth() - 24, box.getHeight());
    label.setFont(juce::Font(13.0f));
}

// =============================================================================
// GroupComponent — cadres de section
// =============================================================================
void MixMeLookAndFeel::drawGroupComponentOutline(juce::Graphics& g,
                                                  int width, int height,
                                                  const juce::String& text,
                                                  const juce::Justification& /*position*/,
                                                  juce::GroupComponent& /*group*/)
{
    const float cornerSize   = 6.0f;
    const float textIndent   = 10.0f;
    const float textHeight   = 14.0f;
    const float textY        = 0.0f;
    const float lineY        = textY + textHeight * 0.5f;

    const juce::Font titleFont(11.0f, juce::Font::bold);
    const float textW = titleFont.getStringWidthFloat(text) + 8.0f;

    // Bordure du groupe (en dessous du texte).
    juce::Path outline;
    outline.addRoundedRectangle(1.0f, lineY,
                                static_cast<float>(width) - 2.0f,
                                static_cast<float>(height) - lineY - 1.0f,
                                cornerSize);

    g.setColour(juce::Colour(kColorBorder));
    g.strokePath(outline, juce::PathStrokeType(1.0f));

    // Texte du titre (fond effacé pour lisibilité sur la bordure).
    const juce::Rectangle<float> textRect(textIndent, textY, textW, textHeight);
    g.setColour(juce::Colour(kColorPanel));
    g.fillRect(textRect);

    g.setColour(juce::Colour(kColorTextSecondary));
    g.setFont(titleFont);
    g.drawFittedText(text,
                     static_cast<int>(textIndent + 4),
                     static_cast<int>(textY),
                     static_cast<int>(textW),
                     static_cast<int>(textHeight),
                     juce::Justification::left, 1);
}

// =============================================================================
// Helper : dessin du thumb (partagé entre les sliders linéaires)
// =============================================================================
void MixMeLookAndFeel::drawThumb(juce::Graphics& g,
                                  float cx, float cy, float radius,
                                  bool highlighted) const
{
    // Ombre légère
    g.setColour(juce::Colours::black.withAlpha(0.4f));
    g.fillEllipse(cx - radius + 1.0f, cy - radius + 1.5f,
                  radius * 2.0f, radius * 2.0f);

    // Corps du thumb
    const juce::Colour thumbColor = highlighted
        ? juce::Colour(kColorAccent).brighter(0.2f)
        : juce::Colour(kColorAccent);

    g.setColour(thumbColor);
    g.fillEllipse(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);

    // Reflet
    g.setColour(juce::Colours::white.withAlpha(0.15f));
    g.fillEllipse(cx - radius * 0.6f, cy - radius * 0.7f,
                  radius * 0.8f, radius * 0.5f);
}

} // namespace mixme
