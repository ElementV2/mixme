#pragma once

#include "DspTypes.h"
#include "LevelDetector.h"
#include "GainSmoother.h"
#include "Biquad.h"
#include "ChannelDynamics.h"
#include "VoiceDenoiser.h"

#include <array>
#include <vector>

// =============================================================================
// ConsoleEngine — console d'automixage MULTI-CANAL synchrone (jusqu'à 64 voies
// dans UNE seule instance de plugin). Nouvelle direction « console » (PHASE 1).
//
// ── Différence avec l'ancienne approche single-canal (supprimée) ─────────────
//
//   Approche historique (1 instance = 1 micro, retirée du projet) : chaque micro
//   vivait sur un processBlock SÉPARÉ, donc le partage de la somme du groupe devait
//   transiter par un bus inter-instances lock-free (std::atomic, AVEC un bloc de
//   retard volontaire).
//
//   ConsoleEngine : TOUTES les voies sont traitées dans le MÊME processBlock, sur
//   le MÊME thread. La somme par groupe est donc calculée DIRECTEMENT et
//   EXACTEMENT dans le bloc courant : AUCUN std::atomic, AUCUN bus inter-instances,
//   AUCUN retard d'un bloc. C'est plus simple ET plus précis (numérateur et
//   dénominateur du gain-sharing proviennent du même instant exact).
//
// ── Conventions de gain-sharing (gain partagé, DSP_SPEC §4) ──────────────────
//
//   Pour chaque canal i en mode Auto du groupe g :
//     channelPower = dbToPower(levelDb_i)          (enveloppe LevelDetector, /10)
//     wp_i         = channelPower * dbToPower(weightDb_i)   (puissance pondérée /10)
//     totalSum_g   = Σ wp_j ; sumSq_g = Σ wp_j² ; overrideSum_g = Σ override wp_j
//     D            = clamp(overrideSum_g / max(totalSum_g, kEps), 0, 1)
//     override   : gain_lin = wp_i / max(overrideSum + (1-D)*(totalSum-overrideSum), kEps)
//     non-override: gain_lin = (wp_i / totalSum) * (1 - D)
//     gain_lin est un RATIO DE PUISSANCE -> gainDb = powerToDb(gain_lin) = 10*log10
//   NOM limiting :
//     NOM_eff_g = totalSum_g² / max(sumSq_g, kEps)
//     si NOM_eff_g > nomLimit : gainDb -= 10*log10(NOM_eff_g / nomLimit)
//   Le gain (dB de puissance) est lissé par le GainSmoother du canal puis appliqué
//   au signal en AMPLITUDE via dbToLin (/20). Distinction /10 vs /20 stricte.
//
//   Propriété préservée : Σ_i gain_lin_i ≈ 1 (gain système constant), exactement
//   dans le bloc puisque toutes les sommes sont calculées sur place.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception dans
// processBlock(). Tout est pré-alloué dans prepare() ; les boucles sont bornées
// (numCh <= kMaxConsoleChannels, numSamples). Headless : signature en pointeurs
// bruts, ZÉRO dépendance JUCE (testable dans dsp_tests sans JUCE).
// =============================================================================

namespace mixme::dsp {

class ConsoleEngine
{
public:
    ConsoleEngine() = default;
    ~ConsoleEngine() = default;

    ConsoleEngine(const ConsoleEngine&)            = delete;
    ConsoleEngine& operator=(const ConsoleEngine&) = delete;

    // ── Constantes de capacité (fixées à la compilation -> zéro alloc runtime) ──

    /// Nombre maximum de voies de la console. 64 couvre un grand plateau broadcast.
    static constexpr int kMaxConsoleChannels = 64;

    /// Nombre de groupes d'automix (a, b, c -> indices 0, 1, 2). Un canal peut
    /// aussi n'appartenir à AUCUN groupe (group == kNoGroup).
    static constexpr int kNumGroups = 3;

    /// Valeur de `group` signifiant « aucun groupe » (pas d'automixage : gain 0 dB).
    static constexpr int kNoGroup = -1;

