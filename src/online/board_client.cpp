#include "online/board_client.h"

#include "custom/text.h"
#include "formats/md5.h"
#include "online/account.h"
#include "online/discord_ipc.h"
#include "online/http.h"
#include "online/json.h"
#include "save/best.h"
#include "save/profiles.h"
#include "save/save.h"
#include "settings/ini.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <thread>

namespace gh2::board_client
{
    // The clock lane's alone, but for `untimed`.
    struct SongClock
    {
        std::string token, ticket; // the ticket empty once one was not given
        bool refused = false;      // the last not given by the service's own word, not for want of a reply
        std::atomic<Untimed> untimed{Untimed::kNo};
    };

    Untimed untimed(const std::shared_ptr<SongClock> &clock) { return clock ? clock->untimed.load() : Untimed::kNo; }

    namespace
    {
        using Clock = std::chrono::steady_clock;
        using json::Json;
        namespace fs = std::filesystem;

        constexpr size_t kTop = 100u;                // runs a board shows (the service's too)
        constexpr auto kFresh = std::chrono::seconds(30); // how long a board read is as good as new
        constexpr auto kSendGap = std::chrono::milliseconds(10500); // the service takes one run per 10 s
        // A run is answered once judged, after those waiting before it: a
        // minute for an hour's playing.
        constexpr int kJudgeSeconds = 180;
        // When a run goes again after no answer: a few times in kGiveUp, while
        // the save icon still spins for it, then 2 min, 10 min, hourly.
        constexpr std::chrono::seconds kBackoff[] = {std::chrono::seconds(5), std::chrono::seconds(10),
                                                     std::chrono::seconds(15), std::chrono::seconds(20),
                                                     std::chrono::seconds(120), std::chrono::seconds(600),
                                                     std::chrono::seconds(3600)};
        // A song's start and end are told within this, or not at all: the
        // service allows a few seconds.
        constexpr int kClockSeconds = 4;
        // How long the game's icon waits for an answer before it calls the run failed.
        constexpr auto kGiveUp = std::chrono::seconds(60);

        // A run on its way to being answered: its files in outbox/<id>/, the
        // rest in state.ini's [outbox], till it is.
        struct Job
        {
            uint64_t id = 0u;
            std::string pid; // the account it was played on, whichever profile has it now
            std::string key;
            std::string name; // the profile's as it was last sent
            uint32_t score = 0u, accuracy = 0u;
            bool fullCombo = false;
            int held = 0; // the number of the judge that could not rule on it, 0 for none
            Clock::time_point due;
            bool inflight = false, notified = false;
            bool sealing = false; // its clock's last ticket on its way
            bool left = false;    // not answered when the game last ran
            bool awaited = false; // one of those, seen on its way (left())
            size_t attempts = 0u;
            Clock::time_point started = Clock::now();
            std::function<void(const Answer &)> answered;
        };

        struct Mine
        {
            uint32_t score = 0u, stars = 0u;
            bool fullCombo = false;
            uint32_t accuracy = 0u; // their most accurate run's, which may be another
            bool anyFullCombo = false; // whether any run was one

            bool covers(uint32_t otherScore, uint32_t otherAccuracy, bool otherFullCombo) const
            {
                return otherScore <= score && otherAccuracy <= accuracy && (anyFullCombo || !otherFullCombo);
            }
        };

        struct Read
        {
            struct Player
            {
                std::string pid, name;
                int number = 0;
                uint32_t score = 0u, stars = 0u;
                bool fullCombo = false;
                std::string difficulty, controller;
            };
            std::vector<Player> rows; // best first
            std::vector<std::string> others;
            bool have = false, asking = false, wanted = false;
            Clock::time_point at; // of the last answer, good or not
        };

        // A session's settings on their way to its account and back.
        struct PrefsSync
        {
            bool pulled = false, sending = false;
            save::Prefs seen; // the profile's at the last look
            std::optional<save::Prefs> first; // and as first sent, which the service may have though no answer came
            Clock::time_point due;
        };

        // A thread of its own for requests of a kind, one after another.
        struct Lane
        {
            std::deque<std::function<void()>> tasks;
            std::condition_variable wake;
            bool started = false;
        };

        struct State
        {
            // The game's thread's alone.
            bool loaded = false;
            std::vector<Job> jobs;
            uint64_t nextJob = 1u;
            bool anyLeft = false, leftFailed = false; // runs left from the last launch (left())
            int judge = 0; // the service's judge's number, as last said
            std::map<std::string, std::map<std::string, Mine>> bests; // player id -> board -> their best on it
            std::set<std::string> minePulled;                         // player ids whose bests came home this run
            Clock::time_point mineTried;
            std::set<std::string> given;        // boards whose chart was sent
            std::set<std::string> playsSending; // player ids with a batch of plays on its way
            std::map<std::string, PrefsSync> prefs; // by session
            Clock::time_point prefsNext;

            // Shared with the threads.
            std::mutex lock;
            std::map<std::string, Read> boards;
            std::deque<std::function<void()>> done; // answers, run on the game's thread
            // A run takes seconds to judge; a board read does not wait for
            // it, nor a song's clock for either.
            Lane runs, reads, clock;
            Clock::time_point lastSend = Clock::now() - std::chrono::seconds(60); // the runs' lane's
        };

        // Never destroyed: the threads may still be running as the game exits.
        State &S()
        {
            static State *state = new State;
            return *state;
        }

