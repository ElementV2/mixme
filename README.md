# MixMe

**Console d'automixage multi-canal** au format **VST3**, en JUCE/CMake. Un seul plugin traite
jusqu'à **64 voies** dans la même instance, comme une table de mixage broadcast :

- **Automixage à gain partagé** (gain-sharing) synchrone par groupes **a / b / c** — avec
  poids par canal, NOM limiting et override « présentateur prioritaire ».
- **EQ pro 6 étages** par canal (HPF → LF → LMF → HMF → HF → LPF) + analyseur de spectre.
- **Gate + compresseur** par canal (`ChannelDynamics`).
- **Voice de-noise STFT** par canal (`VoiceDenoiser`) — estimation de bruit automatique,
  mode stéréo lié anti-pompage.
- **Master** (fader/mute + vu-mètres) appliqué aux sorties, masters de groupe (MUTE /
  OVERRIDE), layers de 16 voies.
- **Sortie MIX / STEMS** (bouton `OUT`) : mode **MIX** (défaut) = mix stéréo automixé sur les
  canaux 1/2 (route 1/2 → master partout) ; mode **STEMS** = sortie par-voie (l'hôte somme).

> 📖 **Toute reprise de session : lire `docs/CONSOLE.md`** — il contient l'état complet et fait
> autorité (la mémoire locale de Claude Code ne voyage pas entre machines).

## Pourquoi VST3 only
Pas de SDK AAX, pas de compte développeur Avid, pas de iLok, pas de signature PACE. Le VST3
marche partout (Reaper, Live, Cubase, Studio One, vMix...). Pour l'utiliser dans Pro Tools —
qui ne charge pas de VST — on passe par un hôte-wrapper tiers (Blue Cat PatchWork, DDMF
Metaplugin, ou Plugin Buddy gratuit). L'automix reste pleinement fonctionnel : toute la
console vit dans une seule instance, indépendamment de l'hôte.

## Prérequis hors repo
- **JUCE 7+** (récupéré par CMake/FetchContent — le VST3 SDK y est embarqué).
- **CMake** + un compilateur C++20 (MSVC sur Windows, Xcode/clang sur macOS).
- **Reaper** (ou tout hôte VST3) pour le dev/debug rapide.
- `pluginval.exe` est **committé à la racine** du repo (Windows x64) — aucune récupération.
- (Distribution propriétaire fermée : licence JUCE commerciale.)

## Build
```bash
cmake -B build                                        # configure (FetchContent JUCE)
cmake --build build --config Debug --target MixMe     # VST3 (+ Standalone preview dev)
cmake --build build --config Debug --target dsp_tests # tests headless DSP
ctest --test-dir build -C Debug                       # doit être vert
"./pluginval.exe" --strictness-level 10 --validate "build/MixMe_artefacts/Debug/VST3/MixMe.vst3"
```

## Distribution & mises à jour
- Utilisateurs : **[télécharger le dernier installateur](https://github.com/ElementV2/mixme/releases/latest/download/MixMe-Setup.exe)**
  (ou la page des [Releases](https://github.com/ElementV2/mixme/releases/latest)).
  Aucune dépendance (runtime MSVC statique). Le plugin propose ensuite lui-même les mises à jour.
- Livrables en local : `powershell -ExecutionPolicy Bypass -File scripts\package.ps1` → `dist\`.
- Publier une version (local, pas de CI) : bump de version puis `scripts\release.ps1` — voir `docs/RELEASE.md`.

## Structure du code
```
source/
├── dsp/        # DSP core C++ pur, host-agnostic, testable headless
│   ├── DspTypes.h · Biquad.h · Fft.h
│   ├── LevelDetector · GainSmoother
│   ├── ConsoleEngine         # automix multi-canal synchrone (cœur)
│   ├── ChannelDynamics       # gate + compresseur
│   └── VoiceDenoiser         # voice de-noise STFT
└── console/    # couche plugin + UI (JUCE)
    ├── ConsoleProcessor · ConsoleParameterLayout · ConsoleParameterIDs
    ├── update/ # UpdateChecker (releases GitHub, thread dédié) · SemanticVersion
    └── ui/     # ConsoleEditor, ChannelStrip, EQ/Dynamics/Denoise editors, UpdateBanner, LookAndFeel
tests/          # Catch2, headless (ne linke pas JUCE)
installer/      # MixMe.iss (Inno Setup) → MixMe-X.Y.Z-Setup.exe
scripts/        # package.ps1 (livrables dans dist/) · release.ps1 (tests + pluginval + publication)
```

## Documents
- `CLAUDE.md` — contraintes RT, build, conventions, paramètres (chargé auto par Claude Code).
- `docs/CONSOLE.md` — **état complet** : archi, DSP, params, UI, build, ce qui reste à faire.
- `docs/ARCHITECTURE.md` — structure en 3 couches (DSP core / plugin / UI), cycle de vie audio.
- `docs/DSP_SPEC.md` — spécification des algorithmes (gain-sharing, EQ, gate/comp, de-noise).
- `GUIDE_MixMe.txt` — guide utilisateur (prise en main, dépannage).

## Licence
MixMe est distribué sous **GNU GPL v3** (voir `LICENSE`), comme JUCE en édition open source.
Vous pouvez utiliser, modifier et redistribuer MixMe ; toute version redistribuée doit
rester sous GPLv3 avec son code source. Copyright (C) 2026 MixMe Audio.
