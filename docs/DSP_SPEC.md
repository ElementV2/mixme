# Spécification DSP — MixMe

Spécification des deux moteurs. Les comportements de référence sont basés sur le
fonctionnement public du volume riding sur la voix (mode Rider) et d'un algorithme de gain-sharing
(mixage automatique à gain partagé, mode Automix). C'est une réimplémentation indépendante, pas une copie de code.

Conventions :
- `level` est exprimé en **puissance linéaire** en interne, converti en dBFS pour les seuils.
- `dbToLin(x) = 10^(x/20)` (amplitude) — attention : pour la **puissance**, utiliser
  `10^(x/10)`. Être explicite partout (helpers dans `DspTypes.h`).
- Tous les coefficients de lissage sont calculés en fonction du `sampleRate` dans
  `prepare()`.

---

## 1. LevelDetector

Estime le niveau courant du signal. Approche : détecteur RMS à fenêtre glissante avec
lissage exponentiel séparé attack/release, ou suivi de loudness type peak-RMS hybride.

```
power = mean(x[n]^2) sur la fenêtre   (ou moyenne mobile exponentielle)
si power > envelope : envelope += attackCoef * (power - envelope)
sinon               : envelope += releaseCoef * (power - envelope)
levelDb = 10 * log10(envelope + epsilon)
```

- `attackCoef = 1 - exp(-1 / (attackMs * 0.001 * sampleRate))`, idem release.
- `epsilon` pour éviter log(0).
- Paramétrable : fenêtre RMS (par défaut ~20–50 ms), attack/release.
- **Pas d'allocation** : buffer de fenêtre pré-alloué en `prepare()` si fenêtre explicite.

Tests : signal sinus de niveau connu → `levelDb` doit converger vers la valeur RMS
théorique (±0.5 dB). Step up/down → vérifier les temps de montée/descente.

---

## 2. SpeechGate (détection voix vs bruit / respirations)

But : ne **rider** que quand il y a réellement de la voix, ignorer le noise floor, le spill
et les respirations (sinon le fader remonte le bruit entre les phrases). Référence : la
sensibilité de volume riding *différencie le contenu vocal du noise floor, du spill et de
l'ambiance, et identifie le début et la fin des mots*. Plage de sensibilité publique :
`-12..+12 dB`, défaut 0 ; en composant Live, un contrôle "Spill" `-12..-48 dBFS`.

Implémentation pragmatique (sans ML) :
- Seuil adaptatif relatif au noise floor estimé : `threshold = noiseFloorDb + sensitivity`.
- Estimer le noise floor par un suivi lent du minimum (release très long).
- État `Ride` si `levelDb > threshold` avec hystérésis (évite le chattering),
  sinon `Idle`.
- Anti-respiration : exiger une durée minimale d'activité (`holdMs`) et/ou un critère
  spectral simple (les respirations ont peu d'énergie basse-fréquence et une enveloppe
  douce) — version v1 : durée + hystérésis suffisent, le spectral est une amélioration v2.
- Sortie : booléen `isVoice` + un facteur `confidence` 0..1 pour adoucir les transitions.

Tests : bruit blanc faible seul → `Idle`. Voix au-dessus du seuil → `Ride`. Burst court
type respiration sous `holdMs` → reste `Idle`.

---

## 3. RiderEngine (mode mono de volume riding)

Comportement de référence (public) :
- **Target** : niveau de référence, plage `-42..0 dBFS`, défaut `-21`. Le gain riding est
  relatif au target.