        void post(Lane &lane, std::function<void()> task)
        {
            std::lock_guard lock(S().lock);
            lane.tasks.push_back(std::move(task));
            if (!lane.started)
            {
                lane.started = true;
                std::thread([&lane]
                            {
                                for (;;)
                                {
                                    std::function<void()> task;
                                    {
                                        std::unique_lock lock(S().lock);
                                        lane.wake.wait(lock, [&lane] { return !lane.tasks.empty(); });
                                        task = std::move(lane.tasks.front());
                                        lane.tasks.pop_front();
                                    }
                                    task();
                                } })
                    .detach();
            }
            lane.wake.notify_one();
        }

        // Left for tick(), on the game's thread.
        void finish(std::function<void()> closure)
        {
            std::lock_guard lock(S().lock);
            S().done.push_back(std::move(closure));
        }

        // In the runs' lane, before an upload: the service's gap since the last.
        void waitToSend()
        {
            std::this_thread::sleep_until(S().lastSend + kSendGap);
            S().lastSend = Clock::now();
        }

        // ---- the outbox ----

        fs::path folder(uint64_t id)
        {
            return fs::path(save::besideSave("outbox")) / std::to_string(id);
        }

        void put(const fs::path &path, const std::string &bytes)
        {
            ini::writeReplacing(path.string(), [&bytes](std::ofstream &out) { out << bytes; }, std::ios::binary);
        }

        std::string take(const fs::path &path)
        {
            std::ifstream in(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(in), {}};
        }

        // Its chart's file, as it was put there; empty for a disc song's.
        std::string chartName(uint64_t id)
        {
            for (const char *name : {"notes.mid", "notes.chart"})
                if (std::error_code error; fs::exists(folder(id) / name, error))
                    return name;
            return {};
        }

        // A run's files put in its folder.
        void store(uint64_t id, const std::string &run, const Chart &chart)
        {
            std::error_code ignored;
            fs::remove_all(folder(id), ignored);
            fs::create_directories(folder(id), ignored);
            put(folder(id) / "run", run);
            if (!chart.bytes.empty())
                put(folder(id) / chart.name, chart.bytes);
            if (!chart.ini.empty())
                put(folder(id) / "song.ini", chart.ini);
        }

        void keepJob(const Job &job)
        {
            save::keepState("outbox", "j" + std::to_string(job.id),
                            job.pid + "\t" + job.key + "\t" + std::to_string(job.score) + "\t" +
                                std::to_string(job.accuracy) + "\t" + std::to_string(job.held) + "\t" +
                                std::to_string(int(job.fullCombo)));
        }

        void dropJob(uint64_t id)
        {
            save::keepState("outbox", "j" + std::to_string(id), "");
            std::error_code ignored;
            fs::remove_all(folder(id), ignored);
            std::erase_if(S().jobs, [id](const Job &j) { return j.id == id; });
        }

        // Runs not answered when the game last ran.
        void load()
        {
            State &s = S();
            s.loaded = true;
            for (const auto &[name, value] : save::stateSection("outbox"))
            {
                if (name.size() < 2u || name[0] != 'j' || value.empty())
                    continue;
                Job job;
                job.id = std::strtoull(name.c_str() + 1, nullptr, 10);
                std::vector<std::string> parts;
                std::stringstream fields(value);
                for (std::string field; std::getline(fields, field, '\t');)
                    parts.push_back(field);
                if (job.id == 0u || parts.size() != 6u)
                    continue;
                job.pid = parts[0];
                job.key = parts[1];
                job.score = static_cast<uint32_t>(std::strtoul(parts[2].c_str(), nullptr, 10));
                job.accuracy = static_cast<uint32_t>(std::strtoul(parts[3].c_str(), nullptr, 10));
                job.held = std::atoi(parts[4].c_str());
                job.fullCombo = parts[5] == "1";
                job.due = Clock::now();
                job.left = true;
                s.nextJob = std::max(s.nextJob, job.id + 1u);
                s.jobs.push_back(std::move(job));
            }
        }

        // Whoever waits on the run told what came of it.
        void tell(const Job &job, const Answer &answer)
        {
            if (job.left)
                S().leftFailed |= answer.verdict != "accepted";
            else if (job.answered)
                job.answered(answer);
        }

        Job *jobById(uint64_t id)
        {
            for (Job &job : S().jobs)
                if (job.id == id)
                    return &job;
            return nullptr;
        }

        // Runs still waiting that this one, sure to be sent, is as good as.
        void dropCovered(const Job &by)
        {
            if (by.score == kUnscored)
                return;
            std::vector<uint64_t> beaten;
            for (const Job &job : S().jobs)
                if (job.id != by.id && job.score != kUnscored && job.pid == by.pid && job.key == by.key && !job.inflight &&
                    job.score <= by.score && job.accuracy <= by.accuracy && (by.fullCombo || !job.fullCombo))
                    beaten.push_back(job.id);
            for (const uint64_t id : beaten)
                dropJob(id);
        }

        std::string nameOf(int profile)
        {
            const save::Profiles profiles = save::profiles();
            return profiles.here(profile) ? profiles.names[static_cast<size_t>(profile)] : "";
        }

        // A profile's name for the service, if it was changed here since the
        // service last told it: an old one from a machine not used for a while
        // would undo a newer one.
        std::string renamed(int profile, const std::string &known)
        {
            const std::string name = nameOf(profile);
            return name == known ? "" : name;
        }

        // The profile signed in to the account now.
        std::optional<int> holder(const std::string &pid)
        {
            for (int profile = 0; profile < save::kProfiles; ++profile)
                if (const auto has = account::linked(profile); has && has->pid == pid)
                    return profile;
            return std::nullopt;
        }

        // ---- plays ----

