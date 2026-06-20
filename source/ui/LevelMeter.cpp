#include "LevelMeter.h"
#include "MixMeLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace mixme {

// =============================================================================
// LevelMeter — implémentation
// =============================================================================

LevelMeter::LevelMeter(std::atomic<float>& levelDbSource,
                       const juce::String& label)
    : m_levelDbSource(levelDbSource)
    , m_label(label)
{
    setOpaque(false);
}

// ── Conversion dB -> proportion normalisée 0..1 sur l'échelle d'affichage ────
float LevelMeter::dbToNorm(float dB) noexcept
{
    const float clamped = std::clamp(dB, kMinDb, kMaxDb);
    return (clamped - kMinDb) / (kMaxDb - kMinDb);
}

// =============================================================================
// update() — appelé par le Timer de l'éditeur à ~30 Hz.
// Lecture lock-free de l'atomic + ballistic d'affichage (côté UI, pas du DSP).
// =============================================================================
void LevelMeter::update()
{
    // Lecture lock-free (std::memory_order_relaxed : on veut juste une valeur
    // récente, pas de synchronisation stricte — RT-safe par construction).
    const float rawDb = m_levelDbSource.load(std::memory_order_relaxed);

    // ── Barre principale : lissage montée / descente (cosmétique UI) ──────────
    if (rawDb > m_displayDb)
        m_displayDb = kRiseSmooth * m_displayDb + (1.0f - kRiseSmooth) * rawDb;
    else
        m_displayDb = kFallSmooth * m_displayDb + (1.0f - kFallSmooth) * rawDb;

    // Maintenir dans les limites de l'échelle
    m_displayDb = std::clamp(m_displayDb, kMinDb, kMaxDb);

    // ── Peak hold ─────────────────────────────────────────────────────────────
    if (rawDb >= m_peakDb)
    {
        // Nouveau pic : mémoriser et réamorcer le hold
        m_peakDb         = rawDb;
        m_peakHoldCounter = kPeakHoldTicks + kPeakFallTicks;
    }
    else if (m_peakHoldCounter > 0)
    {
        --m_peakHoldCounter;
        // Pendant la phase hold : ne pas descendre
        // Pendant la phase fall : descendre progressivement
        if (m_peakHoldCounter < kPeakFallTicks)
        {
            // Descente linéaire sur kPeakFallTicks ticks : ~2 dB/tick
            const float fallRateDbPerTick = (m_peakDb - kMinDb) / static_cast<float>(kPeakFallTicks);
            m_peakDb -= fallRateDbPerTick;
            m_peakDb  = std::max(m_peakDb, kMinDb);
        }
    }
    else
    {
        // Plus de hold ni de fall : le peak suit la barre
        m_peakDb = m_displayDb;
    }

    repaint();
}

