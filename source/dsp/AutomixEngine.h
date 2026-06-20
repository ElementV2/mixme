#pragma once

#include "DspTypes.h"
#include "LevelDetector.h"
#include "GainSmoother.h"
#include "AutomixBus.h"

// =============================================================================
// AutomixEngine — moteur gain-sharing (mixage automatique à gain partagé) (DSP_SPEC §4, ARCHITECTURE
// §Mode Automix). UNE instance de plugin = UNE instance de AutomixEngine = UN
// micro. Chaque instance ne voit QUE son canal ; la somme des niveaux du groupe
// transite par AutomixBus (lock-free, un bloc de retard).
//
// ── Algorithme (DSP_SPEC §4) ─────────────────────────────────────────────────
//
//   p_i        = puissance moyenne du canal i sur le bloc (LevelDetector)
//   w_i        = dbToPower(weightDb)            (poids EN PUISSANCE, /10)
//   wp_i       = w_i * p_i                       (puissance pondérée publiée au bus)
//   Σ          = somme des wp_j du groupe (bus, bloc N-1)
//   gain_lin_i = wp_i / Σ        soit  gainDb_i = levelDb_i - sumDb + weightDb_i
//
// Propriétés préservées (DSP_SPEC §4) :
//   - GAIN TOTAL CONSTANT : Σ_i gain_lin_i = Σ wp_i / Σ wp_j = 1 (à un bloc de
//     retard près). Pas de pumping du bruit de fond.
//   - Crossfades doux : lissage attack/release EN dB (GainSmoother), conversion
//     dB->amplitude par échantillon -> anti-zipper (comme RiderEngine).
//   - AUCUN micro totalement coupé : pas de gate/compression ; un micro silencieux
//     garde une petite part de Σ (sa puissance n'est jamais nulle au log près).
//
// ── NOM limiting (DSP_SPEC §4, CLAUDE.md §5) ─────────────────────────────────
//
//   Quand N_active micros « ouverts » dépasse nomLimit, on retire un gain global
//   de 10*log10(N_active / nomLimit) dB à TOUS les canaux du groupe, pour
//   préserver la marge avant larsen (Number Of Open Microphones). Détail et
//   justification dans le .cpp.
//
// ── Cycle de vie (RAII) ──────────────────────────────────────────────────────
//
//   prepare()/setGroupId() (dé)enregistrent le canal auprès d'AutomixBus HORS
//   audio thread (sous mutex du bus). Le destructeur et release() désenregistrent.
//   processBlock() est 100 % lock-free et sans allocation.
//
// CONTRAINTE RT (CLAUDE.md §1.1) : aucune allocation / lock / I/O / exception
// dans processBlock(). Tout cela vit dans prepare()/setGroupId()/release().
// =============================================================================

namespace mixme::dsp {

class AutomixEngine
{
public:
    AutomixEngine() = default;

    /// RAII : désenregistre automatiquement le canal du bus (hors RT).
    ~AutomixEngine() noexcept { release(); }

    AutomixEngine(const AutomixEngine&)            = delete;
    AutomixEngine& operator=(const AutomixEngine&) = delete;

    /// nomLimit « auto » : 1 micro plein (défaut gain-sharing, DSP_SPEC §4).
    static constexpr int kAutoNomLimit = 1;

    /// Mode du canal façon mixage automatique (système Automix / Model E) :
    ///   - Auto : gain-sharing automatique (comportement par défaut, DSP_SPEC §4).
    ///   - Man  : canal manuel — passe à l'unité (out = in, gain 0 dB) ET est EXCLU
    ///            du calcul automix (contribue 0 au bus -> n'affecte ni la somme ni
    ///            le NOM des autres canaux).
    ///   - Mute : canal coupé (out = 0) ET exclu du calcul (contribue 0 au bus).
    /// En Man et Mute le slot reste ENREGISTRÉ (toujours actif au sens registre)
    /// mais publie une puissance pondérée NULLE -> n'influence pas les sommes/NOM.
    enum class ChannelMode { Auto = 0, Man = 1, Mute = 2 };

    /// Niveau de gain (dB) reporté en mode Mute : un plancher très bas tenant lieu
    /// de « silence » pour l'affichage, sans -inf. -120 dB << tout signal utile.
    static constexpr float kMuteGainDb = -120.0f;

    struct Params
    {
        float sampleRate { 44100.0f };
        int   maxBlock   { 512      };  ///< réservé (pas de buffer interne en v1)
        float attackMs   { 30.0f    };  ///< montée du gain (~30 ms, DSP_SPEC §5)
        float releaseMs  { 250.0f   };  ///< descente du gain (~250 ms)
        int   groupId    { 1        };  ///< 1..kMaxGroups
        float weightDb   { 0.0f     };  ///< poids du canal (-15..+15 dB, CLAUDE §5)
        int   nomLimit   { kAutoNomLimit }; ///< micros pleins avant limitation NOM
    };

    // ── Préparation / cycle de vie (HORS audio thread) ───────────────────────

    /// Prépare le moteur ET enregistre le canal auprès d'AutomixBus (hors RT).
    /// (Ré)alloue les sous-modules, calcule les coefficients, reset l'état.
    void prepare(const Params& params) noexcept;

