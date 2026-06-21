# MixMe — Console d'automixage multi-canal (à lire en priorité)

> **Ce document fait foi sur le travail « console » et continue toute nouvelle session.**
> Il est volontairement complet : la mémoire locale de Claude (`~/.claude/...`) ne voyage
> PAS d'une machine à l'autre — tout l'état utile est donc consigné ICI, dans le repo.

Dernière mise à jour : 2026-06-21 (refonte UI : colonne droite UNIQUE empilée
MASTER/OVERRIDE/LAYERS ; page Denoise = graphe d'atténuation défilant ; Gate/Comp ON ambre +
valeurs propres. Audit qualité pro + corrections : P1 anti-clic (lissage par échantillon
trim/fader/pan/master + rampe mute/solo + crossfade EQ/de-noise), P2 perf (exp2/log2, skip EQ
0 dB), P3 robustesse (reset FIFO spectre, mirror atomique nb voies, reclamp sélection).
Antérieur : sortie MIX/STEMS `mixOut` ; LINK = une voix d'automix gain L=R ; 13 globaux).

---

## 0. Règle de NOMMAGE / PROPRIÉTÉ (IP) — NON NÉGOCIABLE
Ne JAMAIS faire apparaître de noms de produits/marques tiers dans le code, les tests, les
docs ou l'UI. Notre produit = **MixMe**. Interdits (déjà purgés du repo) :
**Dugan**, **Dan Dugan**, **Dugan Speech**, **Waves**, **Vocal Rider**. Décrire un
comportement inspiré d'un produit tiers en termes génériques (« gain-sharing », « mixage
automatique à gain partagé », « volume riding sur la voix »…). Vérif : `grep -rin
"dugan\|vocal rider\|waves" source tests docs` doit être vide (hors URLs wavescdn).

---

## 1. Un seul plugin : MixMe (console multi-canal)

| Plugin | Cible CMake | Code VST3 | Description |
|---|---|---|---|
| **MixMe** | `MixMe` (VST3 + **Standalone** dev) | `Mxme`/`Mxc1` | Console d'automixage **multi-canal (jusqu'à 64 voies)** type table de mixage broadcast : gain-sharing synchrone par groupes a/b/c + EQ pro 6 étages + gate/comp + voice de-noise STFT, par canal. Sources : `source/dsp/` (core) + `source/console/` (plugin + UI). |

> Historique : un ancien plugin single-canal (`MixMe`, 1 instance = 1 piste, modes Rider +
> Automix inter-instances via `AutomixBus`) a existé puis a été **supprimé**. Tout son code
> (`source/plugin/`, `source/ui/`, `RiderEngine`, `AutomixEngine`, `AutomixBus`, `SpeechGate`)
> et ses tests ont été retirés du repo. Le nom « MixMe » désigne désormais UNIQUEMENT la console.

Le DSP core conservé (`source/dsp/`) : `DspTypes`, `Biquad`, `Fft`, `LevelDetector`,
`GainSmoother`, `ConsoleEngine`, `ChannelDynamics`, `VoiceDenoiser`.

---

## 2. Pourquoi une console + décision d'architecture clé
L'utilisateur veut une console multi-canal (réf. visuelle = une table de mixage broadcast,
notre identité MIXME). Décision validée : **plugin VST3 multi-canal jusqu'à 64 canaux
(layers de 16)**, « le plus complet possible » (automix + mixer + EQ pro + …).

**Insight d'archi central** : dans un plugin multi-canal, **tous les canaux sont traités
dans le même `processBlock`, sur le même thread**. Donc PAS besoin d'un bus lock-free
inter-instances : le gain-sharing par groupe se calcule **synchrone et exact dans le bloc**,
sans atomics ni « retard d'un bloc ». → c'est `ConsoleEngine`. (L'ancien plugin single-canal
réglait ce problème via un bus inter-instances `AutomixBus` ; supprimé avec ce plugin.)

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
canal = formule de gain-sharing éprouvée avec override + NOM limiting.
Conventions : puissance `/10`, amplitude `/20`, gardes `kEpsilon`. Man = unité hors calcul,
Mute = silence hors calcul.