    /// nomLimit « auto » : 1 micro plein (défaut gain-sharing, DSP_SPEC §4).
    static constexpr int kAutoNomLimit = 1;

    /// Plancher de gain (dB) tenant lieu de « silence » sans -inf, pour le report
    /// d'un canal Mute / coupé. -120 dB << tout signal utile.
    static constexpr float kMuteGainDb = -120.0f;

    /// Slopes possibles pour HPF / LPF. Off = étage bypassé (signal non filtré).
    ///   - 12 dB/oct : 1 biquad, Q = 0.707 (Butterworth 2e ordre, plat).
    ///   - 24 dB/oct : 2 biquads en cascade, Q = 0.5412 puis 1.3066 (Butterworth
    ///     4e ordre — la paire de Q donne une réponse maximalement plate combinée).
    static constexpr int kSlopeOff  = 0;
    static constexpr int kSlope12dB = 1;
    static constexpr int kSlope24dB = 2;

    /// Q du HPF/LPF 12 dB/oct : Butterworth 2e ordre (réponse plate, pas de bosse).
    static constexpr float kHpfQ = 0.70710678f;

    // ── Constantes de temps des lissages ANTI-CLIC (domaine LINÉAIRE) ─────────
    // Tous les gains/facteurs autrefois constants par bloc (trim, facteur de
    // canal fader×mute×solo×override, pan, master) sont désormais lissés PAR
    // ÉCHANTILLON par un one-pole linéaire dédié (membre, pré-alloué). Le lissage
    // est en domaine LINÉAIRE (pas dB) : un facteur 0 (mute) doit pouvoir être
    // atteint sans -inf. Le coefficient un-pôle vaut onePoleCoef(tauMs, sr) ;
    // l'état converge EXACTEMENT vers la cible et y reste (exactitude en régime
    // établi : sortie bit-identique à l'ancienne dès convergence).
    //
    /// τ du trim / fader / pan / master : ~12 ms. Assez court pour suivre un geste
    /// utilisateur sans audible « retard », assez long pour étaler un saut de gain
    /// sur ~500 échantillons @48k → plus de zipper/clic.
    static constexpr float kSmoothGainMs = 12.0f;
    /// τ des coupures mute / solo / groupMute / groupOverride : ~7 ms. Une coupure
    /// 0↔1 sèche fait un pop franc ; 7 ms l'étale (~340 éch @48k) tout en restant
    /// perceptivement « instantané ». Fusionné dans le facteur de canal.
    static constexpr float kSmoothCutMs = 7.0f;
    /// τ du crossfade bypass↔EQ (setEqOn) : ~7 ms. out = mix·wet + (1−mix)·dry.
    static constexpr float kSmoothEqXfadeMs = 7.0f;

    /// Paire de Q pour une cascade Butterworth 4e ordre (24 dB/oct). Les facteurs de
    /// qualité des deux sections d'un Butterworth ordre 4 : 1/(2·cos(π·(2k+1)/8)) pour
    /// k=0,1 -> 0.54120 et 1.30656. Produit une réponse globale maximalement plate.
    static constexpr float kButterQ4Lo = 0.54119610f;
    static constexpr float kButterQ4Hi = 1.30656296f;

    /// Mode d'une voie :
    ///   - Auto : gain-sharing automatique (comportement par défaut, DSP_SPEC §4).
    ///   - Man  : voie manuelle -> gain automix à l'unité (0 dB), EXCLUE des sommes
    ///            du groupe (ne contribue ni à la somme, ni au NOM des autres).
    ///   - Mute : voie coupée (out = 0) ET exclue des sommes du groupe.
    enum class ChannelMode { Auto = 0, Man = 1, Mute = 2 };

    // ── Préparation / cycle de vie (HORS audio thread) ───────────────────────

    /// Prépare tous les sous-modules (LevelDetector + GainSmoother de chaque voie),
    /// fixe le nombre de voies actives, pré-dimensionne l'état borné à maxBlockSize
    /// et reset l'état complet. Seul endroit où une allocation peut avoir lieu
    /// (via LevelDetector::prepare). numChannels est borné à [0, kMaxConsoleChannels].
    void prepare(double sampleRate, int maxBlockSize, int numChannels) noexcept;

