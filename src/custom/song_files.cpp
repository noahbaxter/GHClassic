#include "custom/song_files.h"

#include "content/games.h"
#include "content/setlist_printout.h"
#include "content/vgs.h"
#include "custom/audio.h"
#include "custom/cast.h"
#include "custom/gh2_chart.h"
#include "custom/songs.h"
#include "custom/text.h"
#include "formats/dtb.h"
#include "gameplay/extended/guitar/gem_kinds.h"
#include "gh1/face.h"
#include "render/texture_store.h"
#include "script.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>

namespace gh2::custom
{
    namespace
    {
        namespace fs = std::filesystem;

        // Each song's files, songs/<id>/<id>.mid and the rest, made as the
        // game reads them.
        constexpr const char *kFiles = "songs/cs_";

        // ui/image/ghc_art_<id>.png, as the script sets it on a Tex: a
        // stand-in for the song's album art, kept on the host
        // (render/texture_store.h). None for a song without.
        constexpr const char *kArtFiles = "ui/image/gen/ghc_art_";

        // Songs in the game's config at once: the list's window and those
        // listed last, so scrolling back and forth makes few again. Each is
        // a kilobyte or so of the game's heap.
        constexpr size_t kMostEntries = 256u;

        // The song last started, whose sections the locale names.
        std::shared_ptr<const Song> s_playing;
        std::string s_playingId;

        // Each song in the config, by when it was last listed.
        std::map<std::string, uint64_t> s_entries;
        uint64_t s_listings = 0u;

        std::string entry(const Song &song, const std::string &id)
        {
            using dtb::array;
            using dtb::integer;
            using dtb::real;
            using dtb::symbol;
            const std::string dir = "songs/" + id + "/" + id;
            dtb::Node out = array({
                symbol(id),
                array({symbol("name"), dtb::string(title(song))}),
                array({symbol("artist"), dtb::string(plain(tag(song.tags, "artist").value_or("")))}),
                array({symbol("caption"), symbol("performed_by")}),
                array({
                    symbol("song"),
                    array({symbol("name"), symbol(dir)}),
                    array({symbol("tracks"), array({array({symbol("guitar"), array({integer(2), integer(3)})})})}),
                    array({symbol("pans"), array({real(-1.0f), real(1.0f), real(-1.0f), real(1.0f)})}),
                    array({symbol("vols"), array({real(0.0f), real(0.0f), real(0.0f), real(0.0f)})}),
                    array({symbol("cores"), array({integer(-1), integer(-1), integer(1), integer(1)})}),
                    array({symbol("midi_file"), symbol(dir + ".mid")}),
                }),
                array({symbol("bank"), symbol("sfx/song_default")}),
                array({symbol("anim_tempo"), symbol(bandFast(song) ? "kTempoFast" : "kTempoMedium")}),
            });
            if (const char *front = bandFront(song))
            {
                dtb::Node band = array({symbol("band"), symbol("metal_bass"), symbol("metal_drummer")});
                if (*front)
                    band.nodes.push_back(symbol(front));
                out.nodes.push_back(std::move(band));
            }
            // Fifteen seconds from song.ini's start, 30 s in where it has
            // none, kept inside the song: GH2 waits forever on audio past
            // the end.
            const int length = static_cast<int>(song.length * 1000.0);
            const int preview = std::clamp(static_cast<int>(number(song.tags, "preview_start_time").value_or(30000)), 0,
                                           std::max(length - 15000, 0));
            out.nodes.push_back(array({symbol("preview"), integer(preview), integer(std::min(preview + 15000, length))}));
            const Cast cast = castOf(song.tags);
            out.nodes.push_back(array({
                symbol("quickplay"),
                array({symbol("character_outfit"), symbol(cast.outfit)}),
                array({symbol("guitar"), symbol(cast.guitar)}),
                array({symbol("venue"), symbol(cast.venue)}),
            }));
            return dtb::text(out);
        }

