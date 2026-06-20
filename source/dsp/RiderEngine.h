#pragma once

#include "DspTypes.h"
#include "LevelDetector.h"
#include "GainSmoother.h"
#include "SpeechGate.h"

#include <algorithm>

// =============================================================================
// RiderEngine — moteur mono de volume riding sur la voix (DSP_SPEC §3, ARCHITECTURE §Rider).
//
// Chaîne de traitement par échantillon :
//
//   levelDb      = LevelDetector(input)
//   voice        = SpeechGate(levelDb)
//   musicDb      = LevelDetector(sidechain)               (si musicSens > 0)
//   effectiveTgt = target + musicSens01 * (musicDb - musicRefDb)
//   rawGainDb    = voice ? (effectiveTgt - levelDb) : idleDb   (pas de riding du bruit)
//   targetGainDb = clamp(rawGainDb, rangeMin, rangeMax)
//   riderGainDb  = GainSmoother(targetGainDb)              (lissage attack/release)
//   out          = in * dbToLin(riderGainDb)               (amplitude /20, anti-zipper)
//
// Le gain est lissé EN dB par le GainSmoother (domaine perceptif, attack/release
// distincts), puis converti en facteur d'amplitude par échantillon. Comme le
// GainSmoother est appelé à chaque échantillon, le facteur linéaire varie en
// douceur d'un échantillon à l'autre : pas de saut brutal -> pas de zipper noise.
//
// ZÉRO LATENCE par défaut (CLAUDE.md §1.2) : aucun lookahead, aucun pré-scan.
//
// AUTOMATION READ (DSP_SPEC §3, §6) : en mode Read, le moteur court-circuite tout
// le calcul de gain et applique directement la valeur de riderGain fournie par
// l'hôte (setReadModeGainDb). Le DSP core n'écrit PAS dans l'APVTS : il EXPOSE
// getRiderGainDb() que le Processor publiera dans le paramètre automatisable.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// hors prepare(). processBlock()/reset() ne font que du calcul.
// =============================================================================

namespace mixme::dsp {

class RiderEngine
{
public:
    RiderEngine() = default;
    ~RiderEngine() = default;

    RiderEngine(const RiderEngine&) = delete;
    RiderEngine& operator=(const RiderEngine&) = delete;

    struct Params
    {
        float sampleRate    { 44100.0f };
        int   maxBlockSize  { 512      };  ///< réservé (pas de buffer interne en v1)
        float attackMs      { 30.0f    };  ///< montée du fader (~30 ms, DSP_SPEC §3/§5)
        float releaseMs     { 250.0f   };  ///< descente du fader (~250 ms)
        float targetDbFS    { -21.0f   };  ///< niveau cible (-42..0, défaut -21)
        float rangeMinDb    { -12.0f   };  ///< atténuation max (-12..0)
        float rangeMaxDb    { +12.0f   };  ///< gain max (0..+12)
        float idleDb        {   0.0f   };  ///< gain au repos (pas de voix) (-12..+12)
        float sensitivityDb {   0.0f   };  ///< sensibilité SpeechGate (-12..+12)
        float musicSens01   {   0.0f   };  ///< 0..1 — réaction au sidechain musique
    };

    // ── Préparation (hors audio thread) ──────────────────────────────────────

    /// Prépare tous les sous-modules (LevelDetectors, SpeechGate, GainSmoother),
    /// calcule les coefficients et reset l'état complet. Seul endroit où une
    /// allocation peut avoir lieu (via LevelDetector::prepare).
    void prepare(const Params& params) noexcept;

    /// Surcharge pratique : prépare avec un sampleRate et une taille de bloc max.
    /// Conserve les réglages courants. (Ré)alloue + reset.
    void prepare(double sampleRate, int maxBlockSize) noexcept;

    /// Reset complet de l'état (détecteurs, gate, smoother, gain courant). RT-safe.
    void reset() noexcept;

    // ── Setters de paramètres (hors audio thread / début de bloc) ────────────

    void setTargetDb(float targetDbFS) noexcept    { m_targetDbFS  = targetDbFS;  }
    void setRangeMin(float rangeMinDb) noexcept    { m_rangeMinDb  = rangeMinDb;  }
    void setRangeMax(float rangeMaxDb) noexcept    { m_rangeMaxDb  = rangeMaxDb;  }
    void setIdleDb(float idleDb) noexcept          { m_idleDb      = idleDb;      }
    void setMusicSens(float musicSens01) noexcept  { m_musicSens01 = musicSens01; }
    void setSensitivityDb(float sensitivityDb) noexcept
    {
        // Mémoriser la valeur (BUG #6 : sinon un re-prepare(double,int) la perdait
        // et la SpeechGate repassait à sensitivityDb=0). Setter-live == prepare.
        m_sensitivityDb = sensitivityDb;
        m_speechGate.setSensitivityDb(sensitivityDb);
    }

