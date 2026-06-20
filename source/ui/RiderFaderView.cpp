#include "RiderFaderView.h"
#include "MixMeLookAndFeel.h"
#include "../plugin/ParameterIDs.h"

#include <algorithm>
#include <cmath>

namespace mixme {

// =============================================================================
// RiderFaderView — implémentation
// =============================================================================

RiderFaderView::RiderFaderView(std::atomic<float>& riderGainMirrorDb,
                               juce::AudioProcessorValueTreeState& apvts)
    : m_riderGainMirrorDb(riderGainMirrorDb)
{
    // Slider caché : range identique au paramètre APVTS riderGain (-12..+12 dB).
    // Il n'est pas ajouté comme enfant visible (pas de addAndMakeVisible), mais
    // il est dimensionné dans resized() pour que les événements souris relayés
    // (mouseDown/Drag/Up) soient correctement interprétés.
    m_hiddenSlider.setSliderStyle(juce::Slider::LinearVertical);
    m_hiddenSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    m_hiddenSlider.setRange(static_cast<double>(kGainMinDb),
                            static_cast<double>(kGainMaxDb), 0.0);

    // Attachment APVTS : lie le Slider caché au paramètre riderGain.
    // C'est ici que passe l'écriture de l'automation (Slider -> APVTS -> Hôte).
    m_attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        apvts, params::kRiderGain, m_hiddenSlider);

    setOpaque(false);
    setInterceptsMouseClicks(true, true);
}

RiderFaderView::~RiderFaderView()
{
    // Détruire l'attachment avant le Slider (ordre RAII : m_attachment avant
    // m_hiddenSlider — l'ordre de déclaration dans le header garantit cela).
}

// ── Setter d'état Ride/Read ───────────────────────────────────────────────────
void RiderFaderView::setRideActive(bool isRiding) noexcept
{
    if (m_isRiding != isRiding)
    {
        m_isRiding = isRiding;
        repaint();
    }
}

// ── Conversion dB -> proportion 0..1 sur la plage du fader ───────────────────
float RiderFaderView::dbToNorm(float dB) noexcept
{
    const float clamped = std::clamp(dB, kGainMinDb, kGainMaxDb);
    return (clamped - kGainMinDb) / (kGainMaxDb - kGainMinDb);
}

// ── Conversion position verticale pixels -> dB ─────────────────────────────
float RiderFaderView::yPosToDB(float yPos) const noexcept
{
    const auto track = getFaderTrackBounds();
    const float norm = 1.0f - (yPos - track.getY()) / track.getHeight();
    const float n    = std::clamp(norm, 0.0f, 1.0f);
    return kGainMinDb + n * (kGainMaxDb - kGainMinDb);
}

// ── Rectangle de la piste du fader ───────────────────────────────────────────
juce::Rectangle<float> RiderFaderView::getFaderTrackBounds() const noexcept
{
    // La piste occupe la zone centrale du composant, avec marges pour labels/badge.
    const auto b = getLocalBounds().toFloat();
    return { b.getX() + 28.0f,           // à droite des graduations (28 px)
             b.getY() + 20.0f,           // dessus (badge d'état)
             b.getWidth() - 56.0f,       // largeur de la piste
             b.getHeight() - 36.0f };    // dessous (label dB)
}

// =============================================================================
// update() — Timer ~30 Hz, lecture atomic + repaint
// =============================================================================
void RiderFaderView::update()
{
    // Lecture lock-free du mirror atomic (pas de synchronisation stricte requise).
    const float rawDb = m_riderGainMirrorDb.load(std::memory_order_relaxed);

    // Lissage d'affichage cosmétique (purement UI, pas du DSP).
    // Coefficient plus fort pour la montée (réactivité) que pour la descente.
    const float coef = (rawDb > m_displayGainDb) ? 0.65f : 0.55f;
    m_displayGainDb = coef * m_displayGainDb + (1.0f - coef) * rawDb;
    m_displayGainDb = std::clamp(m_displayGainDb, kGainMinDb, kGainMaxDb);

    repaint();
}

