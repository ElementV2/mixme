# MixMeConsole — état du projet console (à lire en priorité)

> **Ce document fait foi sur le travail « console » et continue toute nouvelle session.**
> Il est volontairement complet : la mémoire locale de Claude (`~/.claude/...`) ne voyage
> PAS d'une machine à l'autre — tout l'état utile est donc consigné ICI, dans le repo.

Dernière mise à jour : 2026-06-20.

---

## 0. Règle de NOMMAGE / PROPRIÉTÉ (IP) — NON NÉGOCIABLE
Ne JAMAIS faire apparaître de noms de produits/marques tiers dans le code, les tests, les
docs ou l'UI. Notre produit = **MixMe / MixMeConsole**. Interdits (déjà purgés du repo) :
**Dugan**, **Dan Dugan**, **Dugan Speech**, **Waves**, **Vocal Rider**. Décrire un
comportement inspiré d'un produit tiers en termes génériques (« gain-sharing », « mixage
automatique à gain partagé », « volume riding sur la voix »…). Vérif : `grep -rin
"dugan\|vocal rider\|waves" source tests docs` doit être vide (hors URLs wavescdn).
`SpeechGate` est notre composant générique de détection de voix (≠ produit) — conservé.

---

## 1. Il y a DEUX plugins dans ce repo

| Plugin | Cible CMake | Code VST3 | Description |
|---|---|---|---|
| **MixMe** | `MixMe` (VST3) | `Mxme`/`Mxm1` | Plugin d'origine **1 instance = 1 piste** : modes Rider (volume riding) + Automix (gain-sharing inter-instances via `AutomixBus`). Validé, 99 tests + pluginval s10. **NE PAS CASSER.** Sources : `source/plugin/`, `source/ui/`. |
| **MixMeConsole** | `MixMeConsole` (VST3 + **Standalone** dev) | `Mxme`/`Mxc1` | **NOUVEAU** : console d'automixage **multi-canal (jusqu'à 64)** type table de mixage. C'est le focus actuel. Sources : `source/console/`. |

Les deux partagent le **DSP core** (`source/dsp/*.cpp`). Le single-canal `MixMe` reste
intact ; tout le développement récent porte sur **MixMeConsole**.

---

## 2. Pourquoi une console + décision d'architecture clé
L'utilisateur veut une console multi-canal (réf. visuelle = une table de mixage broadcast,
notre identité MIXME). Décision validée : **plugin VST3 multi-canal jusqu'à 64 canaux
(layers de 16)**, « le plus complet possible » (automix + mixer + EQ pro + …).

**Insight d'archi central** : dans un plugin multi-canal, **tous les canaux sont traités
dans le même `processBlock`, sur le même thread**. Donc PAS besoin du bus lock-free
inter-instances (`AutomixBus`) : le gain-sharing par groupe se calcule **synchrone et exact
dans le bloc**, sans atomics ni « retard d'un bloc ». → c'est `ConsoleEngine` (≠
`AutomixEngine` qui, lui, reste pour le plugin single-canal et utilise `AutomixBus`).

---

## 3. DSP — `ConsoleEngine` (source/dsp/ConsoleEngine.h/.cpp)
Moteur **multi-canal synchrone**, headless (C-pur, sans JUCE), réutilise `LevelDetector`,
`GainSmoother`, `Biquad`, `DspTypes`. Constantes : `kMaxConsoleChannels = 64`,
`kNumGroups = 3` (groupes a/b/c → 0/1/2), `kNoGroup = -1`. `enum ChannelMode {Auto,Man,Mute}`.

### Par canal (std::array<Channel,64>, pré-alloué) :
trim · mode (Auto/Man/Mute) · group (a/b/c ou aucun) · weightDb · override · faderDb ·
pan (equal-power) · mute · solo · un EQ 6 étages (voir §4) · un LevelDetector + un GainSmoother.

