# tests/CMakeLists.txt — cible de tests DSP headless, sans dépendance JUCE hôte.
# Référence : CLAUDE.md §3 (Tâche 2).
#
# Framework : Catch2 v3 via FetchContent.
# Le binaire ne linke PAS JUCE (DSP core est C++ pur).

cmake_minimum_required(VERSION 3.22)

include(FetchContent)

# ── Catch2 v3 ────────────────────────────────────────────────────────────────
set(MIXME_CATCH2_VERSION "v3.7.1" CACHE STRING "Version de Catch2 pour les tests")

FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        ${MIXME_CATCH2_VERSION}
    GIT_SHALLOW    TRUE
)

# Désactiver les extras Catch2 qu'on n'utilise pas (accélère la compilation).
set(CATCH_INSTALL_DOCS   OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(Catch2)

# ── Sources DSP core (sans JUCE, sans plugin, sans UI) ──────────────────────
set(MIXME_DSP_SOURCES
    ${CMAKE_SOURCE_DIR}/source/dsp/LevelDetector.cpp
    ${CMAKE_SOURCE_DIR}/source/dsp/GainSmoother.cpp
    ${CMAKE_SOURCE_DIR}/source/dsp/ConsoleEngine.cpp
    ${CMAKE_SOURCE_DIR}/source/dsp/ChannelDynamics.cpp
    ${CMAKE_SOURCE_DIR}/source/dsp/VoiceDenoiser.cpp
)

# ── Exécutable de tests ──────────────────────────────────────────────────────
add_executable(dsp_tests
    TestMain.cpp
    LevelDetectorTests.cpp
    GainSmootherTests.cpp
    ConsoleEngineTests.cpp
    ChannelDynamicsTests.cpp
    VoiceDenoiserTests.cpp
    AntiClickTests.cpp
    StressLongRunTests.cpp
    SemanticVersionTests.cpp
    ${MIXME_DSP_SOURCES}
)

target_compile_features(dsp_tests PRIVATE cxx_std_20)

target_include_directories(dsp_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/source
)

target_link_libraries(dsp_tests PRIVATE
    Catch2::Catch2
)

# Threads : std::thread est dans la CRT MSVC (pas de linkage supplementaire).
# Sur Linux/clang (CI), il faut linker libpthread.
find_package(Threads REQUIRED)
target_link_libraries(dsp_tests PRIVATE Threads::Threads)

# Flags MSVC : cohérent avec le reste du projet.
if(MSVC)
    target_compile_options(dsp_tests PRIVATE
        /W3
        /utf-8
        /EHsc
    )
else()
    target_compile_options(dsp_tests PRIVATE
        -Wall
        -Wextra
    )
endif()

# ── Enregistrement ctest ─────────────────────────────────────────────────────
# Permet : ctest --test-dir build --output-on-failure -C Debug
include(CTest)

# Enregistrement ctest : on lance le binaire ENTIER comme une seule entrée ctest
# (Catch2 retourne != 0 si une assertion échoue). On évite catch_discover_tests
# qui enregistre chaque cas par son NOM : les noms de tests accentués (français)
# sont mal encodés à l'invocation sous Windows -> ctest ne retrouve pas le test et
# le marque Failed à tort, alors que le binaire passe. La granularité par cas reste
# disponible en lançant directement ./build/tests/<config>/dsp_tests (CLAUDE.md §3).
add_test(NAME dsp_tests COMMAND dsp_tests)
