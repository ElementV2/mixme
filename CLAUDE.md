# CLAUDE.md — MixMe

**Console d'automixage multi-canal** temps réel au format **VST3** (cible unique),
développée avec **JUCE 7+** et **CMake**. UN seul plugin traite jusqu'à **64 voies** dans la
même instance : **gain-sharing synchrone** par groupes (a/b/c), **EQ pro 6 étages**,
**gate + compresseur** et **voice de-noise STFT**, par canal. Tout le traitement multi-canal
vit dans un seul `processBlock` (moteur `ConsoleEngine`).

> Format VST3 only par choix : pas de SDK AAX, pas de compte développeur Avid, pas de iLok,
> pas de signature PACE. Pour utiliser MixMe dans Pro Tools (qui ne charge pas de VST), on
> passe par un hôte-wrapper tiers (Blue Cat PatchWork, DDMF Metaplugin, Plugin Buddy) — voir §9.

> Ce fichier est chargé automatiquement par Claude Code. Il fait autorité sur les
> conventions, les commandes de build et les contraintes non négociables. Lis aussi
> `docs/ARCHITECTURE.md` et `docs/DSP_SPEC.md` avant toute tâche DSP ou structurelle.

> ## ⚠️ IMPORTANT — UN SEUL PLUGIN : LA CONSOLE
> Ce repo contient **un seul** plugin, **MixMe** (cible CMake `MixMe`) : la **console
> d'automixage multi-canal** (jusqu'à 64 voies) + EQ pro 6 étages + gate/comp + voice de-noise
> STFT par canal. Sources : `source/dsp/` (DSP core) + `source/console/` (plugin + UI).
>
> Un ancien plugin single-canal (1 instance = 1 piste, modes Rider + Automix inter-instances
> via `AutomixBus`) a existé puis a été **supprimé** ; il n'en reste aucune trace dans le code.
>
> 👉 **AVANT toute tâche, LIS `docs/CONSOLE.md`** : il décrit l'architecture complète
> (`ConsoleEngine` synchrone, EQ 6 étages, gate/comp, voice de-noise, params, UI, build, état
> d'avancement et ce qui reste à faire). Les §2/§5/§6 ci-dessous résument l'essentiel.
>
> ## ⚠️ RÈGLE IP (NON NÉGOCIABLE)
> Jamais de noms de marques/produits tiers dans le code/tests/docs/UI : **Dugan, Dan Dugan,
> Dugan Speech, Waves, Vocal Rider** sont INTERDITS (déjà purgés). Utiliser des termes
> génériques (gain-sharing, mixage automatique à gain partagé, volume riding). Notre produit
> = MixMe.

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
        ┌────────────────────────────────────────────────────────┐
        │  ConsoleAudioProcessor (JUCE AudioProcessor)            │
        │  - APVTS (~3021 params : 13 globaux + 47/canal × 64)    │
        │  - bus : Channels in (1..64) → Channels out (même cpt)  │
        │  - sortie MIX (déf) : somme stéréo automixée sur 1/2 ;  │
        │    STEMS : par-voie in-place (N→N). PAS de bus master.  │
        │  - processBlock() : pousse les params, appelle le moteur│
        │  - mirrors atomiques + FIFO spectre lock-free → UI      │
        └───────────────────────────┬────────────────────────────┘
                                     │  channelData[ch] (in/out in-place)
                                     │  + scratch MIX stéréo (mixL/mixR)
                                     ▼
        ┌────────────────────────────────────────────────────────┐
        │  ConsoleEngine  (multi-canal synchrone, MÊME bloc)      │
        │  Par voie : trim → EQ(6 étages) → de-noise → gate → comp│
        │             → détection automix → fader → pan → master  │
        │  Gain-sharing par groupe a/b/c calculé EXACT dans le    │
        │  bloc (Σ wp, NOM limiting, override) — pas d'atomics.    │
        │  Écrit aussi le MIX stéréo panné (scratch) → mètre +    │
        │  sorties 1/2 en mode MIX.                                │
        └───────────────────────────┬────────────────────────────┘
                                     ▼
        ┌────────────────────────────────────────────────────────┐
        │  DSP CORE (C++ pur, host-agnostic, testable headless)   │
        │  LevelDetector · GainSmoother · Biquad · ChannelDynamics│
        │  · VoiceDenoiser (Fft) · DspTypes                       │
        └────────────────────────────────────────────────────────┘
```

Le **DSP core** ne dépend PAS de JUCE (sauf `juce_dsp` pour les maths) et est couvert par
des tests unitaires headless. La couche plugin/UI (`source/console/`) est la seule à
connaître JUCE et l'hôte.

Point clé : **toutes les voies sont traitées dans le même `processBlock`, sur le même
thread**. La somme par groupe du gain-sharing est donc calculée **synchrone et exacte dans
le bloc courant** — pas de bus inter-instances, pas d'atomics, pas de retard d'un bloc.

Détail complet dans `docs/ARCHITECTURE.md` et `docs/CONSOLE.md`. Spécification des
algorithmes dans `docs/DSP_SPEC.md`.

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

### Distribution
Runtime MSVC **statique** (aucune dépendance au VC++ Redistributable — ne pas revenir à /MD).
Installateur Inno Setup (`installer/MixMe.iss`, `AppId` STABLE), livrables via
`scripts/package.ps1` → `dist/`, vérification de MAJ dans le plugin (`source/console/update/`).
**PAS de CI GitHub** (aucun crédit Actions — ne pas en recréer) : tests, pluginval et
publication se font en local avec `scripts/release.ps1` (tag `vX.Y.Z` = `project(MixMe VERSION ...)`).
Procédure complète : `docs/RELEASE.md`.

---

## 4. Conventions de code

- **C++20**, RAII partout, pas de pointeurs nus propriétaires (`std::unique_ptr`).
- Namespace racine : `mixme::`. DSP core dans `mixme::dsp`.
- Nommage : `PascalCase` pour types/fichiers, `camelCase` pour méthodes/variables,
  `kPascalCase` pour constantes, `m_`/membre selon le style JUCE existant — rester
  cohérent avec le fichier en cours.
- Un type = un fichier `.h`/`.cpp` (sauf petits helpers).
- Paramètres exposés via **`AudioProcessorValueTreeState` (APVTS)** uniquement. Tout
  paramètre automatisable (faders, EQ, gate/comp, de-noise, masters de groupe) passe par
  l'APVTS pour que l'hôte puisse l'écrire/lire en automation.
- Unités explicites dans les noms : `gainDb`, `levelLinear`, `attackMs`, `thresholdDbFS`.
- Commentaires en français OK, mais le code (identifiants) en anglais.
- Pas de magie : toute constante DSP (time constants, defaults) est nommée et commentée
  avec sa justification, idéalement sourcée depuis `docs/DSP_SPEC.md`.

---

## 5. Paramètres du plugin (référence rapide)

~3021 paramètres APVTS = **13 globaux + 47 par canal × 64**. Détail exhaustif (IDs, plages,
défauts) dans `docs/CONSOLE.md §5`. Résumé des familles :

| Famille            | Portée   | Exemples / plages                                         |
|--------------------|----------|-----------------------------------------------------------|
| Globaux (13)       | global   | `masterGain`, `masterMute`, `mixOut` (sortie MIX 1/2 vs STEMS, déf MIX), `automixOn`, `attackMs`, `releaseMs`, `groupMuteA/B/C`, `groupOverrideA/B/C`, `dnEnable` (moteur de-noise global → latence) |
| Mix par canal (9)  | canal    | `trim`, `mode` (Auto/Man/Mute), `group` (None/A/B/C), `weight` (-15..+15 dB), `override`, `fader`, `pan`, `mute`, `solo` |
| EQ par canal (19)  | canal    | `eqOn`, HPF freq+slope (Off/12/24), LF/LMF/HMF/HF freq+gain+Q (+shelf LF/HF), LPF freq+slope |
| Gate par canal (7) | canal    | `gateOn`, `gateThresh`, `gateRange`, `gateRatio`, `gateAttack`, `gateHold`, `gateRelease` |
| Comp par canal (7) | canal    | `compOn`, `compThresh`, `compRatio`, `compAttack`, `compRelease`, `compKnee`, `compMakeup` |
| De-noise canal (5) | canal    | `dnOn`, `dnThreshold`, `dnReduction`, `dnSmoothing`, `dnStereoLink` (appaire avec la voie suivante, masque commun) |

Le moteur **écrit lui-même** le gain d'automix lissé par voie (le plugin bouge ses faders
d'automix), publié vers l'UI via des mirrors atomiques ; ce n'est pas un paramètre
automatisable de l'hôte (l'automix est calculé en interne, pas écrit dans l'APVTS).

---

## 6. Layout des bus

- **Entrée « Channels »** : 1..64 voies (chaque voie = un signal mono à automixer).
- **Sortie « Channels »** : autant de voies que l'entrée. **Pas de bus master séparé** : le
  bus de sortie est le même que l'entrée (même compte). Deux modes pilotés par le paramètre
  global `mixOut` :
  - **MIX (défaut, `mixOut == true`)** : le plugin **somme lui-même** toutes les voies en un
    **mix stéréo automixé (panné)** et l'écrit sur les **sorties 1/2** ; les autres sorties
    sont mises à zéro. → on route 1/2 → master dans n'importe quel hôte (Pro Tools, REAPER,
    Cubase). Trivial.
  - **STEMS (`mixOut == false`)** : sorties **par-voie en place** (N entrées → N sorties),
    pour récupérer les pistes séparées ; c'est alors l'hôte qui somme.
- Le gain/mute **MASTER** (fader MASTER de l'UI, `masterGain`/`masterMute`) s'applique aux
  sorties par-voie (donc au mix). Le vu-mètre master est un niveau de référence calculé en
  interne (scratch), toujours actif.
- Note cross-host : le parent/master send de REAPER n'envoie nativement que les canaux 1/2
  (pas de downmix multicanal) → le **mode MIX** est la façon propre d'obtenir le mix partout ;
  en STEMS il faut que l'hôte somme (ex. plugin de downmix).
- `isBusesLayoutSupported()` : `mainIn == mainOut` (compte ∈ [1, 64]). Pas de sidechain,
  pas de bus master.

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
« wrappers » directs mais autorise les hôtes AAX qui chargent des VST. L'automix fonctionne
dans ce cas sans condition : toute la console (toutes les voies + le gain-sharing par groupe)
vit dans une seule instance, indépendamment de l'hôte.

## 10. Licence
MixMe est publié sous **GPLv3** (`LICENSE` à la racine, embarqué dans l'installateur et le ZIP),
imposé par JUCE en édition open source. Pour une distribution propriétaire fermée, licence JUCE
commerciale requise (hors scope du code).
