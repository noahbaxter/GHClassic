#pragma once

class PS2Runtime;

namespace gh2
{
    struct Addresses;

    // Changes to the game's menus, made in its own script over its panels,
    // and Select on any screen opening that player's menu. Before
    // locale::install.
    void installMenus(PS2Runtime &runtime, const Addresses &addresses);
    // Those a song has too: pause, practice, its results and every settings
    // page, Options with them.
    void installSongMenus();
}
