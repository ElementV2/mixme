#include "UpdateBanner.h"
#include "ConsoleLookAndFeel.h"

namespace mixme::console {

using update::UpdateChecker;

namespace {
    // Couleurs de la charte MixMe (ConsoleLookAndFeel).
    const juce::Colour kAccent    { ConsoleLookAndFeel::kColorGreenBright };
    const juce::Colour kAccentDim { ConsoleLookAndFeel::kColorGreenDeep };
    const juce::Colour kError     { ConsoleLookAndFeel::kColorRed };

    // Résumé des notes de release pour la boîte de dialogue (markdown brut).
    juce::String summariseNotes(const juce::String& notes)
    {
        auto text = notes.replace("\r", "").trim();
        if (text.length() > 600)
            text = text.substring(0, 600).trimEnd() + juce::String::fromUTF8(" …");
        return text;
    }
} // namespace

UpdateBanner::UpdateBanner()
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    m_checker->addChangeListener(this);
    refresh();
}

UpdateBanner::~UpdateBanner()
{
    m_checker->removeChangeListener(this);
}

void UpdateBanner::changeListenerCallback(juce::ChangeBroadcaster*)
{
    refresh();
}

void UpdateBanner::refresh()
{
    const auto state = m_checker->getState();
    const bool show  = state != UpdateChecker::State::Idle
                    && !(state == UpdateChecker::State::UpdateAvailable && m_checker->isDismissed());
    setVisible(show);
    repaint();
}

juce::String UpdateBanner::currentText() const
{
    switch (m_checker->getState())
    {
        case UpdateChecker::State::Downloading:
        {
            const int pct = juce::roundToInt(m_checker->getDownloadProgress() * 100.0f);
            return juce::String::fromUTF8("Téléchargement ") + juce::String(pct) + "%";
        }
        case UpdateChecker::State::Launched:       return juce::String::fromUTF8("Installateur lancé");
        case UpdateChecker::State::DownloadFailed: return juce::String::fromUTF8("Échec MAJ — réessayer");
        case UpdateChecker::State::UpdateAvailable:
        case UpdateChecker::State::Idle:
        default:
            return "MAJ v" + m_checker->getLatest().version;
    }
}

void UpdateBanner::paint(juce::Graphics& g)
{
    const auto state  = m_checker->getState();
    const bool failed = state == UpdateChecker::State::DownloadFailed;
    const auto colour = failed ? kError : kAccent;
    auto r = getLocalBounds().toFloat().reduced(1.0f);

    g.setColour(colour.withAlpha(isMouseOver() ? 0.28f : 0.16f));
    g.fillRoundedRectangle(r, r.getHeight() * 0.5f);

    // Barre de progression intégrée à la pastille pendant le téléchargement.
    if (state == UpdateChecker::State::Downloading)
    {
        auto fill = r.withWidth(r.getWidth() * juce::jlimit(0.0f, 1.0f, m_checker->getDownloadProgress()));
        g.setColour(kAccentDim.withAlpha(0.6f));
        g.fillRoundedRectangle(fill, r.getHeight() * 0.5f);
    }

    g.setColour(colour);
    g.drawRoundedRectangle(r, r.getHeight() * 0.5f, 1.0f);

    g.setFont(juce::Font(juce::Font::getDefaultSansSerifFontName(), 12.0f, juce::Font::bold));
    g.drawFittedText(currentText(), getLocalBounds().reduced(8, 0), juce::Justification::centred, 1);
}

void UpdateBanner::mouseUp(const juce::MouseEvent& e)
{
    if (!getLocalBounds().contains(e.getPosition()))
        return;

    switch (m_checker->getState())
    {
        case UpdateChecker::State::UpdateAvailable: showUpdateDialog();             break;
        case UpdateChecker::State::DownloadFailed:  m_checker->openReleasePage();   break;
        case UpdateChecker::State::Launched:
        case UpdateChecker::State::Downloading:
        case UpdateChecker::State::Idle:            break;
    }
}

void UpdateBanner::showUpdateDialog()
{
    const auto info = m_checker->getLatest();

    juce::String message;
    message << juce::String::fromUTF8("Version installée : ") << UpdateChecker::getCurrentVersion() << "\n"
            << juce::String::fromUTF8("Nouvelle version : ")  << info.version << "\n\n";

    if (const auto notes = summariseNotes(info.notes); notes.isNotEmpty())
        message << notes << "\n\n";

    message << juce::String::fromUTF8(
        "« Installer » télécharge et lance l'installateur. Enregistre ta session : "
        "l'installateur te proposera de fermer ton logiciel audio pour remplacer le plugin.");

    const auto options = juce::MessageBoxOptions()
                             .withIconType(juce::MessageBoxIconType::InfoIcon)
                             .withTitle(juce::String::fromUTF8("Mise à jour de MixMe disponible"))
                             .withMessage(message)
                             .withButton("Installer")
                             .withButton(juce::String::fromUTF8("Voir les nouveautés"))
                             .withButton("Plus tard")
                             .withAssociatedComponent(this);

    juce::Component::SafePointer<UpdateBanner> safeThis(this);
    juce::NativeMessageBox::showAsync(options, [safeThis](int buttonIndex)
    {
        if (safeThis == nullptr)
            return;

        switch (buttonIndex)
        {
            case 0:  safeThis->m_checker->downloadAndInstall(); break;
            case 1:  safeThis->m_checker->openReleasePage();    break;
            default: safeThis->m_checker->dismissForSession();  break; // « Plus tard » / fermeture
        }
    });
}

} // namespace mixme::console