        // state.ini's [plays]: "<player id>|<board>" counts the songs finished
        // since the last batch; "batch|<player id>" is one on its way, kept as
        // it is until answered, as the service counts its id once.
        // "name|<custom song>" is that song's title and artist, as JSON.
        constexpr size_t kPlayBoards = 500u;       // a batch's boards at most (the service's too)
        constexpr size_t kPlayNames = 48u * 1024u; // its names' bytes at most: the service takes 128 KB in all

        // The custom song a board is of, its chart's MD5; empty for a disc's.
        std::string customSong(const std::string &key)
        {
            return key.rfind("custom.", 0u) == 0u ? key.substr(7u, key.find('.', 7u) - 7u) : std::string();
        }

        // The profile's account's tally sent: the batch not yet answered, else
        // one made of what has been counted since.
        void sendPlays(int profile)
        {
            State &s = S();
            const auto has = account::linked(profile);
            if (!has || s.playsSending.count(has->pid))
                return;
            std::string batch = save::state("plays", "batch|" + has->pid);
            if (batch.empty())
            {
                const std::string mine = has->pid + "|";
                std::vector<std::pair<std::string, std::string>> counted;
                for (const auto &[name, n] : save::stateSection("plays"))
                    if (name.rfind(mine, 0u) == 0u && !n.empty() && counted.size() < kPlayBoards)
                        counted.emplace_back(name.substr(mine.size()), n);
                if (counted.empty())
                    return;
                batch = online::randomId();
                for (const auto &[key, n] : counted)
                {
                    batch += "\t" + key + "\t" + n;
                    save::keepState("plays", mine + key, "");
                }
                save::keepState("plays", "batch|" + has->pid, batch);
            }
            std::stringstream fields(batch);
            std::string id, key, n, plays, names;
            std::set<std::string> named;
            std::getline(fields, id, '\t');
            while (std::getline(fields, key, '\t') && std::getline(fields, n, '\t'))
            {
                plays += (plays.empty() ? "\"" : ",\"") + key + "\":" + n;
                const std::string song = customSong(key), name = song.empty() ? song : save::state("plays", "name|" + song);
                if (!name.empty() && names.size() + name.size() < kPlayNames && named.insert(song).second)
                    names += (names.empty() ? "\"" : ",\"") + song + "\":" + name;
            }
            s.playsSending.insert(has->pid);
            post(s.reads, [pid = has->pid, token = has->token, url = account::serviceUrl(),
                           body = "{\"batch\":\"" + id + "\",\"plays\":{" + plays + "},\"names\":{" + names + "}}", named]
                 {
                     const online::Reply reply = online::post(url + "/v1/plays", "application/json", body, token, 15);
                     finish([pid, reply, named]
                            {
                                S().playsSending.erase(pid);
                                // Counted, or never to be (400). Else it goes
                                // again with the next.
                                if (reply.status == 200 || reply.status == 400)
                                {
                                    save::keepState("plays", "batch|" + pid, "");
                                    for (const std::string &song : named)
                                        save::keepState("plays", "name|" + song, "");
                                }
                                std::cerr << "[board] plays HTTP " << reply.status << std::endl; }); });
        }

        // The judge the service has now: a run the last could not rule on
        // goes to another.
        void judgeNow(const Json &body)
        {
            State &s = S();
            if (const int judge = body.num("judge"); judge > 0)
                s.judge = judge;
            for (Job &job : s.jobs)
                if (job.held != 0 && s.judge != 0 && job.held != s.judge)
                {
                    job.held = 0;
                    job.due = Clock::now();
                    keepJob(job);
                }
        }

        // The profile's best on the board, if it is better than the one known;
        // a run waiting that beats it in nothing has nothing left to wait for,
        // and is told as taken.
        void learn(const std::string &pid, const std::string &key, const Mine &best)
        {
            State &s = S();
            Mine &mine = s.bests[pid][key];
            const uint32_t accuracy = std::max(mine.accuracy, best.accuracy);
            const bool anyFullCombo = mine.anyFullCombo || best.anyFullCombo;
            if (best.score > mine.score)
                mine = best;
            mine.accuracy = accuracy;
            mine.anyFullCombo = anyFullCombo;
            std::vector<Job> beaten;
            for (const Job &job : s.jobs)
                if (job.pid == pid && job.key == key && mine.covers(job.score, job.accuracy, job.fullCombo) && !job.inflight)
                    beaten.push_back(job);
            for (const Job &job : beaten)
            {
                dropJob(job.id);
                tell(job, {"accepted"});
            }
        }

        void retry(Job &job, const std::string &why)
        {
            const auto wait = kBackoff[std::min(job.attempts++, std::size(kBackoff) - 1u)];
            job.due = Clock::now() + wait;
            std::cerr << "[board] " << why << ", again in " << wait.count() << " s" << std::endl;
        }

        // A run the service ruled on: kept where another judge may rule
        // otherwise, else done with.
        void ruled(Job &job, const std::string &verdict, const Json &body)
        {
            const auto by = holder(job.pid);
            const Job told = job;
            const bool accepted = verdict == "accepted";
            const Answer answer{verdict, body.text("code"), body.text("why"), body.num<uint32_t>("place")};
            std::cerr << "[board] " << verdict << " "
                      << (accepted ? std::to_string(body.num<uint32_t>("score")) + " place " + std::to_string(answer.place)
                                   : answer.why)
                      << std::endl;
            if (verdict == "unjudged" || verdict == "unsupported")
            {
                job.held = std::max(1, body.num("judge"));
                job.notified = true;
                keepJob(job);
            }
            else
                dropJob(job.id);
            if (const Json *row = body.get("row"); accepted && row && row->array.size() >= 4u)
                learn(row->array[0].string, body.text("board"),
                      {row->array[1].as<uint32_t>(), row->array[2].as<uint32_t>(), row->array[3].boolean, body.num<uint32_t>("accuracy"),
                       row->array[3].boolean});
            if (const Json *you = body.get("you"); accepted && you)
                account::adoptName(you->text("pid"), told.name, you->text("name"));
            judgeNow(body);
            tell(told, answer);
            if (by)
                sendPlays(*by);
        }