    /// Reset complet de l'état de toutes les voies (détecteurs, smoothers, gains,
    /// mètres) sans réallouer. RT-safe.
    void reset() noexcept;

    // ── Réglages globaux de traitement (attack/release du gain-sharing) ───────

    /// (Re)règle les time constants attack/release appliquées au LevelDetector ET
    /// au GainSmoother de CHAQUE voie. RT-safe (recalcul de coefficients scalaires).
    void setTimes(float attackMs, float releaseMs) noexcept;

    // ── Setters par voie (RT-safe : stores scalaires, index borné [0,numCh)) ──

    void setTrimDb (int ch, float trimDb)      noexcept;
    void setMode   (int ch, ChannelMode mode)  noexcept;
    void setGroup  (int ch, int group)         noexcept;
    void setWeightDb(int ch, float weightDb)   noexcept;
    void setOverride(int ch, bool on)          noexcept;
    void setFaderDb(int ch, float faderDb)     noexcept;
    void setPan    (int ch, float pan)         noexcept;
    void setMute   (int ch, bool on)           noexcept;
    void setSolo   (int ch, bool on)           noexcept;
    void setNomLimit(int ch, int nomLimit)     noexcept;

    // ── EQ PRO par voie (cascade jusqu'à 8 biquads RBJ, RT-safe) ──────────────
    // Cascade en SÉRIE des étages actifs, dans l'ordre :
    //   HPF -> LF -> LMF -> HMF -> HF -> LPF
    // Cascade APRÈS le trim, AVANT la détection d'automix : l'automix détecte ET
    // sort le signal égalisé (EQ -> detection -> gain -> fader -> pan -> master).
    //
    // Étages :
    //   HPF  : coupe-bas. slope ∈ {Off, 12 dB/oct (1 biquad), 24 dB/oct (2 biquads
    //          Butterworth Q=0.5412 et 1.3066)}. Off -> étage bypassé.
    //   LF   : low band. peaking (cloche) OU low-shelf (bool shelf). 1 biquad.
    //   LMF  : low-mid band. cloche (peaking). 1 biquad.
    //   HMF  : high-mid band. cloche (peaking). 1 biquad.
    //   HF   : high band. peaking OU high-shelf (bool shelf). 1 biquad.
    //   LPF  : coupe-haut. slope ∈ {Off, 12, 24 dB/oct}. Même schéma que HPF.
    //
    // Chaque setter ne fait que stocker des scalaires + poser un flag « dirty » par
    // canal (détection de changement : un setter qui ne change rien est un no-op).
    // Le recalcul effectif des coefficients (sin/cos/sqrt) a lieu en début de
    // processBlock UNIQUEMENT si dirty -> jamais par échantillon. Les fréquences
    // sont clampées à ]0, 0.95·Nyquist[ et Q > 0 au moment du recalcul (anti-NaN).
    //
    // eqOn == false (défaut) -> bypass TOTAL : le signal n'entre dans aucun biquad,
    // sortie bit-identique au signal pré-EQ (non-régression garantie).

    /// Active/désactive l'EQ de la voie ch. false par défaut. Ne pose pas dirty :
    /// un passage on->off est un bypass immédiat ; off->on réutilise les coeffs
    /// déjà à jour (recalculés au dernier changement de bande, ou neutres au début).
    void setEqOn(int ch, bool on) noexcept;

    /// HPF (coupe-bas) : freq (clampée), slope ∈ {0=Off, 1=12 dB/oct, 2=24 dB/oct}.
    /// slope hors plage -> clampé. Pose dirty si changement.
    void setEqHpf(int ch, float freq, int slope) noexcept;

    /// LF : freq (clampée), gainDb (dB amplitude), q (> 0), shelf (false=cloche,
    /// true=low-shelf). Pose dirty si changement.
    void setEqLF(int ch, float freq, float gainDb, float q, bool shelf) noexcept;