### Gain-sharing synchrone (par groupe, exact)
Pour chaque groupe g, sur les canaux **Auto** non-mutés du groupe : `total = Σ wp`,
`sumSq = Σ wp²`, `overrideSum = Σ wp (si override)`, `NOM_eff = total²/sumSq`. Gain par
canal = formule éprouvée (reprise de `AutomixEngine`) avec override + NOM limiting.
Conventions : puissance `/10`, amplitude `/20`, gardes `kEpsilon`. Man = unité hors calcul,
Mute = silence hors calcul.

### Masters de groupe (panneau MUTE OVERRIDE)
- `setGroupMute(g,bool)` : coupe tous les canaux du groupe **et** les exclut des sommes.
- `setGroupOverride(g,bool)` : si au moins un groupe override actif, les canaux des groupes
  NON-override sont duckés à 0 (façon « solo de groupe »). N'affecte pas les sommes.

### Solo / master
soloFactor (hard 0/1), master stéréo (pan equal-power, masterGain, masterMute), mètres.

### Signature de traitement (C-pure, headless)
```cpp
void processBlock(float* const* channelData, int numCh, int numSamples,
                  float* masterL, float* masterR) noexcept; // in/out in-place par canal
```
Getters UI (lus par le Processor pour les mirrors) : `getAutomixGainDb(ch)`,
`getChannelLevelDb(ch)`, `getNomCount(group)`, `getMasterLevelDb()`, `isAnySolo()`,
`getNumChannels()`.

RT-safe : zéro alloc/lock/IO en process, boucles bornées (≤64×nSamples), audité CONFORME.

---

## 4. EQ PRO par canal (6 étages) — `Biquad.h` + ConsoleEngine
Cascade en série (si `eqOn`) : **HPF → LF → LMF → HMF → HF → LPF**, jusqu'à 8 biquads/canal.
Biquads RBJ (TDF-II) dans `source/dsp/Biquad.h` (`setHighpass/setLowpass/setPeaking/
setLowShelf/setHighShelf/magnitudeDb`). 24 dB/oct = 2 sections Butterworth (Q 0.5412, 1.3066).

| Étage | Réglages | Type |
|---|---|---|
| HPF | freq + slope (Off/12/24) | coupe-bas |
| LF | freq + gain + Q + **shelf** (bool) | cloche **ou** low-shelf |
| LMF | freq + gain + Q | cloche |
| HMF | freq + gain + Q | cloche |
| HF | freq + gain + Q + **shelf** (bool) | cloche **ou** high-shelf |
| LPF | freq + slope (Off/12/24) | coupe-haut |

Setters (signatures EXACTES) :
```cpp
setEqOn (int ch, bool);
setEqHpf(int ch, float freq, int slope);                       // slope 0=Off,1=12,2=24
setEqLF (int ch, float freq, float gainDb, float q, bool shelf);
setEqLMF(int ch, float freq, float gainDb, float q);
setEqHMF(int ch, float freq, float gainDb, float q);
setEqHF (int ch, float freq, float gainDb, float q, bool shelf);
setEqLpf(int ch, float freq, int slope);
```
Recalcul des coeffs **seulement sur changement** (flag dirty, 1×/bloc, jamais per-sample).
`eqOn=false` = bypass exact. Gardes Nyquist/Q/a0. EQ appliqué **après trim, avant détection
automix** (le signal égalisé est détecté ET sorti).

### Analyseur de spectre (voie sélectionnée)
FIFO **lock-free SPSC** dans `ConsoleProcessor` : `m_specFifo` (juce::AbstractFifo) +
`m_specBuf` pré-alloué. En RT, `pushSpectrumSamples` copie les échantillons de la voie
`m_analyzerChannel`. UI : `setAnalyzerChannel(int)` / `pullSpectrumSamples(float*,int)`,
puis FFT 2048 (Hann, overlap 50%, lissée) côté `EqEditorComponent` (au timer, pas en paint).

---

## 5. Couche plugin — `source/console/`
- `ConsoleParameterIDs.h` — IDs centralisés. Params par canal via `chParam(ch,"suffix")` →
  `"ch<N>_<suffix>"`. Globaux en `constexpr` (namespace `mixme::console::params`).
