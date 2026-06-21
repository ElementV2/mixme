#include "ConsoleParameterLayout.h"
#include "ConsoleParameterIDs.h"
#include "../dsp/ConsoleEngine.h"   // kMaxConsoleChannels

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>
#include <vector>

// =============================================================================
// ConsoleParameterLayout.cpp — création du layout APVTS de MixMe.
//
// Schéma (PHASE 2) :
//   PAR CANAL ch ∈ [0, kMaxConsoleChannels) :
//     ch<N>_trim     Float  -24..+12 dB   déf 0
//     ch<N>_mode     Choice {Auto,Man,Mute} déf Auto (0)
//     ch<N>_group    Choice {None,A,B,C}    déf A    (1)   ← mapping moteur ci-dessous
//     ch<N>_weight   Float  -15..+15 dB   déf 0
//     ch<N>_override Bool                  déf false
//     ch<N>_fader    Float  -60..+10 dB   déf 0
//     ch<N>_pan      Float  -1..+1        déf 0
//     ch<N>_mute     Bool                  déf false
//     ch<N>_solo     Bool                  déf false
//     ch<N>_eqOn        Bool                  déf false            (PHASE 4b-3)
//     ch<N>_eqHpfFreq   Float 20..20000 Hz    déf 80    (skew log, plage pleine)
//     ch<N>_eqHpfSlope  Choice {Off,12,24}    déf Off (0)
//     ch<N>_eqLfFreq    Float 20..20000 Hz    déf 100   (skew log, plage pleine)
//     ch<N>_eqLfGain    Float -18..+18 dB     déf 0
//     ch<N>_eqLfQ       Float 0.3..8          déf 0.7   (skew)
//     ch<N>_eqLfShelf   Bool                  déf true (low-shelf)
//     ch<N>_eqLmfFreq   Float 20..20000 Hz    déf 500   (skew log, plage pleine)
//     ch<N>_eqLmfGain   Float -18..+18 dB     déf 0
//     ch<N>_eqLmfQ      Float 0.3..8          déf 1     (skew)
//     ch<N>_eqHmfFreq   Float 20..20000 Hz    déf 2000  (skew log, plage pleine)
//     ch<N>_eqHmfGain   Float -18..+18 dB     déf 0
//     ch<N>_eqHmfQ      Float 0.3..8          déf 1     (skew)
//     ch<N>_eqHfFreq    Float 20..20000 Hz    déf 8000  (skew log, plage pleine)
//     ch<N>_eqHfGain    Float -18..+18 dB     déf 0
//     ch<N>_eqHfQ       Float 0.3..8          déf 0.7   (skew)
//     ch<N>_eqHfShelf   Bool                  déf true (high-shelf)
//     ch<N>_eqLpfFreq   Float 20..20000 Hz    déf 18000 (skew log, plage pleine)
//     ch<N>_eqLpfSlope  Choice {Off,12,24}    déf Off (0)
//   GLOBAUX :
//     masterGain  Float -60..+10 dB  déf 0
//     masterMute  Bool               déf false
//     automixOn   Bool               déf true
//     attackMs    Float 1..300 ms    déf 30  (skew vers le bas)
//     releaseMs   Float 50..2000 ms  déf 250 (skew vers le bas)
//
// Mapping group choice -> moteur (ConsoleEngine, kNoGroup=-1, A/B/C = 0/1/2) :
//   None -> -1, A -> 0, B -> 1, C -> 2  (effectué côté Processor, pas ici).
//   Le défaut A (index 1) place les voies dans le groupe d'automix 0 par défaut,
//   cohérent avec un automix « tout le monde dans le groupe A » prêt à l'emploi.
//
// ORDRE DE GÉNÉRATION STABLE : globaux d'abord, puis canaux 0..63 dans l'ordre
// des suffixes ci-dessus. NE PAS réordonner (sessions/presets).
// =============================================================================

