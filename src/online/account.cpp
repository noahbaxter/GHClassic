#include "online/account.h"

#include "online/http.h"
#include "online/json.h"
#include "online/loopback.h"
#include "save/profiles.h"
#include "save/save.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace gh2::account
{
    namespace
    {
        constexpr const char *kDefaultUrl = "https://api.guitarheroclassic.com";
        constexpr auto kPollEvery = std::chrono::seconds(2);
        constexpr auto kGiveUp = std::chrono::minutes(10);
        constexpr uint32_t kConfirmMs = 4000;

        std::string key(int profile, const char *field)
        {
            return "p" + std::to_string(profile + 1) + "_" + field;
        }

        // The sign-in being waited on, if any.
        struct Attempt
        {
            int profile = -1;
            bool waiting = false, failed = false;

            // Shared with the polling thread.
            std::mutex lock;
            std::atomic<uint64_t> gen{0}; // the attempt the thread works for; a newer one ends it
            bool ready = false;           // the thread is done, with a session or none
            std::optional<Linked> got;
        };
        Attempt s_attempt;
        uint32_t s_version = 1;
        int s_confirmProfile = -1;
        uint32_t s_confirmAt = 0;

        // The attempt under way ended and its thread told to stop.
        uint64_t nextAttempt()
        {
            std::lock_guard lock(s_attempt.lock);
            s_attempt.ready = false;
            return ++s_attempt.gen;
        }

        void cancel()
        {
            nextAttempt();
            s_attempt.waiting = s_attempt.failed = false;
            ++s_version;
        }

        // GHC_SIGNIN_POLL: a sign-in a scenario finishes itself on a dev
        // service, without a browser, so with nothing brought back.
        std::string fixedPoll()
        {
            const char *fixed = std::getenv("GHC_SIGNIN_POLL");
            return fixed ? fixed : "";
        }

        // Asks the service for the sign-in `poll` until it is done, the
        // attempt is replaced, or ten minutes pass; with `browser`, once that
        // has brought back the claim the service gives it alone.
        void wait(uint64_t gen, std::string url, std::string poll, std::shared_ptr<online::Loopback> browser)
        {
            std::optional<Linked> got;
            std::string claim;
            const auto giveUp = std::chrono::steady_clock::now() + kGiveUp;
            while (!got && std::chrono::steady_clock::now() < giveUp)
            {
                if (!browser)
                    std::this_thread::sleep_for(kPollEvery);
                else if (const auto came = browser->wait(std::chrono::milliseconds(kPollEvery).count(), url + "/v1/auth/done"))
                {
                    if (came->empty())
                        break; // turned down in the browser
                    claim = *came;
                }
                if (s_attempt.gen != gen)
                    return;
                if (browser && claim.empty())
                    continue;
                const auto parsed = json::parse(
                    online::get(url + "/v1/auth/poll?poll=" + poll + (browser ? "&claim=" + claim : ""), {}, 5).body);
                if (parsed && parsed->text("status") == "ok")
                    got = Linked{parsed->text("token"), parsed->text("pid"), parsed->num("number"),
                                 parsed->text("name")};
            }
            std::lock_guard lock(s_attempt.lock);
            if (s_attempt.gen != gen)
                return;
            s_attempt.ready = true;
            s_attempt.got = std::move(got);
        }

        void fail(const std::string &why)
        {
            std::cerr << "[account] sign in failed: " << why << std::endl;
            s_attempt.waiting = false;
            s_attempt.failed = true;
            ++s_version;
        }

        // What the thread left, taken in on the game's thread, and a SIGN
        // OUT? nobody pressed again let go.
        void take()
        {
            if (s_confirmProfile >= 0 && SDL_GetTicks() - s_confirmAt > kConfirmMs)
            {
                s_confirmProfile = -1;
                ++s_version;
            }
            std::optional<Linked> got;
            {
                std::lock_guard lock(s_attempt.lock);
                if (!s_attempt.ready)
                    return;
                s_attempt.ready = false;
                got = std::exchange(s_attempt.got, std::nullopt);
            }
            if (!got)
                return fail("nobody signed in");
            if (got->token.empty() || got->pid.empty())
                return fail("the service's answer made no sense");
            const int profile = s_attempt.profile;
            const save::Profiles profiles = save::profiles();
            if (!profiles.here(profile))
                return fail("that profile is gone");
            // An account is one person: it signs in on one profile.
            for (int other = 0; other < save::kProfiles; ++other)
                if (other != profile)
                    if (const auto has = linked(other); has && has->pid == got->pid)
                        return fail("already signed in as " + profiles.names[static_cast<size_t>(other)]);
            save::keepState("online", key(profile, "token"), got->token);
            save::keepState("online", key(profile, "pid"), got->pid);
            save::keepState("online", key(profile, "number"), std::to_string(got->number));
            save::keepState("online", key(profile, "name"), got->name);
            setAsk(profile, false);
            // A first sign-in sent this profile's name; one signing in again
            // gets whatever it has had since.
            if (!got->name.empty() && profiles.names[static_cast<size_t>(profile)] != got->name)
                save::nameProfile(profile, got->name);
            s_attempt.waiting = s_attempt.failed = false;
            ++s_version;
        }
    }

    std::string serviceUrl()
    {
        const char *url = std::getenv("GHC_BOARD_URL");
        return url && *url ? url : kDefaultUrl;
    }

    std::optional<Linked> linked(int profile)
    {
        Linked out;
        out.token = save::state("online", key(profile, "token"));
        if (out.token.empty())
            return std::nullopt;
        out.pid = save::state("online", key(profile, "pid"));
        out.number = std::atoi(save::state("online", key(profile, "number")).c_str());
        out.name = save::state("online", key(profile, "name"));
        return out;
    }

    void unlink(int profile)
    {
        std::cerr << "[account] profile " << profile + 1 << " signed out" << std::endl;
        for (const char *field : {"token", "pid", "number", "name"})
            save::keepState("online", key(profile, field), "");
        // One under way too: a deleted profile's must not land on the next
        // one made in its place.
        if (s_attempt.profile == profile)
            cancel();
        ++s_version;
    }

    bool ask(int profile)
    {
        return !linked(profile) && save::state("online", key(profile, "ask")) != "no";
    }

    void setAsk(int profile, bool ask)
    {
        save::keepState("online", key(profile, "ask"), ask ? "" : "no");
    }

    bool anySignedIn()
    {
        for (int profile = 0; profile < save::kProfiles; ++profile)
            if (linked(profile))
                return true;
        return false;
    }

    void renew(const std::string &pid, const std::string &token)
    {
        for (int profile = 0; profile < save::kProfiles; ++profile)
            if (const auto has = linked(profile); has && has->pid == pid)
                save::keepState("online", key(profile, "token"), token);
    }

    void adoptName(const std::string &pid, const std::string &was, const std::string &name)
    {
        if (name.empty())
            return;
        for (int profile = 0; profile < save::kProfiles; ++profile)
        {
            const auto has = linked(profile);
            if (!has || has->pid != pid)
                continue;
            save::keepState("online", key(profile, "name"), name);
            const save::Profiles profiles = save::profiles();
            if (profiles.here(profile) && was != name && profiles.names[static_cast<size_t>(profile)] == was)
            {
                save::nameProfile(profile, name);
                ++s_version;
            }
            return;
        }
    }

    uint32_t version()
    {
        take();
        return s_version;
    }

    std::string rowText(int profile)
    {
        take();
        if (s_attempt.waiting && s_attempt.profile == profile)
            return "SIGNING IN...";
        if (s_confirmProfile == profile)
            return "SIGN OUT?";
        if (linked(profile))
            return "SIGN OUT";
        if (s_attempt.failed && s_attempt.profile == profile)
            return "SIGN IN FAILED";
        return "SIGN IN";
    }

    void press(int profile)
    {
        take();
        if (s_attempt.waiting && s_attempt.profile == profile)
            return cancel();
        if (linked(profile))
        {
            if (s_confirmProfile == profile)
            {
                s_confirmProfile = -1;
                unlink(profile);
                setAsk(profile, false);
            }
            else
            {
                s_confirmProfile = profile;
                s_confirmAt = SDL_GetTicks();
                ++s_version;
            }
            return;
        }
        const save::Profiles profiles = save::profiles();
        if (!profiles.here(profile))
            return;
        const std::string &name = profiles.names[static_cast<size_t>(profile)];
        const std::string fixed = fixedPoll(), url = serviceUrl(), poll = fixed.empty() ? online::randomId() : fixed;
        const auto back = fixed.empty() ? std::make_shared<online::Loopback>() : nullptr;
        if (back && back->port() == 0)
            return fail("no port to listen on");
        const std::string open = url + "/v1/auth/discord?poll=" + poll + "&name=" + online::escaped(name) +
                                 (back ? "&port=" + std::to_string(back->port()) : "");
        const uint64_t gen = nextAttempt();
        s_attempt.profile = profile;
        s_attempt.waiting = true;
        s_attempt.failed = false;
        ++s_version;
        // GHC_NO_BROWSER: the address only printed, for a run that is hidden
        // or tested, which must not put a window up. Else it is not, as
        // whoever has it can take the sign-in and logs are passed around.
        const bool browser = !std::getenv("GHC_NO_BROWSER");
        std::cerr << "[account] signing in " << name << (browser ? "" : ": " + open) << std::endl;
        if (browser && !SDL_OpenURL(open.c_str()))
            return fail("could not open the browser");
        std::thread(wait, gen, url, poll, back).detach();
    }
}