### Masters de groupe (panneau MUTE OVERRIDE)
- `setGroupMute(g,bool)` : coupe tous les canaux du groupe **et** les exclut des sommes.
- `setGroupOverride(g,bool)` : si au moins un groupe override actif, les canaux des groupes
  NON-override sont duckés à 0 (façon « solo de groupe »). N'affecte pas les sommes.

### Solo / master / sortie MIX vs STEMS
soloFactor (hard 0/1). Le moteur calcule TOUJOURS le **mix global** (somme pannée
equal-power des voies, `masterGain`/`masterMute` appliqués) dans un scratch interne
(`m_masterScratchL/R`, alloué en prepare). Ce mix alimente :
- le **vu-mètre master** (`getMasterLevelDb`), calculé EN PERMANENCE et suivant le
  fader/mute master ;
- en **mode MIX**, les **sorties 1/2** du bus principal (voir routage ci-dessous).

Le master gain/mute s'applique aussi **aux sorties par-voie** (donc au mix comme aux stems).
**Il n'y a PAS de bus de sortie « Master » séparé** : le bus de sortie est le bus « Channels »
lui-même (même compte que l'entrée). Le routage final est piloté par le paramètre global
`mixOut` (côté `ConsoleProcessor`) :
- **MIX (défaut)** : le Processor recopie le mix stéréo sur les sorties 1/2 et met à zéro les
  autres sorties → on route 1/2 → master dans n'importe quel hôte.
- **STEMS** : on laisse les sorties par-voie traitées in-place (N → N), l'hôte somme.

Note cross-host : le parent/master send de REAPER n'envoie nativement que 1/2 (pas de downmix
multicanal) → le mode MIX est la façon propre d'obtenir le mix partout.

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

## 4bis. GATE + COMPRESSEUR (PHASE 4c) + VOICE DE-NOISE (PHASE 4d) par canal

Traitements de dynamique/nettoyage par voie, headless et RT-safe, insérés dans la
cascade APRÈS l'EQ et AVANT la détection automix :

```
trim → EQ → VOICE DE-NOISE → GATE → COMP → [détection automix] → fader → pan → master
```

Le signal traité est celui détecté par l'automix ET sorti. Le gate et le comp se
bypassent au bit près quand ils sont OFF (défauts OFF). Le voice de-noise est
DÉSACTIVÉ globalement par défaut (0 latence).

### `ChannelDynamics` (`source/dsp/ChannelDynamics.h/.cpp`) — gate + comp
Feed-forward en **domaine log (dB)**, d'après la conception de référence de
Giannoulis, Massberg & Reiss (« Digital Dynamic Range Compressor Design », JAES
2012) : niveau instantané `20·log10(|x|)` → gain-computer statique → lissage
attack/release du GAIN (détecteur « decoupled »).
- **GATE** = expandeur vers le bas : seuil, range (atténuation max), ratio (pente),
  attack/hold/release, **hystérésis** 3 dB fixe (anti-chattering) + **hold**.
- **COMP** = soft-knee : seuil, ratio, attack, release, knee, makeup gain.
- Getters mètres : `getGateReductionDb()`, `getCompReductionDb()` (dB ≥ 0).

### `VoiceDenoiser` (`source/dsp/VoiceDenoiser.h/.cpp`) — voice de-noise STFT
Réduction de bruit **spectrale par STFT**, inspirée du module **Voice De-noise**
d'iZotope RX (≠ Spectral De-noise de post-prod) : pensée pour les MICROS/VOIX, le
bruit est estimé **automatiquement et en continu** (PAS de « Learn »).
- **STFT** : FFT 1024 (`Fft.h`, radix-2 headless), fenêtre SINUS analyse+synthèse,
  recouvrement 50 % → WOLA à **reconstruction parfaite** (off = entrée retardée,
  sans coloration). Latence = `kLatencySamples` (= 1024 ≈ 21 ms @48k), vérifiée par
  test (réponse impulsionnelle).
