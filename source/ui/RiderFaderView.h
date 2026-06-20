#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>

// =============================================================================
// RiderFaderView — fader animé représentant le gain du Rider (ARCHITECTURE.md).
//
// Affiche la valeur courante de riderGain calculée par le moteur DSP, lue via
// un std::atomic<float> publié par l'audio thread. Le fader "bouge tout seul"
// pour visualiser l'action du moteur en temps quasi-réel.
//
// RÈGLE D'OR : aucun traitement audio ici. Pas de lock vers l'audio thread.
// Communication UI -> DSP uniquement via l'APVTS attachment du riderGain.
//
// Design :
//   - Fader vertical sur l'échelle -12..+12 dB (plage du paramètre riderGain).
//   - La piste grisée représente la plage disponible.
//   - Le thumb cyan se déplace pour montrer la position courante du moteur.
//   - Graduation en dB (0 dB, ±6, ±12).
//   - Indicateur d'état : "RIDE" (moteur pilote) ou "READ" (hôte pilote).
//   - Interaction souris : le clic/drag déplace le Slider APVTS sous-jacent,
//     ce qui écrit le paramètre via l'attachment (automation Write compatible).
//
// Architecture :
//   Le composant contient un juce::Slider caché (lié par SliderAttachment APVTS)
//   et un rendu personnalisé superposé qui lit le mirror atomic.
//   - L'atomic m_riderGainMirrorDb est lu pour l'AFFICHAGE du fader animé.
//   - Le Slider APVTS caché gère l'ÉCRITURE de l'automation (drag souris).
//   - Le Slider visible reçoit les événements souris via mouseDown/mouseDrag.
// =============================================================================

namespace mixme {

class RiderFaderView final : public juce::Component
{
public:
    // Plage du paramètre riderGain (CLAUDE.md §5) — dupliquée ici pour l'affichage.
    static constexpr float kGainMinDb = -12.0f;
    static constexpr float kGainMaxDb = +12.0f;

    // ── Construction / destruction ─────────────────────────────────────────────
    /// @param riderGainMirrorDb  atomic miroir du gain moteur (écrit par le DSP,
    ///                           lu par le Timer UI à 30 Hz pour animer le fader).
    /// @param apvts              APVTS du Processor, pour l'attachment du Slider.
    RiderFaderView(std::atomic<float>& riderGainMirrorDb,
                   juce::AudioProcessorValueTreeState& apvts);

    ~RiderFaderView() override;

    // ── Appelé par le Timer de l'éditeur (~30 Hz) ────────────────────────────
    /// Met à jour l'affichage du fader animé (lecture de l'atomic).
    /// NE PAS appeler depuis l'audio thread.
    void update();

    // ── Indicateur d'état Ride/Read (optionnel) ───────────────────────────────
    /// true = moteur Rider pilote le fader (état normal "RIDE").
    /// false = hôte pilote via automation Read.
    void setRideActive(bool isRiding) noexcept;

    // ── juce::Component ──────────────────────────────────────────────────────
    void paint(juce::Graphics& g) override;
    void resized() override;

    // Délègue les événements souris au Slider caché (pour écrire l'automation).
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

    // ── Rétro-compatibilité (stub step-1) ────────────────────────────────────
    void timerCallback() { update(); }

private:
    // Convertit une valeur dB -> proportion 0..1 sur l'échelle du fader.
    static float dbToNorm(float dB) noexcept;
    // Convertit une position verticale en pixels -> dB (pour le drag).
    float yPosToDB(float yPos) const noexcept;

    // Retourne le rectangle de la piste du fader (zone de dessin effective).
    juce::Rectangle<float> getFaderTrackBounds() const noexcept;

    std::atomic<float>& m_riderGainMirrorDb;

    // Valeur lissée pour l'affichage (ballistic UI purement cosmétique).
    float m_displayGainDb  { 0.0f };

    // État Ride vs Read
    bool  m_isRiding       { true };

    // Slider APVTS caché : porte le paramètre riderGain pour l'automation.
    // Invisible, mais reçoit les événements souris relayés par ce composant.
    juce::Slider m_hiddenSlider;

    // Attachment APVTS (propriété de ce composant, durée de vie liée).
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> m_attachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RiderFaderView)
};

} // namespace mixme
