#pragma once

#include "DspTypes.h"

#include <vector>

// =============================================================================
// LevelDetector — détecteur de niveau RMS à FENÊTRE GLISSANTE + lissage
// exponentiel attack/release séparé.
//
// Spécification : DSP_SPEC.md §1 (« détecteur RMS à fenêtre glissante avec
// lissage exponentiel séparé attack/release »).
//
//   power  = mean(x[n]^2) sur une fenêtre glissante de `windowMs`   (RMS)
//   si power > env : env += attackCoef *(power-env)
//   sinon          : env += releaseCoef*(power-env)
//   levelDb = 10*log10(env + epsilon)                                (PUISSANCE -> /10)
//
// POURQUOI une fenêtre glissante AVANT l'EMA (correctif d'un bug confirmé) :
//   Appliquer directement une EMA attack/release ASYMÉTRIQUE (attack court ≪
//   release long) sur la puissance instantanée x[n]^2 — qui oscille à 2·f0 pour
//   un sinus — biaise l'état stable vers le PIC de puissance (A²) au lieu de la
//   moyenne (A²/2). L'attack rapide accroche les maxima, le release lent les
//   retient -> convergence ~+2.4..+3 dB AU-DESSUS du vrai RMS.
//   La moyenne mobile de x² sur plusieurs périodes vaut EXACTEMENT A²/2 au
//   régime établi (à l'ondulation de fenêtre près, négligeable). On alimente
//   ALORS l'EMA avec cette puissance déjà stable : une EMA asymétrique nourrie
//   par une quasi-constante converge vers cette constante -> plus de biais.
//   Le rôle de l'EMA attack/release est conservé pour le lissage des transitoires.
//
// Implémentation de la fenêtre : buffer circulaire pré-alloué en prepare() avec
// somme courante glissante (running sum : add new, subtract oldest) -> O(1) par
// échantillon, ZÉRO allocation hors prepare().
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// hors prepare(). processSample()/processBlock()/reset() ne font que du calcul.
// =============================================================================

namespace mixme::dsp {

class LevelDetector
{
public:
    LevelDetector() = default;
    ~LevelDetector() = default;

    // Non-copiable, non-movable (cohérent avec le reste du DSP core).
    LevelDetector(const LevelDetector&) = delete;
    LevelDetector& operator=(const LevelDetector&) = delete;

    /// Fenêtre RMS par défaut. 30 ms est dans la plage recommandée DSP_SPEC.md §1
    /// (« fenêtre RMS ~20–50 ms »). Choix : à 30 ms la fenêtre couvre plusieurs
    /// périodes dès ~67 Hz (et des dizaines pour la voix/le 1 kHz), donc
    /// l'ondulation résiduelle de puissance est très en dessous de la tolérance
    /// ±0.5 dB ; assez court pour rester réactif aux transitoires.
    static constexpr float kDefaultWindowMs = 30.0f;

    /// Borne haute de la fenêtre (capacité allouée en prepare). Au-delà la
    /// réactivité devient trop lente pour du riding de voix ; borne aussi la
    /// mémoire allouée. DSP_SPEC.md §1 : fenêtre « par défaut ~20–50 ms ».
    static constexpr float kMaxWindowMs = 100.0f;

    /// Time constants par défaut : montée rapide (suit les attaques), descente
    /// plus lente (lit le niveau soutenu) — DSP_SPEC.md §1.
    struct Params
    {
        float sampleRate { 44100.0f };
        float attackMs   { 5.0f   };  ///< montée rapide (suivi des attaques)
        float releaseMs  { 100.0f };  ///< descente lente (niveau soutenu)
        float windowMs   { kDefaultWindowMs }; ///< fenêtre RMS glissante
    };

    // ── Préparation (hors audio thread) ──────────────────────────────────────

    /// Prépare le détecteur via une struct Params : calcule les coefficients,
    /// (RÉ)ALLOUE le buffer de fenêtre glissante et reset l'état complet.
    /// OBLIGATOIRE avant tout process. Seul endroit où une allocation a lieu.
    void prepare(const Params& params);

