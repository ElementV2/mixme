# Architecture — MixMe

Document de référence structurel. À lire avec `docs/DSP_SPEC.md` (algorithmes) et
`CLAUDE.md` (contraintes + build).

## Principe directeur

Séparation stricte en 3 couches, de la plus pure à la plus dépendante de l'hôte :

1. **DSP core** — C++ pur, sans dépendance à l'hôte ni à l'UI. 100 % testable headless.
2. **Plugin** — `AudioProcessor` JUCE : paramètres, bus, routage vers les moteurs.
3. **Editor / UI** — `AudioProcessorEditor` JUCE : purement présentation, jamais de DSP.

Règle d'or : le DSP ne connaît pas JUCE (au plus `juce_dsp` pour les maths), le moteur ne
connaît pas l'UI, l'UI ne fait jamais de traitement audio.

## Arborescence cible

```
mixme/
├── CLAUDE.md
├── CMakeLists.txt
├── docs/
│   ├── ARCHITECTURE.md
│   └── DSP_SPEC.md
├── source/
│   ├── dsp/                      # === DSP CORE (pas de JUCE hôte) ===
│   │   ├── LevelDetector.h/.cpp  # estimation de niveau (RMS lissé / loudness)
│   │   ├── GainSmoother.h/.cpp   # lissage attack/release du gain
│   │   ├── SpeechGate.h/.cpp     # détection voix vs bruit/respirations
│   │   ├── RiderEngine.h/.cpp    # moteur mono de volume riding
│   │   ├── AutomixEngine.h/.cpp  # moteur gain-sharing (mixage automatique à gain partagé)
│   │   ├── AutomixBus.h/.cpp     # registre inter-instances lock-free
│   │   └── DspTypes.h            # alias, constantes, helpers dB<->linéaire
│   ├── plugin/
│   │   ├── PluginProcessor.h/.cpp
│   │   ├── ParameterIDs.h        # IDs APVTS centralisés
│   │   └── ParameterLayout.cpp   # création du layout APVTS
│   └── ui/
│       ├── PluginEditor.h/.cpp
│       ├── LevelMeter.h/.cpp
│       ├── RiderFaderView.h/.cpp
│       └── MixMeLookAndFeel.h/.cpp
└── tests/
    ├── CMakeLists.txt
    ├── LevelDetectorTests.cpp
    ├── GainSmootherTests.cpp
    ├── RiderEngineTests.cpp
    ├── AutomixEngineTests.cpp
    └── AutomixBusTests.cpp
```

## Cycle de vie audio

- `prepareToPlay(sampleRate, blockSize)` : tous les moteurs reçoivent `prepare()`, qui
  pré-alloue les buffers, calcule les coefficients de lissage à partir des time constants,
  et reset l'état. **Toute allocation vit ici, jamais dans processBlock.**
- `processBlock(buffer, midi)` :
  1. récupère les valeurs de paramètres (atomiques, depuis l'APVTS),
  2. route vers `RiderEngine` ou `AutomixEngine` selon `mode`,
  3. le moteur calcule un gain par échantillon (ou par bloc lissé) et l'applique,
  4. en mode Rider, écrit le gain courant dans le paramètre automatisable `riderGain`.
- `releaseResources()` : libère ce qui doit l'être (hors temps réel).

## Mode Rider (mono, riding de volume sur la voix)

Chaîne par bloc :
```
input ──> LevelDetector ──> SpeechGate ──> calcul gain cible ──> GainSmoother ──> apply
                 ▲                                  ▲
            sidechain (musique) ───────────────────┘  (décale le target via musicSens)
```
- Le gain cible = `clamp(target - levelDetected, rangeMin, rangeMax)`.
- Si `SpeechGate` indique "pas de voix" → on tend vers `idleDb` (pas vers le bruit).
- Le `riderGain` est exposé en automation : le plugin bouge son propre fader, l'hôte peut
  l'enregistrer (Write) puis le rejouer (Read). En Read, le moteur applique la valeur lue.
- Zéro latence par défaut.

## Mode Automix (multi-canaux, gain-sharing)

Problème central : chaque instance ne voit que **son** canal, mais l'algorithme a besoin de
la **somme des niveaux de tout le groupe**. → communication inter-instances via `AutomixBus`.

### AutomixBus — registre partagé lock-free

- Un singleton process-wide qui maintient, **par `groupId`**, un tableau de slots (un par
  instance enregistrée).
- Enregistrement/désenregistrement d'une instance : se fait dans le **constructeur /
  destructeur** du Processor (hors audio thread), sous mutex — autorisé car non temps réel.
- Échange de données par bloc (temps réel) : **lock-free**.
  - Chaque instance écrit la **puissance** (linéaire) de son canal pour le bloc courant
    dans son slot atomique.
  - La somme du groupe est obtenue par accumulation lock-free **double-bufférisée** :
    on lit la somme calculée au bloc N-1 et on contribue à la somme du bloc N.
  - Conséquence : la somme accuse **un bloc de retard**. Acceptable (≈ 1–10 ms selon le
    buffer) et stable. Documenté, ne pas tenter de le supprimer avec un lock.
- Gain par canal : `gainDb = levelDb - sumDb + weightDb`, lissé par `GainSmoother`.
- `nomLimit` : limite le nombre de micros à pleine ouverture (gain limiting NOM) pour
  préserver la marge avant larsen, comme l'implémentation à gain partagé d'origine.

### Pourquoi pas un lock ?
Un mutex partagé entre toutes les instances audio = priority inversion garantie et glitches.
Le pattern double-buffer atomique est la seule approche RT-safe. Voir `DSP_SPEC.md §4`.

## Couche plugin (JUCE)

- `PluginProcessor` détient : l'APVTS, une instance `RiderEngine`, une instance
  `AutomixEngine`, et la référence d'enregistrement à `AutomixBus`.
- `ParameterIDs.h` centralise tous les IDs (string) — jamais de string littérale ailleurs.
- `isBusesLayoutSupported()` : autoriser mono→mono, stéréo→stéréo, + sidechain mono/stéréo
  optionnel. Refuser le reste (Pro Tools rejette sinon).
- `getStateInformation` / `setStateInformation` : sérialiser l'APVTS (XML/binaire).

## Couche UI

- Communication UI ↔ DSP **uniquement** via l'APVTS (attachments) + `AudioProcessor`
  atomics pour les valeurs de visualisation (niveaux, position du fader).
- L'UI lit les niveaux via un `Timer` (~30 Hz), jamais en interrogeant l'audio thread
  par lock. Les meters lisent des `std::atomic<float>` écrits par l'audio thread.
- `RiderFaderView` affiche/anime le `riderGain` (le fameux fader qui bouge tout seul).
- `LevelMeter` : entrée, sortie, gain appliqué.

## Décisions à NE PAS reconsidérer sans raison forte
- Format VST3 only (pas d'AAX) : zéro friction Avid/iLok/PACE. Pro Tools via hôte-wrapper.
- JUCE + CMake (écosystème mature, VST3 SDK embarqué).
- DSP core découplé de JUCE (testabilité).
- AutomixBus en double-buffer atomique (pas de lock), interne au plugin donc indépendant
  de l'hôte (marche aussi quand MixMe est hébergé dans un wrapper).
- Dev et debug dans Reaper.