    /// LMF : cloche (peaking). freq (clampée), gainDb (dB amplitude), q (> 0). dirty.
    void setEqLMF(int ch, float freq, float gainDb, float q) noexcept;

    /// HMF : cloche (peaking). freq (clampée), gainDb (dB amplitude), q (> 0). dirty.
    void setEqHMF(int ch, float freq, float gainDb, float q) noexcept;

    /// HF : freq (clampée), gainDb (dB amplitude), q (> 0), shelf (false=cloche,
    /// true=high-shelf). Pose dirty si changement.
    void setEqHF(int ch, float freq, float gainDb, float q, bool shelf) noexcept;

    /// LPF (coupe-haut) : freq (clampée), slope ∈ {0=Off, 1=12 dB/oct, 2=24 dB/oct}.
    /// slope hors plage -> clampé. Pose dirty si changement.
    void setEqLpf(int ch, float freq, int slope) noexcept;

    // ── Dynamique par voie : GATE + COMPRESSEUR (ChannelDynamics) ─────────────
    // Cascade APRÈS l'EQ et le denoise, AVANT la détection automix : le signal
    // gaté/compressé est celui détecté ET sorti. Setters RT-safe (délèguent aux
    // setters à détection de changement de ChannelDynamics).

    void setGateOn(int ch, bool on) noexcept;
    void setGate(int ch, float thresholdDb, float rangeDb, float ratio,
                 float attackMs, float holdMs, float releaseMs,
                 float hysteresisDb) noexcept;
    void setCompOn(int ch, bool on) noexcept;
    void setComp(int ch, float thresholdDb, float ratio, float attackMs,
                 float releaseMs, float kneeDb, float makeupDb) noexcept;

    // ── VOICE DE-NOISE par voie (STFT, VoiceDenoiser) ──────────────────────
    // Cascade APRÈS l'EQ, AVANT le gate. Moteur DÉSACTIVABLE globalement (latence
    // opt-in, CLAUDE.md §1.2) : quand le denoise global est actif, le chemin de
    // CHAQUE voie passe par le VoiceDenoiser (latence kLatencySamples déclarée
    // à l'hôte par le Processor) ; sinon le denoise est entièrement bypassé (0 lat).

    /// Active/désactive globalement le moteur denoise (et donc la latence).
    void setDenoiseEnabled(bool on) noexcept { m_denoiseEnabled = on; }
    [[nodiscard]] bool getDenoiseEnabled() const noexcept { return m_denoiseEnabled; }

    /// Latence (échantillons) du chemin denoise courant : kLatencySamples si le
    /// moteur global est actif, 0 sinon. Lu par le Processor pour setLatencySamples.
    [[nodiscard]] int getDenoiseLatencySamples() const noexcept
    {
        return m_denoiseEnabled ? VoiceDenoiser::kLatencySamples : 0;
    }

    void setVoiceOn(int ch, bool on) noexcept;
    void setVoiceParams(int ch, float thresholdDb, float reductionDb,
                        float smoothing) noexcept;

    /// STÉRÉO LIÉ : quand `on`, la voie ch est appairée avec ch+1 pour le denoise
    /// (masque de gain commun L/R, image stéréo préservée). Le denoise de la voie
    /// ch+1 est alors piloté par celui de ch. RT-safe (store scalaire).
    void setVoiceLink(int ch, bool on) noexcept;

    // ── Masters de GROUPE (panneau MUTE OVERRIDE de la console, PHASE 4a) ──────
    // g ∈ {0=a, 1=b, 2=c}. Setters RT-safe (stores scalaires bool, g borné).

    /// Group MUTE : quand actif, TOUS les canaux du groupe g se comportent comme
    /// un canal muté : (1) EXCLUS des sommes d'automix du groupe (ils ne volent pas
    /// de gain aux autres), et (2) sortie = 0 (silence hard). Piloté au niveau
    /// groupe, sémantique strictement identique au mute canal.
    void setGroupMute(int g, bool on) noexcept;