    /// Surcharge pratique (DSP_SPEC.md) : prépare avec un sampleRate ; conserve
    /// les time constants et la fenêtre courantes. (Ré)alloue + reset l'état.
    void prepare(double sampleRate);

    /// (Re)calcule les coefficients attack/release à partir des time constants
    /// et du sampleRate courant. Appelable hors audio thread quand un paramètre
    /// change. Ne touche pas à l'état (enveloppe / fenêtre).
    void setTimes(float attackMs, float releaseMs) noexcept;

    /// Change la longueur de la fenêtre RMS active (en ms), bornée à la capacité
    /// allouée en prepare() (kMaxWindowMs). Réinitialise l'accumulateur de
    /// fenêtre (somme/index/remplissage). N'alloue PAS : la capacité est déjà
    /// dimensionnée pour kMaxWindowMs. À appeler hors audio thread.
    void setWindowMs(float windowMs) noexcept;

    // ── Audio thread (RT-safe) ───────────────────────────────────────────────

    /// Reset complet de l'état (fenêtre + enveloppe + niveau) SANS réallouer.
    /// RT-safe.
    void reset() noexcept;

    /// Traite un échantillon, met à jour la fenêtre puis l'enveloppe et retourne
    /// le niveau en dB.
    [[nodiscard]] float processSample(float sample) noexcept;

    /// Traite un bloc et retourne le niveau (dB) après le dernier échantillon.
    /// Équivaut à processSample() appelé en boucle.
    [[nodiscard]] float processBlock(const float* samples, int numSamples) noexcept;

    // ── Accès lecture ────────────────────────────────────────────────────────

    /// Niveau courant en dB (PUISSANCE, /10). Nom canonique DSP_SPEC.
    [[nodiscard]] float getLevelDb() const noexcept { return m_levelDb; }

    /// Alias historique de getLevelDb() (utilisé par du code existant).
    [[nodiscard]] float getCurrentLevelDb() const noexcept { return m_levelDb; }

private:
    /// (Ré)alloue le buffer circulaire de fenêtre à la capacité kMaxWindowMs et
    /// fixe la fenêtre active à partir de windowMs. Allocation autorisée ici
    /// (appelé uniquement depuis prepare(), hors audio thread).
    void allocateWindow(float windowMs);

    /// Réinitialise l'accumulateur de fenêtre (somme, index, remplissage) sans
    /// réallouer. RT-safe.
    void resetWindow() noexcept;

    // Valeur de niveau renvoyée sur silence absolu (enveloppe == 0) :
    // powerToDb(0) = 10*log10(kEpsilon) = -300 dB. État initial cohérent avant
    // tout process.
    static constexpr float kSilenceDb = -300.0f;

    float m_sampleRate  { 44100.0f };
    float m_attackMs    { 5.0f   };
    float m_releaseMs   { 100.0f };
    float m_windowMs    { kDefaultWindowMs };

    float m_attackCoef  { 1.0f };
    float m_releaseCoef { 1.0f };

    // ── Fenêtre glissante de puissance (buffer circulaire pré-alloué) ─────────
    // Initialisé à 1 élément par construction pour garantir l'invariant
    // « m_window non vide » (et m_windowSize <= m_window.size()) AVANT tout
    // prepare(). Évite l'UB si processSample() est appelé avant prepare() (hors
    // flux JUCE normal, mais le DSP core est testé headless). prepare() réalloue
    // ensuite à la capacité kMaxWindowMs. Aucune allocation hors prepare/ctor.
    std::vector<float> m_window { 0.0f }; ///< x[n]^2 récents (capacité = kMaxWindowMs)
    int    m_windowSize  { 1 };           ///< nb d'échantillons de la fenêtre active
    int    m_writeIndex  { 0 };           ///< prochaine position d'écriture (circulaire)
    int    m_filled      { 0 };           ///< nb d'échantillons valides (montée en charge)
    double m_runningSum  { 0.0 };         ///< somme courante des x² (double : anti-dérive)

    float m_envelope    { 0.0f };         ///< puissance lissée (linéaire)
    float m_levelDb     { kSilenceDb };   ///< dernier niveau calculé (dB)
};

} // namespace mixme::dsp
