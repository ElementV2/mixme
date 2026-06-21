# Architecture — MixMe

Document de référence structurel. À lire avec `docs/DSP_SPEC.md` (algorithmes) et
`CLAUDE.md` (contraintes RT + build).

MixMe est un **unique plugin VST3** : une **console d'automixage multi-canal** (jusqu'à
64 voies) avec, par voie, un EQ pro 6 étages, un voice de-noise spectral, un gate et un
compresseur, et des masters de groupe. Selon le mode de sortie (`mixOut`), le plugin sort
soit un **mix stéréo automixé** sur les sorties 1/2 (mode MIX, défaut), soit les **stems
par-voie** (N → N). Tout le traitement vit dans **une seule instance** de plugin : aucune
communication entre instances n'est requise.

## Principe directeur — 3 couches

Séparation stricte, de la plus pure à la plus dépendante de l'hôte :

1. **DSP core** (`source/dsp/`) — C++ pur, sans dépendance à JUCE hôte ni à l'UI.
   100 % testable headless (cible `dsp_tests`).
2. **Plugin** (`source/console/`) — `AudioProcessor` JUCE : APVTS, bus, routage des
   paramètres vers le moteur, sérialisation d'état, mirrors atomiques de visualisation.
3. **Editor / UI** (`source/console/ui/`) — `AudioProcessorEditor` JUCE : purement
   présentation. **Jamais de DSP**, jamais de lock sur l'audio thread.

Règle d'or : le DSP ne connaît pas JUCE, le moteur ne connaît pas l'UI, l'UI ne fait
jamais de traitement audio (elle lit des mirrors atomiques et un FIFO lock-free).

## Arborescence réelle

```
mixme/
├── CLAUDE.md
├── CMakeLists.txt
├── pluginval.exe                       # validateur committé (Windows x64)
├── docs/
│   ├── ARCHITECTURE.md
│   ├── DSP_SPEC.md
│   └── CONSOLE.md                      # état complet et à jour du projet
├── source/
│   ├── dsp/                            # === DSP CORE (C++ pur, pas de JUCE) ===
│   │   ├── DspTypes.h                  # constantes + helpers dB<->linéaire (/10, /20)
│   │   ├── Biquad.h                    # biquad RBJ TDF-II (EQ)
│   │   ├── Fft.h                       # FFT radix-2 itérative (STFT du denoiser)
│   │   ├── LevelDetector.h/.cpp        # détecteur RMS fenêtré + EMA attack/release
│   │   ├── GainSmoother.h/.cpp         # lissage attack/release du gain (dB)
│   │   ├── ConsoleEngine.h/.cpp        # moteur console multi-canal synchrone
│   │   ├── ChannelDynamics.h/.cpp      # gate (expandeur) + compresseur par voie
│   │   └── VoiceDenoiser.h/.cpp        # voice de-noise STFT par voie
│   └── console/                        # === COUCHE PLUGIN (JUCE) ===
│       ├── ConsoleProcessor.h/.cpp     # ConsoleAudioProcessor (APVTS + ConsoleEngine)
│       ├── ConsoleParameterIDs.h       # IDs APVTS centralisés (chParam(ch,"suffix"))
│       ├── ConsoleParameterLayout.h/.cpp  # construction du layout APVTS
│       └── ui/                         # === COUCHE UI (JUCE) ===
│           ├── ConsoleLookAndFeel.h/.cpp
│           ├── ConsoleEditor.h/.cpp            # éditeur principal + Timer 30 Hz
│           ├── ChannelStripComponent.h/.cpp    # une tranche de voie
│           ├── EqEditorComponent.h/.cpp        # vue EQ + analyseur de spectre
│           ├── DynamicsEditorComponent.h/.cpp  # vue Gate/Comp
│           └── DenoiseEditorComponent.h/.cpp   # vue Voice De-noise
└── tests/                             # === TESTS HEADLESS (dsp_tests) ===
    ├── TestMain.cpp
    ├── LevelDetectorTests.cpp
    ├── GainSmootherTests.cpp
    ├── ConsoleEngineTests.cpp
    ├── ChannelDynamicsTests.cpp
    ├── VoiceDenoiserTests.cpp
    └── StressLongRunTests.cpp
```

## Architecture de traitement — UNE instance = TOUTE la console

