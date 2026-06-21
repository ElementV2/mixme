#include "ConsoleLookAndFeel.h"

// =============================================================================
// ConsoleLookAndFeel.cpp — implémentation du LookAndFeel MIXME Console.
//
// Dessin en code pur : pas d'images, pas de ressources externes. Polices
// système (sans sérif condensé) — Barlow n'étant pas livrable en binaire JUCE,
// on utilise une police système condensée ; les proportions sont ajustées en
// conséquence.
// =============================================================================

namespace mixme::console {

ConsoleLookAndFeel::ConsoleLookAndFeel()
    : m_fontCondensed(juce::Font(juce::Font::getDefaultSansSerifFontName(), 13.0f, juce::Font::bold))
    , m_fontMono(juce::Font(juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain))
{
    // Couleurs globales JUCE LookAndFeel
    setColour(juce::ResizableWindow::backgroundColourId,    juce::Colour(kColorBg));
    setColour(juce::Label::textColourId,                    juce::Colour(kColorInk));
    setColour(juce::TextButton::buttonColourId,             juce::Colour(kColorBtnNeutral));
    setColour(juce::TextButton::buttonOnColourId,           juce::Colour(kColorGreen));
    setColour(juce::TextButton::textColourOffId,            juce::Colour(kColorBtnText));
    setColour(juce::TextButton::textColourOnId,             juce::Colour(kColorCream));
    setColour(juce::Slider::thumbColourId,                  juce::Colour(kColorGreenDeep));
    setColour(juce::Slider::trackColourId,                  juce::Colour(kColorFrameLine));
    setColour(juce::ComboBox::backgroundColourId,           juce::Colour(kColorBtnNeutral));
    setColour(juce::ComboBox::textColourId,                 juce::Colour(kColorInk));
    setColour(juce::ComboBox::outlineColourId,              juce::Colour(kColorBtnBorder));
    setColour(juce::PopupMenu::backgroundColourId,          juce::Colour(kColorBtnNeutral));
    setColour(juce::PopupMenu::textColourId,                juce::Colour(kColorInk));
    setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(kColorGreen));
    setColour(juce::PopupMenu::highlightedTextColourId,     juce::Colour(kColorCream));
}

