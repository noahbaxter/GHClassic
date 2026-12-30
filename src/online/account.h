#pragma once

// Which Discord account each profile is signed in as, for the online service:
// who is responsible for its scores. A profile signs in from its menu (SIGN IN):
// the browser opens at the service's Discord page, the player picks their
// account there and allows it, and the game, polling the service meanwhile,
// is handed a session for it. Each profile has its own, so one computer can
// have a different Discord on each, and an account signs in on one profile
// at a time. The session is kept in state.ini, which stays on this machine
// (save.bin travels with a copied save).
//
// All of it is called on the game's thread.

#include <cstdint>
#include <optional>
#include <string>

namespace gh2::account
{
    // What a signed-in profile holds.
    struct Linked
    {
        std::string token;   // the session, sent as the bearer
        std::string pid;     // the player's public id on the boards
        int number = 0;      // and their public number
        std::string name;    // the name the service has for them
    };

    std::optional<Linked> linked(int profile);
    // Signed out of the service on this profile (its session is forgotten).
    void unlink(int profile);

    // Whether to ask this profile to sign in: once ever, and once more each
    // time the service, not the player, signs it out.
    bool ask(int profile);
    void setAsk(int profile, bool ask);
    bool anySignedIn();
    // The service's name for this player, which its profile takes unless it is
    // no longer called `was`, as it was when the service was asked.
    void adoptName(const std::string &pid, const std::string &was, const std::string &name);

    // A new session for this player in place of one getting old.
    void renew(const std::string &pid, const std::string &token);

    // The service's address: GHC_BOARD_URL, else the real one.
    std::string serviceUrl();

    // Changes when the SIGN IN row should be drawn again.
    uint32_t version();
    // The SIGN IN row's text for the profile as things stand.
    std::string rowText(int profile);
    // Its press: signs in if the profile is not, cancels a sign-in under way,
    // and signs out if pressed twice within a few seconds.
    void press(int profile);
}
