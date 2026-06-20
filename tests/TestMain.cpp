// Point d'entrée du runner de tests DSP.
// On utilise Catch2 v3 (récupéré via FetchContent dans tests/CMakeLists.txt).
// La macro CATCH_CONFIG_RUNNER permet de personnaliser le main si besoin ultérieurement.

#define CATCH_CONFIG_RUNNER
#include <catch2/catch_session.hpp>

int main(int argc, char* argv[])
{
    return Catch::Session().run(argc, argv);
}