L'insight d'architecture central : dans un plugin multi-canal, **toutes les voies sont
traitées dans le même `processBlock`, sur le même thread**.

Conséquence sur le gain-sharing : le numérateur (puissance pondérée d'une voie) et le
dénominateur (somme du groupe) proviennent **du même instant exact**, dans le bloc courant.
On calcule donc la somme par groupe **directement et exactement**, sans aucun
registre partagé, sans `std::atomic`, sans retard d'un bloc.

Pourquoi c'est à la fois plus simple ET plus précis :

- **Plus simple** : pas de singleton process-wide, pas d'enregistrement/désenregistrement
  de slots, pas de double-buffer atomique, pas d'agrégateur, pas de barrière. Une boucle
  par groupe sur les voies du même `std::array` suffit.
- **Plus précis** : la somme du groupe est celle du bloc courant (pas du bloc N-1). Le
  ratio de gain-sharing est exact à l'échantillon de calcul près. Aucune dérive due au
  désynchronisme des instances.

Le moteur `mixme::dsp::ConsoleEngine` détient un `std::array<Channel, 64>` pré-alloué et
un `std::array<GroupSums, 3>` (groupes a/b/c → indices 0/1/2 ; `kNoGroup == -1` = hors
automix). Chaque `Channel` embarque son `LevelDetector`, son `GainSmoother`, son EQ 6
étages (`Biquad` × 8), son `VoiceDenoiser` et son `ChannelDynamics`.

### Chaîne de traitement par voie

Dans l'ordre, par voie (signature C-pure `processBlock(float* const* channelData, int
numCh, int numSamples, float* masterL, float* masterR)`, in/out in-place par voie) :

```
trim → EQ (6 étages) → VOICE DE-NOISE → GATE → COMP → [détection automix]
     → fader → pan (equal-power) → master
