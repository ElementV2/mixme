#pragma once

#include "DspTypes.h"
#include "Fft.h"

#include <vector>

// =============================================================================
// VoiceDenoiser — VOICE DE-NOISE par STFT, qualité « studio » (inspiré du
// module Voice De-noise d'iZotope RX). Headless (C++ pur), RT-safe.
//
// ── Pourquoi « voice » et pas « spectral » (choix produit) ───────────────────
//   MixMe traite des MICROS / VOIX. Le Voice De-noise estime le bruit
//   AUTOMATIQUEMENT et en CONTINU (pas de bouton « Learn » / profil manuel comme
//   les denoisers de post-prod) et est réglé pour préserver la parole.
//   C'est le bon outil sur des micros live : on branche, ça nettoie tout seul.
//
// ── Principe (vrai DSP, références) ──────────────────────────────────────────
//   STFT (FFT à fenêtre glissante). Le bruit est estimé par BLIND NOISE PSD :
//   MINIMUM STATISTICS (R. Martin, 2001) — le plancher de bruit par bin est le
//   minimum glissant du périodogramme lissé (la voix laisse des creux ; le min
//   suit le bruit), corrigé d'un biais. Aucun apprentissage requis.
//   Le gain par bin est un gain de Wiener piloté par un a priori SNR estimé par
//   l'approche DECISION-DIRECTED d'Ephraim & Malah (1984) — c'est ce qui supprime
//   le « musical noise ». Plancher spectral (Berouti) = atténuation max bornée.
//
//   |X[k]|² (FFT du frame fenêtré)      P̄[k] = lissage(|X|²)
//   N̂[k]   = bias · min_glissant(P̄[k])  γ[k] = |X[k]|² / N̂[k]   (a posteriori SNR)
//   ξ[k]   = α·G_prev²·γ_prev + (1−α)·max(γ−1,0)   (a priori SNR, decision-directed)
//   G[k]   = max( ξ/(1+ξ), 10^(−reductionDb/20) )  (Wiener + plancher)
//
// ── Reconstruction (WOLA) ─────────────────────────────────────────────────────
//   Fenêtre SINUS w(n)=sin(π(n+0.5)/N) en analyse ET synthèse, recouvrement 50 %
//   -> Σ w² = 1 : reconstruction PARFAITE à gain unité (denoiser off -> sortie =
//   entrée retardée de la latence, sans coloration).
//
// ── Latence ───────────────────────────────────────────────────────────────────
//   Inhérente au STFT : kLatencySamples (= taille de trame), à DÉCLARER à l'hôte.
//   C'est pourquoi le moteur denoise global est DÉSACTIVABLE (latence opt-in,
//   CLAUDE.md §1.2).
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception hors
// prepare(). processSample() ne fait que du calcul borné (1 FFT toutes les kHop
// échantillons, amortie). Tous les buffers sont des std::vector alloués en prepare.
// =============================================================================

namespace mixme::dsp {

class VoiceDenoiser
{
public:
    VoiceDenoiser() = default;
    ~VoiceDenoiser() = default;

    VoiceDenoiser(const VoiceDenoiser&)            = delete;
    VoiceDenoiser& operator=(const VoiceDenoiser&) = delete;

    static constexpr int kOrder = 10;
    static constexpr int kN     = 1 << kOrder;   // 1024
    static constexpr int kHop   = kN / 2;        // recouvrement 50 %
    static constexpr int kBins  = kN / 2 + 1;    // 513 (DC..Nyquist)

    /// Latence de groupe constante (échantillons), à déclarer à l'hôte. Vérifiée
    /// par test (réponse impulsionnelle).
    static constexpr int kLatencySamples = kN;

    static constexpr float kMaxReductionDb = 48.0f;

    // ── Préparation (HORS audio thread) ──────────────────────────────────────
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // ── Setters (RT-safe ; appelés en début de bloc) ─────────────────────────
    void setOn(bool on) noexcept { m_on = on; }

    /// @param thresholdDb  sensibilité : décale le plancher de bruit estimé (dB de
    ///                     puissance). 0 = neutre ; >0 = plus agressif.
    /// @param reductionDb  atténuation max des bins de bruit (≥ 0) -> plancher.
    /// @param smoothing    0..1 : lissage du gain (a priori SNR + bins voisins) ->
    ///                     réduit le bruit musical.
    void setParams(float thresholdDb, float reductionDb, float smoothing) noexcept;

    /// Mode STÉRÉO LIÉ : quand actif, le denoiser traite une PAIRE L/R via
    /// processSampleStereo() et applique UN SEUL masque de gain (calculé sur
    /// l'énergie combinée |L|²+|R|²) IDENTIQUEMENT à L et R. -> image stéréo
    /// préservée, pas de pompage L/R (les deux canaux partagent exactement le même
    /// gain par fréquence). En mono (false), seul L est utilisé (processSample).
    void setLinked(bool on) noexcept { m_linked = on; }
    [[nodiscard]] bool isLinked() const noexcept { return m_linked; }

    // ── Audio thread (RT-safe) ────────────────────────────────────────────────

    /// Traite un échantillon MONO. Retourne l'échantillon retardé de la latence.
    [[nodiscard]] float processSample(float x) noexcept;

