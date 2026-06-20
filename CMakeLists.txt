cmake_minimum_required(VERSION 3.22)

# ── Métadonnées du projet ────────────────────────────────────────────────────
project(MixMe VERSION 0.1.0 LANGUAGES CXX)

# C++20 strict, sans extensions (conformité cross-platform).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── JUCE via FetchContent ────────────────────────────────────────────────────
# Changer ce tag pour mettre à jour JUCE. NE PAS modifier à la légère :
# vérifier la compatibilité avec les modules utilisés.
set(MIXME_JUCE_VERSION "7.0.12" CACHE STRING "Tag JUCE à télécharger via FetchContent")

include(FetchContent)

FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        ${MIXME_JUCE_VERSION}
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(JUCE)

# ── Tests (headless, sans JUCE hôte) ─────────────────────────────────────────
# Doit être avant juce_add_plugin pour que enable_testing() soit actif globalement.
enable_testing()
add_subdirectory(tests)

# ── Cible plugin VST3 ────────────────────────────────────────────────────────
juce_add_plugin(MixMe
    # ── Identité (STABLE — NE JAMAIS CHANGER) ────────────────────────────────
    # Modifier PLUGIN_MANUFACTURER_CODE ou PLUGIN_CODE entre versions invalide
    # les sessions enregistrées dans les DAWs (les instances ne sont plus retrouvées).
    PLUGIN_MANUFACTURER_CODE Mxme        # 4 chars uniques pour MixMe Audio
    PLUGIN_CODE              Mxm1        # 4 chars uniques pour ce plugin

    # ── Formats : VST3 UNIQUEMENT (CLAUDE.md §1.3) ───────────────────────────
    FORMATS                  VST3

    # ── Métadonnées ──────────────────────────────────────────────────────────
    PLUGIN_NAME              "MixMe"
    PRODUCT_NAME             "MixMe"
    COMPANY_NAME             "MixMe Audio"
    COMPANY_WEBSITE          "https://github.com/mixme-audio"
    COMPANY_EMAIL            "contact via GitHub issues"
    BUNDLE_ID                "com.mixme-audio.MixMe"

    # ── Catégorie VST3 : Fx|Dynamics (CLAUDE.md §1.3) ────────────────────────
    VST3_CATEGORIES          "Fx" "Dynamics"

    # ── Type de plugin ────────────────────────────────────────────────────────
    IS_SYNTH                 FALSE
    NEEDS_MIDI_INPUT         FALSE
    NEEDS_MIDI_OUTPUT        FALSE
    IS_MIDI_EFFECT           FALSE

    # ── Copie après build pour test rapide dans Reaper (CLAUDE.md §Tâche 1) ──
    COPY_PLUGIN_AFTER_BUILD  TRUE
)

# ── Génération du header JUCE ─────────────────────────────────────────────────
juce_generate_juce_header(MixMe)

# ── Sources ───────────────────────────────────────────────────────────────────
target_sources(MixMe
    PRIVATE
        # DSP core (C++ pur, host-agnostic)
        source/dsp/LevelDetector.cpp
        source/dsp/GainSmoother.cpp
        source/dsp/SpeechGate.cpp
        source/dsp/RiderEngine.cpp
        source/dsp/AutomixEngine.cpp
        source/dsp/AutomixBus.cpp

        # Couche plugin (JUCE)
        source/plugin/PluginProcessor.cpp
        source/plugin/ParameterLayout.cpp

        # Couche UI (JUCE)
        source/ui/PluginEditor.cpp
        source/ui/LevelMeter.cpp
        source/ui/RiderFaderView.cpp
        source/ui/MixMeLookAndFeel.cpp
)

# ── Includes ──────────────────────────────────────────────────────────────────
target_include_directories(MixMe
    PRIVATE
        source
)

# ── Définitions de compilation ────────────────────────────────────────────────
target_compile_definitions(MixMe
    PUBLIC
        # Désactiver les fonctionnalités JUCE inutilisées et réduire les dépendances.
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        # Ne pas essayer de remplacer VST2 (on n'a pas le VST2 SDK).
        JUCE_VST3_CAN_REPLACE_VST2=0
        # Supprimer les avertissements JUCE sur les identifiants.
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_REPORT_APP_USAGE=0
)