    /// Group OVERRIDE : priorité de MONITORING (n'affecte PAS les sommes d'automix).
    /// Si AU MOINS un groupe a son override actif, tout canal dont le groupe n'est
    /// PAS un groupe override-actif voit sa sortie duckée à 0 (façon solo de groupe).
    /// Les canaux des groupes override-actifs passent normalement. Aucun group
    /// override actif -> aucun effet. Duck hard (= 0), cohérent avec solo/mute.
    void setGroupOverride(int g, bool on) noexcept;

    // ── Master ────────────────────────────────────────────────────────────────

    void setMasterDb  (float masterDb) noexcept { m_masterDb   = masterDb; }
    void setMasterMute(bool on)        noexcept { m_masterMute = on;       }

    // ── Traitement (audio thread, RT-safe, headless) ─────────────────────────

    /// Traite un bloc. Signature C-pure (pointeurs bruts) -> testable sans JUCE.
    /// @param channelData  channelData[ch] = buffer mono in/out IN-PLACE de la voie
    ///                     ch (lu puis réécrit). Doit contenir au moins numCh entrées.
    /// @param numCh        nombre de voies à traiter (borné à numChannels actif).
    /// @param numSamples   taille du bloc (borné à maxBlockSize préparé).
    /// @param masterL/R    sortie master stéréo (accumulation des voies pannées).
    ///                     Peuvent être nullptr (master non utilisé). Écrits (pas
    ///                     accumulés sur l'existant) : zéro-initialisés en interne.
    void processBlock(float* const* channelData, int numCh, int numSamples,
                      float* masterL, float* masterR) noexcept;

    // ── Getters lecture pour l'UI (RT-safe) ──────────────────────────────────

    /// Gain automix lissé courant (dB) de la voie ch (0 si index invalide).
    [[nodiscard]] float getAutomixGainDb(int ch) const noexcept;

    /// Niveau mètre post-traitement de la voie ch (dB, /10 puissance) (silence si
    /// index invalide).
    [[nodiscard]] float getChannelLevelDb(int ch) const noexcept;

    /// NOM effectif (Number Of Open Mics) du groupe g, arrondi à l'entier le plus
    /// proche (>= 0). Mis à jour chaque bloc. 0 si group invalide.
    [[nodiscard]] int getNomCount(int group) const noexcept;

    /// NOM effectif brut (non arrondi) du groupe g, pour tests/diagnostics.
    [[nodiscard]] float getNomEff(int group) const noexcept;

    /// Niveau master post-master (dB, /10 puissance), max(L, R). Silence si master
    /// non utilisé sur le dernier bloc.
    [[nodiscard]] float getMasterLevelDb() const noexcept;

    /// true si au moins une voie non-Mute a solo == true (au dernier bloc).
    [[nodiscard]] bool isAnySolo() const noexcept { return m_anySolo; }

    [[nodiscard]] int getNumChannels() const noexcept { return m_numChannels; }

    // ── Mètres de dynamique / denoise (lecture UI, dB POSITIF de réduction) ───

    /// Réduction de gain du GATE de la voie ch (dB ≥ 0). 0 si index invalide.
    [[nodiscard]] float getGateReductionDb(int ch) const noexcept
    {
        return indexValid(ch) ? m_channels[static_cast<size_t>(ch)].dynamics.getGateReductionDb()
                              : 0.0f;
    }

    /// Réduction de gain du COMPRESSEUR de la voie ch (dB ≥ 0). 0 si invalide.
    [[nodiscard]] float getCompReductionDb(int ch) const noexcept
    {
        return indexValid(ch) ? m_channels[static_cast<size_t>(ch)].dynamics.getCompReductionDb()
                              : 0.0f;
    }