        // Whether a reply is the service's own refusal, {"error": ...}, and not
        // a proxy's or a challenge page.
        bool refused(const std::optional<Json> &body)
        {
            return body && !body->text("error").empty();
        }

        // The profile on this session signed out, the service having turned it
        // away: the row offers SIGN IN again, the menus ask about it, and its
        // runs wait for it. One that has signed in anew since is on another.
        void signOut(const std::string &token)
        {
            for (int profile = 0; profile < save::kProfiles; ++profile)
                if (const auto has = account::linked(profile); has && has->token == token)
                {
                    account::unlink(profile);
                    account::setAsk(profile, true);
                }
        }

        // Up to `most`, another on every machine: what spreads their retries.
        int spread(int most)
        {
            return static_cast<int>(std::random_device{}() % static_cast<unsigned>(most));
        }

        // What the service said to run `id`, sent with the session `token`.
        void answerJob(uint64_t id, const std::string &token, const online::Reply &reply)
        {
            Job *job = jobById(id);
            if (!job)
                return;
            job->inflight = false;
            const auto body = json::parse(reply.body);
            const bool json = body && body->kind == Json::kObject;
            const std::string verdict = reply.status == 200 && json ? body->text("verdict") : "";
            for (const char *one : {"accepted", "rejected", "unjudged", "unsupported", "toolong", "outdated", "banned", "untimed"})
                if (verdict == one)
                    return ruled(*job, verdict, *body);
            // The day's runs used up: the service says so, or past the free
            // plan's requests Cloudflare answers for it, with no JSON (its
            // error 1027 page). Again after 00:00 UTC, spread over half an hour.
            if (verdict == "busy" || (!json && (reply.status == 429 || reply.body.find("1027") != std::string::npos)))
            {
                const auto now = std::chrono::system_clock::now();
                const auto tomorrow = std::chrono::floor<std::chrono::days>(now) + std::chrono::days(1);
                job->due = Clock::now() + std::chrono::duration_cast<Clock::duration>(tomorrow - now) +
                           std::chrono::seconds(spread(1800));
                std::cerr << "[board] servers busy, again after 00:00 UTC" << std::endl;
                if (!std::exchange(job->notified, true))
                    tell(*job, {"busy"});
                return;
            }
            // Too many waiting, or this player's last too recent.
            if (verdict == "later" || reply.status == 429)
            {
                const int after = verdict == "later" ? std::max(5, body->num("after")) : 11;
                job->due = Clock::now() + std::chrono::seconds(after) + std::chrono::milliseconds(spread(5000));
                return;
            }
            // The session is over (its 90 days up, or the player deleted), and
            // the run waits for another. Any other 401 (a deploy, a hiccup)
            // must not lose it: the run goes again like any other.
            if (reply.status == 401 && !refused(body))
                return retry(*job, "session turned away (HTTP 401)");
            if (reply.status == 401)
            {
                signOut(token);
                if (!std::exchange(job->notified, true))
                    tell(*job, {"signedout"});
                return;
            }
            // Only the service's own JSON turns a run away: a challenge page,
            // a 404 in a deploy or a proxy's 400 is not its word, so it goes again.
            if (json && reply.status >= 400 && reply.status < 500 && reply.status != 408)
            {
                std::cerr << "[board] run dropped, HTTP " << reply.status << std::endl;
                const Job told = *job;
                dropJob(id);
                return tell(told, {reply.status == 403 ? "banned" : "rejected", {}, "HTTP " + std::to_string(reply.status)});
            }
            // No reply, or the service failing: again later, the icon still
            // spinning for it until kGiveUp.
            retry(*job, "no answer (HTTP " + std::to_string(reply.status) + ")");
        }

        std::vector<online::Field> withChart(std::vector<online::Field> fields, const Chart &chart)
        {
            if (!chart.bytes.empty())
                fields.push_back({"chart", chart.bytes, chart.name});
            if (!chart.ini.empty())
                fields.push_back({"ini", chart.ini, "song.ini"});
            return fields;
        }

        // ---- a song's clock ----

        // In its lane: the next ticket for the last, asked for till there is
        // an answer or it is `until`. One that comes later is none: the song
        // would seem to have taken longer than it did.
        void nextTicket(SongClock &clock, const std::string &url, const std::string &body, Clock::time_point until)
        {
            online::Reply reply;
            do
            {
                reply = online::post(url + "/v1/clock", "application/json", body, clock.token, kClockSeconds);
                if (reply.status >= 200 && reply.status < 500 && reply.status != 429)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            } while (Clock::now() < until);
            const auto answer = reply.status == 200 && Clock::now() < until ? json::parse(reply.body) : std::nullopt;
            clock.ticket = answer ? answer->text("ticket") : "";
            if (!clock.ticket.empty())
                return;
            std::cerr << "[board] song not timed, HTTP " << reply.status << std::endl;
            const auto said = json::parse(reply.body);
            const bool signedOut = reply.status == 401 && refused(said);
            clock.refused = !signedOut && (reply.status == 200 ? said.has_value() : reply.status >= 400 && reply.status < 500 && refused(said));
            clock.untimed = signedOut ? Untimed::kSignedOut : Untimed::kLost;
            if (signedOut)
                finish([token = clock.token] { signOut(token); });
        }