# ── Modules JUCE ──────────────────────────────────────────────────────────────
target_link_libraries(MixMe
    PRIVATE
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_plugin_client
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_core
        juce::juce_data_structures
        juce::juce_dsp
        juce::juce_events
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ── Flags compilateur spécifiques ────────────────────────────────────────────
if(MSVC)
    target_compile_options(MixMe PRIVATE
        /W3
        /utf-8      # Encodage UTF-8 pour les sources (commentaires français)
        /EHsc       # Exception C++ standard
        /MP         # Compilation parallèle
    )
endif()

# =============================================================================
# Cible plugin VST3 — MixMeConsole (PHASE 2, console multi-canal)
#   NOUVEAU plugin à côté de MixMe (qu'on NE casse PAS). Réutilise le DSP core
#   (mêmes .cpp), avec sa propre couche plugin source/console/*. Cible : VST3.
# =============================================================================
juce_add_plugin(MixMeConsole
    # ── Identité (STABLE — NE JAMAIS CHANGER) ────────────────────────────────
    # Même fabricant que MixMe ; PLUGIN_CODE NOUVEAU et distinct (sinon collision
    # d'UID VST3 entre les deux plugins). Modifier ces codes invaliderait les
    # sessions enregistrées dans les DAWs.
    PLUGIN_MANUFACTURER_CODE Mxme        # 4 chars fabricant (identique à MixMe)
    PLUGIN_CODE              Mxc1        # 4 chars uniques MixMeConsole — NE JAMAIS CHANGER

    # ── Formats : VST3 (distribution) + Standalone (PREVIEW DEV uniquement) ───
    # Le Standalone n'est qu'un outil de prévisualisation de l'UI (fenêtre qui
    # reste ouverte). La distribution reste VST3 only (CLAUDE.md §1.3).
    FORMATS                  VST3 Standalone

    # ── Métadonnées ──────────────────────────────────────────────────────────
    PLUGIN_NAME              "MixMeConsole"
    PRODUCT_NAME             "MixMeConsole"
    COMPANY_NAME             "MixMe Audio"
    COMPANY_WEBSITE          "https://github.com/mixme-audio"
    COMPANY_EMAIL            "contact via GitHub issues"
    BUNDLE_ID                "com.mixme-audio.MixMeConsole"

    # ── Catégorie VST3 : Fx|Dynamics (CLAUDE.md §1.3) ────────────────────────
    VST3_CATEGORIES          "Fx" "Dynamics"

    # ── Type de plugin ────────────────────────────────────────────────────────
    IS_SYNTH                 FALSE
    NEEDS_MIDI_INPUT         FALSE
    NEEDS_MIDI_OUTPUT        FALSE
    IS_MIDI_EFFECT           FALSE

    # ── Copie après build pour test rapide dans Reaper ───────────────────────
    COPY_PLUGIN_AFTER_BUILD  TRUE
)

juce_generate_juce_header(MixMeConsole)

target_sources(MixMeConsole
    PRIVATE
        # DSP core RÉUTILISÉ (mêmes .cpp que MixMe ; partagés, non dupliqués)
        source/dsp/LevelDetector.cpp
        source/dsp/GainSmoother.cpp
        source/dsp/SpeechGate.cpp
        source/dsp/RiderEngine.cpp
        source/dsp/AutomixEngine.cpp
        source/dsp/AutomixBus.cpp
        source/dsp/ConsoleEngine.cpp
        source/dsp/ChannelDynamics.cpp
        source/dsp/VoiceDenoiser.cpp

        # Couche plugin console (JUCE) — SON propre createPluginFilter()
        source/console/ConsoleProcessor.cpp
        source/console/ConsoleParameterLayout.cpp

        # Couche UI console (PHASE 3 + PHASE 4b-3 + PHASE 4c dyn/denoise)
        source/console/ui/ConsoleLookAndFeel.cpp
        source/console/ui/ChannelStripComponent.cpp
        source/console/ui/ConsoleEditor.cpp
        source/console/ui/EqEditorComponent.cpp
        source/console/ui/DynamicsEditorComponent.cpp
        source/console/ui/DenoiseEditorComponent.cpp
)

target_include_directories(MixMeConsole
    PRIVATE
        source
)

target_compile_definitions(MixMeConsole
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_REPORT_APP_USAGE=0
)

target_link_libraries(MixMeConsole
    PRIVATE
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_plugin_client
        juce::juce_audio_processors
        juce::juce_audio_utils
        juce::juce_core
        juce::juce_data_structures
        juce::juce_dsp
        juce::juce_events
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

if(MSVC)
    target_compile_options(MixMeConsole PRIVATE
        /W3
        /utf-8
        /EHsc
        /MP
    )
endif()