    /// Réduction moyenne du VOICE DE-NOISE de la voie ch (dB ≥ 0). 0 si invalide
    /// ou moteur global désactivé.
    [[nodiscard]] float getDenoiseReductionDb(int ch) const noexcept
    {
        if (!indexValid(ch) || !m_denoiseEnabled) return 0.0f;
        return m_channels[static_cast<size_t>(ch)].voice.getReductionDb();
    }

private:
    /// Lisseur un-pôle LINÉAIRE anti-clic (RT-safe, sans alloc). État `current`
    /// rampé vers `target` par `coef = onePoleCoef(tauMs, sr)`. Travaille en
    /// domaine linéaire (≠ GainSmoother qui lisse en dB) : un target de 0.0
    /// (mute/cut) est atteignable sans -inf. Convergence EXACTE : quand
    /// |current−target| est négligeable, snap(target) garantit l'égalité au bit
    /// près (exactitude en régime établi). `snap()` initialise current=target
    /// (pas de rampe : utilisé en reset/prepare).
    struct LinearSmoother
    {
        float current { 0.0f };
        float coef    { 1.0f };

        void setCoef(float c) noexcept { coef = c; }
        void snap(float v) noexcept { current = v; }

        /// Seuil de « settle » : sous cette distance à la cible, on COLLE à la
        /// cible (current = target). Garantit l'EXACTITUDE en régime établi :
        /// - target == 0 (mute/solo/cut) -> sortie EXACTEMENT 0 une fois convergé
        ///   (les tests exigent `== 0.0f` au bit près) ;
        /// - cible quelconque -> convergence finie et stable (pas d'asymptote
        ///   résiduelle qui empêcherait l'égalité bit-à-bit attendue).
        /// 1e-7 ≈ −140 dB : très en dessous de tout signal utile, donc inaudible,
        /// et atteint en quelques τ -> la rampe anti-clic reste pleinement étalée.
        static constexpr float kSettleEps = 1.0e-7f;

        /// Avance d'un échantillon vers `target` et retourne la valeur lissée.
        [[nodiscard]] float process(float target) noexcept
        {
            current += coef * (target - current);
            const float d = current - target;
            if (d < kSettleEps && d > -kSettleEps)
                current = target;   // settle exact (anti-asymptote, voir kSettleEps)
            return current;
        }
    };

    /// EQ PRO d'une voie : cascade HPF -> LF -> LMF -> HMF -> HF -> LPF, jusqu'à 8
    /// biquads (HPF×2, LF, LMF, HMF, HF, LPF×2) + paramètres mémorisés. Pré-alloué
    /// (membre de Channel) -> zéro alloc. Les setters posent `dirty` (sur changement
    /// réel uniquement) ; le recalcul des coeffs n'a lieu que si dirty (jamais par
    /// échantillon).
    ///
    /// Valeurs par défaut = EQ neutre / inactif :
    ///   hpfSlope=Off, lpfSlope=Off (étages bypassés),
    ///   LF 100 Hz / 0 dB / Q 0.7 / low-shelf,  LMF 500 Hz / 0 dB / Q 1,
    ///   HMF 2 kHz / 0 dB / Q 1, HF 8 kHz / 0 dB / Q 0.7 / high-shelf.
    /// Gains à 0 dB -> biquads transparents (H(z)=1). Combiné à eqOn=false par défaut,
    /// l'EQ est totalement inactif tant qu'il n'est pas réglé ET activé.
    struct ChannelEq
    {
        bool  on { false };          ///< flag global EQ voie. false = bypass total.
        bool  dirty { true };        ///< coeffs à recalculer (posé par les setters).

        // ── Paramètres courants (mémorisés -> recalcul au changement de SR). ──
        // HPF (coupe-bas)
        float hpfHz    { 80.0f };
        int   hpfSlope { kSlopeOff };
        // LF
        float lfHz     { 100.0f };
        float lfGainDb { 0.0f };
        float lfQ      { 0.70710678f };
        bool  lfShelf  { true };     ///< true=low-shelf, false=peaking
        // LMF
        float lmfHz     { 500.0f };
        float lmfGainDb { 0.0f };
        float lmfQ      { 1.0f };
        // HMF
        float hmfHz     { 2000.0f };
        float hmfGainDb { 0.0f };
        float hmfQ      { 1.0f };
        // HF
        float hfHz     { 8000.0f };
        float hfGainDb { 0.0f };
        float hfQ      { 0.70710678f };
        bool  hfShelf  { true };     ///< true=high-shelf, false=peaking
        // LPF (coupe-haut)
        float lpfHz    { 18000.0f };
        int   lpfSlope { kSlopeOff };

