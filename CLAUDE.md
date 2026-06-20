# CLAUDE.md — MixMe

Plugin audio temps réel d'**auto-mixage de volume** au format **VST3** (cible unique),
développé avec **JUCE 7+** et **CMake**. Deux moteurs DSP dans un seul plugin : un mode
« Rider » (riding de volume sur une piste) et un mode « Automix »
(gain-sharing multi-canaux, mixage automatique à gain partagé).

> Format VST3 only par choix : pas de SDK AAX, pas de compte développeur Avid, pas de iLok,
> pas de signature PACE. Pour utiliser MixMe dans Pro Tools (qui ne charge pas de VST), on
> passe par un hôte-wrapper tiers (Blue Cat PatchWork, DDMF Metaplugin, Plugin Buddy) — voir §9.

> Ce fichier est chargé automatiquement par Claude Code. Il fait autorité sur les
> conventions, les commandes de build et les contraintes non négociables. Lis aussi
> `docs/ARCHITECTURE.md` et `docs/DSP_SPEC.md` avant toute tâche DSP ou structurelle.

> ## ⚠️ IMPORTANT — DEUX PLUGINS, ET LE FOCUS ACTUEL = LA CONSOLE
> Ce repo contient **deux** plugins qui partagent le DSP core :
> 1. **MixMe** (cible `MixMe`) — le plugin d'origine **1 instance = 1 piste** décrit dans
>    le reste de ce fichier (Rider + Automix). Validé, NE PAS CASSER.
> 2. **MixMeConsole** (cible `MixMeConsole`) — **NOUVEAU**, une **console d'automixage
>    multi-canal (jusqu'à 64 voies)** + **EQ pro 6 étages** + analyseur de spectre + **gate +
>    compresseur** + **voice de-noise STFT** par canal.
>    **C'est le développement en cours.** Sources : `source/console/` et `source/dsp/ConsoleEngine`.
>
> 👉 **AVANT toute tâche sur la console, LIS `docs/CONSOLE.md`** : il décrit l'architecture
> complète (`ConsoleEngine` synchrone, EQ 6 étages, gate/comp, voice de-noise, params ~2956, UI,
> build, état d'avancement et ce qui reste à faire). Les §2/§5/§6 ci-dessous décrivent le plugin
> MixMe d'origine, PAS la console.
>
> ## ⚠️ RÈGLE IP (NON NÉGOCIABLE)
> Jamais de noms de marques/produits tiers dans le code/tests/docs/UI : **Dugan, Dan Dugan,
> Dugan Speech, Waves, Vocal Rider** sont INTERDITS (déjà purgés). Utiliser des termes
> génériques (gain-sharing, mixage automatique à gain partagé, volume riding). Notre produit
> = MixMe / MixMeConsole. (`SpeechGate` = générique, conservé.)

---

## 1. Contraintes NON NÉGOCIABLES

Ces règles priment sur toute autre considération. Ne jamais les violer même si une tâche
semble plus simple en les ignorant.

### 1.1 Temps réel (audio thread)
- **AUCUNE allocation mémoire** dans `processBlock()` ni dans aucun code appelé depuis
  l'audio thread (pas de `new`, `malloc`, `std::vector::push_back` qui réalloue,
  `std::string`, `std::function` capturant par valeur lourde, etc.).
- **AUCUN lock** (`std::mutex`, etc.) dans l'audio thread. Communication thread → audio
  via `std::atomic` ou structures lock-free uniquement.
- **AUCUNE I/O** (fichier, log, réseau) dans l'audio thread.
- Pré-allouer tous les buffers dans `prepareToPlay()`. `processBlock()` ne fait que
  lire/écrire dans des buffers déjà dimensionnés.
- Pas d'exceptions levées depuis l'audio thread.

### 1.2 Latence
- Objectif : **zéro latence** par défaut (riding sans lookahead). `getLatencySamples()`
  retourne 0 sauf si un lookahead optionnel est explicitement activé par l'utilisateur.
- Si un lookahead est implémenté, il doit déclarer sa latence à l'hôte via
  `setLatencySamples()` et être désactivable.

### 1.3 Conformité VST3
- Le plugin doit valider `pluginval --strictness-level 10` sans erreur (voir §3).
- Catégorie VST3 : `Fx|Dynamics`. Codes/uid stables entre versions (ne pas régénérer le
  GUID à chaque build, sinon les sessions perdent l'instance).
- Tester chargement/déchargement, sauvegarde/restauration d'état, automation des paramètres.

---

## 2. Architecture en une page

```
                ┌─────────────────────────────────────────┐
                │  PluginProcessor (JUCE AudioProcessor)    │
                │  - APVTS (paramètres + automation)        │
                │  - layout de bus (main + sidechain)       │
                │  - processBlock() : route vers le moteur  │
                └───────────────┬───────────────────────────┘
                                │
              ┌─────────────────┴──────────────────┐
              ▼                                    ▼
   ┌────────────────────┐               ┌────────────────────────┐
   │  RiderEngine        │               │  AutomixEngine          │
   │  (1 piste)          │               │  (gain-sharing)         │
   │  - LevelDetector    │               │  - LevelDetector        │
   │  - SpeechGate       │               │  - lit/écrit AutomixBus │
   │  - target → gain    │               │  - gi = Li − Σ (en dB)  │
   │  - GainSmoother      │               │  - GainSmoother         │
   └─────────┬───────────┘               └───────────┬─────────────┘
             │                                        │
             ▼                                        ▼
        ┌─────────────────────────────────────────────────┐
        │  DSP CORE (C++ pur, host-agnostic, testable)      │
        │  LevelDetector · GainSmoother · SpeechGate ·      │
        │  AutomixBus (registre inter-instances lock-free)  │
        └───────────────────────────────────────────────────┘
```

Le **DSP core** ne dépend PAS de JUCE (sauf éventuellement `juce_dsp` pour les maths) et
est couvert par des tests unitaires headless. La couche plugin (Processor/Editor) est la
seule à connaître JUCE et l'hôte.

Note Automix : la communication inter-instances passe par `AutomixBus`, **interne au
plugin**, pas par l'hôte. Donc le gain-sharing fonctionne identiquement que MixMe tourne en
VST3 natif (Reaper, vMix...) ou hébergé dans un wrapper dans Pro Tools. Seule condition :
chaque micro sur une instance MixMe distincte, même `groupId`.

Détail complet dans `docs/ARCHITECTURE.md`. Spécification des algorithmes dans
`docs/DSP_SPEC.md`.

---

## 3. Build

Build system = **CMake + JUCE** (récupéré via `FetchContent` ou submodule). Cross-platform
Windows (MSVC, ton MSI Vector) et macOS. Cible unique : **VST3**.

### Configure
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug
```

### Compile
```bash
cmake --build build --config Debug          # Debug
cmake --build build --config Release        # Release
cmake --build build --target MixMe_VST3
```

### Tests
```bash
ctest --test-dir build --output-on-failure
# ou directement le binaire de tests :
./build/tests/dsp_tests
```

### Validation plugin (obligatoire avant de déclarer une tâche terminée)
```bash
pluginval --validate build/.../MixMe.vst3 --strictness-level 10
```

> Développer/déboguer dans **Reaper** (chargement rapide du VST3, scan instantané).

---

## 4. Conventions de code

- **C++20**, RAII partout, pas de pointeurs nus propriétaires (`std::unique_ptr`).
- Namespace racine : `mixme::`. DSP core dans `mixme::dsp`.
- Nommage : `PascalCase` pour types/fichiers, `camelCase` pour méthodes/variables,
  `kPascalCase` pour constantes, `m_`/membre selon le style JUCE existant — rester
  cohérent avec le fichier en cours.
- Un type = un fichier `.h`/`.cpp` (sauf petits helpers).
- Paramètres exposés via **`AudioProcessorValueTreeState` (APVTS)** uniquement. Tout
  paramètre automatisable (notamment le gain « Rider Fader ») passe par l'APVTS pour que
  l'hôte puisse l'écrire/lire en automation.
- Unités explicites dans les noms : `gainDb`, `levelLinear`, `attackMs`, `thresholdDbFS`.
- Commentaires en français OK, mais le code (identifiants) en anglais.
- Pas de magie : toute constante DSP (time constants, defaults) est nommée et commentée
  avec sa justification, idéalement sourcée depuis `docs/DSP_SPEC.md`.

---

## 5. Paramètres du plugin (référence rapide)

Voir `docs/DSP_SPEC.md` pour les plages exactes et le comportement. Résumé :

| Paramètre        | Mode      | Plage           | Défaut   | Rôle |
|------------------|-----------|-----------------|----------|------|
| `mode`           | global    | Rider / Automix | Rider    | sélecteur de moteur |
| `target`         | Rider     | -42..0 dBFS     | -21      | niveau cible |
| `riderGain`      | Rider     | -12..+12 dB     | 0        | gain appliqué (AUTOMATISABLE) |
| `sensitivity`    | Rider     | -12..+12 dB     | 0        | seuil de détection voix vs bruit |
| `attackMs`       | both      | 1..300 ms       | ~30      | vitesse de montée du fader |
| `releaseMs`      | both      | 50..2000 ms     | ~250     | vitesse de descente |
| `rangeMin`       | Rider     | -12..0 dB       | -12      | atténuation max |
| `rangeMax`       | Rider     | 0..+12 dB       | +12      | gain max |
| `idleDb`         | Rider     | -12..+12 dB     | 0        | repos quand pas de voix |
| `musicSens`      | Rider     | 0..100 %        | 0        | réaction au niveau du sidechain musique |
| `groupId`        | Automix   | 1..8            | 1        | groupe d'automix partagé |
| `weightDb`       | Automix   | -15..+15 db     | 0        | poids relatif du canal |
| `nomLimit`       | Automix   | 1..N            | auto     | nb de micros « ouverts » avant limitation de gain |
| `bypass`         | global    | on/off          | off      | bypass propre (latency-compensated) |

`riderGain` est le seul paramètre que le moteur **écrit lui-même** (le plugin bouge son
propre fader, l'hôte enregistre l'automation). En mode Read, le moteur respecte
l'automation lue.

---

## 6. Layout des bus

- **Main** : mono ou stéréo in → même out.
- **Sidechain** (entrée auxiliaire) :
  - Mode Rider : la musique (submix instrumental) pour `musicSens`.
  - Mode Automix : non utilisé (chaque instance traite son propre micro).
- Déclarer le sidechain via `BusesProperties().withInput("Sidechain", mono/stéréo, false)`
  et vérifier `isBusesLayoutSupported()` (mono→mono, stéréo→stéréo, + sidechain optionnel).

---

## 7. Workflow attendu de Claude Code

1. Lire `docs/ARCHITECTURE.md` + `docs/DSP_SPEC.md` avant d'écrire du DSP.
2. Implémenter/modifier le **DSP core en premier**, avec ses **tests unitaires**, et les
   faire passer (`ctest`) AVANT de toucher à la couche plugin.
3. Pour toute modif de l'audio thread : déléguer une revue à l'agent
   `realtime-safety-reviewer` avant de considérer la tâche terminée.
4. Builder le VST3, valider avec `pluginval --strictness-level 10`.
5. Ne jamais marquer une tâche « terminée » si : les tests échouent, pluginval signale une
   erreur, ou une allocation/lock a été introduite dans l'audio thread.

## 8. Sous-agents disponibles (`.claude/agents/`)

- `dsp-engineer` — algorithmes DSP, real-time safe, le cœur du projet.
- `juce-plugin-engineer` — AudioProcessor, APVTS, bus, conformité VST3.
- `ui-engineer` — éditeur JUCE, vu-mètres, fader animé, LookAndFeel.
- `build-engineer` — CMake, JUCE, cible VST3, cible de tests.
- `audio-test-engineer` — tests unitaires DSP, pluginval, null tests, rendus offline.
- `realtime-safety-reviewer` — audit allocations/locks/UB dans l'audio thread.

## 9. Usage dans Pro Tools (hors scope du code)
Pro Tools ne charge pas de VST. Pour y utiliser MixMe, le charger dans un plugin-hôte AAX
tiers : Blue Cat PatchWork, DDMF Metaplugin, ou Plugin Buddy (gratuit). Avid interdit les
« wrappers » directs mais autorise les hôtes AAX qui chargent des VST. Le mode Automix
fonctionne dans ce cas car `AutomixBus` est interne au plugin (indépendant de l'hôte).

## 10. Licence
JUCE en GPLv3 par défaut. Pour une distribution propriétaire fermée, licence JUCE
commerciale requise (hors scope du code).
