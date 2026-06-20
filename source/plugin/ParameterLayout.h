#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace mixme {

/// Crée et retourne le layout complet des paramètres APVTS.
/// Appelé depuis le constructeur de PluginProcessor.
juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

} // namespace mixme