        // Biquads pré-alloués (cascade). HPF/LPF utilisent 2 sections (la 2e n'est
        // employée qu'en mode 24 dB/oct ; en 12 dB/oct elle est passée en bypass ;
        // en Off l'étage entier est sauté à la cascade).
        Biquad hpf1, hpf2;
        Biquad lf;
        Biquad lmf;
        Biquad hmf;
        Biquad hf;
        Biquad lpf1, lpf2;
    };

    /// État complet d'une voie. Pré-alloué dans le std::array fixe -> zéro alloc
    /// runtime pour la structure ; seuls les LevelDetector réallouent leur fenêtre
    /// RMS en prepare(). Les setters n'écrivent que des scalaires.
    struct Channel
    {
        // Réglages (écrits hors RT ou en début de bloc par les setters).
        float       trimDb    {  0.0f };               ///< gain d'entrée (-24..+12)
        ChannelMode mode      { ChannelMode::Auto };   ///< Auto / Man / Mute
        int         group     {  0 };                  ///< -1=aucun, 0=a,1=b,2=c
        float       weightDb  {  0.0f };               ///< poids automix (-15..+15)
        bool        override_ { false };               ///< présentateur prioritaire
        float       faderDb   {  0.0f };               ///< niveau de voie (-60..+10)
        float       pan       {  0.0f };               ///< -1..+1 (0 = centre)
        bool        mute      { false };
        bool        solo      { false };
        bool        voiceLink { false };               ///< denoise stéréo lié avec ch+1
        int         nomLimit  { kAutoNomLimit };       ///< micros pleins avant NOM

        // États internes / lecture.
        float automixGainDb { 0.0f };          ///< gain automix lissé courant (dB)
        float meterLevelDb  { -300.0f };       ///< niveau mètre post-traitement (dB)

        // Marqueur RUNTIME (recalculé chaque bloc) : true si cette voie est la
        // PARTENAIRE (ch+1) d'une paire stéréo liée. Une partenaire NE compte PAS
        // comme une voix séparée dans l'automix : elle ne contribue ni aux sommes
        // du groupe, ni au NOM, ni à overrideSum (seul le MAÎTRE représente la
        // paire) et reçoit le gain automix lissé du maître (image stéréo préservée).
        bool linkedPartner { false };

        // Travail intra-bloc (rempli en début de processBlock, borné, pas d'alloc).
        float weightedPower { 0.0f };          ///< wp_i du bloc courant (puissance)

        // ── Lisseurs anti-clic LINÉAIRES par voie (P1.1/P1.2/P1.3) ────────────
        // Évitent les sauts secs (zipper/pop) sur les gains autrefois constants
        // par bloc. Initialisés à leur cible en reset (pas de rampe au démarrage).
        LinearSmoother trimSmoother;  ///< trim linéaire (étape 1a)
        LinearSmoother chanSmoother;  ///< fader×mute×solo×groupOverride (étape 5)
        LinearSmoother panLSmoother;  ///< pan gauche equal-power (étape 5)
        LinearSmoother panRSmoother;  ///< pan droite equal-power (étape 5)
        LinearSmoother eqMixSmoother; ///< crossfade dry↔wet EQ (0=dry,1=wet)

        ChannelEq     eq;                      ///< EQ 6 étages par voie (PHASE 4b)
        VoiceDenoiser voice;             ///< voice de-noise STFT (PHASE 4d)
        ChannelDynamics  dynamics;             ///< gate + compresseur

        LevelDetector levelDetector;           ///< détection de niveau (automix)
        GainSmoother  gainSmoother;            ///< lissage attack/release du gain
    };

