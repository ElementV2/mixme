# Spécification DSP — MixMe

Spécification des algorithmes du **DSP core** de la console MixMe (`source/dsp/`, C++ pur,
headless, testable sans JUCE). Chaque module est RT-safe : aucune allocation / lock / I/O /
exception hors `prepare()` (CLAUDE.md §1.1). Toute constante est nommée et justifiée.

Le DSP core comprend : `LevelDetector`, `GainSmoother`, `Biquad` (EQ), `ChannelDynamics`
(gate + comp), `VoiceDenoiser` (voice de-noise STFT, sur `Fft`), et le moteur multi-canal
`ConsoleEngine` qui les assemble par voie et calcule le gain-sharing synchrone.

## Conventions générales

- `level` est manipulé en **puissance linéaire** en interne, converti en dB pour les seuils.
- Les coefficients de lissage dépendent du `sampleRate` et sont calculés en `prepare()`.
- Réimplémentation indépendante : aucun code tiers. Comportements génériques
  (volume riding, automixage à gain partagé / gain-sharing).

---

## 1. LevelDetector (`LevelDetector.h/.cpp`)

Détecteur de niveau **RMS à fenêtre glissante** suivi d'un lissage exponentiel
attack/release séparé.

```
power  = mean(x[n]^2) sur une fenêtre glissante de windowMs        (RMS)
si power > env : env += attackCoef *(power - env)
sinon          : env += releaseCoef*(power - env)
levelDb = 10*log10(env + kEpsilon)                                 (PUISSANCE -> /10)
```

- **Pourquoi la fenêtre AVANT l'EMA** (bug confirmé) : appliquer directement une EMA
  asymétrique (attack court ≪ release long) sur la puissance instantanée `x[n]²` — qui
  oscille à 2·f0 pour un sinus — biaise l'état stable vers le **pic** (A²) au lieu de la
  moyenne (A²/2), soit ~+2.4..+3 dB au-dessus du vrai RMS. La moyenne mobile de `x²` sur
  plusieurs périodes vaut exactement A²/2 ; nourrir l'EMA avec cette puissance déjà stable
  supprime le biais, tout en conservant le rôle de lissage des transitoires.
- Implémentation : **buffer circulaire** pré-alloué (`prepare`) + somme courante glissante
  (running sum en `double`, anti-dérive) → O(1) par échantillon, zéro alloc hors prepare.
- Constantes : `kDefaultWindowMs = 30`, `kMaxWindowMs = 100` (capacité allouée),
  `kSilenceDb = -300`. Défauts `Params` : attack 5 ms (suit les attaques), release 100 ms
  (niveau soutenu).
- API : `prepare(Params)` / `prepare(double sr)`, `setTimes(atk, rel)`, `setWindowMs`,
  `processSample` / `processBlock`, `getLevelDb()`.

Tests : sinus de niveau connu → convergence vers le RMS théorique (±0.5 dB) ; step up/down
→ temps de montée/descente.

---

## 2. GainSmoother (`GainSmoother.h`)

Lissage de gain **en dB** par filtre un-pôle, coefficients attack/release distincts.

```
si targetDb > currentDb : currentDb += attackCoef *(targetDb - currentDb)
sinon                   : currentDb += releaseCoef*(targetDb - currentDb)
```

- Travaille en domaine perceptif (dB). Lisse UNIQUEMENT le gain d'**automix**.
- Défauts : attack 30 ms (montée du fader), release 250 ms (descente).
- API : `prepare(Params)` / `prepare(double sr)`, `setTimes`, `reset(initialDb=0)`,
  `processSample(targetDb)`, `getCurrentDb()`, `getCurrentGainLinear()` (dB → /20).

Tests : step de gain → temps pour atteindre 63 % == time constant (±tolérance).

### Lissage anti-clic des autres gains (`ConsoleEngine::LinearSmoother`)
Le `GainSmoother` ci-dessus ne couvre que l'automix. Les autres gains de la chaîne
(**trim, fader, pan L/R, master**, et la coupure combinée **mute/solo/groupMute/groupOverride**
qui est un saut 0↔1) sont lissés **par échantillon** par un one-pole **LINÉAIRE** distinct
(`current += coef·(target − current)`) — surtout PAS en dB (un facteur 0 donnerait −∞).
Constantes : ~12 ms (trim/fader/pan/master), ~7 ms (coupures), ~7 ms (crossfade bypass EQ).
« Settle exact » : dès `|current − target| < 1e-7`, on colle à la cible → **sortie bit-exacte
en régime établi** (et pas de traîne dénormale). Amorçage au 1er bloc (`m_primed`) : snap aux
cibles → une config statique posée avant lecture est exacte dès le 1er échantillon ; les rampes
n'apparaissent que sur un changement EN COURS de lecture (le vrai cas « clic »). De-noise : un
crossfade wet/dry par trame à l'(dés)activation + lissage temporel du gain de Wiener par bin.