        // The chart in GH2's form, made from the song's folder, PART GUITAR
        // that part.
        std::optional<Gh2Chart> gh2Of(const Song &song, Part part)
        {
            std::string why;
            const auto chart = parseSongChart(song.chart, songFile(songPath(song, song.chart)), options(song.tags), why);
            const double length = number(song.tags, "song_length").value_or(0) / 1000.0;
            auto gh2 = chart ? toGh2(*chart, length, part) : std::nullopt;
            if (!gh2)
                std::cerr << "[custom] " << utf8(song.dir) << ": chart no longer reads" << (why.empty() ? "" : ": " + why)
                          << std::endl;
            return gh2;
        }

        // What each chart made sings, by its path less its extension, so its
        // lip sync needn't read the chart again.
        std::mutex s_sungMutex;
        std::map<std::string, std::vector<Sung>> s_sung;

        // The chart at `path`, and beside it its gems' kinds, for the engine
        // to take as the song loads (gameplay/extended/guitar/gem_kinds.h),
        // and when GH1's singer opens its mouth (gh1/face.h), by its id.
        std::optional<ark::Made> chartOf(const std::string &path, const std::string &id, const Song &song, Part part)
        {
            const auto gh2 = gh2Of(song, part);
            if (!gh2)
                return std::nullopt;
            guitar::setGems(path, gh2->gems, gh2->hopoThreshold);
            gh1::addSinging(id, mouthOpen(mouthShapes(gh2->sung)));
            {
                const std::lock_guard lock(s_sungMutex);
                s_sung[path.substr(0u, path.rfind('.'))] = gh2->sung;
            }
            return ark::held(gh2->mid);
        }

        // Its singer's lip sync at `path`: GH2's blink track (its blinks)
        // with the mouth's shapes from what is sung (custom/lipsync.h).
        std::optional<ark::Made> vocOf(const std::string &path, const Song &song, Part part)
        {
            static const auto s_blink =
                ark::readFile(games::disc("gh2").value_or(0u), "songs/_blinktrack/_blinktrack.voc");
            if (!s_blink)
                return std::nullopt;
            std::optional<std::vector<Sung>> sung;
            {
                const std::lock_guard lock(s_sungMutex);
                if (const auto it = s_sung.find(path.substr(0u, path.rfind('.'))); it != s_sung.end())
                {
                    sung = std::move(it->second);
                    s_sung.erase(it);
                }
            }
            if (!sung)
                if (auto gh2 = gh2Of(song, part))
                    sung = std::move(gh2->sung);
            return ark::held(sung ? withMouth(*s_blink, mouthShapes(*sung)) : *s_blink);
        }

        // songs/<id>/<id>[_bass|_rhythm].<mid|vgs|voc>: its chart, audio and
        // lip sync for its own part, or for the bass or rhythm where it has
        // one besides.
        std::optional<ark::Made> fileOf(const std::string &path)
        {
            const size_t slash = path.find('/', 6u), dot = path.rfind('.');
            if (slash == std::string::npos || dot == std::string::npos || dot < slash)
                return std::nullopt;
            const std::string id = path.substr(6u, slash - 6u);
            const auto song = catalog().find(id);
            if (!song)
                return std::nullopt;
            const std::string name = path.substr(slash + 1u, dot - slash - 1u), ext = path.substr(dot);
            const Part part = name == id + "_bass"     ? Part::Bass
                              : name == id + "_rhythm" ? Part::Rhythm
                                                       : playedPart(song->parts);
            if (!hasPart(song->parts, part) || (name != id && name != id + '_' + kPartNames[static_cast<int>(part)]))
                return std::nullopt;
            if (ext == ".mid")
                return chartOf(path, id, *song, part);
            if (ext == ".vgs")
                return madeMix(path, *song, playedStem(part));
            if (ext == ".voc")
                return vocOf(path, *song, part);
            return std::nullopt;
        }