    /// Sommes par groupe calculées EXACTEMENT dans le bloc courant (pas d'atomic).
    struct GroupSums
    {
        float total       { 0.0f };  ///< Σ wp des canaux Auto du groupe
        float sumSquared  { 0.0f };  ///< Σ wp² (pour le NOM effectif)
        float overrideSum { 0.0f };  ///< Σ wp des canaux Auto+override du groupe
        float nomEff      { 0.0f };  ///< NOM effectif = total² / sumSquared
    };

    [[nodiscard]] bool indexValid(int ch) const noexcept
    {
        return ch >= 0 && ch < m_numChannels;
    }

    /// Recalcule les coefficients des biquads d'un EQ de voie à partir de ses
    /// paramètres courants (clamp Nyquist / Q). Appelée HORS per-sample : en
    /// prepare() (toutes voies) et en début de processBlock pour les voies dirty.
    /// RT-safe (sin/cos/sqrt bornés). N'alloue rien. Remet dirty à false. Ne touche
    /// pas aux états (z1,z2) : pas de discontinuité brutale.
    void recomputeEq(ChannelEq& eq) const noexcept;

    /// Réinitialise TOUT l'état traitant d'une voie (EQ, denoise, gate/comp,
    /// détecteur, smoother). RT-safe (aucune alloc). Utilisé par reset() et par le
    /// FILET DE SÉCURITÉ anti-NaN du processBlock (auto-guérison d'une voie bloquée).
    void resetChannelState(Channel& ch) noexcept;

    float m_sampleRate  { 44100.0f };
    int   m_maxBlock    { 512 };
    int   m_numChannels { 0 };

    float m_attackMs    {  30.0f };
    float m_releaseMs   { 250.0f };

    float m_masterDb    {  0.0f };
    bool  m_masterMute  { false };

    /// Lisseur anti-clic du facteur master (un seul pour tout le moteur, appliqué
    /// de façon COHÉRENTE à L/R et à chaque voie/paire). Linéaire : mute->0 sans -inf.
    LinearSmoother m_masterSmoother;

    bool  m_denoiseEnabled { false };  ///< true = voice de-noise actif (latence)

    /// Amorçage anti-clic : false après prepare()/reset(). Au PREMIER processBlock
    /// qui suit, tous les lisseurs anti-clic sont SNAPPÉS à leur cible (config
    /// statique posée avant le démarrage audio -> AUCUNE rampe au 1er bloc, sortie
    /// exacte immédiate). Les rampes n'apparaissent donc QUE sur un changement de
    /// paramètre EN COURS de lecture (le vrai cas « clic » à éliminer).
    bool  m_primed { false };

    // États de lecture mis à jour par bloc.
    bool  m_anySolo        { false };
    float m_masterLevelDb  { -300.0f };

    // Masters de groupe (PHASE 4a). false par défaut -> comportement strictement
    // identique à avant tant qu'aucun n'est engagé.
    std::array<bool, kNumGroups> m_groupMute     {};  ///< mute par groupe (a,b,c)
    std::array<bool, kNumGroups> m_groupOverride {};  ///< override par groupe (a,b,c)

    std::array<Channel,   kMaxConsoleChannels> m_channels {};
    std::array<GroupSums, kNumGroups>          m_groupSums {};

    // Scratch d'accumulation du mix master quand l'hôte ne route PAS le bus master
    // stéréo : permet de calculer le VU-MÈTRE master en permanence. Alloué dans
    // prepare() (taille maxBlock). Jamais (ré)alloué en RT.
    std::vector<float> m_masterScratchL;
    std::vector<float> m_masterScratchR;

    // Facteur master lissé pré-calculé UNE fois par bloc (m_masterSmoother avancé
    // exactement nS fois), puis indexé par chaque voie/paire à l'étape 5 -> le
    // master avance de façon cohérente et identique pour toutes les voies (sinon
    // un avancement par voie le ferait converger nCh× trop vite). Alloué en
    // prepare (taille maxBlock), jamais (ré)alloué en RT.
    std::vector<float> m_masterFactorScratch;
};

} // namespace mixme::dsp
