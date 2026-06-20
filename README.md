# MixMe

Plugin d'auto-mixage de volume au format **VST3**, en JUCE/CMake.
Deux moteurs : **Rider** (riding de volume mono sur la voix) et **Automix**
(gain-sharing multi-micros, mixage automatique à gain partagé).

> 🎛️ **Développement en cours = la console multi-canal `MixMeConsole`** (jusqu'à 64 voies,
> EQ pro par canal, analyseur de spectre). **Toute reprise de session : lire `docs/CONSOLE.md`**
> qui contient l'état complet (la mémoire locale de Claude ne voyage pas entre machines).

Ce dépôt contient la **configuration Claude Code** pour construire le projet : le contexte
(`CLAUDE.md`), les specs (`docs/`) et les sous-agents (`.claude/agents/`). Le code source
(`source/`, `tests/`, `CMakeLists.txt`) est à générer par Claude Code en suivant ces specs.

## Pourquoi VST3 only
Pas de SDK AAX, pas de compte développeur Avid, pas de iLok, pas de signature PACE.
Le VST3 marche partout (Reaper, Live, Cubase, Studio One, vMix...). Pour l'utiliser dans
Pro Tools — qui ne charge pas de VST — on passe par un hôte-wrapper tiers (Blue Cat
PatchWork, DDMF Metaplugin, ou Plugin Buddy gratuit). Le mode Automix reste fonctionnel
dans ce cas car la communication inter-instances (`AutomixBus`) est interne au plugin.

## Prérequis hors repo (à faire manuellement)
- **JUCE 7+** (récupéré par CMake/FetchContent — le VST3 SDK y est embarqué).
- **CMake** + un compilateur C++20 (MSVC sur Windows, Xcode/clang sur macOS).
- **Reaper** (ou tout hôte VST3) pour le dev/debug rapide.
- **pluginval** pour la validation.
- (Distribution propriétaire fermée : licence JUCE commerciale.)

## Ordre de bootstrap suggéré (à donner à Claude Code)
1. `build-engineer` : créer `CMakeLists.txt` (JUCE via FetchContent, cible VST3, cible de
   tests).
2. `dsp-engineer` : `DspTypes.h`, `LevelDetector`, `GainSmoother` + tests
   (`audio-test-engineer`). Faire passer `ctest`.
3. `dsp-engineer` : `SpeechGate`, `RiderEngine` + tests + null test.
4. `dsp-engineer` : `AutomixBus` (double-buffer atomique) puis `AutomixEngine` + tests,
   y compris test ThreadSanitizer.
5. `juce-plugin-engineer` : `ParameterIDs`, `ParameterLayout`, `PluginProcessor`
   (routage, bus + sidechain, state). Valider `pluginval --strictness-level 10`.
6. `ui-engineer` : `PluginEditor`, meters, `RiderFaderView`, LookAndFeel.
7. `realtime-safety-reviewer` : audit de tout le chemin audio thread.
8. Tester dans Reaper, puis (si besoin Pro Tools) charger le VST3 dans un hôte-wrapper.

## Documents
- `CLAUDE.md` — contraintes, build, conventions, paramètres (chargé auto par Claude Code).
- `docs/ARCHITECTURE.md` — structure en 3 couches, cycle de vie audio, AutomixBus.
- `docs/DSP_SPEC.md` — spécification des algorithmes (Rider + gain-sharing), tests attendus.