// =============================================================================
// drawLinearSlider — style broadcast pour faders verticaux.
// SliderStyle::LinearVertical : canal crème-vert, thumb vert foncé.
// =============================================================================
void ConsoleLookAndFeel::drawLinearSlider(juce::Graphics& g,
                                          int x, int y, int width, int height,
                                          float sliderPos,
                                          float /*minSliderPos*/, float /*maxSliderPos*/,
                                          juce::Slider::SliderStyle style,
                                          juce::Slider& slider)
{
    const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat();

    if (style == juce::Slider::LinearVertical)
    {
        // ── Fader master superposé au vu-mètre ────────────────────────────────
        // componentID "masterfader" : on ne peint AUCUN fond (le vu-mètre est
        // dessous et doit transparaître), seulement une poignée horizontale
        // traversant toute la largeur à la position courante.
        if (slider.getComponentID() == "masterfader")
        {
            const float thumbH = 18.0f;                       // 2× plus épais
            const float thumbY = sliderPos - thumbH * 0.5f;
            const float inset  = bounds.getWidth() * 0.22f;    // moins large
            juce::Rectangle<float> thumb(bounds.getX() + inset, thumbY,
                                         bounds.getWidth() - 2.0f * inset, thumbH);

            // Liseré sombre pour détacher la poignée du mètre, puis cap crème.
            g.setColour(juce::Colour(0xCC0B110A));
            g.fillRoundedRectangle(thumb.expanded(0.0f, 1.0f), 2.0f);

            juce::ColourGradient capGrad(juce::Colour(0xFFEAF6DD), thumb.getX(), thumb.getY(),
                                         juce::Colour(0xFFB7C9A6), thumb.getX(), thumb.getBottom(), false);
            g.setGradientFill(capGrad);
            g.fillRoundedRectangle(thumb, 2.0f);
            g.setColour(juce::Colour(0xFF1A2412));
            g.drawRoundedRectangle(thumb, 2.0f, 1.0f);

            // Ligne centrale de repère
            g.setColour(juce::Colour(0xFF2A3A1C));
            g.fillRect(thumb.getX() + 3.0f, thumb.getCentreY() - 0.5f,
                       thumb.getWidth() - 6.0f, 1.5f);
            return;
        }

        // Fond du canal
        g.setColour(juce::Colour(kColorStripDark));
        g.fillRoundedRectangle(bounds, 3.0f);
        g.setColour(juce::Colour(kColorStripEdge));
        g.drawRoundedRectangle(bounds, 3.0f, 1.0f);

        // Rail central
        const float trackW = 4.0f;
        const float trackX = bounds.getCentreX() - trackW * 0.5f;
        const float trackTop = bounds.getY() + 8.0f;
        const float trackBot = bounds.getBottom() - 8.0f;
        g.setColour(juce::Colour(kColorStripEdge));
        g.fillRoundedRectangle(trackX, trackTop, trackW, trackBot - trackTop, 2.0f);

        // Thumb
        const float thumbH = 16.0f;
        const float thumbY = sliderPos - thumbH * 0.5f;
        juce::Rectangle<float> thumb(bounds.getX() + 4.0f, thumbY,
                                     bounds.getWidth() - 8.0f, thumbH);

        // Dégradé du thumb (vert foncé)
        juce::ColourGradient thumbGrad(juce::Colour(0xFF3F5133), thumb.getX(), thumb.getY(),
                                       juce::Colour(0xFF212D18), thumb.getX(), thumb.getBottom(), false);
        g.setGradientFill(thumbGrad);
        g.fillRoundedRectangle(thumb, 2.5f);
        g.setColour(juce::Colour(0xFF1A2412));
        g.drawRoundedRectangle(thumb, 2.5f, 1.0f);

        // Ligne centrale sur le thumb
        g.setColour(juce::Colour(0xFF7F9166));
        g.fillRect(thumb.getX() + 5.0f, thumb.getCentreY() - 0.5f,
                   thumb.getWidth() - 10.0f, 1.5f);
    }
    else if (style == juce::Slider::LinearHorizontal)
    {
        // ── Style "eqslider" : curseur BOULE colorée sur piste fine sombre ─────
        // Détecté via componentID "eqslider" sur le slider.
        // La couleur de la boule = slider.findColour(Slider::thumbColourId).
        // La piste est fine (2 px), fond transparent (on peint la zone dans paint()).
        if (slider.getComponentID() == "eqslider")
        {
            // Piste fine horizontale, couleur sombre
            const float trackH  = 2.0f;
            const float trackY  = bounds.getCentreY() - trackH * 0.5f;
            const float trackX0 = bounds.getX() + 8.0f;
            const float trackX1 = bounds.getRight() - 8.0f;
            const float trackW  = juce::jmax(0.0f, trackX1 - trackX0);

            g.setColour(slider.findColour(juce::Slider::trackColourId));
            g.fillRoundedRectangle(trackX0, trackY, trackW, trackH, 1.0f);

            // Boule (thumb) : rayon 6 px, couleur de bande (thumbColourId)
            const float r      = 6.5f;
            const float cx     = juce::jlimit(bounds.getX() + r, bounds.getRight() - r, sliderPos);
            const float cy     = bounds.getCentreY();
            const juce::Colour bandCol = slider.findColour(juce::Slider::thumbColourId);

            // Halo léger
            g.setColour(bandCol.withAlpha(0.18f));
            g.fillEllipse(cx - r - 2.0f, cy - r - 2.0f, (r + 2.0f) * 2.0f, (r + 2.0f) * 2.0f);

            // Corps boule (dégradé léger du centre vers le bas)
            juce::ColourGradient bGrad(bandCol.brighter(0.25f), cx, cy - r,
                                       bandCol.darker(0.20f),   cx, cy + r, false);
            g.setGradientFill(bGrad);
            g.fillEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);

            // Bord blanc semi-transparent
            g.setColour(juce::Colour(0xFFFFFFFF).withAlpha(0.40f));
            g.drawEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f, 1.0f);
            return;
        }

        // Style horizontal générique (trim compact)
        g.setColour(juce::Colour(kColorStripDark));
        g.fillRoundedRectangle(bounds, 2.0f);
        g.setColour(juce::Colour(kColorStripEdge));
        g.drawRoundedRectangle(bounds, 2.0f, 1.0f);

        const float trackH = 3.0f;
        const float trackY = bounds.getCentreY() - trackH * 0.5f;
        g.setColour(juce::Colour(kColorStripEdge));
        g.fillRoundedRectangle(bounds.getX() + 4.0f, trackY,
                               bounds.getWidth() - 8.0f, trackH, 1.5f);

        const float thumbW = 8.0f;
        const float thumbX = sliderPos - thumbW * 0.5f;
        juce::Rectangle<float> thumb(thumbX, bounds.getY() + 2.0f,
                                     thumbW, bounds.getHeight() - 4.0f);
        juce::ColourGradient tg(juce::Colour(0xFF527044), thumb.getX(), thumb.getY(),
                                juce::Colour(0xFF26331C), thumb.getX(), thumb.getBottom(), false);
        g.setGradientFill(tg);
        g.fillRoundedRectangle(thumb, 1.5f);
        g.setColour(juce::Colour(0xFF1C2614));
        g.drawRoundedRectangle(thumb, 1.5f, 1.0f);
    }
    else
    {
        // Fallback générique
        LookAndFeel_V4::drawLinearSlider(g, x, y, width, height,
                                         sliderPos, 0, 0, style, slider);
    }
}