// =============================================================================
// paint() — rendu du vu-mètre
// =============================================================================
void LevelMeter::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();

    // Hauteur réservée pour le label (si présent)
    const float labelH  = m_label.isNotEmpty() ? 14.0f : 0.0f;
    const float meterH  = bounds.getHeight() - labelH - 2.0f;  // 2 px de marge
    const float meterX  = bounds.getX() + 2.0f;
    const float meterY  = bounds.getY();
    const float meterW  = bounds.getWidth() - 4.0f;            // marges latérales

    // ── Fond du vu-mètre ─────────────────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorControl));
    g.fillRoundedRectangle(meterX, meterY, meterW, meterH, 2.0f);

    // ── Barre de niveau ───────────────────────────────────────────────────────
    // La barre monte de bas en haut. 0 dB = sommet, kMinDb = bas.
    const float norm    = dbToNorm(m_displayDb);
    const float barH    = norm * meterH;
    const float barY    = meterY + meterH - barH;

    // Seuils de couleur (dB)
    constexpr float kWarnDb  = -12.0f;  // vert -> jaune
    constexpr float kClipDb  =  -3.0f;  // jaune -> rouge

    const float normWarn = dbToNorm(kWarnDb);
    const float normClip = dbToNorm(kClipDb);

    // On dessine en 3 passes (vert/jaune/rouge) en partant du bas.
    if (barH > 0.0f)
    {
        // Proportion de chaque zone dans la barre
        const float greenH  = std::min(barH, normWarn * meterH);
        const float yellowH = std::max(0.0f, std::min(barH - greenH,
                                    (normClip - normWarn) * meterH));
        const float redH    = std::max(0.0f, barH - greenH - yellowH);

        // Zone verte (partie basse)
        if (greenH > 0.0f)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorNominal));
            g.fillRoundedRectangle(meterX, meterY + meterH - greenH,
                                   meterW, greenH, 1.0f);
        }
        // Zone jaune
        if (yellowH > 0.0f)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorWarn));
            g.fillRect(meterX, meterY + meterH - greenH - yellowH,
                       meterW, yellowH);
        }
        // Zone rouge (partie haute)
        if (redH > 0.0f)
        {
            g.setColour(juce::Colour(MixMeLookAndFeel::kColorDanger));
            g.fillRect(meterX, barY, meterW, redH);
        }
    }

    // ── Peak hold marker ─────────────────────────────────────────────────────
    if (m_peakDb > kMinDb + 1.0f)
    {
        const float peakNorm = dbToNorm(m_peakDb);
        const float peakY    = meterY + meterH * (1.0f - peakNorm);

        // Couleur selon la zone
        const juce::Colour peakColor =
            m_peakDb >= kClipDb ? juce::Colour(MixMeLookAndFeel::kColorDanger)
          : m_peakDb >= kWarnDb ? juce::Colour(MixMeLookAndFeel::kColorWarn)
                                : juce::Colour(MixMeLookAndFeel::kColorNominal);

        g.setColour(peakColor.brighter(0.3f));
        g.fillRect(meterX, peakY - 1.5f, meterW, 2.0f);
    }

    // ── Graduations dB ───────────────────────────────────────────────────────
    // Graduations aux niveaux clés : 0, -3, -12, -24, -48 dB
    static constexpr float kGraduations[] = { 0.0f, -3.0f, -12.0f, -24.0f, -48.0f };
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextSecondary).withAlpha(0.5f));

    for (float db : kGraduations)
    {
        const float n  = dbToNorm(db);
        const float gy = meterY + meterH * (1.0f - n);
        g.drawHorizontalLine(static_cast<int>(gy), meterX, meterX + meterW);
    }

    // Valeur numérique actuelle (petit texte en bas du vu-mètre)
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextSecondary));
    g.setFont(juce::Font(9.0f));
    const juce::String valText = m_displayDb > kMinDb + 1.0f
                                 ? juce::String(m_displayDb, 1) + " dB"
                                 : "-inf";
    g.drawText(valText,
               static_cast<int>(meterX),
               static_cast<int>(meterY + meterH - 12.0f),
               static_cast<int>(meterW),
               12,
               juce::Justification::centred,
               false);

    // ── Bordure du vu-mètre ───────────────────────────────────────────────────
    g.setColour(juce::Colour(MixMeLookAndFeel::kColorBorder));
    g.drawRoundedRectangle(meterX, meterY, meterW, meterH, 2.0f, 1.0f);

    // ── Label ─────────────────────────────────────────────────────────────────
    if (m_label.isNotEmpty())
    {
        g.setColour(juce::Colour(MixMeLookAndFeel::kColorTextSecondary));
        g.setFont(juce::Font(10.0f, juce::Font::bold));
        g.drawText(m_label,
                   static_cast<int>(bounds.getX()),
                   static_cast<int>(bounds.getBottom() - labelH),
                   static_cast<int>(bounds.getWidth()),
                   static_cast<int>(labelH),
                   juce::Justification::centred,
                   false);
    }
}

void LevelMeter::resized()
{
    // Pas de composants enfants — rien à layout ici.
}

} // namespace mixme
