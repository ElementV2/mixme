#include "UpdateChecker.h"
#include "SemanticVersion.h"

#include <JuceHeader.h>

namespace mixme::update {

namespace {
    // Intervalle minimal entre deux interrogations de l'API GitHub. 24 h : une
    // release n'est pas urgente à la minute, et l'API anonyme est limitée à
    // 60 requêtes/h par IP (studios derrière une même IP publique).
    constexpr juce::int64 kCheckIntervalMs = 24LL * 60 * 60 * 1000;

    // Délai de connexion : au-delà, on abandonne silencieusement (hors-ligne).
    constexpr int kConnectionTimeoutMs = 8000;

    // Garde-fou sur la taille de l'installateur (un Setup Inno fait ~5-10 Mo).
    constexpr juce::int64 kMaxInstallerBytes = 200LL * 1024 * 1024;

    constexpr const char* kKeyEnabled     = "updateCheckEnabled";
    constexpr const char* kKeyLastCheckMs = "updateLastCheckMs";
    constexpr const char* kKeyVersion     = "updateLatestVersion";
    constexpr const char* kKeyPageUrl     = "updateLatestPageUrl";
    constexpr const char* kKeyInstaller   = "updateLatestInstallerUrl";
    constexpr const char* kKeyNotes       = "updateLatestNotes";

    juce::String repo()            { return MIXME_UPDATE_REPO; }
    juce::String repoPagePrefix()  { return "https://github.com/" + repo() + "/"; }