// =============================================================================
// drawRotarySlider — knob pan : style broadcast sobre.
// =============================================================================
void ConsoleLookAndFeel::drawRotarySlider(juce::Graphics& g,
                                          int x, int y, int width, int height,
                                          float sliderPosProportional,
                                          float rotaryStartAngle, float rotaryEndAngle,
                                          juce::Slider& /*slider*/)
{
    const float radius  = (float)juce::jmin(width, height) * 0.5f - 2.0f;
    const float centreX = (float)x + (float)width  * 0.5f;
    const float centreY = (float)y + (float)height * 0.5f;
    const float angle   = rotaryStartAngle + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);

    // Corps du knob
    juce::ColourGradient knobGrad(juce::Colour(0xFFFBFDF6), centreX, centreY - radius * 0.4f,
                                  juce::Colour(0xFFD7E0C8), centreX, centreY + radius, false);
    g.setGradientFill(knobGrad);
    g.fillEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);

    g.setColour(juce::Colour(0xFFC2CDB0));
    g.drawEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f, 1.0f);

    // Indicateur (trait)
    juce::Path indicator;
    const float pointerLen = radius - 4.0f;
    indicator.addRectangle(-1.0f, -pointerLen, 2.0f, pointerLen * 0.6f);
    indicator.applyTransform(juce::AffineTransform::rotation(angle).translated(centreX, centreY));
    g.setColour(juce::Colour(kColorInk));
    g.fillPath(indicator);
}