- `ConsoleParameterLayout.h/.cpp` — construit l'APVTS (helpers `freqRangeHz` log, `qRange`).
- `ConsoleProcessor.h/.cpp` — `ConsoleAudioProcessor` : APVTS + une instance `ConsoleEngine`,
  bus, routage, state, mirrors atomiques de visu, FIFO spectre.

### Paramètres (~1803 au total = 11 globaux + 28/canal × 64)
- **Globaux (11)** : `masterGain`, `masterMute`, `automixOn` (param conservé mais SANS bouton
  UI — voir §6), `attackMs`, `releaseMs`, `groupMuteA/B/C`, `groupOverrideA/B/C`.
- **Par canal (28)** : mix de base (9) = `trim`, `mode` (Choice Auto/Man/Mute),
  `group` (Choice None/A/B/C), `weight`, `override`, `fader`, `pan`, `mute`, `solo` ;
  EQ (19) = `eqOn`, `eqHpfFreq`, `eqHpfSlope` (Choice Off/12/24), `eqLfFreq/eqLfGain/eqLfQ/
  eqLfShelf`, `eqLmfFreq/Gain/Q`, `eqHmfFreq/Gain/Q`, `eqHfFreq/Gain/Q/eqHfShelf`,
  `eqLpfFreq`, `eqLpfSlope`. Gains EQ bornés ±18 dB (moteur clampe ±24). Fréquences en skew log.

### Bus
Entrée « Channels » (1..64), sortie « Channels » (autant), sortie « Master » stéréo
OPTIONNELLE. `isBusesLayoutSupported` : mainIn==mainOut en compte ∈[1,64], master désactivé
ou stéréo. (pluginval émet un WARNING bénin « Enabling all buses failed » — c'est normal, on
rejette à juste titre les layouts incohérents.)

### processBlock (RT-safe)
`ScopedNoDenormals`, pousse tous les params au moteur (stores scalaires + setTimes à
détection de changement + group mute/override + EQ par canal), garde nullptr canaux, appelle
`m_engine.processBlock(...)`, publie les mirrors de visu (atomics relaxed), pousse le FIFO
spectre. Mirrors : `getChMeterDb(ch)`, `getChAutomixGainDb(ch)`, `getNomCount(g)`,
`getMasterMeterDb()`, `getAnySolo()`, `getConsoleNumChannels()`.

---

## 6. UI — `source/console/ui/`
- `ConsoleLookAndFeel.h/.cpp` — thème broadcast sombre (vert/rouge/orange, **aucun blanc**),
  vu-mètres dégradés, sliders « boule » (`componentID "eqslider"`), styles boutons.
- `ChannelStripComponent.h/.cpp` — une tranche, attachée aux params d'un canal (rebind au
  changement de layer). Clic en-tête → sélectionne la voie (callback `onSelect`).
- `EqEditorComponent.h/.cpp` — vue Dyn/EQ : courbe (somme des magnitudes biquad) + 6 nœuds
  boules draggables (HPF bleu / LF vert / LMF lime / HMF orange / HF rouge / LPF violet ;
  drag freq/gain, molette=Q, double-clic HPF/LPF=pente) + bande de sliders 6 étages (toggles
  cloche/shelf, combos pente) + **analyseur de spectre** derrière la courbe.
- `ConsoleEditor.h/.cpp` — éditeur principal + Timer 30 Hz (lit les mirrors, jamais de DSP/lock).

### Disposition ACTUELLE (après simplification demandée par l'utilisateur)
- **Top bar** : `PRESET` (cosmétique) · `CLR SOLO` (fonctionnel) · toggle **[ Mixme | Dyn/EQ ]**
  (bascule de vue) · wordmark `MIXME`. (Supprimés : TALK, onglets Mixer/Channel/Show/Patch/
  Setup, sélecteur de canal, horloge.)
- **PAS de panneau gauche** (supprimé : MIXME AUTOMIX ON/OFF, USER, MUTES). Les 16 tranches
  s'étalent jusqu'au master.