- **Estimation de bruit aveugle PRÉSENCE-AWARE** : MCRA-lite (Minimum Controlled
  Recursive Averaging, Cohen 2002, simplifié). Un minimum glissant (2 sous-fenêtres,
  ~2 s) sert de PLANCHER de référence ; si la puissance courante d'un bin est bien
  au-dessus (`> kPresenceRatio`), le signal est jugé PRÉSENT et l'estimation de bruit
  est **gelée** (montée lente/descente rapide sinon, seed = 0). → ça ne « mange » PAS
  le contenu soutenu (musique évolutive, voyelles tenues), contrairement au pur
  minimum statistics qui se verrouillait sur tout signal sans creux et coupait le son
  au bout de quelques secondes. Aucun apprentissage requis. (NB : un sinus
  rigoureusement CONSTANT à vie reste légitimement atténué — c'est un denoiser de voix.)
- **Gain par bin** : a priori SNR par approche DECISION-DIRECTED (Ephraim & Malah,
  1984) → gain de Wiener `ξ/(1+ξ)` (anti « musical noise »), borné par un plancher
  spectral (Berouti) = `Reduction` dB. `Threshold` = sensibilité (oversubtraction),
  `Smoothing` = lissage du gain (temporel via α + fréquentiel 3 points).
- Buffers sur le **tas** (`std::vector` alloués en prepare) : zéro alloc RT, et
  ConsoleEngine (64 voies) ne déborde pas la pile.
- **STÉRÉO LIÉ** (`setLinked`/`processSampleStereo`) : traite une PAIRE L/R avec UN
  SEUL masque de gain calculé sur l'énergie combinée `|L|²+|R|²` et appliqué
  identiquement aux deux → image stéréo préservée, **plus de pompage L/R** (le
  défaut du denoise per-canal naïf). Buffers R dédiés (`m_inFifoR…`).
- Getters : `getReductionDb()`, `hasProfile()`, `getLatencySamples()`.

### STÉRÉO LIÉ (`LINK`) — une PAIRE = UNE voix d'automix (+ denoise/gate/comp/EQ)
Un seul toggle par voie (`dnStereoLink`/`ConsoleEngine::setVoiceLink`) apparie la voie
MAÎTRE (gauche) avec la SUIVANTE (partenaire = droite ; appairage glouton gauche→droite,
`c += 2`). La paire se comporte comme **UNE SEULE voix d'automix** ET partage tout le
traitement L/R :
- **Automix** : l'énergie est **combinée** L+R (somme des puissances `|L|²+|R|²`) et comptée
  comme **un seul contributeur** (celui du maître, pondéré par son `weightDb`). La voie
  PARTENAIRE est **EXCLUE** des sommes de groupe, du NOM et de l'override (`linkedPartner`,
  `wp = 0`). Le gain d'automix est **IDENTIQUE sur L et R** : la partenaire suit le
  `GainSmoother` du maître échantillon par échantillon → image stéréo **préservée** (plus de
  wobble / repli mono). Pan dur (maître = full L, partenaire = full R).
- **Denoise** : masque de gain commun calculé sur `|L|²+|R|²` (ci-dessus).
- **Gate + Comp** : `ChannelDynamics::processStereoSample` — détection commune sur
  `max(|L|,|R|)`, un seul gain appliqué aux deux (pas de pompage de la dynamique).
- **EQ** : la voie partenaire hérite des paramètres EQ de la voie maître (miroir
  poussé par le Processor) → coefficients identiques L/R. L'EQ étant linéaire, des
  paramètres identiques suffisent à préserver l'image.
- **Affichage** : tranche fusionnée « CH n/n+1 » ; le vu-mètre maître affiche
  `max(niveau maître, niveau partenaire)`.

> **Cascade en 3 passes** (ConsoleEngine Étape 1) : 1a trim+EQ (par voie, EQ partenaire
> miroir), 1b denoise (mono OU paire liée), 1c gate/comp + détection automix (mono OU
> paire liée). Le découpage est nécessaire car le traitement stéréo a besoin des DEUX
> canaux d'une paire en même temps. Ordre per-sample préservé.