// =============================================================================
// drawButtonBackground — styles broadcast.
// La couleur de fond encode l'état (isToggled via button.getToggleState()).
// =============================================================================
void ConsoleLookAndFeel::drawButtonBackground(juce::Graphics& g,
                                              juce::Button& button,
                                              const juce::Colour& /*backgroundColour*/,
                                              bool shouldDrawButtonAsHighlighted,
                                              bool shouldDrawButtonAsDown)
{
    const auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
    const bool toggled = button.getToggleState();

    juce::Colour fill;
    juce::Colour border;

    // Couleur de base transmise via ComponentID (convention MIXME) :
    // componentID contient la "classe" du bouton pour différencier les styles.
    const auto cid = button.getComponentID();

    if (cid == "mute")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorRed);
            border = juce::Colour(0xFFF06A55);
        }
        else
        {
            fill   = juce::Colour(kColorBtnNeutral);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "solo")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorAmber).interpolatedWith(juce::Colour(0xFFC98E00), 0.5f);
            border = juce::Colour(0xFFFFD23A);
        }
        else
        {
            fill   = juce::Colour(0xFFEEF4E2);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "auto")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorGreen);
            border = juce::Colour(kColorGreenBright);
        }
        else
        {
            fill   = juce::Colour(0xFFE9EFDD);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "groupmute")
    {
        // Bouton M du panneau MUTE OVERRIDE : rouge allumé, neutre éteint
        if (toggled)
        {
            fill   = juce::Colour(kColorRed);
            border = juce::Colour(0xFFF06A55);
        }
        else
        {
            fill   = juce::Colour(kColorBtnOff);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "groupoverride")
    {
        // Bouton O du panneau MUTE OVERRIDE : orange allumé, neutre éteint
        if (toggled)
        {
            fill   = juce::Colour(kColorOrange);
            border = juce::Colour(0xFFF5A83A);
        }
        else
        {
            fill   = juce::Colour(kColorBtnOff);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "ovr")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorOrange);
            border = juce::Colour(0xFFF5A83A);
        }
        else
        {
            fill   = juce::Colour(kColorBtnOff);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "automixon")
    {
        // Pilule ON/OFF (verte)
        if (toggled)
        {
            fill   = juce::Colour(kColorGreen);
            border = juce::Colour(kColorGreenBright);
        }
        else
        {
            fill   = juce::Colour(kColorBtnOff);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "automixon_amber")
    {
        // Pilule ON/OFF ambre (compresseur)
        if (toggled)
        {
            fill   = juce::Colour(kColorOrange);
            border = juce::Colour(kColorAmber);
        }
        else
        {
            fill   = juce::Colour(kColorBtnOff);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "mastermute")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorRed);
            border = juce::Colour(0xFFF06A55);
        }
        else
        {
            fill   = juce::Colour(0xFF16210F);
            border = juce::Colour(kColorFrameLine);
        }
    }
    else if (cid == "layer" || cid == "modeselector")
    {
        if (toggled)
        {
            fill   = juce::Colour(0xFFEAF3DF);
            border = juce::Colour(kColorGreenBright);
        }
        else
        {
            fill   = juce::Colour(kColorBtnNeutral);
            border = juce::Colour(kColorBtnBorder);
        }
    }
    else if (cid == "eqshelf")
    {
        // Toggle bell/shelf pour les bandes LF et HF de l'EqEditor.
        // Allumé = shelf activé (couleur de la bande semi-transparente),
        // éteint = mode cloche (fond sombre, texte coloré).
        if (toggled)
        {
            // Couleur de la bande passée via buttonOnColourId
            fill   = button.findColour(juce::TextButton::buttonOnColourId);
            border = fill.brighter(0.3f);
        }
        else
        {
            fill   = juce::Colour(0xFF141B12);
            border = juce::Colour(0xFF26331F);
        }
    }
    else if (cid == "clearsolo")
    {
        fill   = juce::Colour(kColorRed);
        border = juce::Colour(0xFFF06A55);
    }
    else if (cid == "topbar")
    {
        if (toggled)
        {
            fill   = juce::Colour(kColorGreen);
            border = juce::Colour(0xFF6AD257);
        }
        else
        {
            fill   = juce::Colour(0xFF1A2716);
            border = juce::Colour(0xFF2C3D22);
        }
    }
    else
    {
        // Défaut
        fill   = toggled ? juce::Colour(kColorGreen) : juce::Colour(kColorBtnNeutral);
        border = toggled ? juce::Colour(kColorGreenBright) : juce::Colour(kColorBtnBorder);
    }

    if (shouldDrawButtonAsDown)
        fill = fill.darker(0.15f);
    else if (shouldDrawButtonAsHighlighted)
        fill = fill.brighter(0.05f);

    g.setColour(fill);
    g.fillRoundedRectangle(bounds, 5.0f);
    g.setColour(border);
    g.drawRoundedRectangle(bounds, 5.0f, 1.0f);
}

