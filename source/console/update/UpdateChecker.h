#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>

#include <atomic>

// =============================================================================
// UpdateChecker — vérification et téléchargement des mises à jour de MixMe.
//
// Principe :
//   - À l'ouverture de l'éditeur, interroge l'API GitHub
//     (GET /repos/<MIXME_UPDATE_REPO>/releases/latest) au plus UNE fois par 24 h
//     (horodatage dans le fichier de réglages utilisateur « Updater.settings »).
//     Entre deux vérifications, le résultat en cache est affiché immédiatement.
//   - Si le tag de la release (vX.Y.Z) est plus récent que JucePlugin_VersionString,
//     l'état passe à UpdateAvailable et les écouteurs (UpdateBanner) sont notifiés.
//   - Sur demande de l'utilisateur, télécharge l'installateur (asset
//     « MixMe-X.Y.Z-Setup.exe ») dans le dossier temporaire puis le lance.
//     Le plugin ne se remplace jamais lui-même (la DLL est verrouillée par l'hôte) :
//     c'est l'installateur qui fait la mise à jour, hôte fermé.
//
// Threads :
//   - Tout le réseau tourne sur un juce::Thread dédié. JAMAIS sur l'audio thread,
//     JAMAIS sur le message thread (pas de gel de l'UI ni de l'hôte).
//   - Les résultats sont repassés au message thread via AsyncUpdater ; les réglages
//     (PropertiesFile) et les notifications ChangeBroadcaster n'y sont manipulés
//     que depuis le message thread.
//   - Les transferts sont interruptibles (progress callback → threadShouldExit())
//     pour que le déchargement du plugin ne bloque pas l'hôte.
//
// Instance unique par processus : à utiliser via juce::SharedResourcePointer, de
// sorte que 10 instances de MixMe ouvertes ne déclenchent qu'une vérification.
//
// Désactivation : réglage « updateCheckEnabled=0 » dans Updater.settings, ou variable
// d'environnement MIXME_DISABLE_UPDATE_CHECK=1 (CI, pluginval, studios hors-ligne).
// Dépôt privé / hors-ligne / API en erreur → silence total (aucune alerte).
// =============================================================================

namespace mixme::update {

struct ReleaseInfo
{
    juce::String version;       // « 0.2.0 » (sans le « v »)
    juce::String pageUrl;       // page HTML de la release
    juce::String installerUrl;  // asset *-Setup.exe (vide si absent)
    juce::String notes;         // corps de la release (markdown brut)
};

class UpdateChecker final : public juce::ChangeBroadcaster,
                            private juce::Thread,
                            private juce::AsyncUpdater
{
public:
    enum class State
    {
        Idle,             // rien à signaler (à jour, désactivé, hors-ligne…)
        UpdateAvailable,  // une version plus récente existe
        Downloading,      // téléchargement de l'installateur en cours
        Launched,         // installateur lancé
        DownloadFailed    // échec du téléchargement / lancement
    };

    UpdateChecker();
    ~UpdateChecker() override;

    // ── Message thread uniquement ────────────────────────────────────────────
    [[nodiscard]] State       getState() const noexcept   { return m_state.load(); }
    [[nodiscard]] ReleaseInfo getLatest() const;
    [[nodiscard]] float       getDownloadProgress() const noexcept { return m_progress.load(); }
    [[nodiscard]] static juce::String getCurrentVersion();

    // Masque la notification jusqu'au prochain chargement du plugin.
    void dismissForSession();
    [[nodiscard]] bool isDismissed() const noexcept { return m_dismissed; }

    // Télécharge l'installateur puis le lance (Windows). Ailleurs / sans asset :
    // ouvre la page de la release dans le navigateur.
    void downloadAndInstall();
    void openReleasePage() const;

private:
    enum class Task { None, Check, Download };

    void run() override;               // thread réseau
    void handleAsyncUpdate() override; // retour message thread

    void performCheck();
    void performDownload();

    [[nodiscard]] static bool isDisabledByEnvironment();
    [[nodiscard]] std::unique_ptr<juce::InputStream> openStream(const juce::URL& url,
                                                                int& statusCode);

    void loadCachedRelease();

    juce::PropertiesFile m_settings;

    mutable juce::CriticalSection m_lock;   // protège les champs ci-dessous (jamais audio)
    ReleaseInfo  m_latest;                  // dernière release connue
    bool         m_checkCompleted { false };// résultat réseau à persister
    juce::File   m_downloadedInstaller;     // fichier prêt à lancer

    std::atomic<Task>  m_pendingTask { Task::None };
    std::atomic<State> m_state       { State::Idle };
    std::atomic<float> m_progress    { 0.0f };
    bool m_dismissed { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UpdateChecker)
};

} // namespace mixme::update