        std::optional<ark::Made> artFile(const std::string &path)
        {
            const std::string suffix = ".png_ps2";
            const size_t prefix = std::char_traits<char>::length(kArtFiles);
            if (path.size() <= prefix + suffix.size() || path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0)
                return std::nullopt;
            const auto song = catalog().find(path.substr(prefix, path.size() - prefix - suffix.size()));
            if (!song || song->art.empty())
                return std::nullopt;
            const fs::path art = songPath(*song, song->art);
            // Drawn from the bytes the list waited for ({custom art}).
            const auto file = [song, art]
            {
                const auto held = heldArt(*song);
                return held ? std::string(held->begin(), held->end()) : songFile(art);
            };
            std::vector<uint8_t> standIn = textures::standIn(
                textures::add({.path = utf8(art), .file = file}), setlist_printout::kArtStandIn, setlist_printout::kArtStandIn);
            return standIn.empty() ? std::nullopt : std::optional(ark::held(std::move(standIn)));
        }
    }

    void readyEntries(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const std::vector<std::string> &ids)
    {
        ++s_listings;
        std::string text;
        for (const std::string &id : ids)
        {
            if (!s_entries.count(id))
            {
                const auto song = catalog().find(id);
                if (!song)
                    continue;
                text += "{push_back {find $syscfg songs} " + entry(*song, id) + "}\n";
            }
            s_entries[id] = s_listings;
        }
        if (s_entries.size() > kMostEntries)
        {
            std::vector<std::pair<uint64_t, std::string>> byAge;
            for (const auto &[id, when] : s_entries)
                if (when != s_listings && id != s_playingId)
                    byAge.emplace_back(when, id);
            std::sort(byAge.begin(), byAge.end());
            for (size_t i = 0; i < byAge.size() && s_entries.size() > kMostEntries; ++i)
            {
                const std::string &id = byAge[i].second;
                text += "{remove_elem {find $syscfg songs} {find $syscfg songs " + id + "}}\n";
                s_entries.erase(id);
            }
        }
        if (!text.empty())
            script::run(rdram, ctx, runtime, text);
    }

    std::string startSong(const std::string &id, std::shared_ptr<const Song> song, Part part)
    {
        s_playing = std::move(song);
        s_playingId = id;
        // Its audio opened again, read whole (audio.h), if a preview had it.
        for (const char *suffix : {".vgs", "_bass.vgs", "_rhythm.vgs"})
            vgs::reopen("songs/" + id + "/" + id + suffix);
        return base(id, s_playing->parts, part);
    }

    std::shared_ptr<const Song> playingSong() { return s_playing; }

    board_client::Chart sentChart(const Song &song)
    {
        board_client::Chart out;
        out.name = lower(song.chart).ends_with(".mid") ? "notes.mid" : "notes.chart";
        out.bytes = songFile(songPath(song, song.chart));
        out.ini = songFile(songPath(song, "song.ini"));
        if (out.ini.empty())
        {
            out.ini = "[song]\n";
            for (const auto &[key, value] : song.tags)
                out.ini += key + " = " + value + "\n";
        }
        return out;
    }

    std::string boardName(const Song &song)
    {
        const Options said = options(song.tags);
        std::string name = song.chartMd5;
        if (said.hopoFrequency || said.eighthNoteHopo)
        {
            // In the chart's own ticks, so the chart is read for it, once.
            static std::map<std::string, std::string> s_names;
            const std::string key = name + " " + std::to_string(said.hopoFrequency.value_or(0u)) + (said.eighthNoteHopo ? "e" : "");
            const auto [known, added] = s_names.try_emplace(key, name);
            if (added)
            {
                std::string why;
                const auto chart = parseSongChart(song.chart, songFile(songPath(song, song.chart)), said, why);
                if (chart && chart->hopoThreshold)
                    known->second += "-h" + std::to_string(*chart->hopoThreshold);
            }
            name = known->second;
        }
        return name + (said.starPowerOn103 && lower(song.chart).ends_with(".mid") ? "-s103" : "");
    }

    void installSongFiles()
    {
        ark::addMaker(kFiles, fileOf);
        ark::addMaker(kArtFiles, artFile);
    }
}