        // The run's file sealed in its clock, and the last ticket put with it.
        // Till it is, the song's own is kept as "ended": with no reply, or a
        // game that quits first, sendDue seals it again, within the service's
        // hour. Only the service's own refusal drops the run.
        void seal(uint64_t id, const std::string &run, const std::shared_ptr<SongClock> &clock)
        {
            post(S().clock, [id, clock, hash = md5::hex(run), url = account::serviceUrl()]
                 {
                     const bool ended = clock && !clock->ticket.empty();
                     if (ended)
                     {
                         put(folder(id) / "ended", clock->ticket);
                         nextTicket(*clock, url, "{\"ticket\":\"" + clock->ticket + "\",\"run\":\"" + hash + "\"}", Clock::now() + std::chrono::seconds(20));
                     }
                     const bool timed = clock && !clock->ticket.empty();
                     if (timed)
                     {
                         put(folder(id) / "clock", clock->ticket);
                         std::error_code ignored;
                         fs::remove(folder(id) / "ended", ignored);
                     }
                     finish([id, timed, again = ended && !timed && !clock->refused,
                             signedOut = clock && clock->untimed == Untimed::kSignedOut]
                            {
                                Job *job = jobById(id);
                                if (!job)
                                    return;
                                job->sealing = false;
                                if (timed)
                                    return dropCovered(*job);
                                if (again)
                                {
                                    retry(*job, "song's end not sealed");
                                    if (signedOut && !std::exchange(job->notified, true))
                                        tell(*job, {"signedout"});
                                    return;
                                }
                                const Job told = *job;
                                dropJob(id);
                                tell(told, {"untimed"}); }); });
        }

        // Runs due go to their lane, one at a time with the service's gap, the
        // ones just played before those left from the last launch.
        void sendDue()
        {
            State &s = S();
            const auto now = Clock::now();
            if (std::any_of(s.jobs.begin(), s.jobs.end(), [](const Job &job) { return job.inflight; }))
                return;
            std::stable_partition(s.jobs.begin(), s.jobs.end(), [](const Job &job) { return !job.left; });
            for (Job &job : s.jobs)
            {
                if (job.held != 0 || job.sealing || job.due > now)
                    continue;
                // Its account signed out, or no profile there (a save that
                // could not be read has none): it waits till it is back.
                const save::Profiles profiles = save::profiles();
                const auto profile = holder(job.pid);
                if (!profiles.here(profile))
                    continue;
                const uint64_t id = job.id;
                if (std::error_code error; !fs::exists(folder(id) / "run", error))
                {
                    const Job told = job;
                    dropJob(id);
                    return tell(told, {});
                }
                if (const std::string ended = take(folder(id) / "ended"); !ended.empty())
                {
                    const auto clock = std::make_shared<SongClock>();
                    clock->token = account::linked(*profile)->token;
                    clock->ticket = ended;
                    job.sealing = true;
                    return seal(id, take(folder(id) / "run"), clock);
                }
                job.inflight = true;
                job.name = nameOf(*profile);
                const auto has = account::linked(*profile);
                post(s.runs, [id, token = has->token, name = renamed(*profile, has->name), url = account::serviceUrl()]
                     {
                         waitToSend();
                         const std::string chart = chartName(id);
                         const auto fields =
                             withChart({{"run", take(folder(id) / "run"), "run"}, {"name", name, {}}, {"clock", take(folder(id) / "clock"), {}}},
                                       {chart, chart.empty() ? "" : take(folder(id) / chart), take(folder(id) / "song.ini")});
                         const online::Reply reply = online::postForm(url + "/v1/submit", fields, token, kJudgeSeconds);
                         finish([id, token, reply] { answerJob(id, token, reply); }); });
                return;
            }
        }

        // ---- bests brought home ----

        // A board's key as the game's own bests have it: a custom song by its
        // chart alone, without what its song.ini changes (save::onlineKey).
        std::string localKey(std::string key)
        {
            const size_t dash = key.rfind("custom.", 0u) == 0u ? key.find('-') : std::string::npos;
            if (dash != std::string::npos)
                key.erase(dash, key.find('.', dash) - dash);
            // The game's own bests have a keyboard's with the guitar's.
            if (const size_t at = key.find(".keyboard"); at != std::string::npos)
                key.replace(at, 9u, ".guitar");
            return key;
        }

        void bringHome(int profile, const std::string &pid, const Json &boards)
        {
            for (const auto &[key, v] : boards.object)
            {
                if (v.kind != Json::kArray || v.array.size() < 7u)
                    continue;
                save::Best best;
                best.score = v.array[0].as<uint32_t>();
                best.streak = v.array[1].as<uint32_t>();
                best.stars = v.array[2].as<uint32_t>();
                const uint32_t hit = v.array[3].as<uint32_t>(), passed = v.array[4].as<uint32_t>();
                best.percent = hit + passed ? hit * 100u / (hit + passed) : 0u;
                const bool itsOwn = passed == 0u && hit > 0u && best.streak == hit;
                best.fullCombo = v.array[6].boolean; // of any run
                // The game keeps no best of its own for a board of failed runs.
                if (!key.ends_with(".failed"))
                    save::keepBest(localKey(key), profile, best);
                learn(pid, key, {best.score, best.stars, itsOwn, v.array[5].as<uint32_t>(), best.fullCombo});
            }
        }