    /// Traite une paire STÉRÉO (in/out par référence). À utiliser quand setLinked(true).
    /// L et R sont retardés de la MÊME latence et reçoivent le MÊME masque de gain.
    void processSampleStereo(float& l, float& r) noexcept;

    // ── Lecture (UI) ──────────────────────────────────────────────────────────
    [[nodiscard]] float getReductionDb() const noexcept { return m_avgReductionDb; }
    /// true une fois l'estimateur de bruit « chauffé » (fenêtre de min remplie).
    [[nodiscard]] bool  hasProfile() const noexcept { return m_framesSeen > m_subLen; }
    [[nodiscard]] int   getLatencySamples() const noexcept { return kLatencySamples; }

private:
    void processFrame() noexcept;
    void recomputeDerived() noexcept;

    static constexpr float kSilenceDb = -300.0f;

    // ── Estimateur de bruit MCRA-lite (Minimum Controlled Recursive Averaging,
    //    Cohen 2002, simplifié) : robuste sur du contenu SOUTENU (musique, voyelles
    //    tenues) — il NE « mange » PAS le signal présent, contrairement au pur
    //    minimum statistics qui se verrouille sur tout signal sans creux. ────────
    /// Lissage du périodogramme.
    static constexpr float kPsmoothEta = 0.9f;
    /// Longueur d'un sous-fenêtre du minimum suivi (frames). Fenêtre = 2× ≈ 2 s
    /// @48k (hop 512) : référence du plancher pour la décision de présence.
    static constexpr int kSubLen = 96;
    /// Présence de signal : puissance courante > kPresenceRatio × plancher suivi
    /// -> on GÈLE l'estimation de bruit (le contenu soutenu est préservé).
    static constexpr float kPresenceRatio = 2.5f;   // ≈ +4 dB
    /// Coefficient de MONTÉE (lent) de l'estimation de bruit sur les bins « absents »
    /// (pas de signal) : apprend le bruit en ~0.5 s sans accrocher le signal.
    static constexpr float kNoiseUp = 0.02f;
    /// Coefficient de DESCENTE (rapide) : si la puissance passe sous l'estimation,
    /// c'est que le plancher a baissé -> on suit vite vers le bas.
    static constexpr float kNoiseDown = 0.5f;

    float m_sampleRate { 44100.0f };

    bool  m_on          { false };
    bool  m_linked      { false };  ///< true = traite une paire stéréo L/R liée
    float m_thresholdDb { 0.0f };
    float m_reductionDb { 18.0f };
    float m_smoothing   { 0.5f };

    float m_overScale { 1.0f };   ///< 10^(thresholdDb/10) (sensibilité)
    float m_gainFloor { 0.1259f };///< 10^(-reductionDb/20) (plancher spectral)
    float m_alpha     { 0.98f };  ///< coef decision-directed (de smoothing)
    float m_gainBeta  { 0.0f };   ///< lissage TEMPOREL du gain appliqué par bin
    bool  m_freqSmooth{ true };

    /// Crossfade dry↔wet du de-noise au toggle on/off (P1.3) : cible 1 (on) / 0
    /// (off). Lissé PAR TRAME (kEngageStep) -> le masque glisse doucement vers
    /// l'identité à l'extinction (pas de saut d'enveloppe spectrale = pas de
    /// clic). Effectif : gain_eff = wet·g + (1−wet)·1. Quand wet retombe à 0, le
    /// chemin FFT est entièrement sauté (identité exacte = entrée retardée).
    float m_wetMix    { 0.0f };
    /// Pas de rampe du crossfade par TRAME (hop = kN/2). ~0.12 -> ~8 trames pour
    /// converger ≈ 85 ms @48k : transition douce et inaudible.
    static constexpr float kEngageStep = 0.12f;

    // ── STFT : fenêtre + buffers ring + scratch FFT (heap, alloués en prepare) ─
    // L = canal principal (mono ou gauche) ; R = canal droit (mode stéréo lié).
    Fft m_fft;
    std::vector<float> m_win, m_inFifo, m_outFifo, m_re, m_im, m_gain;  // taille kN (L)
    std::vector<float> m_inFifoR, m_outFifoR, m_reR, m_imR;             // taille kN (R)
    int m_pos      { 0 };
    int m_hopCount { 0 };

    // ── Estimation de bruit (minimum statistics) + état DD (taille kBins) ─────
    std::vector<float> m_noisePow;   ///< bruit estimé par bin (= bias·min)
    std::vector<float> m_psmooth;    ///< périodogramme lissé
    std::vector<float> m_minCur;     ///< min du sous-fenêtre courant
    std::vector<float> m_minStore;   ///< min du sous-fenêtre précédent
    std::vector<float> m_gPrev;      ///< gain trame précédente (DD)
    std::vector<float> m_postPrev;   ///< a posteriori SNR trame préc. (DD)
    std::vector<float> m_gApplied;   ///< gain APPLIQUÉ trame préc. (lissage temporel)
    int  m_subLen   { kSubLen };
    int  m_subCount { 0 };
    long m_framesSeen { 0 };

    float m_avgReductionDb { 0.0f };
};

} // namespace mixme::dsp
