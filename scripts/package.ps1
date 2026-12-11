<#
.SYNOPSIS
    Construit les livrables de distribution Windows de MixMe dans dist\ :
      - MixMe-<version>-Setup.exe      (installateur, à donner aux utilisateurs)
      - MixMe-Setup.exe                (même fichier, nom FIXE → lien direct permanent
                                        /releases/latest/download/MixMe-Setup.exe)
      - MixMe-<version>-Windows-x64.zip (bundle VST3 brut + guide, installation manuelle)
      - SHA256SUMS.txt

.DESCRIPTION
    La version est lue dans CMakeLists.txt (project(MixMe VERSION X.Y.Z)).
    Le script vérifie aussi que le plugin ne dépend PAS du Visual C++
    Redistributable (runtime MSVC statique), sinon il échoue.

    Appelé par scripts\release.ps1 (publication locale, pas de CI).

.PARAMETER SkipBuild
    Ne recompile pas : empaquette le build Release existant.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\package.ps1
#>
[CmdletBinding()]
param(
    [switch]$SkipBuild,
    [string]$BuildDir = "build"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# ── Version (source unique : CMakeLists.txt) ─────────────────────────────────
$cmake = Get-Content (Join-Path $root "CMakeLists.txt") -Raw
if ($cmake -notmatch 'project\(\s*MixMe\s+VERSION\s+(\d+\.\d+\.\d+)') {
    throw "Version introuvable dans CMakeLists.txt (project(MixMe VERSION X.Y.Z))."
}
$version = $Matches[1]
Write-Host "==> MixMe $version" -ForegroundColor Cyan

# ── Build Release ────────────────────────────────────────────────────────────
if (-not $SkipBuild) {
    cmake -B $BuildDir -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE -ne 0) { throw "Échec de la configuration CMake." }
    cmake --build $BuildDir --config Release --target MixMe_VST3
    if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation." }
}

$bundle = Join-Path $root "$BuildDir\MixMe_artefacts\Release\VST3\MixMe.vst3"
$binary = Join-Path $bundle "Contents\x86_64-win\MixMe.vst3"
if (-not (Test-Path $binary)) { throw "Bundle VST3 introuvable : $bundle" }

# ── Garde-fou : aucune dépendance au Visual C++ Redistributable ──────────────
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$dumpbin = $null
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($vsPath) {
        $dumpbin = Get-ChildItem "$vsPath\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe" -ErrorAction SilentlyContinue |
                   Select-Object -Last 1 -ExpandProperty FullName
    }
}
if ($dumpbin) {
    $deps = & $dumpbin /nologo /dependents $binary | Out-String
    $bad  = [regex]::Matches($deps, '(?im)^\s*(msvcp\d+\w*\.dll|vcruntime\d+\w*\.dll|api-ms-win-crt-[\w-]+\.dll|ucrtbase\.dll)\s*$') |
            ForEach-Object { $_.Groups[1].Value }
    if ($bad) {
        throw "Le plugin dépend du runtime MSVC en DLL ($($bad -join ', ')). Vérifier CMAKE_MSVC_RUNTIME_LIBRARY et reconfigurer."
    }
    Write-Host "==> OK : aucune dépendance au Visual C++ Redistributable" -ForegroundColor Green
} else {
    Write-Warning "dumpbin introuvable : vérification des dépendances MSVC ignorée."
}

# ── Inno Setup ───────────────────────────────────────────────────────────────
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
if (-not $iscc) {
    $iscc = @(
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $iscc) {
    throw "Inno Setup 6 introuvable. Installer avec : winget install JRSoftware.InnoSetup"
}

$dist = Join-Path $root "dist"
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Path $dist | Out-Null

& $iscc /Q "/DAppVersion=$version" "/DBundleDir=$bundle" "/DOutputDir=$dist" (Join-Path $root "installer\MixMe.iss")
if ($LASTEXITCODE -ne 0) { throw "Échec de la compilation de l'installateur." }

# ── Copie à nom fixe (lien de téléchargement direct permanent) ───────────────
# GitHub sert /releases/latest/download/<nom> pour un nom d'asset constant :
# https://github.com/<repo>/releases/latest/download/MixMe-Setup.exe télécharge
# toujours le dernier installateur. Le nom finit par « -Setup.exe » : l'UpdateChecker
# l'accepte aussi (contenu identique à la version numérotée).
Copy-Item (Join-Path $dist "MixMe-$version-Setup.exe") (Join-Path $dist "MixMe-Setup.exe")

# ── ZIP portable (installation manuelle) ─────────────────────────────────────
$staging = Join-Path $dist "zip-staging"
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item $bundle -Destination $staging -Recurse
Copy-Item (Join-Path $root "GUIDE_MixMe.txt") -Destination $staging
if (Test-Path (Join-Path $root "LICENSE")) { Copy-Item (Join-Path $root "LICENSE") -Destination $staging }
$zip = Join-Path $dist "MixMe-$version-Windows-x64.zip"
Compress-Archive -Path (Join-Path $staging "*") -DestinationPath $zip
Remove-Item $staging -Recurse -Force

# ── Empreintes ───────────────────────────────────────────────────────────────
Get-ChildItem $dist -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } | ForEach-Object {
    "{0}  {1}" -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name
} | Set-Content (Join-Path $dist "SHA256SUMS.txt") -Encoding ascii

Write-Host ""
Write-Host "==> Livrables dans dist\ :" -ForegroundColor Cyan
Get-ChildItem $dist -File | ForEach-Object { "    {0,-40} {1,8:N1} Mo" -f $_.Name, ($_.Length / 1MB) }
