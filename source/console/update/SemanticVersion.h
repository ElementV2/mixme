#pragma once

#include <array>
#include <charconv>
#include <optional>
#include <string_view>

// =============================================================================
// SemanticVersion — parse/compare de versions « X.Y.Z » (C++ pur, sans JUCE).
//
// Utilisé par l'UpdateChecker pour comparer la version du plugin
// (JucePlugin_VersionString, issue de project(MixMe VERSION ...)) au tag de la
// dernière release GitHub (« v0.2.0 »). Header-only pour être testé headless
// dans dsp_tests sans linker JUCE.
//
// Règles :
//   - préfixe « v » / « V » optionnel ;
//   - 1 à 3 composants numériques (« 1 » == « 1.0.0 », « 1.2 » == « 1.2.0 ») ;
//   - un suffixe pré-release (« -beta.1 ») est accepté : la version est alors
//     marquée isPreRelease et classée AVANT la version finale du même X.Y.Z ;
//     les métadonnées de build (« +abc ») sont ignorées ;
//   - toute autre forme → std::nullopt (tag mal formé = pas de mise à jour).
// =============================================================================

namespace mixme::update {

struct SemanticVersion
{
    std::array<int, 3> parts { 0, 0, 0 };
    bool isPreRelease { false };

    [[nodiscard]] static std::optional<SemanticVersion> parse(std::string_view text) noexcept
    {
        if (!text.empty() && (text.front() == 'v' || text.front() == 'V'))
            text.remove_prefix(1);

        // Métadonnées de build : ignorées.
        if (const auto plus = text.find('+'); plus != std::string_view::npos)
            text = text.substr(0, plus);

        SemanticVersion v;
        if (const auto dash = text.find('-'); dash != std::string_view::npos)
        {
            if (dash + 1 >= text.size())
                return std::nullopt; // « 1.0.0- » : pré-release vide
            v.isPreRelease = true;
            text = text.substr(0, dash);
        }

        if (text.empty())
            return std::nullopt;

        int index = 0;
        const char* p   = text.data();
        const char* end = text.data() + text.size();
        while (true)
        {
            if (index >= 3 || p == end)
                return std::nullopt;

            int value = 0;
            const auto [next, ec] = std::from_chars(p, end, value);
            if (ec != std::errc{} || next == p || value < 0)
                return std::nullopt;

            v.parts[static_cast<size_t>(index++)] = value;
            p = next;

            if (p == end)
                break;
            if (*p != '.')
                return std::nullopt;
            ++p; // saute le '.'
        }
        return v;
    }

    // <0 si a < b, 0 si égales, >0 si a > b.
    [[nodiscard]] static int compare(const SemanticVersion& a, const SemanticVersion& b) noexcept
    {
        for (size_t i = 0; i < 3; ++i)
            if (a.parts[i] != b.parts[i])
                return a.parts[i] < b.parts[i] ? -1 : 1;

        if (a.isPreRelease != b.isPreRelease)
            return a.isPreRelease ? -1 : 1; // 1.0.0-beta < 1.0.0
        return 0;
    }

    // true si `candidate` est strictement plus récente que `current`.
    // Tag ou version courante illisible → false (prudence : pas de faux positif).
    [[nodiscard]] static bool isNewer(std::string_view candidate, std::string_view current) noexcept
    {
        const auto c = parse(candidate);
        const auto r = parse(current);
        return c && r && compare(*c, *r) > 0;
    }
};

} // namespace mixme::update
