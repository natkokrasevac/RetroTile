// ps5fwdgen - One game in an emulator's library, as a forwarder can start it.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fwd/library_game.hpp"

#include "fwd/forwarder.hpp"
#include "fwd/crux2_library.hpp"
#include "fwd/ecam_library.hpp"
#include "fwd/eden_library.hpp"
#include "fwd/porpoise_library.hpp"
#include "fwd/ps2_library.hpp"
#include "fwd/psx_library.hpp"
#include "fwd/retroarch_library.hpp"
#include "fwd/rom_library.hpp"
#include "fwd/x360_library.hpp"

namespace fwd
{

std::string library_game_name(const std::string &target, const std::string &path)
{
    switch (library_of(target))
    {
    case GameLibrary::eden:
        return eden_game_title(path);
    case GameLibrary::ecam:
        return ecam_game_title(path);
    case GameLibrary::x360:
        return x360_game_name(path);
    case GameLibrary::psx:
    case GameLibrary::psswan:
    {
        const std::size_t slash = path.find_last_of('/');
        return psx_game_title(slash == std::string::npos ? path : path.substr(slash + 1));
    }
    case GameLibrary::ps2:
    case GameLibrary::crux2:
        return ps2_game_title(path);
    case GameLibrary::porpoise:
        return porpoise_game_title(path);
    case GameLibrary::retroarch:
        return retroarch_game_title(path);
    case GameLibrary::flycast:
    case GameLibrary::ymirstation:
    case GameLibrary::cyclestation:
    case GameLibrary::turbostation:
    case GameLibrary::megastation:
    case GameLibrary::redstation:
    case GameLibrary::snes9x:
    case GameLibrary::genplus:
    case GameLibrary::fbneo:
    case GameLibrary::beetlepce:
    case GameLibrary::stella:
    case GameLibrary::mariachii:
        return rom_library_title(path);
    case GameLibrary::none:
        break;
    }
    return path;
}

} // namespace fwd