    // Fichier DÉDIÉ %APPDATA%\MixMe\Updater.settings. Surtout pas « MixMe.settings » :
    // c'est celui de l'hôte Standalone de JUCE (périphérique audio + état) ; deux
    // PropertiesFile sur le même fichier s'écraseraient mutuellement.
    juce::PropertiesFile::Options settingsOptions()
    {
        juce::PropertiesFile::Options o;
        o.applicationName     = "Updater";
        o.filenameSuffix      = ".settings";
        o.folderName          = "MixMe";
        o.osxLibrarySubFolder = "Application Support";
        o.storageFormat       = juce::PropertiesFile::storeAsXML;
        o.millisecondsBeforeSaving = 0; // écrit au saveIfNeeded() explicite
        return o;
    }
} // namespace

// =============================================================================
UpdateChecker::UpdateChecker()
    : juce::Thread("MixMe update checker")
    , m_settings(settingsOptions())
{
    if (isDisabledByEnvironment() || !m_settings.getBoolValue(kKeyEnabled, true))
        return;

    loadCachedRelease();

    const auto now  = juce::Time::currentTimeMillis();
    const auto last = m_settings.getValue(kKeyLastCheckMs, "0").getLargeIntValue();
    // `now < last` : horloge système reculée → on revérifie.
    if (now - last >= kCheckIntervalMs || now < last)
    {
        m_pendingTask = Task::Check;
        startThread(juce::Thread::Priority::low);
    }
}

UpdateChecker::~UpdateChecker()
{
    cancelPendingUpdate();
    // Les transferts testent threadShouldExit() dans leur progress callback :
    // l'arrêt est rapide, sauf blocage DNS/connexion (borné par kConnectionTimeoutMs).
    stopThread(kConnectionTimeoutMs + 2000);
}

juce::String UpdateChecker::getCurrentVersion()
{
    return JucePlugin_VersionString;
}

ReleaseInfo UpdateChecker::getLatest() const
{
    const juce::ScopedLock sl(m_lock);
    return m_latest;
}

void UpdateChecker::dismissForSession()
{
    m_dismissed = true;
    sendChangeMessage();
}

void UpdateChecker::openReleasePage() const
{
    const auto info = getLatest();
    const auto url  = info.pageUrl.startsWith(repoPagePrefix())
                    ? info.pageUrl
                    : repoPagePrefix() + "releases/latest";
    juce::URL(url).launchInDefaultBrowser();
}

void UpdateChecker::downloadAndInstall()
{
    const auto state = m_state.load();
    if (state == State::Downloading || state == State::Launched)
        return;

   #if JUCE_WINDOWS
    if (getLatest().installerUrl.isNotEmpty())
    {
        m_progress    = 0.0f;
        m_state       = State::Downloading;
        m_pendingTask = Task::Download;
        sendChangeMessage();

        if (isThreadRunning())
            notify();
        else
            startThread(juce::Thread::Priority::low);
        return;
    }
   #endif

    // Pas d'installateur exploitable pour cette plateforme : page de la release.
    openReleasePage();
}

// =============================================================================
// Cache (message thread)
// =============================================================================
void UpdateChecker::loadCachedRelease()
{
    ReleaseInfo cached;
    cached.version      = m_settings.getValue(kKeyVersion);
    cached.pageUrl      = m_settings.getValue(kKeyPageUrl);
    cached.installerUrl = m_settings.getValue(kKeyInstaller);
    cached.notes        = m_settings.getValue(kKeyNotes);

    if (SemanticVersion::isNewer(cached.version.toStdString(),
                                 getCurrentVersion().toStdString()))
    {
        const juce::ScopedLock sl(m_lock);
        m_latest = cached;
        m_state  = State::UpdateAvailable;
    }
}

// =============================================================================
// Thread réseau
// =============================================================================
void UpdateChecker::run()
{
    while (!threadShouldExit())
    {
        switch (m_pendingTask.exchange(Task::None))
        {
            case Task::Check:    performCheck();    break;
            case Task::Download: performDownload(); break;
            case Task::None:     wait(-1);          break; // réveillé par notify()/stopThread()
        }
    }
}

bool UpdateChecker::isDisabledByEnvironment()
{
    const auto v = juce::SystemStats::getEnvironmentVariable("MIXME_DISABLE_UPDATE_CHECK", {});
    return v.isNotEmpty() && v != "0";
}

std::unique_ptr<juce::InputStream> UpdateChecker::openStream(const juce::URL& url, int& statusCode)
{
    const juce::String headers = "User-Agent: MixMe-Updater/" + getCurrentVersion() + "\r\n"
                                 "Accept: application/vnd.github+json\r\n"
                                 "X-GitHub-Api-Version: 2022-11-28";

    auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                       .withExtraHeaders(headers)
                       .withConnectionTimeoutMs(kConnectionTimeoutMs)
                       .withNumRedirectsToFollow(5) // assets servis via redirection CDN
                       .withStatusCode(&statusCode)
                       .withProgressCallback([this](int, int) { return !threadShouldExit(); });

    return url.createInputStream(options);
}

void UpdateChecker::performCheck()
{
    int status = 0;
    auto stream = openStream(juce::URL("https://api.github.com/repos/" + repo() + "/releases/latest"),
                             status);

    // 404 = aucune release publiée ou dépôt privé ; tout échec = silence.
    if (stream == nullptr || status != 200 || threadShouldExit())
        return;

    const auto json = juce::JSON::parse(stream->readEntireStreamAsString());
    if (!json.isObject() || json["draft"] || json["prerelease"])
        return;

    ReleaseInfo info;
    info.version = json["tag_name"].toString().trimCharactersAtStart("vV");
    info.pageUrl = json["html_url"].toString();
    info.notes   = json["body"].toString().substring(0, 4000);

    if (!SemanticVersion::parse(info.version.toStdString()).has_value())
        return;

    // Sécurité : on n'accepte qu'un asset hébergé sur CE dépôt
    // (https://github.com/<owner>/<repo>/releases/download/...).
    if (const auto* assets = json["assets"].getArray())
    {
        for (const auto& asset : *assets)
        {
            const auto name = asset["name"].toString();
            const auto url  = asset["browser_download_url"].toString();
            if (name.endsWithIgnoreCase("-Setup.exe")
                && url.startsWith(repoPagePrefix() + "releases/download/"))
            {
                info.installerUrl = url;
                break;
            }
        }
    }

    {
        const juce::ScopedLock sl(m_lock);
        m_latest         = info;
        m_checkCompleted = true;
    }
    triggerAsyncUpdate();
}

void UpdateChecker::performDownload()
{
    const auto info = getLatest();
    auto fail = [this]
    {
        m_state = State::DownloadFailed;
        triggerAsyncUpdate();
    };

    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("MixMe-Update");
    if (!dir.createDirectory())
        return fail();

    const auto target  = dir.getChildFile("MixMe-" + info.version + "-Setup.exe");
    const auto partial = target.withFileExtension(".part");
    partial.deleteFile();

    int status = 0;
    auto in = openStream(juce::URL(info.installerUrl), status);
    if (in == nullptr || status != 200)
        return fail();

    const auto total = in->getTotalLength(); // -1 si inconnu
    if (total > kMaxInstallerBytes)
        return fail();

    {
        juce::FileOutputStream out(partial);
        if (!out.openedOk())
            return fail();

        juce::HeapBlock<char> buffer(64 * 1024);
        juce::int64 written = 0;
        while (!in->isExhausted())
        {
            if (threadShouldExit())
                return; // déchargement du plugin : abandon silencieux

            const auto n = in->read(buffer.get(), 64 * 1024);
            if (n < 0)
                return fail();
            if (n == 0)
                break;

            written += n;
            if (written > kMaxInstallerBytes || !out.write(buffer.get(), (size_t) n))
                return fail();

            if (total > 0)
                m_progress = (float) ((double) written / (double) total);
            triggerAsyncUpdate(); // rafraîchit la barre (coalescé par AsyncUpdater)
        }
        out.flush();

        if (written == 0 || (total > 0 && written != total) || out.getStatus().failed())
            return fail();
    }

    // Vérifie la signature PE « MZ » : on ne lance jamais une page d'erreur HTML.
    {
        juce::FileInputStream check(partial);
        char magic[2] {};
        if (!check.openedOk() || check.read(magic, 2) != 2 || magic[0] != 'M' || magic[1] != 'Z')
            return fail();
    }

    target.deleteFile();
    if (!partial.moveFileTo(target))
        return fail();

    {
        const juce::ScopedLock sl(m_lock);
        m_downloadedInstaller = target;
    }
    m_progress = 1.0f;
    triggerAsyncUpdate();
}

// =============================================================================
// Retour message thread
// =============================================================================
void UpdateChecker::handleAsyncUpdate()
{
    ReleaseInfo info;
    bool checkCompleted = false;
    juce::File installer;
    {
        const juce::ScopedLock sl(m_lock);
        info           = m_latest;
        checkCompleted = std::exchange(m_checkCompleted, false);
        installer      = std::exchange(m_downloadedInstaller, juce::File());
    }

    if (checkCompleted)
    {
        m_settings.setValue(kKeyLastCheckMs, juce::String(juce::Time::currentTimeMillis()));
        m_settings.setValue(kKeyVersion,   info.version);
        m_settings.setValue(kKeyPageUrl,   info.pageUrl);
        m_settings.setValue(kKeyInstaller, info.installerUrl);
        m_settings.setValue(kKeyNotes,     info.notes);
        m_settings.saveIfNeeded();

        const bool newer = SemanticVersion::isNewer(info.version.toStdString(),
                                                    getCurrentVersion().toStdString());
        if (m_state == State::Idle && newer)
            m_state = State::UpdateAvailable;
        else if (m_state == State::UpdateAvailable && !newer)
            m_state = State::Idle;
    }

    if (installer != juce::File())
    {
        // ShellExecute : déclenche l'invite UAC (l'installateur exige les droits admin).
        // L'installateur détecte lui-même l'hôte qui verrouille MixMe.vst3 et propose
        // de le fermer (Restart Manager) : l'utilisateur garde la main sur sa session.
        m_state = installer.startAsProcess() ? State::Launched : State::DownloadFailed;
    }

    sendChangeMessage();
}

} // namespace mixme::update
