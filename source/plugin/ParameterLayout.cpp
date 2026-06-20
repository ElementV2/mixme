#include "ParameterLayout.h"
#include "ParameterIDs.h"
#include "../dsp/DspTypes.h"   // kMaxGroups, kMaxChannels

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>
#include <vector>

// =============================================================================
// ParameterLayout.cpp — création du layout APVTS (CLAUDE.md §5).
//
// Plages / défauts EXACTS du tableau CLAUDE.md §5. Conventions :
//  - Unités explicites dans les labels (dB, dBFS, ms, %).
//  - Version hint (params::kParamVersion) sur chaque ParameterID -> compat VST3.
//  - Skew sur les paramètres de temps (attack/release) : les ms utiles se
//    concentrent dans le bas de la plage ; un skew < 1 donne plus de résolution
//    perceptive là où ça compte. Les paramètres en dB restent linéaires en dB
//    (le dB est déjà une échelle perceptive).
//  - `bypass` est marqué via withMeta puis exposé comme bypass parameter VST3
//    par le Processor (getBypassParameter) -> bypass propre côté hôte.
// =============================================================================

namespace mixme {

namespace {

// Skew centré sur une valeur "milieu perceptif" pour une plage de temps en ms.
// JUCE NormalisableRange avec un skew calculé pour que `centre` tombe à 0.5 de
// la course du fader. Donne plus de résolution dans le bas (attaques courtes).
juce::NormalisableRange<float> timeRangeMs(float minMs, float maxMs, float centreMs)
{
    juce::NormalisableRange<float> range(minMs, maxMs, 0.0f, 1.0f);
    range.interval = 0.0f;  // continu (pas de pas) — la granularité reste fine
    range.setSkewForCentre(centreMs);
    return range;
}

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
{
    using namespace juce;
    using namespace mixme::params;

    const int v = kParamVersion;

    std::vector<std::unique_ptr<RangedAudioParameter>> params;

    // ── Mode global ─────────────────────────────────────────────────────────
    // 0 = Rider, 1 = Automix. Choix discret (pas automatisable en continu).
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID { kMode, v },
        "Mode",
        StringArray { "Rider", "Automix" },
        0  // défaut : Rider (CLAUDE.md §5)
    ));

    // bypass : on/off (CLAUDE.md §5). Marqué meta + boolean. Le Processor le
    // déclare comme bypass parameter VST3 via getBypassParameter().
    params.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kBypass, v },
        "Bypass",
        false,
        AudioParameterBoolAttributes().withLabel("").withAutomatable(true)
    ));

    // ── Paramètres Rider ────────────────────────────────────────────────────

    // target : -42..0 dBFS, défaut -21 (linéaire en dB).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kTarget, v },
        "Target",
        NormalisableRange<float>(-42.0f, 0.0f, 0.1f),
        -21.0f,
        AudioParameterFloatAttributes().withLabel("dBFS")
    ));

    // riderGain : -12..+12 dB, défaut 0. AUTOMATISABLE — le moteur Rider bouge
    // ce fader lui-même ; l'hôte l'enregistre (Write) / le rejoue (Read).
    // Pas de skew (dB linéaire), pas d'intervalle grossier (lecture/écriture
    // fluide en automation).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kRiderGain, v },
        "Rider Gain",
        NormalisableRange<float>(-12.0f, 12.0f, 0.0f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("dB").withAutomatable(true)
    ));

    // sensitivity : -12..+12 dB, défaut 0.
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kSensitivity, v },
        "Sensitivity",
        NormalisableRange<float>(-12.0f, 12.0f, 0.1f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("dB")
    ));

    // attackMs : 1..300 ms, défaut 30, skew vers le bas (résolution fine courte).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kAttackMs, v },
        "Attack",
        timeRangeMs(1.0f, 300.0f, 30.0f),
        30.0f,
        AudioParameterFloatAttributes().withLabel("ms")
    ));

    // releaseMs : 50..2000 ms, défaut 250, skew vers le bas.
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kReleaseMs, v },
        "Release",
        timeRangeMs(50.0f, 2000.0f, 250.0f),
        250.0f,
        AudioParameterFloatAttributes().withLabel("ms")
    ));

    // rangeMin : -12..0 dB, défaut -12 (atténuation max).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kRangeMin, v },
        "Range Min",
        NormalisableRange<float>(-12.0f, 0.0f, 0.1f),
        -12.0f,
        AudioParameterFloatAttributes().withLabel("dB")
    ));

    // rangeMax : 0..+12 dB, défaut +12 (gain max).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kRangeMax, v },
        "Range Max",
        NormalisableRange<float>(0.0f, 12.0f, 0.1f),
        12.0f,
        AudioParameterFloatAttributes().withLabel("dB")
    ));

    // idleDb : -12..+12 dB, défaut 0 (repos quand pas de voix).
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kIdleDb, v },
        "Idle Gain",
        NormalisableRange<float>(-12.0f, 12.0f, 0.1f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("dB")
    ));

    // musicSens : 0..100 %, défaut 0.
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kMusicSens, v },
        "Music Sensitivity",
        NormalisableRange<float>(0.0f, 100.0f, 1.0f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("%")
    ));

    // ── Paramètres Automix ──────────────────────────────────────────────────

    // groupId : 1..kMaxGroups (=8), défaut 1.
    params.push_back(std::make_unique<AudioParameterInt>(
        ParameterID { kGroupId, v },
        "Group ID",
        1, dsp::kMaxGroups, 1
    ));

    // weightDb : -15..+15 dB, défaut 0.
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kWeightDb, v },
        "Weight",
        NormalisableRange<float>(-15.0f, 15.0f, 0.1f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("dB")
    ));

    // nomLimit : 1..N (N = kMaxChannels), défaut 1 (auto = 1 micro plein, gain-sharing).
    params.push_back(std::make_unique<AudioParameterInt>(
        ParameterID { kNomLimit, v },
        "NOM Limit",
        1, dsp::kMaxChannels, 1
    ));

    // channelMode : mode par canal façon mixage automatique. Auto = automixé (défaut),
    // Man = manuel à l'unité (exclu du calcul), Mute = coupé (exclu du calcul).
    // Choix discret -> AudioParameterChoice, défaut index 0 (Auto).
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID { kChannelMode, v },
        "Channel Mode",
        StringArray { "Auto", "Man", "Mute" },
        0  // défaut : Auto
    ));

    // override : priorité présentateur (gain-sharing). Booléen, défaut false.
    params.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kOverride, v },
        "Override",
        false,
        AudioParameterBoolAttributes().withLabel("")
    ));

    return { params.begin(), params.end() };
}

} // namespace mixme