---

## 3. Conventions dB (`DspTypes.h`)

Seule référence des conversions. La distinction **AMPLITUDE (/20)** vs **PUISSANCE (/10)**
est explicite dans les noms — c'est le piège n°1 : choisir le helper dont le nom correspond
à la grandeur manipulée, ne jamais deviner.

| Grandeur   | dB → linéaire                | linéaire → dB                 |
|------------|------------------------------|-------------------------------|
| amplitude  | `dbToLin(db) = 10^(db/20)`   | `linToDb(x) = 20*log10(x)`    |
| puissance  | `dbToPower(db) = 10^(db/10)` | `powerToDb(p) = 10*log10(p)`  |

- **Implémentation** : ces identités sont calculées via `exp2`/`log2` (changement de base par
  `log2(10) = 3.3219280…`), p.ex. `dbToLin(db) = exp2(db · log2(10)/20)` et
  `linToDb(x) = log2(x)·20/log2(10)`. C'est **exactement** la même fonction mathématique que
  `pow`/`log10` (aucune approximation), mais plus rapide sur le hot path per-sample ×64 voies.
- `kEpsilon = 1e-30f` : plancher ajouté avant tout `log10` (évite `log(0)`). En puissance
  → −300 dB, en amplitude → −600 dB : sous tout signal utile, biais négligeable, résultat
  fini et déterministe sur silence absolu.