void ConsoleLookAndFeel::drawButtonText(juce::Graphics& g,
                                        juce::TextButton& button,
                                        bool /*shouldDrawButtonAsHighlighted*/,
                                        bool /*shouldDrawButtonAsDown*/)
{
    const auto cid = button.getComponentID();
    const bool toggled = button.getToggleState();

    juce::Colour textCol;
    if (cid == "mute")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFF5A6A4B);
    else if (cid == "solo")
        textCol = toggled ? juce::Colour(0xFF231A00) : juce::Colour(0xFF5A6A4B);
    else if (cid == "auto")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFF5A6A4B);
    else if (cid == "eqshelf")
        textCol = toggled ? juce::Colour(0xFFFFFFFF)
                          : button.findColour(juce::TextButton::textColourOffId);
    else if (cid == "groupmute")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(kColorBtnOffText);
    else if (cid == "groupoverride")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(kColorBtnOffText);
    else if (cid == "ovr")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(kColorBtnOffText);
    else if (cid == "mastermute")
        textCol = toggled ? juce::Colour(0xFFFFFFFF) : juce::Colour(0xFF9FB389);
    else if (cid == "clearsolo")
        textCol = juce::Colour(0xFFFFFFFF);
    else if (cid == "topbar")
        textCol = toggled ? juce::Colour(0xFF08220A) : juce::Colour(0xFFDFECCF);
    else if (cid == "layer" || cid == "modeselector")
        textCol = toggled ? juce::Colour(0xFF1C3315) : juce::Colour(0xFF3A4A30);
    else
        textCol = toggled ? juce::Colour(kColorCream) : juce::Colour(kColorBtnText);

    // Pour les boutons de la top bar, on plafonne la police à 12pt pour que le texte
    // reste lisible sans être compressé même si le bouton fait 48 px de haut.
    // Pour les autres boutons (strips, panneaux), on garde height/2 mais plafonné à 14pt.
    float fontSize;
    if (button.getComponentID() == "topbar" || button.getComponentID() == "clearsolo")
        fontSize = 12.0f;
    else
        fontSize = static_cast<float>(juce::jmin(14, juce::jmax(10, button.getHeight() / 2)));

    auto font = m_fontCondensed.withHeight(fontSize);
    g.setFont(font);
    g.setColour(textCol);
    g.drawFittedText(button.getButtonText(), button.getLocalBounds().reduced(2, 1),
                     juce::Justification::centred, 1);
}

// =============================================================================
// drawComboBox
// =============================================================================
void ConsoleLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height,
                                      bool /*isButtonDown*/,
                                      int /*buttonX*/, int /*buttonY*/,
                                      int /*buttonW*/, int /*buttonH*/,
                                      juce::ComboBox& box)
{
    const auto bounds = juce::Rectangle<float>(0, 0, (float)width, (float)height);

    // Pour les ComboBox de l'EqEditor (fond sombre), on lit les couleurs
    // setColour() sur le composant lui-même.
    const bool isEqSlope = (box.getComponentID() == "eqslope");
    if (isEqSlope)
    {
        g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
        g.fillRoundedRectangle(bounds, 3.0f);
        g.setColour(box.findColour(juce::ComboBox::outlineColourId));
        g.drawRoundedRectangle(bounds.reduced(0.5f), 3.0f, 1.0f);

        // Flèche colorée (couleur de la bande)
        const float arrowX = (float)width - 12.0f;
        const float arrowY = (float)height * 0.5f;
        juce::Path arrow;
        arrow.addTriangle(arrowX, arrowY - 2.5f,
                          arrowX + 6.0f, arrowY - 2.5f,
                          arrowX + 3.0f, arrowY + 2.5f);
        g.setColour(box.findColour(juce::ComboBox::arrowColourId).withAlpha(0.7f));
        g.fillPath(arrow);
        return;
    }

    g.setColour(juce::Colour(kColorBtnNeutral));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(juce::Colour(kColorBtnBorder));
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    // Flèche
    const float arrowX = (float)width - 14.0f;
    const float arrowY = (float)height * 0.5f;
    juce::Path arrow;
    arrow.addTriangle(arrowX, arrowY - 3.0f,
                      arrowX + 7.0f, arrowY - 3.0f,
                      arrowX + 3.5f, arrowY + 3.0f);
    g.setColour(juce::Colour(kColorInkSoft));
    g.fillPath(arrow);
}

