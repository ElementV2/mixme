# Distribution & releases — MixMe

## Ce que reçoit l'utilisateur

Chaque release GitHub contient :

| Fichier | Pour qui |
|---|---|
| `MixMe-X.Y.Z-Setup.exe` | **Tout le monde.** Assistant FR/EN, choix du dossier VST3, désinstalleur. |
| `MixMe-Setup.exe` | Le même installateur sous un nom fixe, pour le lien direct permanent. |
| `MixMe-X.Y.Z-Windows-x64.zip` | Installation manuelle (bundle `MixMe.vst3` + guide). |
| `SHA256SUMS.txt` | Empreintes de contrôle. |

**Aucune dépendance à installer** : le plugin est lié au runtime MSVC **statique**
(`CMAKE_MSVC_RUNTIME_LIBRARY` dans `CMakeLists.txt`). Il n'importe que des DLL système
présentes sur tout Windows 10/11 (y compris les éditions N). `scripts/package.ps1` refuse
d'empaqueter un binaire qui dépendrait de `MSVCP140.dll` / `VCRUNTIME140.dll`.

## Liens à partager (toujours la dernière version)

- Page de la dernière release : https://github.com/ElementV2/mixme/releases/latest
- Téléchargement direct de l'installateur :
  https://github.com/ElementV2/mixme/releases/latest/download/MixMe-Setup.exe

Le second repose sur l'asset au nom fixe `MixMe-Setup.exe` (créé par `scripts/package.ps1`) :
ne pas le renommer.

## Installateur (`installer/MixMe.iss`, Inno Setup 6)

- Dossier par défaut : `C:\Program Files\Common Files\VST3` (modifiable à la 1re installation).
- **Mise à jour en place** : même `AppId` → le dossier choisi est retrouvé, la page « dossier »
  est sautée, l'ancien bundle est supprimé avant la copie (pas de fichier orphelin).
- Si un hôte a chargé MixMe (DLL verrouillée), l'installateur propose de le fermer.
- Désinstalleur + guide dans `Program Files\MixMe`, entrée dans « Applications ».
- ⚠️ **Ne jamais changer l'`AppId`** (comme `PLUGIN_CODE` dans CMake) : les mises à jour
  ne retrouveraient plus l'installation existante.

## Mises à jour automatiques (dans le plugin)

`source/console/update/UpdateChecker` (thread réseau dédié, jamais l'audio thread) :

1. À l'ouverture de la fenêtre de MixMe, interroge
   `https://api.github.com/repos/<MIXME_UPDATE_REPO>/releases/latest`, **au plus une fois
   par 24 h** (résultat mis en cache dans `%APPDATA%\MixMe\Updater.settings`).
2. Si le tag `vX.Y.Z` est plus récent que la version du plugin → pastille **« MAJ vX.Y.Z »**
   dans la barre du haut (`UpdateBanner`).
3. Clic → boîte de dialogue : **Installer** (télécharge l'asset `*-Setup.exe` dans `%TEMP%`,
   vérifie qu'il s'agit d'un exécutable, le lance → invite UAC → assistant) /
   **Voir les nouveautés** (page de la release) / **Plus tard** (masqué jusqu'au prochain
   chargement).

Garde-fous : seuls les assets hébergés sur `https://github.com/<repo>/releases/download/`
sont acceptés ; drafts et pre-releases ignorés ; dépôt privé, hors-ligne ou erreur API →
**aucun message** (silence total). Le plugin ne se remplace jamais lui-même : la DLL est
verrouillée par l'hôte, c'est l'installateur qui fait le travail.

Désactivation : `updateCheckEnabled` = `0` dans `Updater.settings`, ou variable
d'environnement `MIXME_DISABLE_UPDATE_CHECK=1` (posée par `release.ps1` pendant pluginval).

> Tant que le dépôt est **privé**, l'API répond 404 : la vérification ne fait rien.
> Elle s'active d'elle-même dès que le dépôt est public et qu'une release existe.

### Tester la pastille sans publier de release

Fermer l'hôte, puis créer/éditer `%APPDATA%\MixMe\Updater.settings` :

```xml
<?xml version="1.0" encoding="UTF-8"?>
<PROPERTIES>
  <VALUE name="updateLastCheckMs" val="9999999999999"/>
  <VALUE name="updateLatestVersion" val="9.9.9"/>
  <VALUE name="updateLatestPageUrl" val="https://github.com/ElementV2/mixme/releases"/>
  <VALUE name="updateLatestInstallerUrl" val=""/>
  <VALUE name="updateLatestNotes" val="Test de la pastille."/>
</PROPERTIES>
```

Rouvrir MixMe : la pastille « MAJ v9.9.9 » apparaît. Supprimer le fichier ensuite.

## Publier une nouvelle version (100 % local, pas de CI)

Il n'y a **pas de CI GitHub** (pas de crédits Actions) : tout se fait depuis le PC de dev
avec `scripts/release.ps1`, qui enchaîne build Release → tests → pluginval strictness 10 →
installateur/ZIP/SHA256 → tag Git → release GitHub (`gh`). Rien n'est publié si une étape échoue.

1. Monter la version dans `CMakeLists.txt` : `project(MixMe VERSION 0.2.0 ...)`.
   (Ne **jamais** toucher `PLUGIN_CODE` / `PLUGIN_MANUFACTURER_CODE`.)
2. Commit + push sur `main` (le script exige un arbre propre et synchronisé avec origin).
3. Publier :
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\release.ps1
   ```
   Le script refuse si le tag `vX.Y.Z` existe déjà. Les utilisateurs voient la pastille
   de mise à jour dans les 24 h.

Vérifier une version sans rien publier (tout sauf tag/push/release) :

```powershell
powershell -ExecutionPolicy Bypass -File scripts\release.ps1 -DryRun
```

Livrables seuls (sans tests ni pluginval) : `scripts\package.ps1`.

Prérequis locaux : Visual Studio 2022 (C++), CMake, Inno Setup 6
(`winget install JRSoftware.InnoSetup`), GitHub CLI connecté (`gh auth login`).

## Points ouverts avant une diffusion large

- **Signature de code** : l'installateur n'est pas signé → Windows SmartScreen affiche
  « Windows a protégé votre ordinateur » (Informations complémentaires → Exécuter quand
  même) tant que le fichier n'a pas de réputation. Un certificat de signature (ou Azure
  Trusted Signing) supprime l'alerte ; à brancher dans `scripts/release.ps1` avant la publication.
- **Licence** : ✅ MixMe est sous GPLv3 (`LICENSE`), copié automatiquement dans
  l'installateur et le ZIP. Distribution fermée → licence JUCE commerciale.
- **macOS** : non couvert (build sur Mac + signature + notarisation Apple).