```

- **trim** : gain d'entrée (−24..+12 dB).
- **EQ** : cascade série HPF → LF → LMF → HMF → HF → LPF (jusqu'à 8 biquads). Bypass
  bit-exact quand `eqOn == false` (avec un **crossfade dry/wet court** à la bascule pour éviter
  le clic). Les bandes peaking/shelf à exactement 0 dB sont sautées (transparentes au bit près).
  Coeffs recalculés seulement sur changement (flag dirty, 1×/bloc), jamais par échantillon.
- **voice de-noise** : réduction spectrale STFT, désactivable globalement (porte la latence,
  voir plus bas). Bypass = entrée retardée sans coloration.
- **gate / comp** : `ChannelDynamics`, feed-forward en domaine log. Bypass bit-exact OFF.
- **détection automix** : le `LevelDetector` mesure le signal **déjà traité** (égalisé,
  débruité, gaté/compressé) → c'est ce signal qui est à la fois détecté et sorti. Le
  gain-sharing par groupe est calculé sur ces niveaux (voir `DSP_SPEC.md §4`).
- **fader / pan / master** : niveau de voie, panoramique equal-power, accumulation dans
  le mix stéréo (scratch interne) servant au mètre master et, en mode MIX, aux sorties 1/2.
- **Anti-clic** : trim, fader, pan et master (et la coupure mute/solo/groupOverride, 0↔1) sont
  **lissés par échantillon** (one-pole linéaire, ~12 ms ; coupures ~7 ms) en plus du
  `GainSmoother` de l'automix → pas de zipper ni de pop. Exact au bit près en régime établi
  (settle vers la cible + amorçage au 1er bloc).

### Modes de voie et masters de groupe

- `ChannelMode` : **Auto** (gain-sharing), **Man** (gain automix unité, voie exclue des
  sommes du groupe), **Mute** (sortie nulle, exclue des sommes).
- **Group mute** (`setGroupMute`) : coupe toutes les voies du groupe **et** les exclut des
  sommes.
- **Group override** (`setGroupOverride`) : si au moins un groupe est override-actif, les
  voies des groupes non-override sont duckées à 0 (solo de groupe) ; n'affecte pas les sommes.
- **Solo** : facteur hard (0/1) par voie ; `isAnySolo()` agrège l'état.
- **Master** : `masterGain`/`masterMute` s'appliquent **aux sorties par-voie** (donc au mix
  comme aux stems). Le moteur écrit toujours le mix stéréo panné dans un scratch interne
  (`m_masterScratchL/R`, alloué en prepare) ; ce mix alimente le vu-mètre master (référence,
  toujours actif) et, en **mode MIX**, les sorties 1/2. Il n'y a **pas** de bus master de
  sortie séparé (voir « Bus » plus bas pour MIX vs STEMS).

### Mode stéréo lié (paires L/R)

Un toggle par voie (`setVoiceLink`, param `dnStereoLink`) apparie la voie MAÎTRE (gauche) avec
la suivante (partenaire = droite ; appairage glouton gauche→droite, `c += 2`). La paire se
comporte comme **UNE SEULE voix d'automix** et rend tout le traitement cohérent L/R :

- **Automix** : l'énergie est **combinée** L+R (somme des puissances `|L|²+|R|²`) et comptée
  comme **un seul contributeur** (le maître). La partenaire (`linkedPartner`) est **exclue**
  des sommes de groupe, du NOM et de l'override (`wp = 0`) et reçoit le **gain d'automix
  identique** au maître (elle suit son `GainSmoother`, échantillon par échantillon) → gain
  L = R, image stéréo préservée (plus de wobble / repli mono). Pan dur (maître L, partenaire R).
- **Denoise** : `VoiceDenoiser::processSampleStereo` — UN SEUL masque de gain calculé sur
  l'énergie combinée `|L|²+|R|²`, appliqué identiquement à L et R → image stéréo préservée,
  pas de pompage L/R.
- **Gate + Comp** : `ChannelDynamics::processStereoSample` — détection commune sur
  `max(|L|,|R|)`, un seul gain appliqué aux deux.
- **EQ** : la voie partenaire hérite des paramètres EQ de la maître (miroir poussé par le
  Processor) → coefficients identiques. L'EQ étant linéaire, des paramètres identiques
  suffisent à préserver l'image.

Le traitement stéréo lié impose un découpage en passes dans le bloc (1a trim+EQ par voie,
1b denoise mono ou paire, 1c gate/comp + détection mono ou paire), car une paire a besoin
des deux voies au même instant. L'ordre per-sample est préservé.

## Cycle de vie audio

- **`prepareToPlay(sampleRate, blockSize)`** → `ConsoleEngine::prepare(sr, maxBlock,
  numChannels)` : prépare chaque sous-module (LevelDetector, GainSmoother, biquads,
  VoiceDenoiser, ChannelDynamics), pré-dimensionne les scratch master et reset l'état
  complet. **Toute allocation vit ici, jamais dans processBlock** (CLAUDE.md §1.1). Le
  Processor pré-alloue aussi `m_chanPtrs` (tableau de pointeurs canaux) et le buffer du
  FIFO spectre.
- **`processBlock`** (RT-safe : zéro alloc / lock / I/O / exception) :
  1. `ScopedNoDenormals` ;
  2. pousse les paramètres au moteur (stores scalaires, `setTimes` à détection de
     changement, group mute/override, EQ par voie sur changement) ;
  3. remplit `m_chanPtrs` avec les `getWritePointer` du buffer, garde les nullptr ;
  4. `m_engine.processBlock(..., mixL, mixR)` (boucles bornées ≤ 64 × numSamples ; écrit les
     sorties par-voie in-place ET le mix stéréo panné dans le scratch `m_mixScratchL/R`) ;
  5. publie les **mirrors atomiques** de visualisation (stores relaxed) ;
  6. pousse les échantillons de la voie analysée dans le **FIFO spectre lock-free** ;
  7. **routage de sortie** selon `mixOut` : en **MIX**, recopie le mix stéréo sur les sorties
     1/2 et met à zéro les autres ; en **STEMS**, laisse les sorties par-voie in-place.
- **`releaseResources`** : libération hors temps réel.

### Latence

Zéro latence par défaut. Le voice de-noise est **désactivé globalement par défaut**. Quand
le moteur denoise global est activé (`dnEnable`), le chemin de chaque voie traverse le
STFT : la latence `VoiceDenoiser::kLatencySamples` (= 1024 échantillons) est alors déclarée
à l'hôte par le Processor (`setLatencySamples`). C'est un lookahead opt-in conforme à
CLAUDE.md §1.2.

## Couche plugin (JUCE) — `source/console/`

- `ConsoleAudioProcessor` détient l'APVTS et **une** instance `ConsoleEngine`.
- `ConsoleParameterIDs.h` centralise tous les IDs ; les params par canal sont générés via
  `chParam(ch, "suffix")` → `"ch<N>_<suffix>"`, les globaux en `constexpr`.
- `ConsoleParameterLayout.cpp` construit le layout APVTS (helpers `freqRangeHz` log,
  `qRange`, `timeRangeMs`).
- **Pointeurs de paramètres cachés** (`std::atomic<float>*`) mis en cache en prepare → pas
  de lookup string en RT.
- **Bus** : entrée « Channels » (1..64) → sortie « Channels » (même compte). **Pas de bus
  master séparé.** Mode de sortie piloté par le paramètre global `mixOut` :
  - **MIX (défaut)** : le Processor somme lui-même les voies (mix stéréo automixé panné) et
    l'écrit sur les **sorties 1/2** ; les autres sorties sont mises à zéro → routing trivial
    (1/2 → master) dans n'importe quel hôte.
  - **STEMS** : sorties **par-voie in-place** (N → N) ; c'est l'hôte qui somme.
  `isBusesLayoutSupported` exige `mainIn == mainOut ∈ [1,64]`, sans sidechain ni bus master
  (les layouts incohérents sont rejetés à juste titre). Note : REAPER n'envoie nativement que
  1/2 au master → le mode MIX est la voie propre pour obtenir le mix partout.
- `getStateInformation` / `setStateInformation` : sérialisation de l'APVTS.

## Couche UI — `source/console/ui/`

- Communication UI ↔ DSP **uniquement** via l'APVTS (attachments) + mirrors atomiques du
  Processor (`getChMeterDb`, `getChAutomixGainDb`, `getGateReductionDb`,
  `getCompReductionDb`, `getDenoiseReductionDb`, `getNomCount`, `getMasterMeterDb`,
  `getAnySolo`) lus par un `Timer` ~30 Hz. Jamais de lock ni de DSP côté UI.
- **Analyseur de spectre** : le Processor pousse en RT les échantillons de la voie
  sélectionnée dans un FIFO **lock-free SPSC** (`juce::AbstractFifo` + buffer pré-alloué) ;
  l'UI les retire hors RT (`pullSpectrumSamples`) et fait sa propre FFT au timer.
- `ConsoleEditor` orchestre les vues : tranches de voies (vue Mixme), `EqEditorComponent`,
  `DynamicsEditorComponent`, `DenoiseEditorComponent` — ces trois dernières agissent sur la
  voie sélectionnée. **Top bar** : `PRESET` · `CLR SOLO` · **`OUT: MIX`/`OUT: STEMS`** (toggle
  attaché à `mixOut`) · onglets [ Mixme | EQ | Gate/Comp | Denoise ] · wordmark `MIXME`.
  **Colonne droite UNIQUE** (globale) empilée : MASTER (boîte haute — fader/mute/double
  vu-mètre dominant) puis MUTE OVERRIDE a/b/c puis sélecteur de LAYERS (banques de 16 voies).
- **Tranche** (`ChannelStripComponent`) : TRIM horizontal au-dessus du MUTE ; l'affichage de
  l'automix se fait sur le FADER via un **repère fantôme** (`GhostMarkerOverlay` : ligne ambrée
  + chevron au niveau réel = fader + gain d'automix) plus une lecture chiffrée « AUTOMIX
  -X.X dB » près du SOLO (« MAN » hors mode Auto). La page Denoise n'a qu'un bouton `ON` par
  voie (le moteur global `dnEnable` = OR des `dnOn`, pas de bouton dédié).

## Décisions à NE PAS reconsidérer sans raison forte

- Format **VST3 only** (pas d'AAX) : zéro friction Avid/iLok/PACE. Pour Pro Tools, héberger
  dans un wrapper AAX tiers (l'automix est interne au plugin, donc indépendant de l'hôte).
- **Gain-sharing synchrone** dans une seule instance : exact, sans atomics ni retard de bloc.
- DSP core **découplé de JUCE** (testabilité headless).
- JUCE + CMake (VST3 SDK embarqué). Dev et debug dans Reaper ; preview UI via la cible
  Standalone (dev uniquement).
