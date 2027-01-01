#pragma once

#include "milo/milo.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gh2
{
    // A change to the 360 scene served at a PS2 path, made once it is
    // converted, as ark::addFix makes one to the PS2's own. Before
    // installGh2xModels, which starts converting the pickers' scenes.
    void addGh2xSceneFix(const std::string &path, std::function<void(milo::Dir &)> fix);

    // 360 scenes from loose files (a mods folder), each {its file, the PS2
    // path it is served at}, converted as a disc's are with no 360 disc
    // mounted, their pictures read from the files. After ark::install.
    void installGh2xLooseScenes(const std::vector<std::pair<std::string, std::string>> &files);

    // 360 GH2's venues, characters and guitars in place of the game disc's,
    // when its disc is mounted and settings::hd says so of each: each
    // scene under world/ and char/ is converted when the game first asks for
    // it (gh2x/scene.h), at the PS2's path, those only the 360 has (its
    // characters' viseme and menu clips, which theirs name) included. After
    // ark::install, and after anything that reads those scenes at startup for
    // the PS2's own.
    void installGh2xModels();

    // Whether the 360 has its own of a game disc scene whose path starts
    // `prefix`: "char/punk1/", an outfit's.
    bool gh2xHasModel(const std::string &prefix);

    // The 360's scene (true) or the PS2's (false) served at the paths that
    // start `prefix` whatever settings::hd says of them, or what it says
    // (nullopt): one player's outfit or guitar of two. True if there was
    // one set before.
    bool setGh2xLook(const std::string &prefix, std::optional<bool> hd);
    // Every one of those let go; true if there were any.
    bool clearGh2xLooks();
    // Whether the 360's scene is served at that path now.
    bool gh2xServes(const std::string &path);
}