    /// Surcharge pratique (signature demandée DSP_SPEC §4) : prépare avec
    /// sampleRate / taille de bloc max / groupId, conserve attack/release/weight/
    /// nomLimit courants. (Ré)enregistre le canal. HORS audio thread.
    void prepare(double sampleRate, int maxBlock, int groupId) noexcept;

    /// Désenregistre le canal du bus et invalide le slot. Idempotent. HORS RT.
    void release() noexcept;

    /// Reset complet de l'état interne (détecteur, smoother, gain). RT-safe.
    void reset() noexcept;

    // ── Setters ───────────────────────────────────────────────────────────────

    /// Change le groupe : désenregistre l'ancien, enregistre le nouveau (hors RT).
    void setGroupId(int newGroupId) noexcept;

    /// Poids du canal (dB, -15..+15). Modifiable à chaud, lu par bloc. RT-safe.
    void setWeightDb(float weightDb) noexcept { m_weightDb = weightDb; }

    /// nomLimit (>=1). RT-safe (simple membre lu par bloc).
    void setNomLimit(int nomLimit) noexcept
    {
        m_nomLimit = (nomLimit < 1) ? 1 : nomLimit;
    }

    /// Mode du canal (Auto/Man/Mute). Modifiable à chaud, lu par bloc. RT-safe
    /// (simple membre ; les transitions de gain sont lissées par le GainSmoother).
    void setChannelMode(ChannelMode m) noexcept { m_channelMode = m; }

    /// Override « présentateur prioritaire » (gain-sharing). Pertinent en mode Auto :
    /// quand engagé, ce canal prend le dessus et les canaux NON-override du même
    /// groupe sont duckés. RT-safe (membre lu/publié par bloc). Défaut false.
    void setOverride(bool on) noexcept { m_override = on; }

    /// Met à jour attack/release des sous-modules (hors RT : recalcule des coefs).
    void setAttack(float attackMs) noexcept;
    void setRelease(float releaseMs) noexcept;

    // ── Traitement (audio thread, RT-safe) ───────────────────────────────────

    struct Result
    {
        float gainDb { 0.0f };
    };

    /// Traite un bloc mono in-place (chaque instance traite SON micro).
    /// @returns le gainDb appliqué (après lissage), pour la visualisation/tests.
    Result processBlock(float* channel, int numSamples) noexcept;

    /// Variante out-of-place (mainOut peut aliaser mainIn).
    Result processBlock(const float* mainIn, float* mainOut, int numSamples) noexcept;

    // ── Accès lecture ─────────────────────────────────────────────────────────

    [[nodiscard]] float getGainDb()        const noexcept { return m_gainSmoother.getCurrentDb(); }
    [[nodiscard]] float getCurrentGainDb() const noexcept { return m_gainSmoother.getCurrentDb(); }
    [[nodiscard]] int   getSlotIndex()     const noexcept { return m_slotIndex; }
    [[nodiscard]] int   getGroupId()       const noexcept { return m_groupId;   }
    [[nodiscard]] float getWeightDb()      const noexcept { return m_weightDb;  }
    [[nodiscard]] int   getNomLimit()      const noexcept { return m_nomLimit;  }

    [[nodiscard]] ChannelMode getChannelMode() const noexcept { return m_channelMode; }
    [[nodiscard]] bool        getOverride()    const noexcept { return m_override;    }

    /// NOM effectif courant (Number Of Open Microphones), arrondi à l'entier le
    /// plus proche pour l'affichage UI (>= 0). C'est l'inverse participation ratio
    /// du dernier bloc : (Σ wp)² / Σ wp² (DSP_SPEC §4). Mis à jour chaque bloc Auto.
    [[nodiscard]] int getNomCount() const noexcept
    {
        // Arrondi au plus proche, jamais négatif (NOM_eff >= 0 par construction).
        const float n = m_nomEff;
        return (n < 0.0f) ? 0 : static_cast<int>(n + 0.5f);
    }

    /// Variante brute (non arrondie) du NOM effectif, pour les tests/diagnostics.
    [[nodiscard]] float getNomEff() const noexcept { return m_nomEff; }

private:
    /// (Dé)enregistre auprès du bus selon m_groupId (HORS RT). Helpers internes.
    void registerToBus() noexcept;
    void unregisterFromBus() noexcept;

    int         m_groupId     { 1                        };
    int         m_slotIndex   { AutomixBus::kInvalidSlot };
    float       m_weightDb    { 0.0f                      };
    int         m_nomLimit    { kAutoNomLimit             };
    ChannelMode m_channelMode { ChannelMode::Auto         };
    bool        m_override    { false                     };

    /// NOM effectif du dernier bloc (inverse participation ratio), exposé à l'UI.
    /// Reset à 0 dans reset(). Mis à jour en mode Auto uniquement.
    float       m_nomEff      { 0.0f                      };

    // Time constants courantes (mémorisées pour que setAttack/setRelease puissent
    // recomposer le couple attack+release sans réinterroger les sous-modules).
    float m_attackMs  { 30.0f  };
    float m_releaseMs { 250.0f };

    LevelDetector m_levelDetector;  ///< puissance/niveau du canal (son propre micro)
    GainSmoother  m_gainSmoother;   ///< lissage attack/release du gain (dB)
};

} // namespace mixme::dsp
