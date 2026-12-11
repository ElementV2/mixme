cmake_minimum_required(VERSION 3.22)

# ── Métadonnées du projet ────────────────────────────────────────────────────
project(MixMe VERSION 0.1.1 LANGUAGES CXX)

# C++20 strict, sans extensions (conformité cross-platform).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Runtime MSVC STATIQUE (distribution sans dépendance Microsoft) ──────────
# Par défaut MSVC lie la CRT en DLL (/MD) → le plugin exige MSVCP140.dll /
# VCRUNTIME140.dll (Visual C++ Redistributable). Absent chez l'utilisateur, le
# VST3 n'apparaît tout simplement pas après le scan. /MT embarque la CRT dans le
# binaire : rien à installer. Défini AVANT FetchContent pour que JUCE, juceaide
# et Catch2 utilisent la même CRT (sinon erreurs LNK2038 au link).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Dépôt GitHub interrogé par la vérification de mise à jour (owner/repo).
# Releases attendues : tag vX.Y.Z + asset « MixMe-X.Y.Z-Setup.exe » (docs/RELEASE.md).
set(MIXME_UPDATE_REPO "ElementV2/mixme" CACHE STRING "Dépôt GitHub des releases (owner/repo)")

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

# =============================================================================
# Cible plugin VST3 — MixMe : console d'automixage multi-canal (jusqu'à 64 voies)
#   Un seul processBlock, gain-sharing synchrone (ConsoleEngine) + EQ pro 6 étages
#   + gate/comp + voice de-noise STFT par canal. DSP core C++ pur (headless,
#   testable) ; couche plugin/UI dans source/console/. Cible : VST3 (+ Standalone
#   pour la prévisualisation UI en dev).
# =============================================================================
juce_add_plugin(MixMe
    # ── Identité (STABLE — NE JAMAIS CHANGER) ────────────────────────────────
    # Modifier PLUGIN_MANUFACTURER_CODE ou PLUGIN_CODE entre versions invalide
    # les sessions enregistrées dans les DAWs (les instances ne sont plus retrouvées).
    PLUGIN_MANUFACTURER_CODE Mxme        # 4 chars uniques pour MixMe Audio
    PLUGIN_CODE              Mxc1        # 4 chars uniques pour ce plugin — NE JAMAIS CHANGER

    # ── Formats : VST3 (distribution) + Standalone (PREVIEW DEV uniquement) ───
    # Le Standalone n'est qu'un outil de prévisualisation de l'UI (fenêtre qui
    # reste ouverte). La distribution reste VST3 only (CLAUDE.md §1.3).
    FORMATS                  VST3 Standalone

    # ── Métadonnées ──────────────────────────────────────────────────────────
    PLUGIN_NAME              "MixMe"
    PRODUCT_NAME             "MixMe"
    COMPANY_NAME             "MixMe Audio"
    COMPANY_WEBSITE          "https://github.com/ElementV2/mixme"
    # Pas de COMPANY_EMAIL : il serait gravé dans le binaire distribué. Contact = issues GitHub.
    BUNDLE_ID                "com.mixme-audio.MixMe"

    # ── Catégorie VST3 : Fx|Dynamics (CLAUDE.md §1.3) ────────────────────────
    VST3_CATEGORIES          "Fx" "Dynamics"

    # ── Type de plugin ────────────────────────────────────────────────────────
    IS_SYNTH                 FALSE
    NEEDS_MIDI_INPUT         FALSE
    NEEDS_MIDI_OUTPUT        FALSE
    IS_MIDI_EFFECT           FALSE

    # ── Copie après build pour test rapide dans Reaper (CLAUDE.md §3) ────────
    COPY_PLUGIN_AFTER_BUILD  TRUE
)

# ── Génération du header JUCE ─────────────────────────────────────────────────
juce_generate_juce_header(MixMe)

# ── Sources ───────────────────────────────────────────────────────────────────
target_sources(MixMe
    PRIVATE
        # DSP core (C++ pur, host-agnostic, testable headless)
        source/dsp/LevelDetector.cpp
        source/dsp/GainSmoother.cpp
        source/dsp/ConsoleEngine.cpp
        source/dsp/ChannelDynamics.cpp
        source/dsp/VoiceDenoiser.cpp

        # Couche plugin console (JUCE)
        source/console/ConsoleProcessor.cpp
        source/console/ConsoleParameterLayout.cpp

        # Couche UI console (JUCE)
        source/console/ui/ConsoleLookAndFeel.cpp
        source/console/ui/ChannelStripComponent.cpp
        source/console/ui/ConsoleEditor.cpp
        source/console/ui/EqEditorComponent.cpp
        source/console/ui/DynamicsEditorComponent.cpp
        source/console/ui/DenoiseEditorComponent.cpp
        source/console/ui/UpdateBanner.cpp

        # Vérification / téléchargement des mises à jour (thread dédié, jamais audio)
        source/console/update/UpdateChecker.cpp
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
    PRIVATE
        MIXME_UPDATE_REPO="${MIXME_UPDATE_REPO}"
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