        // Each signed-in profile's bests, once a launch, and the name the
        // service has for it, told the profile's.
        void pullMine()
        {
            State &s = S();
            const auto now = Clock::now();
            // Signed out, its bests come home again with the next sign-in.
            std::erase_if(s.minePulled, [](const std::string &pid) { return !holder(pid); });
            if (now - s.mineTried < std::chrono::seconds(60))
                return;
            for (int profile = 0; profile < save::kProfiles; ++profile)
            {
                const auto has = account::linked(profile);
                if (!has || s.minePulled.count(has->pid))
                    continue;
                s.mineTried = now;
                post(s.reads, [profile, token = has->token, pid = has->pid, name = nameOf(profile),
                               url = account::serviceUrl() + "/v1/mine?name=" + online::escaped(renamed(profile, has->name))]
                     {
                         const online::Reply reply = online::get(url, token, 20);
                         finish([profile, token, pid, name, reply]
                                {
                                    const auto body = json::parse(reply.body);
                                    // The profile may have signed out, or in as another, meanwhile.
                                    const auto has = account::linked(profile);
                                    if (!has || has->pid != pid)
                                        return;
                                    // The session is over, or the account banned or deleted.
                                    if ((reply.status == 401 || reply.status == 403) && refused(body))
                                    {
                                        std::cerr << "[board] turned away: " << body->text("error") << std::endl;
                                        return signOut(token);
                                    }
                                    if (reply.status != 200 || !body)
                                        return;
                                    if (const Json *boards = body->get("boards"))
                                        bringHome(profile, pid, *boards);
                                    if (const Json *you = body->get("you"))
                                        account::adoptName(pid, name, you->text("name"));
                                    if (const std::string renewed = body->text("token"); !renewed.empty())
                                        account::renew(pid, renewed);
                                    judgeNow(*body);
                                    S().minePulled.insert(pid);
                                    S().mineTried = {};
                                    std::cerr << "[board] bests brought home for profile " << profile + 1 << std::endl;
                                    sendPlays(profile);
                                }); });
                return;
            }
        }

        // ---- settings ----

        std::string jsonOf(const save::Prefs &prefs)
        {
            std::string out;
            for (const auto &[key, value] : prefs)
            {
                out += (out.empty() ? "\"" : ",\"") + key + "\":\"";
                for (const char c : value)
                    out += c == '"' || c == '\\' ? std::string{'\\', c} : std::string{c};
                out += '"';
            }
            return "{" + out + "}";
        }

        // The account's settings, as they came, for the profile: in place of
        // its own but where those were changed since `sent`.
        void takePrefs(int profile, const std::string &pid, const save::Prefs &sent, const Json &theirs)
        {
            save::Prefs prefs;
            for (const auto &[key, value] : theirs.object)
                if (value.kind == Json::kString)
                    prefs[key] = value.string;
            save::keepSyncedPrefs(profile, pid, prefs);
            const save::Prefs now = save::profilePrefs(profile);
            for (const auto &[key, value] : now)
                if (const auto was = sent.find(key); was == sent.end() || was->second != value)
                    prefs[key] = value;
            if (prefs != now)
                save::keepProfilePrefs(profile, prefs);
        }

        // Each signed-in profile's settings kept with its account's: only what
        // was changed here since they last agreed is sent, and the account's
        // are taken back, so an old machine undoes nothing. One new to the
        // account takes the account's, or gives it its first. Once a sign-in
        // or launch, then as they are changed.
        void syncPrefs()
        {
            State &s = S();
            const auto now = Clock::now();
            if (now < s.prefsNext)
                return;
            s.prefsNext = now + std::chrono::seconds(1);
            for (int profile = 0; profile < save::kProfiles; ++profile)
            {
                const auto has = account::linked(profile);
                if (!has || !save::profiles().here(profile))
                    continue;
                PrefsSync &sync = s.prefs[has->token];
                if (sync.sending || now < sync.due)
                    continue;
                const save::Prefs prefs = save::profilePrefs(profile);
                const auto synced = save::syncedPrefs(profile, has->pid);
                // A change goes once the next look finds no other.
                const bool still = std::exchange(sync.seen, prefs) == prefs;
                if (sync.pulled && synced && (prefs == *synced || !still))
                    continue;
                save::Prefs changed;
                for (const auto &[key, value] : prefs)
                    if (const auto was = synced ? synced->find(key) : save::Prefs::const_iterator{};
                        !synced || was == synced->end() || was->second != value)
                        changed[key] = value;
                sync.sending = true;
                if (!synced && !sync.first)
                    sync.first = prefs;
                post(s.reads, [profile, sent = synced ? prefs : *sync.first, token = has->token, pid = has->pid, url = account::serviceUrl(),
                               body = std::string(synced ? "{\"set\":" : "{\"first\":") + jsonOf(changed) + "}"]
                     {
                         const online::Reply reply = online::post(url + "/v1/settings", "application/json", body, token, 15);
                         finish([profile, sent, token, pid, reply]
                                {
                                    PrefsSync &sync = S().prefs[token];
                                    sync.sending = false;
                                    const auto body = json::parse(reply.body);
                                    // The profile may have signed out, or in as another, meanwhile.
                                    const auto has = account::linked(profile);
                                    if (!has || has->pid != pid)
                                        return;
                                    if ((reply.status == 401 || reply.status == 403) && refused(body))
                                        return signOut(token);
                                    std::cerr << "[board] settings HTTP " << reply.status << std::endl;
                                    const Json *theirs = body ? body->get("settings") : nullptr;
                                    if (reply.status != 200 || !theirs)
                                    {
                                        sync.due = Clock::now() + std::chrono::seconds(60);
                                        return;
                                    }
                                    takePrefs(profile, pid, sent, *theirs);
                                    sync.pulled = true; }); });
            }
        }

        // ---- boards ----