- **Zone centrale** : 16 `ChannelStripComponent` (vue Mixme) OU `EqEditorComponent` (vue Dyn/EQ).
- **Master** : fader (`masterGain`) + MUTE (`masterMute`) + double vu-mètre.
- **Panneau droit** : **MUTE OVERRIDE a/b/c** (pastille groupe + M rouge/O orange, attachés à
  `groupMuteA/B/C` / `groupOverrideA/B/C`) + **LAYERS** (CH 1-16 / 17-32 / 33-48 / 49-64
  uniquement — switch de banque).

Maquette de design de référence (HTML interactif, à jour de l'intention) :
`design/mixme-console.html` (à ouvrir dans un navigateur).

---

## 7. Build / test / preview
pluginval.exe est **committé À LA RACINE du repo** (`./pluginval.exe`, Windows x64) → présent
juste après le clone, aucune récupération manuelle. (GPLv3 Tracktion, redistribution OK.)

```bash
cmake -B build                                              # configure (FetchContent JUCE 7.0.12)
cmake --build build --config Debug --target MixMeConsole    # VST3 + Standalone(dev)
cmake --build build --config Debug --target dsp_tests       # tests
ctest --test-dir build -C Debug                             # 141 tests (doivent être verts)
"./pluginval.exe" --strictness-level 10 --validate "build/MixMeConsole_artefacts/Debug/VST3/MixMeConsole.vst3"
```

### Prévisualiser l'UI (Standalone DEV — pas une cible de distribution)
La cible `MixMeConsole` a le format **Standalone** ajouté UNIQUEMENT pour voir l'UI dans une
fenêtre (`FORMATS VST3 Standalone` dans CMakeLists). Exe :
`build/MixMeConsole_artefacts/Debug/Standalone/MixMeConsole.exe`.
⚠️ **PIÈGE** : si le standalone est **ouvert**, Windows **verrouille le .exe** → le build ne
le met PAS à jour (il reste périmé). **Toujours tuer le process AVANT de rebuild** :
`powershell -Command "Get-Process MixMeConsole -EA SilentlyContinue | Stop-Process -Force"`.

---

## 8. État d'avancement (console)
**FAIT et validé** (141 tests dsp_tests verts, RT CONFORME à chaque couche, pluginval s10 SUCCESS) :
- Ph1 `ConsoleEngine` (multi-canal synchrone) · Ph2 plugin `MixMeConsole` (bus, params, state) ·
  Ph3 UI (LookAndFeel, strips, éditeur, layers, mirrors) ·
  Ph4a masters de groupe (MUTE OVERRIDE a/b/c) ·
  Ph4b EQ PRO 6 étages + analyseur de spectre + UI Dyn/EQ ·
  Simplification UI (top bar, suppression panneau gauche, panneau droit).

**À FAIRE (suite Phase 4) :**
- **Tests EQ rigoureux** pour les nouveaux étages (les ~7 tests EQ existants ont été ADAPTÉS
  pour compiler, pas durcis : à compléter — pentes 12 vs 24, LPF, bascule cloche/shelf LF/HF,
  LMF/HMF distincts).
- **reset `m_specFifo`** dans `ConsoleProcessor::prepareToPlay` (cosmétique, signalé par l'audit RT).
- **Mute-groups (MUTES M1-8)** — assignation de voies à des groupes de mute (params + DSP + UI).
- **Aux sends + bus aux** (monitoring/effets).
- **Routing / Patch**.
- Cosmétiques restants éventuels.

**Décisions produit à connaître :**
- `automixOn` : param conservé dans l'APVTS mais SANS bouton UI (l'utilisateur préfère
  bypasser le VST). L'automix est donc toujours actif côté UI.
- Q du Mid/bandes réglé à la **molette** sur le nœud ; pentes HPF/LPF au **double-clic** sur le nœud.

---

## 9. Workflow de dev (rappel, cf. CLAUDE.md §7)
DSP d'abord + tests headless (`ctest`) → revue `realtime-safety-reviewer` pour tout code
audio thread → build → `pluginval --strictness-level 10` SUCCESS. Ne jamais déclarer
« terminé » si tests rouges / pluginval en erreur / alloc-lock introduit en RT. Respecter
strictement les contraintes RT de CLAUDE.md §1 et la règle IP (§0 ici).