juce::Font ConsoleLookAndFeel::getComboBoxFont(juce::ComboBox& comboBox)
{
    return m_fontCondensed.withHeight(static_cast<float>(juce::jmax(10, comboBox.getHeight() - 4)));
}

juce::Font ConsoleLookAndFeel::getLabelFont(juce::Label& label)
{
    // Polices mono pour les valeurs numériques (componentID "mono")
    if (label.getComponentID() == "mono")
        return m_fontMono.withHeight(static_cast<float>(juce::jmax(10, label.getHeight() - 2)));
    return m_fontCondensed.withHeight(static_cast<float>(juce::jmax(10, label.getHeight() - 2)));
}

// =============================================================================
// drawVerticalMeter — vu-mètre vertical dégradé.
// levelDb ∈ [-80, +10].  peakDb : peak-hold (segment 2 px blanc au sommet).
// =============================================================================
void ConsoleLookAndFeel::drawVerticalMeter(juce::Graphics& g,
                                           juce::Rectangle<int> bounds,
                                           float levelDb, float peakDb)
{
    // Fond
    g.setColour(juce::Colour(kColorMtrBg));
    g.fillRoundedRectangle(bounds.toFloat(), 2.0f);
    g.setColour(juce::Colour(0xFF20301A));
    g.drawRoundedRectangle(bounds.toFloat(), 2.0f, 1.0f);

    // Calcul hauteur (dB -> 0..1, clamped)
    const float dbMin = -60.0f;
    const float dbMax =  10.0f;
    const float level = juce::jlimit(0.0f, 1.0f, (levelDb - dbMin) / (dbMax - dbMin));

    if (level > 0.001f)
    {
        const float meterH = (float)bounds.getHeight() * level;
        const float meterY = (float)bounds.getBottom() - meterH;

        // Dégradé vert->jaune->orange->rouge (de bas en haut)
        juce::ColourGradient grad(
            juce::Colour(kColorMtrPk),  bounds.toFloat().getX(), meterY,
            juce::Colour(kColorMtrLo),  bounds.toFloat().getX(), (float)bounds.getBottom(),
            false);
        grad.addColour(0.3, juce::Colour(kColorMtrHi));
        grad.addColour(0.6, juce::Colour(kColorMtrMid));

        g.setGradientFill(grad);
        g.fillRect(bounds.getX() + 1, (int)meterY,
                   bounds.getWidth() - 2, (int)meterH);
    }

    // Peak-hold
    if (peakDb > dbMin)
    {
        const float peakLevel = juce::jlimit(0.0f, 1.0f, (peakDb - dbMin) / (dbMax - dbMin));
        const float peakY = (float)bounds.getBottom() - (float)bounds.getHeight() * peakLevel;
        g.setColour(juce::Colour(0xFFFFFFFF).withAlpha(0.7f));
        g.fillRect(bounds.getX() + 1, (int)peakY, bounds.getWidth() - 2, 2);
    }
}

// =============================================================================
// groupColour — couleur de la pastille groupe.
// =============================================================================
juce::Colour ConsoleLookAndFeel::groupColour(int groupChoiceIndex)
{
    switch (groupChoiceIndex)
    {
        case 1:  return juce::Colour(kColorGreen);   // A
        case 2:  return juce::Colour(kColorOrange);  // B
        case 3:  return juce::Colour(kColorBlue);    // C
        default: return juce::Colour(kColorStripEdge); // None
    }
}

} // namespace mixme::console
