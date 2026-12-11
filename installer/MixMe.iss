; =============================================================================
; MixMe — installateur Windows (Inno Setup 6)
;
; Produit : MixMe-<version>-Setup.exe
;   - assistant FR/EN, l'utilisateur choisit le dossier VST3
;     (défaut : C:\Program Files\Common Files\VST3, le dossier standard scanné
;     par tous les hôtes) ;
;   - mise à jour en place : même AppId → l'installateur retrouve le dossier
;     choisi la première fois et remplace le bundle (pas de doublon) ;
;   - si un logiciel audio a MixMe chargé, propose de le fermer (Restart Manager) ;
;   - désinstalleur dans « Applications et fonctionnalités ».
;
; Aucune dépendance Microsoft à installer : le plugin est lié au runtime MSVC
; statique (CMAKE_MSVC_RUNTIME_LIBRARY dans CMakeLists.txt).
;
; Compilation (normalement via scripts/package.ps1 ou scripts/release.ps1) :
;   ISCC.exe /DAppVersion=0.1.0 /DBundleDir=<...>\MixMe.vst3 /DOutputDir=dist installer\MixMe.iss
; =============================================================================

#ifndef AppVersion
  #error "Passer /DAppVersion=X.Y.Z (voir scripts/package.ps1)"
#endif
#ifndef BundleDir
  #define BundleDir "..\build\MixMe_artefacts\Release\VST3\MixMe.vst3"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif
#ifndef RepoUrl
  #define RepoUrl "https://github.com/ElementV2/mixme"
#endif

#define AppName "MixMe"
; Tests automatisés uniquement : /DPrivileges=lowest (installation sans UAC dans un dossier temporaire).
#ifndef Privileges
  #define Privileges "admin"
#endif
#define AppPublisher "MixMe Audio"

[Setup]
; AppId : identifiant STABLE de l'installation. NE JAMAIS LE CHANGER, sinon les
; mises à jour ne retrouvent plus l'installation précédente (doublons).
AppId={{AC3E2B6C-68BA-4B07-893E-43B4FDA8AB57}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#RepoUrl}
AppSupportURL={#RepoUrl}/issues
AppUpdatesURL={#RepoUrl}/releases
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
VersionInfoDescription={#AppName} — installateur du plugin VST3

; Dossier d'installation = dossier VST3 choisi par l'utilisateur.
DefaultDirName={commoncf64}\VST3
AppendDefaultDirName=no
DirExistsWarning=no
UsePreviousAppDir=yes
; Page « dossier » affichée à la 1re installation, sautée lors d'une mise à jour.
DisableDirPage=auto
DisableWelcomePage=no
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes

; Le désinstalleur et le guide vont dans Program Files\MixMe ({autopf} en mode admin) : le dossier VST3
; ne contient que le bundle (les hôtes ne voient rien d'autre).
UninstallFilesDir={autopf}\{#AppName}
UninstallDisplayName={#AppName} {#AppVersion}
UninstallDisplayIcon={uninstallexe}

; Le dossier VST3 commun exige les droits administrateur.
PrivilegesRequired={#Privileges}
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0

; Un hôte qui a chargé MixMe verrouille la DLL : proposer de le fermer.
CloseApplications=yes
RestartApplications=no

WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir={#OutputDir}
OutputBaseFilename={#AppName}-{#AppVersion}-Setup
SetupLogging=yes
ShowLanguageDialog=auto

[Languages]
Name: "french";  MessagesFile: "compiler:Languages\French.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
french.GuideShortcut=Guide d'utilisation de MixMe
english.GuideShortcut=MixMe user guide
french.OpenGuide=Ouvrir le guide d'utilisation
english.OpenGuide=Open the user guide
french.SelectDirDesc=Dans quel dossier installer le plugin VST3 MixMe ?
english.SelectDirDesc=Where should the MixMe VST3 plugin be installed?

[Messages]
french.SelectDirLabel3=Le plugin sera installé dans ce dossier. Le dossier par défaut est celui que tous les logiciels audio scannent : ne le changez que si votre logiciel utilise un autre dossier VST3.
english.SelectDirLabel3=The plugin will be installed in this folder. The default folder is scanned by every audio application: only change it if your host uses a different VST3 folder.
french.FinishedLabel=MixMe est installé.%n%nOuvrez votre logiciel audio et relancez le scan des plugins : MixMe apparaît dans la catégorie Dynamics.
english.FinishedLabel=MixMe is installed.%n%nOpen your audio application and rescan plugins: MixMe appears in the Dynamics category.

[InstallDelete]
; Mise à jour propre : on retire l'ancien bundle avant de copier le nouveau
; (aucun fichier orphelin d'une version précédente).
Type: filesandordirs; Name: "{app}\MixMe.vst3"

[Files]
Source: "{#BundleDir}\*"; DestDir: "{app}\MixMe.vst3"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\GUIDE_MixMe.txt"; DestDir: "{autopf}\{#AppName}"; Flags: ignoreversion
#ifexist "..\LICENSE"
Source: "..\LICENSE"; DestDir: "{autopf}\{#AppName}"; DestName: "LICENSE.txt"; Flags: ignoreversion
#endif

[Icons]
Name: "{group}\{cm:GuideShortcut}"; Filename: "{autopf}\{#AppName}\GUIDE_MixMe.txt"
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"

[Run]
Filename: "{autopf}\{#AppName}\GUIDE_MixMe.txt"; Description: "{cm:OpenGuide}"; Flags: postinstall shellexec skipifsilent nowait unchecked

[UninstallDelete]
Type: filesandordirs; Name: "{app}\MixMe.vst3"

[Code]
// Texte de la page « dossier » plus explicite que le message générique.
procedure InitializeWizard;
begin
  WizardForm.SelectDirLabel.Caption := CustomMessage('SelectDirDesc');
end;