### Intégration `ConsoleEngine`
Membres `VoiceDenoiser voice` + `ChannelDynamics dynamics` par `Channel`. Le voice
de-noise est activé GLOBALEMENT (`setDenoiseEnabled`, drive la latence). Setters
délégués : `setGateOn/setGate`, `setCompOn/setComp`, `setVoiceOn/setVoiceParams`.
Mètres : `getGateReductionDb(ch)`, `getCompReductionDb(ch)`, `getDenoiseReductionDb(ch)`,
`getDenoiseLatencySamples()`.

### Tests
`tests/ChannelDynamicsTests.cpp` (gain statique comp, gate ouvert/fermé/hold,
makeup, intégration) + `tests/VoiceDenoiserTests.cpp` (FFT forward/inverse +
spectres connus ; reconstruction WOLA = entrée retardée, latence mesurée = 1024 ;
bruit auto-estimé atténué ; signal fort préservé ; **stéréo lié : R reste 0.5·L en
sortie si 0.5·L en entrée → anti-pompage prouvé, pour le denoise ET le gate/comp**).
+ `tests/StressLongRunTests.cpp` [stress] : 5 min de traitement — **musique évolutive
PRÉSERVÉE** (≈−2 dB, ≠ effondrement au plancher de l'ancien estimateur), pas de NaN/Inf
sur entrées pathologiques (silence/DC/clip). `dsp_tests` 100 % vert (162 cas).

---

## 5. Couche plugin — `source/console/`
- `ConsoleParameterIDs.h` — IDs centralisés. Params par canal via `chParam(ch,"suffix")` →
  `"ch<N>_<suffix>"`. Globaux en `constexpr` (namespace `mixme::console::params`).
- `ConsoleParameterLayout.h/.cpp` — construit l'APVTS (helpers `freqRangeHz` log, `qRange`).
- `ConsoleProcessor.h/.cpp` — `ConsoleAudioProcessor` : APVTS + une instance `ConsoleEngine`,
  bus, routage, state, mirrors atomiques de visu, FIFO spectre.

### Paramètres (~3021 au total = 13 globaux + 47/canal × 64)
- **Globaux (13)** : `masterGain`, `masterMute`, `automixOn` (param conservé mais SANS bouton
  UI — voir §6), `attackMs`, `releaseMs`, `groupMuteA/B/C`, `groupOverrideA/B/C`,
  `dnEnable` (moteur voice de-noise global → latence, déf OFF ; pousse à `true` par OR des
  `dnOn` de toutes les voies — plus de bouton dédié, voir §6), **`mixOut`** (Bool, déf `true`
  = mode MIX : somme stéréo automixée sur sorties 1/2 ; `false` = STEMS par-voie, voir §3/Bus).
- **Par canal (47)** : mix de base (9) = `trim`, `mode` (Choice Auto/Man/Mute),
  `group` (Choice None/A/B/C), `weight`, `override`, `fader`, `pan`, `mute`, `solo` ;
  EQ (19) = `eqOn`, `eqHpfFreq`, `eqHpfSlope` (Choice Off/12/24), `eqLfFreq/eqLfGain/eqLfQ/
  eqLfShelf`, `eqLmfFreq/Gain/Q`, `eqHmfFreq/Gain/Q`, `eqHfFreq/Gain/Q/eqHfShelf`,
  `eqLpfFreq`, `eqLpfSlope` ;
  GATE (7) = `gateOn`, `gateThresh`, `gateRange`, `gateRatio`, `gateAttack`, `gateHold`,
  `gateRelease` ; COMP (7) = `compOn`, `compThresh`, `compRatio`, `compAttack`,
  `compRelease`, `compKnee`, `compMakeup` ; VOICE DE-NOISE (5) = `dnOn`, `dnThreshold`,
  `dnReduction`, `dnSmoothing`, `dnStereoLink` (appaire la voie avec ch+1, masque commun).
  Gains EQ bornés ±18 dB (moteur clampe ±24). Fréquences en skew log.

### Bus (MIX / STEMS, pas de bus master)
Entrée « Channels » (1..64), sortie « Channels » (même compte). **Pas de bus master séparé.**
Le routage est piloté par le paramètre global `mixOut` :
- **MIX (défaut)** : le Processor somme lui-même les voies (le moteur écrit le mix stéréo
  panné dans son scratch) et le recopie sur les **sorties 1/2** ; les autres sorties sont
  mises à zéro → routing trivial (1/2 → master) dans n'importe quel hôte.
- **STEMS** : sorties **par-voie en place** (N → N) ; c'est l'hôte qui somme.

Le gain/mute master (fader MASTER de l'UI) est appliqué aux sorties par-voie (donc au mix) ;
le vu-mètre master est calculé en interne (scratch) comme référence, toujours actif.
`isBusesLayoutSupported` : mainIn==mainOut, compte ∈[1,64]. Pas de sidechain. (pluginval émet
un WARNING bénin « Enabling all buses failed » — c'est normal, on rejette à juste titre les
layouts incohérents.) Note cross-host : REAPER n'envoie nativement que 1/2 au master (pas de
downmix multicanal) → le mode MIX est la voie propre pour obtenir le mix partout.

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
  changement de layer). Clic en-tête → sélectionne la voie (callback `onSelect`). Bouton
  **LINK** (param `dnStereoLink`) = stéréo lié avec la voie suivante ; `setMergedPair(bool)`
  fusionne l'affichage (nom « CH n/n+1 », pan masqué).
  - **Ordre vertical** : en-tête « CH N » → pastille groupe + `OVR` → `AUTO`/`LINK` → knob PAN
    + label « C » → **TRIM (slider HORIZONTAL + valeur dB)** → `MUTE` → valeur fader + niveau
    de sortie live → **FADER** → label **AUTOMIX** → `SOLO`. Le TRIM est désormais HORIZONTAL
    et placé juste au-dessus de MUTE (avant : vertical, tout en haut).
  - **Affichage automix** : le petit vu-mètre d'automix du haut a été SUPPRIMÉ. À la place,
    sur le FADER, un **repère fantôme** (`GhostMarkerOverlay` : ligne ambrée + chevron) montre
    le niveau RÉEL = fader + gain d'automix (le fader ne bouge pas ; le repère descend quand
    l'automix baisse la voie), et une lecture chiffrée **« AUTOMIX -X.X dB »** s'affiche
    près du SOLO (« MAN » en mode Man/Mute). Visible seulement en mode Auto. Le vu-mètre d'une
    tranche maître fusionnée affiche `max(maître, partenaire)`.
  - **Perf sélection** : un clic sur l'en-tête ne reconstruit plus les éditeurs invisibles
    (les vues EQ/Gate-Comp/Denoise se resynchronisent à leur affichage dans `switchMode`).