        // The board asked for, unless it is being or was just now.
        void ask(const std::string &key)
        {
            State &s = S();
            {
                std::lock_guard lock(s.lock);
                Read &read = s.boards[key];
                if (read.asking || (read.at != Clock::time_point{} && Clock::now() - read.at < kFresh))
                    return;
                read.asking = true;
            }
            post(s.reads, [key, url = account::serviceUrl() + "/v1/board?key=" + online::escaped(key)]
                 {
                     const online::Reply reply = online::get(url, {}, 10);
                     const auto body = json::parse(reply.body);
                     const Json *rows = reply.status == 200 && body ? body->get("rows") : nullptr;
                     std::vector<Read::Player> players;
                     for (const Json &r : rows ? rows->array : std::vector<Json>{})
                         if (r.array.size() >= 8u)
                             players.push_back({r.array[0].string, r.array[1].string, r.array[2].as<int>(),
                                                r.array[3].as<uint32_t>(), r.array[4].as<uint32_t>(), r.array[5].boolean,
                                                r.array[6].string, r.array[7].string});
                     std::vector<std::string> others;
                     if (const Json *its = body ? body->get("others") : nullptr)
                         for (const Json &one : its->array)
                             others.push_back(one.string);
                     std::lock_guard lock(S().lock);
                     Read &read = S().boards[key];
                     read.asking = false;
                     read.at = Clock::now();
                     if (!rows)
                         return;
                     read.have = true;
                     read.wanted = body->flag("wanted");
                     read.others = std::move(others);
                     read.rows = std::move(players); });
        }

        // The boards of one difficulty and controller that `key`'s is made of:
        // several where either word, its fifth and sixth, is "all".
        struct One
        {
            std::string key, difficulty, controller;
        };
        std::vector<One> eachBoard(const std::string &key)
        {
            size_t at = 0u;
            for (int dot = 0; dot < 4; ++dot)
                at = key.find('.', at) + 1u;
            const size_t next = key.find('.', at) + 1u, end = std::min(key.find('.', next), key.size());
            const std::string difficulty = key.substr(at, next - 1u - at), controller = key.substr(next, end - next);
            std::vector<One> each;
            for (const std::string on : {"expert", "hard", "medium", "easy"})
                for (const std::string with : {"guitar", "gamepad", "keyboard"})
                    if ((difficulty == kAll || difficulty == on) && (controller == kAll || controller == with))
                        each.push_back({key.substr(0u, at) + on + "." + with + key.substr(end), on, with});
            return each;
        }
    }

    bool on()
    {
        return account::anySignedIn();
    }

    bool signedIn(std::optional<int> profile)
    {
        return profile && account::linked(*profile);
    }

    void played(int profile, const std::string &key, const std::string &title, const std::string &artist)
    {
        const auto has = account::linked(profile);
        if (!has)
            return;
        const std::string name = has->pid + "|" + key;
        const unsigned long n = std::strtoul(save::state("plays", name).c_str(), nullptr, 10);
        // A batch takes 1000 of a board at most.
        save::keepState("plays", name, std::to_string(std::min(n + 1u, 1000ul)));
        if (const std::string song = customSong(key); !song.empty() && !title.empty())
            save::keepState("plays", "name|" + song,
                            "[" + online::jsonString(title.substr(0u, 100u)) + "," + online::jsonString(artist.substr(0u, 100u)) + "]");
    }

    bool beaten(int profile, const std::string &key, uint32_t score)
    {
        State &s = S();
        if (!s.loaded)
            load();
        const auto has = account::linked(profile);
        if (!has || score == kUnscored)
            return false;
        const auto &mine = s.bests[has->pid];
        const auto each = eachBoard(key);
        return std::any_of(each.begin(), each.end(), [&](const auto &one)
                           { return (mine.count(one.key) && score <= mine.at(one.key).score) ||
                                    std::any_of(s.jobs.begin(), s.jobs.end(), [&](const Job &job)
                                                { return job.held == 0 && job.pid == has->pid && job.key == one.key && job.score != kUnscored && score <= job.score; }); });
    }

    Left left()
    {
        State &s = S();
        bool sending = false;
        for (Job &job : s.jobs)
            if (job.left && job.held == 0 && !job.notified && holder(job.pid))
                s.anyLeft = job.awaited = sending = true;
        if (sending)
            return Left::kSending;
        // One still here was not accepted: its account signed out, say.
        const bool failed = s.leftFailed || std::any_of(s.jobs.begin(), s.jobs.end(), [](const Job &job) { return job.awaited; });
        return !s.anyLeft ? Left::kNone : failed ? Left::kFailed : Left::kSent;
    }

    bool submit(int profile, const std::string &key, uint32_t score, uint32_t accuracy, bool fullCombo,
                const std::string &run, const Chart &chart, const std::shared_ptr<SongClock> &clock,
                std::function<void(const Answer &answer)> answered)
    {
        State &s = S();
        if (!s.loaded)
            load();
        const auto has = account::linked(profile);
        if (!has)
            return false;
        const bool scored = score != kUnscored;
        if (const auto &mine = s.bests[has->pid]; scored && mine.count(key) && mine.at(key).covers(score, accuracy, fullCombo))
            return false;
        // One held is not on its way: no judge may ever take it.
        for (const Job &job : s.jobs)
            if (scored && job.held == 0 && job.score != kUnscored && job.pid == has->pid && job.key == key && score <= job.score &&
                accuracy <= job.accuracy && (job.fullCombo || !fullCombo))
                return false;
        Job job;
        job.id = s.nextJob++;
        job.pid = has->pid;
        job.key = key;
        job.score = score;
        job.accuracy = accuracy;
        job.fullCombo = fullCombo;
        job.due = Clock::now();
        job.sealing = true;
        job.answered = std::move(answered);
        // On disk before anything else: the game may quit right after a song.
        store(job.id, run, chart);
        keepJob(job);
        const uint64_t id = job.id;
        s.jobs.push_back(std::move(job));
        seal(id, run, clock);
        return true;
    }

