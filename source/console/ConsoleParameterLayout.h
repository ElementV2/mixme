#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace mixme::console {

/// Crée et retourne le layout complet des paramètres APVTS de MixMeConsole :
/// 9 paramètres PAR CANAL × kMaxConsoleChannels (64) + 5 paramètres GLOBAUX.
/// Construit programmatiquement (ConsoleParameterIDs::chParam). Appelé depuis le
/// constructeur de ConsoleAudioProcessor.
juce::AudioProcessorValueTreeState::ParameterLayout createConsoleParameterLayout();

} // namespace mixme::console