- **Range** : limite le gain appliqué, `±12 dB` (12 dB d'atténuation / 12 dB de gain max).
- **Idle** : valeur où le fader se repose quand aucune voix n'est détectée.
- **Attack** : règle la vitesse de détection et de déplacement du fader.
- **Music sensitivity** : via le sidechain, fait monter la voix quand la musique monte
  (ex. refrain plus fort → voix relevée).
- **Zéro latence**, pas de pré-scan.

Algorithme par bloc (ou par échantillon avec lissage) :
```
levelDb       = LevelDetector(input)
voice         = SpeechGate(input, levelDb)
musicDb       = LevelDetector(sidechain)        # si musicSens > 0
effectiveTgt  = target + musicSens01 * (musicDb - musicRefDb)   # le target suit la musique
if voice:
    rawGainDb = effectiveTgt - levelDb
else:
    rawGainDb = idleDb                            # repos, pas de riding sur le bruit
targetGainDb  = clamp(rawGainDb, rangeMin, rangeMax)
riderGainDb   = GainSmoother(targetGainDb)        # lissage attack/release
apply gain dbToLin(riderGainDb) au signal
publier riderGainDb dans le paramètre APVTS automatisable
```

- En **automation Read**, ne pas recalculer : appliquer la valeur de `riderGain` lue depuis
  l'hôte. En **Write/Off**, le moteur pilote et publie.
- Conversion dB→linéaire **lissée par échantillon** (ramp) pour éviter les zipper noise.

Tests : entrée à `-30 dBFS`, target `-21` → gain doit tendre vers `+9 dB` (borné par range).
Entrée à `-10`, target `-21` → gain tend vers `-11 dB` borné à `-12`. Silence → tend vers
`idleDb`. Null test : musicSens=0, target tel que gain=0 → sortie == entrée (à epsilon près).

---

## 4. AutomixEngine + AutomixBus (gain-sharing)

### Algorithme de gain-sharing (référence)
> Chaque canal d'entrée est atténué d'une valeur en dB égale à la différence entre le
> niveau de ce canal et la somme de tous les niveaux du système ; le gain total du système
> reste constant. Quand un micro devient actif il reçoit plus de gain pendant que les
> canaux inactifs sont réduits ; aucun micro n'est totalement coupé.

En linéaire, pour le canal *i* d'un groupe de *N* canaux, de puissance `p_i` :
```
gain_lin_i = (w_i * p_i) / Σ_j (w_j * p_j)
```
soit en dB : `gainDb_i = levelDb_i - sumDb + weightDb_i`.

Propriétés à préserver :
- **Gain total constant** : Σ gains ≈ unité → pas de pumping du bruit de fond, ambiance
  naturelle d'un seul micro ouvert.
- **Crossfades doux**, sans gate, sans compression.
- **NOM limiting** (`nomLimit`) : nombre de micros pouvant être à pleine ouverture avant
  limitation, pour garder la marge avant larsen (réglable, défaut auto = 1 micro plein).
- **Weight** : ajuste l'interaction entre canaux sans changer le niveau du mix ; sert à
  compenser des préamplis de gains différents.

### AutomixBus — échange inter-instances (lock-free, RT-safe)

Contraintes (cf. CLAUDE.md §1.1) : aucun lock dans l'audio thread.

Structure par `groupId` :
```cpp
struct GroupSlot {
    std::atomic<float> power;     // puissance pondérée du canal pour ce bloc
    std::atomic<bool>  active;    // slot occupé
};
struct Group {
    std::array<GroupSlot, kMaxChannels> slots;
    std::atomic<float> sumPrev;   // somme calculée au bloc précédent (double-buffer)
};
```

Par bloc, chaque instance :
1. lit `sumPrev` (somme du groupe au bloc N-1),
2. calcule son gain avec cette somme,
3. écrit sa propre puissance pondérée dans son slot,
4. **un seul "agrégateur"** (la première instance active, ou via compteur atomique de
   barrière) recalcule `sumPrev = Σ slots.power` une fois par bloc.

→ La somme accuse **un bloc de retard**. C'est voulu et stable. Ne PAS introduire de
barrière bloquante ni de mutex pour l'éviter.

- Enregistrement/désenregistrement de slot : **constructeur/destructeur du Processor**
  (hors audio thread) — un `std::mutex` est ici acceptable car non temps réel.
- `kMaxChannels` (ex. 64) et `kMaxGroups` (ex. 8) fixés à la compilation → zéro allocation
  dynamique runtime.

Tests :
- 1 canal seul actif → son gain tend vers 0 dB (il a toute la somme).
- 2 canaux de niveaux égaux actifs → chacun ≈ -3 dB (partage), somme ≈ 0 dB.
- 3 canaux, un seul parle → le parleur ≈ 0 dB, les deux autres fortement atténués.
- Somme des gains linéaires pondérés ≈ 1.0 (gain système constant) à tout instant.
- Test multi-thread : N instances simulées sur threads séparés, aucun data race
  (lancer sous ThreadSanitizer).

---

## 5. GainSmoother

Lissage commun aux deux moteurs. Filtre à un pôle, coefficients attack/release distincts,
appliqué soit par bloc (puis rampé), soit par échantillon.

```
if targetDb > currentDb : currentDb += attackCoef * (targetDb - currentDb)
else                    : currentDb += releaseCoef * (targetDb - currentDb)
```
- Coefs depuis `attackMs`/`releaseMs` et `sampleRate`.
- Fournir une variante `juce::SmoothedValue` pour le ramp linéaire par échantillon de la
  conversion dB→gain, anti-zipper.

Tests : step de gain → temps pour atteindre 63 % == time constant (±tolérance).

---

## 6. Notes de précision / pièges
- Bien distinguer amplitude (`/20`) et puissance (`/10`) dans les conversions dB.
- `epsilon` partout où on prend un log.
- Reset complet de l'état dans `prepare()` (envelopes, smoothers, slots).
- Tester à plusieurs sample rates (44.1 / 48 / 96 kHz) et buffer sizes (64 → 1024).
- Le mode Read d'automation court-circuite le calcul de gain (Rider) — ne pas l'oublier.