- `onePoleCoef(timeMs, sr) = 1 − exp(−1 / (timeMs·0.001·sr))` : coefficient un-pôle pour
  une time constant (état à ~63 % d'un step après `timeMs`). Cas limites `timeMs ≤ 0` ou
  `sr ≤ 0` → coef = 1 (suit immédiatement la cible).

---

## 4. Gain-sharing synchrone (`ConsoleEngine.h/.cpp`)

Toutes les voies étant traitées dans le même bloc/thread, la somme par groupe est calculée
**exactement dans le bloc courant** : aucun registre partagé, aucun atomic, aucun retard
d'un bloc. Formules issues du commentaire de tête de `ConsoleEngine.h`.

Constantes : `kMaxConsoleChannels = 64`, `kNumGroups = 3` (a/b/c → 0/1/2),
`kNoGroup = -1`, `kAutoNomLimit = 1`, `kMuteGainDb = -120`.

### Calcul par groupe g (voies en mode **Auto**, non mutées, du groupe g)

```
channelPower = dbToPower(levelDb_i)            (enveloppe LevelDetector, /10)
wp_i         = channelPower * dbToPower(weightDb_i)      (puissance pondérée)
total_g      = Σ wp_j
sumSq_g      = Σ wp_j²
overrideSum_g= Σ (override ? wp_j : 0)
D            = clamp(overrideSum_g / max(total_g, kEpsilon), 0, 1)
```

Gain linéaire (ratio de **puissance**) par voie :

```
override     : gain_lin = wp_i / max(overrideSum_g + (1-D)*(total_g - overrideSum_g), kEps)
non-override : gain_lin = (wp_i / total_g) * (1 - D)
gainDb       = powerToDb(gain_lin) = 10*log10(gain_lin)
```

**NOM limiting** (Number Of Open Mics) :

```
NOM_eff_g = total_g² / max(sumSq_g, kEpsilon)
si NOM_eff_g > nomLimit : gainDb -= 10*log10(NOM_eff_g / nomLimit)
```

Le `gainDb` (dB de puissance) est lissé par le `GainSmoother` de la voie, puis appliqué au
signal **en amplitude** via `dbToLin` (/20). Distinction /10 vs /20 stricte.

**Propriété préservée** : Σ_i gain_lin_i ≈ 1 (gain système constant) → pas de pumping du
bruit de fond ; un seul micro ouvert garde une ambiance naturelle. Exact dans le bloc
puisque toutes les sommes sont calculées sur place.

### Modes de voie

- **Auto** : gain-sharing automatique (défaut).
- **Man** : gain automix unité (0 dB), voie **exclue** des sommes (`total`, `sumSq`, NOM).
- **Mute** : sortie 0, voie exclue des sommes.

### Paire stéréo liée = UNE seule voix d'automix

Quand une voie active `voiceLink` (param `dnStereoLink`) avec une voisine existante,
ConsoleEngine recalcule à chaque bloc le marqueur runtime `linkedPartner` (appairage glouton
gauche→droite, `c += 2` : maître = la voie en link, partenaire = la suivante). La paire
contribue alors au gain-sharing comme **un seul contributeur** :

- **Énergie combinée** : la puissance pondérée du MAÎTRE utilise l'énergie L+R combinée,
  `wp_master = (dbToPower(lvlL) + dbToPower(lvlR)) · dbToPower(weightDb_master)`.
- **Partenaire exclue** : `linkedPartner == true` → la voie partenaire est **sautée** dans les
  sommes de groupe (`total`, `sumSq`, `overrideSum`) ET dans le NOM (`wp = 0`). Son énergie a
  déjà été comptée dans le maître.
- **Gain identique L/R** : la partenaire reçoit la **même cible de gain automix** que le
  maître et suit le **même `GainSmoother`** (échantillon par échantillon) → gain L = R, image
  stéréo préservée (plus de wobble / repli mono). Pan dur (maître L, partenaire R).

(Le denoise, le gate et le comp de la paire sont également mutualisés — voir §6/§7 — et l'EQ
de la partenaire est un miroir de celui du maître, poussé par le Processor.)

### Masters de groupe

- `setGroupMute(g, on)` : toutes les voies du groupe g se comportent comme mutées →
  exclues des sommes ET sortie 0.
- `setGroupOverride(g, on)` : priorité de **monitoring** (n'affecte pas les sommes). Si au
  moins un groupe est override-actif, toute voie d'un groupe non override-actif est duckée
  à 0 (solo de groupe). Aucun override actif → aucun effet.

Getters : `getAutomixGainDb(ch)`, `getChannelLevelDb(ch)`, `getNomCount(g)` (entier),
`getNomEff(g)` (brut), `getMasterLevelDb()`, `isAnySolo()`.

Tests (`ConsoleEngineTests.cpp`) : 1 voie active → gain ≈ 0 dB ; 2 voies égales → ≈ −3 dB
chacune, somme ≈ 0 dB ; override prioritaire ; NOM limiting ; Σ gain_lin ≈ 1 ; modes
Man/Mute exclus des sommes ; group mute / group override.

---

## 5. EQ 6 étages (`Biquad.h` + `ConsoleEngine`)

Cascade **série** par voie, dans l'ordre : **HPF → LF → LMF → HMF → HF → LPF** (jusqu'à 8
biquads). Appliquée après le trim, avant la détection automix (le signal égalisé est détecté
ET sorti). `eqOn == false` (défaut) → bypass total bit-exact.

Biquads RBJ (Audio EQ Cookbook) en **Transposed Direct Form II** (`Biquad`) : état minimal
(z1, z2), coefficients normalisés (a0 = 1), `processSample` = MAC pur. Formules
implémentées : `setHighpass`, `setLowpass`, `setLowShelf`, `setPeaking`, `setHighShelf`,
`setBypass`, plus `magnitudeDb` (UI uniquement, non RT-safe).

| Étage | Réglages                                   | Type                       |
|-------|--------------------------------------------|----------------------------|
| HPF   | freq + slope (Off / 12 / 24)               | coupe-bas                  |
| LF    | freq + gain + Q + **shelf** (bool)         | cloche **ou** low-shelf    |
| LMF   | freq + gain + Q                            | cloche (peaking)           |
| HMF   | freq + gain + Q                            | cloche (peaking)           |
| HF    | freq + gain + Q + **shelf** (bool)         | cloche **ou** high-shelf   |
| LPF   | freq + slope (Off / 12 / 24)               | coupe-haut                 |

- **Pentes** (`kSlopeOff/12dB/24dB`) : 12 dB/oct = 1 biquad Butterworth 2e ordre
  (`kHpfQ = 0.70710678`) ; 24 dB/oct = 2 biquads en cascade Butterworth 4e ordre
  (`kButterQ4Lo = 0.54119610`, `kButterQ4Hi = 1.30656296`) → réponse maximalement plate.
- **Recalcul des coeffs** : flag `dirty` par voie posé **seulement sur changement réel**
  (un setter no-op n'invalide rien). Recalcul groupé en début de `processBlock` si dirty —
  **jamais par échantillon** (le `sin/cos/sqrt` n'est appelé qu'au changement).
- **Gardes** : fréquences clampées à `]0, 0.95·Nyquist[`, Q > 0 ; `Biquad::normalise`
  retombe sur bypass si `|a0| ~ 0` (anti-NaN/division).
- Setters (signatures exactes, voir `ConsoleEngine.h`) :
  ```cpp
  setEqOn (int ch, bool);
  setEqHpf(int ch, float freq, int slope);                       // 0=Off,1=12,2=24
  setEqLF (int ch, float freq, float gainDb, float q, bool shelf);
  setEqLMF(int ch, float freq, float gainDb, float q);
  setEqHMF(int ch, float freq, float gainDb, float q);
  setEqHF (int ch, float freq, float gainDb, float q, bool shelf);
  setEqLpf(int ch, float freq, int slope);
  ```

---

## 6. ChannelDynamics — gate + compresseur (`ChannelDynamics.h/.cpp`)

Gate (expandeur vers le bas) en série avec un compresseur feed-forward, **en domaine log
(dB)**, d'après la conception de référence de Giannoulis, Massberg & Reiss (« Digital
Dynamic Range Compressor Design », JAES 2012). Insérés après le denoise, avant la détection
automix. Chaque étage se bypasse bit-exact quand OFF (défauts OFF).

Architecture par échantillon (détecteur « decoupled ») :

```
xDb     = 20*log10(|x|)                  (niveau instantané, /20)
gainDb  = gain-computer statique(xDb)    (gate et/ou comp -> gain cible ≤ 0)
gainDb  = lissage attack/release(gainDb) (branche atk si baisse de gain, rel sinon)
y       = x * 10^(gainDb/20)             (+ makeup pour le comp)
```

- **GATE** : seuil, range (atténuation max, bornée `kMaxRangeDb = 80`), ratio (pente
  d'expansion), attack (ouverture) / hold / release (fermeture), **hystérésis** (défaut
  3 dB : fermeture à `seuil − hyst`) + **hold** anti-chattering. Setter :
  `setGate(thresholdDb, rangeDb, ratio, attackMs, holdMs, releaseMs, hysteresisDb)`.
- **COMP** : seuil, ratio, attack, release, **knee** (genou doux, 0 = dur), makeup. Setter :
  `setComp(thresholdDb, ratio, attackMs, releaseMs, kneeDb, makeupDb)`.
- Coefficients un-pôle recalculés uniquement sur changement d'un temps (détection interne).
- **Stéréo lié** : `processStereoSample(l, r)` — un seul gain calculé sur `max(|l|,|r|)`
  appliqué aux deux (pas de pompage L/R).
- Mètres : `getGateReductionDb()`, `getCompReductionDb()` (dB ≥ 0).

Tests (`ChannelDynamicsTests.cpp`) : gain statique du comp, gate ouvert/fermé/hold, makeup,
intégration, anti-pompage stéréo.

---

## 7. VoiceDenoiser — voice de-noise STFT (`VoiceDenoiser.h/.cpp`)

Réduction de bruit **spectrale par STFT**, pensée pour les micros/voix (inspiré du module
Voice De-noise d'iZotope RX) : le bruit est estimé **automatiquement et en continu** (pas
de bouton « Learn »). Inséré après l'EQ, avant le gate.

### STFT / WOLA

- FFT de taille `kN = 1024` (`Fft`, radix-2 itérative DIT, twiddles + bit-reversal
  pré-calculés en prepare → `transform` RT-safe). `kHop = 512` (recouvrement 50 %),
  `kBins = 513` (DC..Nyquist).
- Fenêtre **SINUS** `w(n) = sin(π(n+0.5)/N)` en analyse ET synthèse, overlap 50 % → Σw² = 1
  : **reconstruction parfaite** à gain unité (off → entrée retardée, sans coloration).
- **Latence** = `kLatencySamples = kN = 1024` (≈ 21 ms @48k), vérifiée par test
  (réponse impulsionnelle). Opt-in : le moteur denoise global pilote la latence déclarée à
  l'hôte (CLAUDE.md §1.2).

### Estimation de bruit — MCRA-lite présence-aware (Cohen 2002, simplifié)

Un **minimum glissant** (2 sous-fenêtres `kSubLen = 96`, ≈ 2 s @48k) sert de plancher de
référence. Décision de présence : si la puissance courante d'un bin dépasse
`kPresenceRatio = 2.5` (≈ +4 dB) le plancher suivi, le bin est jugé **présent** et
l'estimation de bruit est **gelée** ; sinon montée lente (`kNoiseUp = 0.02`) / descente
rapide (`kNoiseDown = 0.5`). Lissage du périodogramme `kPsmoothEta = 0.9`.

→ Le contenu **soutenu** (musique évolutive, voyelles tenues) est préservé, contrairement
au pur minimum statistics qui se verrouillait sur tout signal sans creux et coupait le son
au bout de quelques secondes. Aucun apprentissage requis. (NB : un sinus rigoureusement
constant à vie reste légitimement atténué — c'est un denoiser de voix.)

### Gain par bin — Wiener decision-directed + plancher

```
γ[k] = |X[k]|² / N̂[k]                                   (a posteriori SNR)
ξ[k] = α·G_prev²·γ_prev + (1−α)·max(γ−1, 0)             (a priori SNR, decision-directed)
G[k] = max( ξ/(1+ξ), 10^(−reductionDb/20) )            (Wiener + plancher spectral)
```

- A priori SNR par approche **decision-directed** (Ephraim & Malah, 1984) → gain de Wiener
  `ξ/(1+ξ)`, qui supprime le « musical noise ».
- **Plancher spectral** (Berouti) = `reductionDb` → atténuation max bornée
  (`m_gainFloor = 10^(−reductionDb/20)`, `kMaxReductionDb = 48`).
- Params (`setParams`) : `thresholdDb` = sensibilité / oversubtraction
  (`m_overScale = 10^(thresholdDb/10)`), `reductionDb` = plancher, `smoothing` = lissage
  du gain (temporel via α + fréquentiel 3 points).
- Buffers sur le **tas** (`std::vector` alloués en prepare) : zéro alloc RT, et la pile ne
  déborde pas avec 64 voies.

### Stéréo lié

`setLinked(true)` + `processSampleStereo(l, r)` : un seul masque de gain calculé sur
l'énergie combinée `|L|²+|R|²`, appliqué identiquement à L et R → image stéréo préservée,
pas de pompage. Buffers R dédiés (`m_inFifoR…`).

Getters : `getReductionDb()`, `hasProfile()`, `getLatencySamples()`.

Tests (`VoiceDenoiserTests.cpp`) : FFT forward/inverse sur spectres connus ; reconstruction
WOLA = entrée retardée (latence mesurée = 1024) ; bruit auto-estimé atténué ; signal fort
préservé ; stéréo lié → R reste 0.5·L en sortie si 0.5·L en entrée (anti-pompage, denoise
ET gate/comp).

---

## 8. Tests attendus (par module)

Cible headless **`dsp_tests`** (sans JUCE). Fichiers réels (`tests/`) :

- `LevelDetectorTests.cpp` — convergence RMS, temps attack/release, silence.
- `GainSmootherTests.cpp` — time constant (63 %), step.
- `ConsoleEngineTests.cpp` — gain-sharing (1 voie, 2 voies égales, override, NOM,
  Σ gain_lin ≈ 1), modes Man/Mute exclus des sommes, masters de groupe, EQ (à durcir :
  pentes 12 vs 24, LPF, bascule cloche/shelf LF/HF, LMF/HMF distincts), pan equal-power,
  mètres.
- `ChannelDynamicsTests.cpp` — gain statique comp, gate ouvert/fermé/hold, makeup,
  intégration, anti-pompage stéréo.
- `VoiceDenoiserTests.cpp` — FFT, reconstruction WOLA + latence, bruit atténué, signal
  préservé, stéréo lié anti-pompage.
- `StressLongRunTests.cpp` `[stress]` — 5 min de traitement : musique évolutive préservée
  (≈ −2 dB, pas d'effondrement au plancher), aucun NaN/Inf sur entrées pathologiques
  (silence / DC / clip).

## 9. Pièges / notes de précision

- Distinguer amplitude (/20) et puissance (/10) — utiliser le helper nommé de `DspTypes.h`.
- `kEpsilon` partout où l'on prend un `log`.
- Reset complet de l'état en `prepare()` (enveloppes, smoothers, biquads z1/z2, FIFO STFT,
  estimateur de bruit). `ConsoleEngine` dispose en plus d'un filet anti-NaN qui reset l'état
  traitant d'une voie bloquée.
- Tester à plusieurs sample rates (44.1 / 48 / 96 kHz) et tailles de bloc (64 → 1024).
- Coeffs EQ et temps de dynamique recalculés uniquement sur changement, jamais par
  échantillon.