    std::shared_ptr<SongClock> startClock(int profile, const std::string &key, float ms)
    {
        const auto has = account::linked(profile);
        if (!has)
            return nullptr;
        auto clock = std::make_shared<SongClock>();
        clock->token = has->token;
        post(S().clock, [clock, url = account::serviceUrl(), until = Clock::now() + std::chrono::seconds(kClockSeconds),
                         body = "{\"key\":\"" + key + "\",\"at\":" + std::to_string(std::lround(ms)) + "}"]
             { nextTicket(*clock, url, body, until); });
        return clock;
    }

    void endClock(const std::shared_ptr<SongClock> &clock, float ms)
    {
        if (!clock)
            return;
        post(S().clock, [clock, url = account::serviceUrl(), at = std::lround(ms), until = Clock::now() + std::chrono::seconds(kClockSeconds)]
             {
                 if (!clock->ticket.empty())
                     nextTicket(*clock, url, "{\"ticket\":\"" + clock->ticket + "\",\"at\":" + std::to_string(at) + "}", until); });
    }

    std::optional<std::vector<Row>> board(const std::string &key, std::optional<int> forProfile)
    {
        State &s = S();
        if (!on())
            return std::nullopt;
        ask(key);
        std::vector<Read::Player> rows;
        {
            std::lock_guard lock(s.lock);
            rows = s.boards[key].rows;
        }
        // Your own best is on it whatever was read: one just sent, or one the
        // service keeps off the boards (you are hidden) and shows to no one else.
        const auto me = forProfile ? account::linked(*forProfile) : std::nullopt;
        Mine best;
        std::string difficulty, controller; // best's
        if (me)
            for (const auto &[one, on, with] : eachBoard(key))
                if (const auto &mine = s.bests[me->pid]; mine.count(one) && mine.at(one).score > best.score)
                {
                    best = mine.at(one);
                    difficulty = on;
                    controller = with;
                }
        // The board may know a better one: not all of yours are always home.
        const auto own = std::find_if(rows.begin(), rows.end(), [&](const Read::Player &r) { return me && r.pid == me->pid; });
        if (best.score > 0u && (own == rows.end() || best.score > own->score))
        {
            std::erase_if(rows, [&](const Read::Player &r) { return r.pid == me->pid; });
            const auto at = std::find_if(rows.begin(), rows.end(), [&](const Read::Player &r) { return r.score < best.score; });
            if (at != rows.end() || rows.size() < kTop)
                rows.insert(at, {me->pid, me->name, me->number, best.score, best.stars, best.fullCombo, difficulty, controller});
            if (rows.size() > kTop)
                rows.resize(kTop);
        }
        // A name two rows share comes with its number.
        std::map<std::string, int> seen;
        for (const Read::Player &r : rows)
            ++seen[custom::lower(r.name)];
        std::vector<Row> out;
        for (const Read::Player &r : rows)
            out.push_back({seen[custom::lower(r.name)] > 1 && r.number > 0 ? r.name + " #" + std::to_string(r.number) : r.name,
                           r.score, r.fullCombo, me && me->pid == r.pid, r.difficulty, r.controller});
        return out;
    }

    std::vector<std::string> others(const std::string &key)
    {
        std::lock_guard lock(S().lock);
        const auto it = S().boards.find(key);
        return it == S().boards.end() ? std::vector<std::string>{} : it->second.others;
    }

    bool loading(const std::string &key)
    {
        std::lock_guard lock(S().lock);
        const auto it = S().boards.find(key);
        return it != S().boards.end() && it->second.asking && !it->second.have;
    }

    bool failed(const std::string &key)
    {
        std::lock_guard lock(S().lock);
        const auto it = S().boards.find(key);
        return it != S().boards.end() && !it->second.asking && !it->second.have;
    }

    bool wantsChart(const std::string &key)
    {
        {
            std::lock_guard lock(S().lock);
            const auto it = S().boards.find(key);
            if (it == S().boards.end() || !it->second.wanted)
                return false;
        }
        return S().given.insert(key).second;
    }

    void giveChart(int profile, const std::string &key, const Chart &chart)
    {
        const auto has = account::linked(profile);
        if (!has || chart.bytes.empty())
            return;
        const std::string song = key.substr(0u, key.find('.', key.find('.') + 1u));
        post(S().runs, [song, chart, token = has->token, url = account::serviceUrl()]
             {
                 waitToSend();
                 const online::Reply reply = online::postForm(url + "/v1/chart", withChart({{"song", song, {}}}, chart), token, kJudgeSeconds);
                 std::cerr << "[board] chart given for " << song << ", HTTP " << reply.status << std::endl; });
    }

    void tick(bool songUp)
    {
        State &s = S();
        if (!s.loaded)
            load();
        if (songUp)
            return;
        // What the threads finished, while a song was up too.
        for (;;)
        {
            std::function<void()> closure;
            {
                std::lock_guard lock(s.lock);
                if (s.done.empty())
                    break;
                closure = std::move(s.done.front());
                s.done.pop_front();
            }
            closure();
        }
        // A run still unanswered after kGiveUp is told as failed; it keeps
        // going in the outbox, and a late answer is told again. One waiting
        // for its account or another judge has its minute when it can go.
        for (Job &job : s.jobs)
            if (job.left && (job.held != 0 || !holder(job.pid)))
                job.started = Clock::now();
            else if (!job.notified && Clock::now() - job.started > kGiveUp)
            {
                job.notified = true;
                tell(job, {});
            }
        sendDue();
        pullMine();
        syncPrefs();
    }
}