- **Fusion stéréo** (ConsoleEditor) : une voie maître LINK occupe 2 emplacements (tranche
  double largeur), sa partenaire est masquée ; le Processor recopie sur la partenaire l'EQ +
  tous les réglages de mix de la maître et panoramise la paire en dur L/R. Re-layout
  automatique au timer quand un LINK change (`channelLinkOn` / `m_lastLinkMask`).
- `EqEditorComponent.h/.cpp` — vue Dyn/EQ : courbe (somme des magnitudes biquad) + 6 nœuds
  boules draggables (HPF bleu / LF vert / LMF lime / HMF orange / HF rouge / LPF violet ;
  drag freq/gain, molette=Q, double-clic HPF/LPF=pente) + bande de sliders 6 étages (toggles
  cloche/shelf, combos pente) + **analyseur de spectre** derrière la courbe.
- `ConsoleEditor.h/.cpp` — éditeur principal + Timer 30 Hz (lit les mirrors, jamais de DSP/lock).

### Disposition ACTUELLE (après simplification demandée par l'utilisateur)
- **Top bar** : `PRESET` (cosmétique) · `CLR SOLO` (fonctionnel) · **`OUT: MIX` / `OUT: STEMS`**
  (toggle attaché à `mixOut` ; texte selon l'état) · onglets de vue
  **[ Mixme | EQ | Gate/Comp | Denoise ]** · wordmark `MIXME` (à droite, hauteur calée car
  `getLabelFont` cale la police sur la hauteur du label).
- **PAS de panneau gauche** (supprimé : MIXME AUTOMIX ON/OFF, USER, MUTES). Les 16 tranches
  s'étalent jusqu'à la **colonne droite**.
- **Zone centrale** : 16 `ChannelStripComponent` (vue Mixme) OU `EqEditorComponent` (vue EQ)
  OU `DynamicsEditorComponent` (vue Gate/Comp) OU `DenoiseEditorComponent` (vue Denoise).
  Les vues EQ/Gate-Comp/Denoise agissent sur la VOIE SÉLECTIONNÉE (clic en-tête de tranche).
  - `DynamicsEditorComponent` : 2 sections (GATE / COMP), knobs attachés APVTS, courbe de
    transfert du compresseur + vu-mètres de réduction de gain (mirrors `getGateReductionDb`/
    `getCompReductionDb`).
  - `DenoiseEditorComponent` : VOICE DE-NOISE. Un seul bouton **`ON` par voie** (param `dnOn`)
    + knobs Threshold/Reduction/Smoothing + **graphe d'ATTÉNUATION défilant** (historique de la
    réduction de gain dans le temps, alimenté par le mirror `getDenoiseReductionDb`, style
    Waves NS1 / Acon DeNoise ; remplace l'ancien pavé de texte). **Plus de bouton `ENGINE ON/OFF`
    global** : le bouton `ON` par
    voie pilote aussi le moteur global → `dnEnable` = OR de tous les `dnOn` des voies (le param
    `dnEnable` existe toujours et déclare la latence, mais n'a plus de bouton dédié). Le LINK
    stéréo (`dnStereoLink`) est sur la TRANCHE (page Mixme), pas ici. Estimation auto → pas de
    Learn.
- **Colonne droite UNIQUE** (globale, toujours visible quel que soit le mode), empilée en
  3 boîtes arrondies de haut en bas :
  - **MASTER** (boîte HAUTE — prend tout le reste après les deux boîtes fixes du bas, donc
    fader/vu-mètre dominant) : valeur de fader (`masterGain`) + niveau live + MUTE (`masterMute`)
    + double vu-mètre stéréo avec fader intégré.
  - **MUTE OVERRIDE a/b/c** (pastille groupe + M rouge / O orange, attachés à
    `groupMuteA/B/C` / `groupOverrideA/B/C`).
  - **LAYERS** (CH 1-16 / 17-32 / 33-48 / 49-64 — switch de banque).
  (Avant : master en colonne séparée + panneau droit séparé ; fusionnés en une seule colonne.)

Maquette de design de référence (HTML interactif, à jour de l'intention) :
`design/mixme-console.html` (à ouvrir dans un navigateur).

---

## 7. Build / test / preview
pluginval.exe est **committé À LA RACINE du repo** (`./pluginval.exe`, Windows x64) → présent
juste après le clone, aucune récupération manuelle. (GPLv3 Tracktion, redistribution OK.)

```bash
cmake -B build                                        # configure (FetchContent JUCE 7.0.12)
cmake --build build --config Debug --target MixMe     # VST3 + Standalone(dev)
cmake --build build --config Debug --target dsp_tests # tests
ctest --test-dir build -C Debug                       # binaire dsp_tests (doit être vert)
"./pluginval.exe" --strictness-level 10 --validate "build/MixMe_artefacts/Debug/VST3/MixMe.vst3"
```

### Prévisualiser l'UI (Standalone DEV — pas une cible de distribution)
La cible `MixMe` a le format **Standalone** ajouté UNIQUEMENT pour voir l'UI dans une
fenêtre (`FORMATS VST3 Standalone` dans CMakeLists). Exe :
`build/MixMe_artefacts/Debug/Standalone/MixMe.exe`.
⚠️ **PIÈGE** : si le standalone est **ouvert**, Windows **verrouille le .exe** → le build ne
le met PAS à jour (il reste périmé). **Toujours tuer le process AVANT de rebuild** :
`powershell -Command "Get-Process MixMe -EA SilentlyContinue | Stop-Process -Force"`.

---

## 8. État d'avancement (console)
**FAIT et validé** (dsp_tests verts : 94 cas Catch2 / ~170 k assertions, RT CONFORME à chaque
couche, pluginval s10 SUCCESS) :
- Ph1 `ConsoleEngine` (multi-canal synchrone) · Ph2 plugin `MixMe` (bus, params, state) ·
  Ph3 UI (LookAndFeel, strips, éditeur, layers, mirrors) ·
  Ph4a masters de groupe (MUTE OVERRIDE a/b/c) ·
  Ph4b EQ PRO 6 étages + analyseur de spectre + UI Dyn/EQ ·
  Ph4c GATE + COMP (`ChannelDynamics`) + onglet UI Gate/Comp (voir §4bis) ·
  Ph4d VOICE DE-NOISE STFT (`VoiceDenoiser` : estimateur MCRA-lite présence-aware +
  Wiener decision-directed, `Fft.h`) + onglet UI Denoise. **Le denoise multibande « Live »
  initial a été REMPLACÉ par le voice de-noise** (l'ancien `ChannelDenoiser` supprimé) ·
  **STÉRÉO LIÉ (bouton `LINK` sur la tranche)** : la paire = UNE voix d'automix (énergie L+R
  combinée, partenaire exclue des sommes/NOM, gain identique L/R) + denoise + gate/comp
  (détection commune) + EQ (miroir) cohérents L/R → plus de pompage ni de wobble stéréo ·
  **Fix « le son coupe sur de la musique »** : l'estimateur ne verrouille plus sur le contenu
  soutenu (voir §4bis) · **Sortie MIX/STEMS** (`mixOut`) : mode MIX par défaut (mix stéréo
  automixé sur 1/2) ou STEMS par-voie · **Page Denoise** : bouton ENGINE global supprimé (le
  `ON` par voie pilote `dnEnable` = OR des `dnOn`) · **Tranche** : trim horizontal + repère
  fantôme automix + lecture « AUTOMIX -X.X dB » · Simplification UI (top bar avec bouton OUT,
  suppression panneau gauche, panneau droit).
- **Refonte UI** : colonne droite UNIQUE empilée (MASTER haut / OVERRIDE / LAYERS) ; page
  Denoise = graphe d'atténuation défilant (plus de pavé de texte) ; Gate/Comp pilule ON ambre +
  valeurs propres (`stringFromValue` sur les params continus ratio/attack/hold/release) ;
  sélection de tranche fiable (labels transparents à la souris + clic sur tout le corps).
- **Audit qualité pro multi-agents + corrections** (P1/P2/P3, validés ctest + RT-review +
  pluginval s10) :
  - **P1 anti-clic** : lissage par échantillon (one-pole linéaire) de trim/fader/pan/master +
    rampe mute/solo/groupOverride + crossfade bypass EQ et toggle de-noise + lissage temporel
    du gain de Wiener. Exactitude bit-exacte en régime établi (settle + amorçage 1er bloc).
  - **P2 perf** : `dbToLin`/`linToDb` via `exp2`/`log2` (équivalents exacts, hot path ×64) ;
    skip des bandes EQ à 0 dB (bit-exact transparent) ; mètre de-noise = 1 `log10`/trame.
  - **P3 robustesse** : `reset m_specFifo` en `prepareToPlay` ; nb de voies publié via
    `std::atomic<int>` mirror (fin data race UI/prepare) ; reclamp sélection si l'hôte réduit
    les voies ; `jassert`/bornes du scratch master (défense API headless).

**À FAIRE (suite Phase 4) :**
- **Tests EQ rigoureux** pour les nouveaux étages (les ~7 tests EQ existants ont été ADAPTÉS
  pour compiler, pas durcis : à compléter — pentes 12 vs 24, LPF, bascule cloche/shelf LF/HF,
  LMF/HMF distincts).
- **Optimisations différées de l'audit** : FFT de-noise en SIMD (radix-2 scalaire actuel) ;
  court-circuit du DSP des voies inaudibles (écarté tel quel : risque sur les sommes de
  gain-sharing en mode solo).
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
