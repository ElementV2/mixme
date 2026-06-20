#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>

// =============================================================================
// LevelMeter — vu-mètre vertical pour l'UI MixMe (ARCHITECTURE.md §Couche UI).
//
// Affiche un niveau en dBFS. Lit un std::atomic<float> publié par l'audio thread
// via un Timer ~30 Hz côté éditeur (appel à update()). Jamais de lock, jamais
// d'accès direct au DSP.
//
// Caractéristiques :
//   - Échelle -60..0 dBFS, graduée.
//   - Lissage d'affichage côté UI (purement cosmétique, pas du DSP) :
//       peak hold ~1 s, descente rapide (200 ms UI ≈ 6 ticks de timer à 30 Hz).
//   - Trois zones de couleur : vert (<-12 dB), jaune (-12..-3 dB), rouge (>-3 dB).
//   - Optionnel : étiquette (titre) positionnée sous le vu-mètre.
//
// Usage :
//   1. Construire avec une référence à l'atomic correspondant.
//   2. Appeler update() depuis le timerCallback() de l'éditeur.
//   3. Le composant se repaint() lui-même si la valeur affichée change.
// =============================================================================

namespace mixme {

class LevelMeter final : public juce::Component
{
public:
    // ── Constantes d'échelle ──────────────────────────────────────────────────
    /// Plancher de l'échelle en dBFS (en dessous : affiché comme silence).
    static constexpr float kMinDb = -60.0f;
    /// Plafond de l'échelle en dBFS.
    static constexpr float kMaxDb =   0.0f;

    // ── Durée du peak hold (en « ticks » du Timer éditeur à 30 Hz) ───────────
    /// Nombre de ticks pendant lesquels le peak hold est maintenu (~1 s à 30 Hz).
    static constexpr int kPeakHoldTicks  = 30;
    /// Nombre de ticks pour la descente du pic après le hold (~0,5 s à 30 Hz).
    static constexpr int kPeakFallTicks  = 15;

    // ── Lissage de la barre (attaque/descente de l'affichage, pas du DSP) ────
    /// Coefficient de lissage pour la montée de barre (proche de 1 = quasi-instantané).
    static constexpr float kRiseSmooth   = 0.85f;
    /// Coefficient de lissage pour la descente de barre (moins rapide).
    static constexpr float kFallSmooth   = 0.60f;

    // ── Construction / destruction ─────────────────────────────────────────────
    /// @param levelDbSource  atomic écrit par l'audio thread (load relaxed = RT-safe).
    /// @param label          texte affiché sous le vu-mètre (ex. "IN", "OUT").
    explicit LevelMeter(std::atomic<float>& levelDbSource,
                        const juce::String& label = {});

    ~LevelMeter() override = default;

    // ── Appelé par le Timer de l'éditeur (~30 Hz) ────────────────────────────
    /// Lit l'atomic, met à jour les variables d'affichage, repaint() si nécessaire.
    /// NE JAMAIS appeler depuis l'audio thread.
    void update();

    // ── juce::Component ──────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;

    // ── Rétro-compatibilité (stub step-1) ────────────────────────────────────
    /// Alias de update() pour la compatibilité avec l'appel existant dans PluginEditor.
    void timerCallback() { update(); }

private:
    // Conversion dB normalisé sur l'échelle [kMinDb, kMaxDb] -> proportion 0..1.
    static float dbToNorm(float dB) noexcept;

    std::atomic<float>& m_levelDbSource;

    // Valeur affichée (barre principale), lissée côté UI.
    float m_displayDb      { kMinDb };
    // Peak hold : valeur de crête mémorisée.
    float m_peakDb         { kMinDb };
    // Compteur de ticks pour le peak hold.
    int   m_peakHoldCounter { 0 };

    juce::String m_label;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LevelMeter)
};

} // namespace mixme