// =============================================================================
// paint() — rendu du fader animé
// =============================================================================
void RiderFaderView::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    const auto track  = getFaderTrackBounds();

    // ── Badge d'état (RIDE / READ) ────────────────────────────────────────────
    {
        const juce::String stateText = m_isRiding ? "RIDE" : "READ";
        const juce::Colour stateColor = m_isRiding
            ? juce::Colour(MixMeLookAndFeel::kColorAccentSecond)  // orange = ride actif
            : juce::Colour(MixMeLookAndFeel::kColorAccent);       // cyan = Read hôte

        const juce::Rectangle<float> badge(bounds.getX() + 4.0f, bounds.getY() + 3.0f,
                                           44.0f, 14.0f);
        g.setColour(stateColor.withAlpha(0.85f));
        g.fillRoundedRectangle(badge, 3.0f);
        g.setColour(juce::Colour(MixMeLookAndFeel::kColorBackground));
        g.setFont(juce::Font(9.0f, juce::Font::bold));
        g.drawText(stateText, badge.toNearestInt(), juce::Justification::centred, false);
    }

    // ── Piste du fader ────────────────────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorControl));
    g.fillRoundedRectangle(track.withSizeKeepingCentre(8.0f, track.getHeight()), 3.0f);

    // ── Graduations dB (sur la gauche de la piste) ─────────────────────────
    struct Grad { float db; bool major; };
    static constexpr Grad kGrads[] = {
        { 12.0f, true  }, {  6.0f, false },
        {  0.0f, true  }, { -6.0f, false },
        {-12.0f, true  }
    };

    g.setFont(juce::Font(8.5f));

    for (const auto& gr : kGrads)
    {
        const float norm = dbToNorm(gr.db);
        const float gy   = track.getY() + track.getHeight() * (1.0f - norm);

        // Tick
        g.setColour(gr.major
            ? juce::Colour(MixMeLookAndFeel::kColorTextSecondary)
            : juce::Colour(MixMeLookAndFeel::kColorBorder));
        const float tickW = gr.major ? 8.0f : 5.0f;
        g.drawHorizontalLine(static_cast<int>(gy),
                             track.getX() - tickW - 2.0f,
                             track.getX() - 2.0f);

        // Valeur numérique (uniquement sur les majeures)
        if (gr.major)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextSecondary));
            const juce::String label = gr.db > 0 ? "+" + juce::String(static_cast<int>(gr.db))
                                                  : juce::String(static_cast<int>(gr.db));
            g.drawText(label,
                       static_cast<int>(bounds.getX()),
                       static_cast<int>(gy) - 5,
                       static_cast<int>(track.getX() - bounds.getX() - 4.0f),
                       10,
                       juce::Justification::right,
                       false);
        }
    }

    // ── Repère 0 dB (ligne de référence sur la piste) ─────────────────────
    {
        const float zeroY = track.getY() + track.getHeight() * (1.0f - dbToNorm(0.0f));
        g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextSecondary).withAlpha(0.5f));
        g.drawHorizontalLine(static_cast<int>(zeroY),
                             track.getX(),
                             track.getRight());
    }

    // ── Thumb animé (position du moteur DSP) ─────────────────────────────────
    const float normDisplay = dbToNorm(m_displayGainDb);
    const float thumbY      = track.getY() + track.getHeight() * (1.0f - normDisplay);
    const float thumbCX     = track.getCentreX();

    // Ombre
    g.setColour(juce::Colours::black.withAlpha(0.35f));
    g.fillRoundedRectangle(thumbCX - 17.0f + 1.5f, thumbY - 7.0f + 1.5f,
                           34.0f, 14.0f, 3.0f);

    // Corps du thumb (couleur selon état RIDE/READ)
    const juce::Colour thumbColor = m_isRiding
        ? juce::Colour(MixMeLookAndFeel::kColorAccentSecond)  // orange = moteur pilote
        : juce::Colour(MixMeLookAndFeel::kColorAccent);       // cyan = hôte pilote

    g.setColour(thumbColor);
    g.fillRoundedRectangle(thumbCX - 17.0f, thumbY - 7.0f, 34.0f, 14.0f, 3.0f);

    // Ligne centrale du thumb
    g.setColour(juce::Colours::white.withAlpha(0.5f));
    g.drawHorizontalLine(static_cast<int>(thumbY),
                         thumbCX - 12.0f, thumbCX + 12.0f);

    // ── Valeur numérique du gain (sous le fader) ──────────────────────────────
    {
        const juce::String gainText = (m_displayGainDb >= 0.0f ? "+" : "")
                                      + juce::String(m_displayGainDb, 1) + " dB";
        g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextPrimary));
        g.setFont(juce::Font(10.0f, juce::Font::bold));
        g.drawText(gainText,
                   static_cast<int>(bounds.getX()),
                   static_cast<int>(bounds.getBottom() - 14.0f),
                   static_cast<int>(bounds.getWidth()),
                   14,
                   juce::Justification::centred,
                   false);
    }
}

void RiderFaderView::resized()
{
    // Dimensionner le Slider caché sur toute la surface pour que les coordonnées
    // de drag soient cohérentes avec les coordonnées de ce composant.
    m_hiddenSlider.setBounds(getLocalBounds());
}

// =============================================================================
// Événements souris — relayés au Slider caché pour l'écriture APVTS
// =============================================================================

void RiderFaderView::mouseDown(const juce::MouseEvent& e)
{
    // Convertir la position en valeur dB et la pousser dans le Slider APVTS.
    const float db = yPosToDB(static_cast<float>(e.y));
    m_hiddenSlider.setValue(static_cast<double>(db),
                            juce::sendNotificationSync);
    m_hiddenSlider.mouseDown(e.getEventRelativeTo(&m_hiddenSlider));
}

void RiderFaderView::mouseDrag(const juce::MouseEvent& e)
{
    m_hiddenSlider.mouseDrag(e.getEventRelativeTo(&m_hiddenSlider));
}

void RiderFaderView::mouseUp(const juce::MouseEvent& e)
{
    m_hiddenSlider.mouseUp(e.getEventRelativeTo(&m_hiddenSlider));
}

void RiderFaderView::mouseDoubleClick(const juce::MouseEvent& e)
{
    // Double-clic : reset à 0 dB
    m_hiddenSlider.setValue(0.0, juce::sendNotificationSync);
    juce::ignoreUnused(e);
}

} // namespace mixme