namespace mixme::console {

namespace {

// Skew centré sur une valeur "milieu perceptif" pour une plage de temps en ms
// (résolution fine dans le bas, attaques courtes). Identique à l'approche MixMe.
juce::NormalisableRange<float> timeRangeMs(float minMs, float maxMs, float centreMs)
{
    juce::NormalisableRange<float> range(minMs, maxMs, 0.0f, 1.0f);
    range.interval = 0.0f;  // continu
    range.setSkewForCentre(centreMs);
    return range;
}

// Plage de fréquence en Hz avec skew LOGARITHMIQUE (course perceptive naturelle :
// autant de résolution par octave). Le centre géométrique sqrt(min*max) tombe au
// milieu du fader. Pas d'intervalle (continu).
juce::NormalisableRange<float> freqRangeHz(float minHz, float maxHz)
{
    juce::NormalisableRange<float> range(minHz, maxHz, 0.0f, 1.0f);
    range.interval = 0.0f;  // continu
    range.setSkewForCentre(std::sqrt(minHz * maxHz));
    return range;
}

// Plage de Q avec skew centré (résolution fine vers les Q faibles / larges).
juce::NormalisableRange<float> qRange(float minQ, float maxQ, float centreQ)
{
    juce::NormalisableRange<float> range(minQ, maxQ, 0.0f, 1.0f);
    range.interval = 0.0f;  // continu
    range.setSkewForCentre(centreQ);
    return range;
}

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout createConsoleParameterLayout()
{
    using namespace juce;
    using namespace mixme::console::params;

    const int v = kParamVersion;

    // Format d'affichage propre pour les params CONTINUS (intervalle 0). Sans ça,
    // AudioParameterFloat::getText() sort 7 décimales (« 4.0221348 », « 119.999… »)
    // — et c'est ce texte que la textbox du slider affiche, surtout pendant le drag.
    // decimals = nombre de décimales voulu. Retourne des attributs prêts à l'emploi.
    auto fmtAttr = [](int decimals, const char* label = nullptr)
    {
        auto attrs = AudioParameterFloatAttributes().withStringFromValueFunction(
            [decimals](float value, int) { return juce::String(value, decimals); });
        if (label != nullptr) attrs = attrs.withLabel(label);
        return attrs;
    };

    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    // 13 globaux (5 + 6 masters de groupe + 1 dnEnable + 1 mixOut) + 47 par canal × 64
    //   = 3021 params.
    //   47 par canal = 9 (mix de base) + 19 (EQ PRO 6 étages) + 14 (gate 7 + comp 7,
    //   PHASE 4c) + 5 (voice de-noise : on/threshold/reduction/smoothing/stereoLink, PHASE 4d).
    // Réserver évite des réallocs (hors RT : construction au démarrage).
    p.reserve(static_cast<std::size_t>(13 + 47 * mixme::dsp::ConsoleEngine::kMaxConsoleChannels));

    // ── GLOBAUX ───────────────────────────────────────────────────────────────
    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kMasterGain, v },
        "Master Gain",
        NormalisableRange<float>(-60.0f, 10.0f, 0.1f),
        0.0f,
        AudioParameterFloatAttributes().withLabel("dB")));

    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kMasterMute, v },
        "Master Mute",
        false));

    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kAutomixOn, v },
        "Automix On",
        true));

    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kAttackMs, v },
        "Attack",
        timeRangeMs(1.0f, 300.0f, 30.0f),
        30.0f,
        AudioParameterFloatAttributes().withLabel("ms")));

    p.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID { kReleaseMs, v },
        "Release",
        timeRangeMs(50.0f, 2000.0f, 250.0f),
        250.0f,
        AudioParameterFloatAttributes().withLabel("ms")));

    // ── MASTERS DE GROUPE (PHASE 4a : mute + override par groupe A/B/C) ────────
    // 6 bools globaux poussés au moteur via setGroupMute/setGroupOverride.
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupMuteA, v }, "Group A Mute", false));
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupMuteB, v }, "Group B Mute", false));
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupMuteC, v }, "Group C Mute", false));

    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupOverrideA, v }, "Group A Override", false));
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupOverrideB, v }, "Group B Override", false));
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kGroupOverrideC, v }, "Group C Override", false));

    // ── Moteur voice de-noise global (PHASE 4d) : OFF (0-lat) / ON (latence) ──
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kDnEnable, v }, "Denoise Enable", false));

    // ── MODE DE SORTIE MIX / STEMS ───────────────────────────────────────────
    // true (déf) = MIX : somme stéréo automixée sur sorties 1/2 (reste silencieux).
    // false = STEMS : par-voie en place (N entrées -> N sorties).
    p.push_back(std::make_unique<AudioParameterBool>(
        ParameterID { kMixOut, v }, "Output Mix (1-2)", true));

    // ── PAR CANAL (ch 0..63) ──────────────────────────────────────────────────
    for (int ch = 0; ch < mixme::dsp::ConsoleEngine::kMaxConsoleChannels; ++ch)
    {
        const String prefix = "Ch " + String(ch + 1) + " ";  // label 1-based lisible

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChTrim), v },
            prefix + "Trim",
            NormalisableRange<float>(-24.0f, 12.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterChoice>(
            ParameterID { chParam(ch, kChMode), v },
            prefix + "Mode",
            StringArray { "Auto", "Man", "Mute" },
            0));   // défaut Auto

        p.push_back(std::make_unique<AudioParameterChoice>(
            ParameterID { chParam(ch, kChGroup), v },
            prefix + "Group",
            StringArray { "None", "A", "B", "C" },
            1));   // défaut A (mappé sur le groupe moteur 0)

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChWeight), v },
            prefix + "Weight",
            NormalisableRange<float>(-15.0f, 15.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChOverride), v },
            prefix + "Override",
            false));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChFader), v },
            prefix + "Fader",
            NormalisableRange<float>(-60.0f, 10.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChPan), v },
            prefix + "Pan",
            NormalisableRange<float>(-1.0f, 1.0f, 0.01f),
            0.0f,
            AudioParameterFloatAttributes()));

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChMute), v },
            prefix + "Mute",
            false));

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChSolo), v },
            prefix + "Solo",
            false));

        // ── EQ PRO par canal (6 étages, PHASE 4b-3) ────────────────────────────
        // Fréquences skew log, Q skew centré, gains BORNÉS ±18 dB (le moteur clampe
        // défensivement ±24). Défauts alignés sur ConsoleEngine::ChannelEq :
        //   HPF 80/Off, LF 100/0/0.7/shelf, LMF 500/0/1, HMF 2000/0/1,
        //   HF 8000/0/0.7/shelf, LPF 18000/Off. Slopes en Choice {Off,12,24}.
        const StringArray slopeChoices { "Off", "12 dB/oct", "24 dB/oct" };

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChEqOn), v },
            prefix + "EQ On",
            false));

        // HPF (coupe-bas) : freq + slope.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHpfFreq), v },
            prefix + "EQ HPF Freq",
            freqRangeHz(20.0f, 20000.0f),
            80.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterChoice>(
            ParameterID { chParam(ch, kChEqHpfSlope), v },
            prefix + "EQ HPF Slope",
            slopeChoices,
            0));   // défaut Off

        // LF : freq + gain + Q + shelf/peaking.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLfFreq), v },
            prefix + "EQ LF Freq",
            freqRangeHz(20.0f, 20000.0f),
            100.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLfGain), v },
            prefix + "EQ LF Gain",
            NormalisableRange<float>(-18.0f, 18.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLfQ), v },
            prefix + "EQ LF Q",
            qRange(0.3f, 8.0f, 0.7f),
            0.7f,
            AudioParameterFloatAttributes()));

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChEqLfShelf), v },
            prefix + "EQ LF Shelf",
            true));   // défaut low-shelf

        // LMF : cloche (peaking). freq + gain + Q.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLmfFreq), v },
            prefix + "EQ LMF Freq",
            freqRangeHz(20.0f, 20000.0f),
            500.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLmfGain), v },
            prefix + "EQ LMF Gain",
            NormalisableRange<float>(-18.0f, 18.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLmfQ), v },
            prefix + "EQ LMF Q",
            qRange(0.3f, 8.0f, 1.0f),
            1.0f,
            AudioParameterFloatAttributes()));

        // HMF : cloche (peaking). freq + gain + Q.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHmfFreq), v },
            prefix + "EQ HMF Freq",
            freqRangeHz(20.0f, 20000.0f),
            2000.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHmfGain), v },
            prefix + "EQ HMF Gain",
            NormalisableRange<float>(-18.0f, 18.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHmfQ), v },
            prefix + "EQ HMF Q",
            qRange(0.3f, 8.0f, 1.0f),
            1.0f,
            AudioParameterFloatAttributes()));

        // HF : freq + gain + Q + shelf/peaking.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHfFreq), v },
            prefix + "EQ HF Freq",
            freqRangeHz(20.0f, 20000.0f),
            8000.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHfGain), v },
            prefix + "EQ HF Gain",
            NormalisableRange<float>(-18.0f, 18.0f, 0.1f),
            0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqHfQ), v },
            prefix + "EQ HF Q",
            qRange(0.3f, 8.0f, 0.7f),
            0.7f,
            AudioParameterFloatAttributes()));

        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChEqHfShelf), v },
            prefix + "EQ HF Shelf",
            true));   // défaut high-shelf

        // LPF (coupe-haut) : freq + slope.
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChEqLpfFreq), v },
            prefix + "EQ LPF Freq",
            freqRangeHz(20.0f, 20000.0f),
            18000.0f,
            AudioParameterFloatAttributes().withLabel("Hz")));

        p.push_back(std::make_unique<AudioParameterChoice>(
            ParameterID { chParam(ch, kChEqLpfSlope), v },
            prefix + "EQ LPF Slope",
            slopeChoices,
            0));   // défaut Off

        // ── GATE (PHASE 4c) ───────────────────────────────────────────────────
        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChGateOn), v }, prefix + "Gate On", false));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateThresh), v }, prefix + "Gate Threshold",
            NormalisableRange<float>(-80.0f, 0.0f, 0.1f), -45.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateRange), v }, prefix + "Gate Range",
            NormalisableRange<float>(0.0f, 80.0f, 0.1f), 60.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateRatio), v }, prefix + "Gate Ratio",
            qRange(1.0f, 20.0f, 4.0f), 3.0f, fmtAttr(1)));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateAttack), v }, prefix + "Gate Attack",
            timeRangeMs(0.1f, 50.0f, 5.0f), 1.0f, fmtAttr(1, "ms")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateHold), v }, prefix + "Gate Hold",
            timeRangeMs(0.0f, 500.0f, 50.0f), 50.0f, fmtAttr(0, "ms")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChGateRelease), v }, prefix + "Gate Release",
            timeRangeMs(5.0f, 1000.0f, 120.0f), 120.0f, fmtAttr(0, "ms")));

        // ── COMPRESSEUR (PHASE 4c) ────────────────────────────────────────────
        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChCompOn), v }, prefix + "Comp On", false));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompThresh), v }, prefix + "Comp Threshold",
            NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -18.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompRatio), v }, prefix + "Comp Ratio",
            qRange(1.0f, 20.0f, 4.0f), 3.0f, fmtAttr(1)));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompAttack), v }, prefix + "Comp Attack",
            timeRangeMs(0.1f, 100.0f, 10.0f), 10.0f, fmtAttr(0, "ms")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompRelease), v }, prefix + "Comp Release",
            timeRangeMs(5.0f, 1000.0f, 120.0f), 120.0f, fmtAttr(0, "ms")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompKnee), v }, prefix + "Comp Knee",
            NormalisableRange<float>(0.0f, 24.0f, 0.1f), 6.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChCompMakeup), v }, prefix + "Comp Makeup",
            NormalisableRange<float>(0.0f, 24.0f, 0.1f), 0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));

        // ── VOICE DE-NOISE (PHASE 4d) : 4 params/canal (estimation auto) ──────
        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChDnOn), v }, prefix + "Denoise On", false));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChDnThreshold), v }, prefix + "Denoise Threshold",
            NormalisableRange<float>(-20.0f, 20.0f, 0.1f), 0.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChDnReduction), v }, prefix + "Denoise Reduction",
            NormalisableRange<float>(0.0f, 48.0f, 0.1f), 18.0f,
            AudioParameterFloatAttributes().withLabel("dB")));
        p.push_back(std::make_unique<AudioParameterFloat>(
            ParameterID { chParam(ch, kChDnSmoothing), v }, prefix + "Denoise Smoothing",
            NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.5f));
        p.push_back(std::make_unique<AudioParameterBool>(
            ParameterID { chParam(ch, kChDnStereoLink), v }, prefix + "Stereo Link", false));
    }

    return { p.begin(), p.end() };
}

} // namespace mixme::console