    /// (Re)règle les time constants attack/release du RIDING en cours de lecture.
    ///
    /// Applique attack/release EXACTEMENT comme prepare() (équivalence
    /// setter-live == prepare), à savoir aux DEUX sous-modules :
    ///   - m_gainSmoother  : vitesse de DÉPLACEMENT du fader (lissage du gain dB) ;
    ///   - m_levelDetector : vitesse de DÉTECTION du niveau du signal principal.
    /// Conforme à DSP_SPEC §3 (« Attack : règle la vitesse de détection ET de
    /// déplacement du fader »). Le m_musicDetector garde son suivi lent fixe
    /// (100/500 ms, DSP_SPEC §3) et N'est PAS affecté — identique à prepare().
    ///
    /// RT-safe : ne fait que recalculer des coefficients scalaires via onePoleCoef
    /// (std::exp borné), sans toucher à l'état (enveloppe/fenêtre/gain courant) ni
    /// allouer/locker. Appelable depuis l'audio thread (début de bloc).
    void setTimes(float attackMs, float releaseMs) noexcept
    {
        m_attackMs  = attackMs;
        m_releaseMs = releaseMs;
        m_gainSmoother.setTimes(attackMs, releaseMs);
        m_levelDetector.setTimes(attackMs, releaseMs);
    }

    /// Règle uniquement l'attack ; conserve le release courant. Voir setTimes().
    void setAttack(float attackMs) noexcept  { setTimes(attackMs, m_releaseMs); }

    /// Règle uniquement le release ; conserve l'attack courant. Voir setTimes().
    void setRelease(float releaseMs) noexcept { setTimes(m_attackMs, releaseMs); }

    // ── Hook automation Read (piloté par le Processor) ───────────────────────

    /// Active/désactive le mode automation Read. En Read, processBlock applique
    /// la valeur fournie par setReadModeGainDb() au lieu de calculer le gain
    /// (DSP_SPEC §3/§6 : « le mode Read court-circuite le calcul de gain »).
    void setAutomationRead(bool readMode) noexcept { m_automationRead = readMode; }

    /// Valeur de riderGain (dB) lue depuis l'hôte, à appliquer en mode Read.
    void setReadModeGainDb(float gainDb) noexcept  { m_readModeGainDb = gainDb; }

    [[nodiscard]] bool isAutomationRead() const noexcept { return m_automationRead; }

    // ── Traitement (audio thread, RT-safe) ───────────────────────────────────

    struct Result
    {
        float gainDb  { 0.0f };   ///< riderGain courant (dB) — à publier dans l'APVTS
        bool  isVoice { false };  ///< état de la SpeechGate sur le bloc
    };

    /// Traite un bloc mono in-place (mainChannel lu et réécrit).
    /// @param mainChannel  Signal principal (in/out, in-place).
    /// @param numSamples   Taille du bloc.
    /// @param sidechain    Sidechain musique (optionnel). nullptr si non utilisé.
    Result processBlock(float* mainChannel, int numSamples,
                        const float* sidechain = nullptr) noexcept;

    /// Variante out-of-place (mainOut peut aliaser mainIn).
    /// Ordre d'arguments (mainIn, mainOut, sidechain, numSamples) conservé pour
    /// compat avec les call sites existants (tests).
    Result processBlock(const float* mainIn, float* mainOut,
                        const float* sidechain, int numSamples) noexcept;

    // ── Accès lecture ────────────────────────────────────────────────────────

    /// riderGain courant (dB) — valeur que le Processor publiera dans le
    /// paramètre APVTS automatisable. En Read, reflète la valeur lue/appliquée.
    [[nodiscard]] float getRiderGainDb() const noexcept { return m_riderGainDb; }

    /// Alias historique de getRiderGainDb() (compat tests/Processor).
    [[nodiscard]] float getCurrentGainDb() const noexcept { return m_riderGainDb; }

    [[nodiscard]] bool isVoice() const noexcept { return m_speechGate.isVoice(); }

private:
    /// Niveau de référence de la musique (dB) au-dessus duquel `musicSens` relève
    /// le target. -30 dBFS : niveau de mix nominal plausible ; au-dessus la voix
    /// est relevée, en dessous abaissée (DSP_SPEC §3 « le target suit la musique »).
    static constexpr float kMusicRefDb = -30.0f;

    // ── Réglages ──────────────────────────────────────────────────────────────
    // Miroirs des time constants du riding, tenus à jour par prepare()/setTimes().
    // Servent aux variantes setAttack()/setRelease() (« conserve l'autre ») et
    // garantissent que setter-live == prepare. Défauts alignés sur Params.
    float m_attackMs    {  30.0f };  ///< attack courant du riding (fader + détection)
    float m_releaseMs   { 250.0f };  ///< release courant du riding (fader + détection)

    float m_targetDbFS  { -21.0f };
    float m_rangeMinDb  { -12.0f };
    float m_rangeMaxDb  { +12.0f };
    float m_idleDb      {   0.0f };
    float m_musicSens01 {   0.0f };

    // Sensibilité courante de la SpeechGate (dB). Mémorisée ici pour qu'un
    // re-prepare(double,int) (changement de sampleRate) la RECONDUISE au lieu de
    // retomber au défaut 0 (BUG #6). prepare(const Params&) et setSensitivityDb()
    // la tiennent à jour ; prepare(double,int) la repasse dans le Params.
    float m_sensitivityDb { 0.0f };

    // ── État Read ─────────────────────────────────────────────────────────────
    bool  m_automationRead { false };
    float m_readModeGainDb {  0.0f };

    // ── Sortie publiée ────────────────────────────────────────────────────────
    float m_riderGainDb {  0.0f };  ///< dernier riderGain (dB) appliqué

    // ── Sous-modules DSP ──────────────────────────────────────────────────────
    LevelDetector m_levelDetector;   ///< niveau du signal principal
    LevelDetector m_musicDetector;   ///< niveau du sidechain musique
    SpeechGate    m_speechGate;      ///< détection voix
    GainSmoother  m_gainSmoother;    ///< lissage attack/release du gain (dB)
};

} // namespace mixme::dsp
