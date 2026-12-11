#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../update/UpdateChecker.h"

// =============================================================================
// UpdateBanner — pastille « mise à jour disponible » de la top bar.
//
// Invisible tant qu'aucune mise à jour n'est connue. Quand l'UpdateChecker
// signale une version plus récente, affiche « MAJ vX.Y.Z » ; un clic ouvre une
// boîte de dialogue : Installer / Voir les nouveautés / Plus tard.
// Pendant le téléchargement, affiche la progression ; ensuite l'installateur
// prend le relais (assistant Windows, invite UAC).
//
// UI uniquement : aucune interaction avec l'audio. L'UpdateChecker est partagé
// par toutes les instances du plugin (SharedResourcePointer).
// =============================================================================

namespace mixme::console {

class UpdateBanner final : public juce::Component,
                           private juce::ChangeListener
{
public:
    UpdateBanner();
    ~UpdateBanner() override;

    void paint(juce::Graphics& g) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseEnter(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override  { repaint(); }

    // Largeur conseillée pour la top bar.
    static constexpr int kPreferredWidth = 128;

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void refresh();
    void showUpdateDialog();
    [[nodiscard]] juce::String currentText() const;

    juce::SharedResourcePointer<update::UpdateChecker> m_checker;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UpdateBanner)
};

} // namespace mixme::console
