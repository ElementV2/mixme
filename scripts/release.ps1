<#
.SYNOPSIS
    Publie une release MixMe DEPUIS CE PC (pas de CI) : build, tests, pluginval,
    installateur, tag Git et release GitHub avec les livrables.

.DESCRIPTION
    Étapes (arrêt à la première erreur, rien n'est publié avant la fin des contrôles) :
      1. Contrôles : branche main, arbre propre, à jour avec origin, tag vX.Y.Z libre,
         gh connecté. La version vient de project(MixMe VERSION X.Y.Z) (CMakeLists.txt).
      2. Build Release (plugin + tests).
      3. Tests unitaires (ctest).
      4. pluginval --strictness-level 10.
      5. Livrables : scripts\package.ps1 (installateur, ZIP, SHA256) dans dist\.
      6. Tag annoté vX.Y.Z poussé sur origin + release GitHub (gh) avec dist\*.

    Le plugin installé chez les utilisateurs détecte la release (UpdateChecker) et
    propose la mise à jour. Procédure : docs/RELEASE.md.

.PARAMETER DryRun
    Fait tout sauf le tag, le push et la publication (pour vérifier une version).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\release.ps1
    powershell -ExecutionPolicy Bypass -File scripts\release.ps1 -DryRun
#>
[CmdletBinding()]
param(
    [switch]$DryRun,
    [string]$BuildDir = "build"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Step($text) { Write-Host ""; Write-Host "==> $text" -ForegroundColor Cyan }
function Invoke-Checked([string]$what, [scriptblock]$cmd) {
    & $cmd
    if ($LASTEXITCODE -ne 0) { throw "$what a échoué (code $LASTEXITCODE)." }
}

# ── 1. Contrôles préalables ──────────────────────────────────────────────────
$cmake = Get-Content (Join-Path $root "CMakeLists.txt") -Raw
if ($cmake -notmatch 'project\(\s*MixMe\s+VERSION\s+(\d+\.\d+\.\d+)') {
    throw "Version introuvable dans CMakeLists.txt (project(MixMe VERSION X.Y.Z))."
}
$version = $Matches[1]
$tag     = "v$version"
Step "Release MixMe $version ($tag)$(if ($DryRun) { ' — DRY RUN' })"

if (-not $DryRun) {
    $branch = (git rev-parse --abbrev-ref HEAD).Trim()
    if ($branch -ne "main") { throw "Il faut être sur main (branche actuelle : $branch)." }

    if (git status --porcelain --untracked-files=no) {
        throw "Des modifications ne sont pas commitées. Commit ou stash avant de publier."
    }

    Invoke-Checked "git fetch" { git fetch --quiet origin main --tags }
    $local  = (git rev-parse HEAD).Trim()
    $remote = (git rev-parse origin/main).Trim()
    if ($local -ne $remote) {
        throw "main n'est pas synchronisé avec origin/main. Faire git pull / git push d'abord."
    }

    if (git ls-remote --tags origin "refs/tags/$tag") {
        throw "Le tag $tag existe déjà sur GitHub. Monter la version dans CMakeLists.txt."
    }

    # Windows PowerShell 5.1 : une redirection de stderr natif + EAP=Stop lève une
    # exception ; on relâche EAP le temps de l'appel.
    $ErrorActionPreference = "Continue"
    gh auth status *> $null
    $ghOk = $LASTEXITCODE -eq 0
    $ErrorActionPreference = "Stop"
    if (-not $ghOk) { throw "gh n'est pas connecté : lancer « gh auth login »." }
}

# ── 2. Build Release ─────────────────────────────────────────────────────────
Step "Compilation Release"
Invoke-Checked "La configuration CMake" { cmake -B $BuildDir -DCMAKE_BUILD_TYPE=Release }
Invoke-Checked "La compilation" { cmake --build $BuildDir --config Release --target MixMe_VST3 dsp_tests }

# ── 3. Tests ─────────────────────────────────────────────────────────────────
Step "Tests unitaires"
Invoke-Checked "Les tests" { ctest --test-dir $BuildDir -C Release --output-on-failure }

# ── 4. pluginval ─────────────────────────────────────────────────────────────
Step "pluginval (strictness 10) — plusieurs minutes"
$bundle = Join-Path $root "$BuildDir\MixMe_artefacts\Release\VST3\MixMe.vst3"
$env:MIXME_DISABLE_UPDATE_CHECK = "1"   # pas d'appel réseau pendant la validation
try {
    Invoke-Checked "pluginval" {
        & (Join-Path $root "pluginval.exe") --validate $bundle --strictness-level 10 --timeout-ms 900000
    }
} finally {
    Remove-Item Env:MIXME_DISABLE_UPDATE_CHECK -ErrorAction SilentlyContinue
}

# ── 5. Livrables ─────────────────────────────────────────────────────────────
Step "Livrables (installateur, ZIP, SHA256)"
& (Join-Path $PSScriptRoot "package.ps1") -SkipBuild -BuildDir $BuildDir
$assets = Get-ChildItem (Join-Path $root "dist") -File
foreach ($required in @("MixMe-$version-Setup.exe", "MixMe-Setup.exe")) {
    if (-not ($assets | Where-Object Name -eq $required)) { throw "$required absent de dist\." }
}

if ($DryRun) {
    Step "DRY RUN terminé : tout est vert, rien n'a été publié. Livrables dans dist\."
    return
}

# ── 6. Tag + release GitHub ──────────────────────────────────────────────────
Step "Tag $tag"
Invoke-Checked "La création du tag" { git tag -a $tag -m "MixMe $version" }
Invoke-Checked "Le push du tag" { git push origin $tag }

Step "Publication de la release GitHub"
$notes = @"
## Installation

1. Télécharger **MixMe-$version-Setup.exe** ci-dessous et le lancer
   (lien direct, toujours la dernière version : https://github.com/ElementV2/mixme/releases/latest/download/MixMe-Setup.exe).
2. Choisir le dossier VST3 (le dossier par défaut convient à tous les logiciels audio).
3. Relancer le scan des plugins dans votre logiciel audio.

Déjà installé ? MixMe propose la mise à jour tout seul à l'ouverture de sa fenêtre.
Installation manuelle : le ZIP contient le dossier ``MixMe.vst3`` à copier dans ``C:\Program Files\Common Files\VST3``.

Windows 10/11 64 bits. Aucun composant supplémentaire à installer.
Windows SmartScreen peut afficher « Windows a protégé votre ordinateur » : Informations complémentaires → Exécuter quand même.
"@
$notesFile = Join-Path $env:TEMP "mixme-release-notes.md"
[System.IO.File]::WriteAllText($notesFile, $notes, (New-Object System.Text.UTF8Encoding($false)))

Invoke-Checked "La publication (gh release create)" {
    gh release create $tag @($assets.FullName) --title "MixMe $version" --notes-file $notesFile --generate-notes --verify-tag
}
Remove-Item $notesFile -ErrorAction SilentlyContinue

Step "Release publiée :"
gh release view $tag --json url --jq .url
