// GH1's career as a campaign (content/campaigns.h). GH1's archive is its own
// engine's, so nothing of it can stand in front: the campaign is the game
// disc with GH1's campaign, store, tips, guitarists and text over it, each
// made here in GH2's form from GH1's own.
//
//   campaign    GH1's tiers and cash, each tier in the GH2 venue standing in
//               for its own (gh1/songs.h), with no encores
//               (content/encores.h)
//   venues      GH1's rooms in those GH2 venues (gh1/venues.cpp)
//   store       GH1's songs, characters, guitars and finishes at GH1's
//               prices, the guitars GH2's models of the same Gibsons
//   guitars     GH2's, less the bodies GH1 has none of, each with GH1's
//               finishes of it (gh1/guitars.h), the Battle Axe locked
//               until the career is won on expert
//   characters  GH1's eight, each its GH1 guitarist (gh1/install.cpp), in
//               the root config and the UI's lists of them
//   text        GH2's locale with GH1's names and blurbs for the venues,
//               characters, guitars, finishes, videos, songs and tips
//   menus       GH1's screens and their text (gh1/menus.h), under GH2's
//               scripts fitted to them
//   music       GH1's menu loops
//   sound       GH1's stingers, for every game, and credits music (gh1/sound.h)
//   highway     GH1's art and colours on GH2's track and HUD (addHighway)

#include "gh1/career.h"

#include "content/campaigns.h"
#include "content/hidden_guitars.h"
#include "content/locale.h"
#include "content/payouts.h"
#include "disc/ark.h"
#include "formats/dtb.h"
#include "gh1/guitars.h"
#include "gh1/menu_scripts.h"
#include "gh1/menus.h"
#include "gh1/scene.h"
#include "gh1/songs.h"
#include "gh1/sound.h"
#include "gh1/venues.h"
#include "milo/milo.h"
#include "render/texture_store.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace gh2::gh1
{
    namespace
    {
        using dtb::array;
        using dtb::symbol;
        using milo::str;
        using milo::u32;

        std::string keyOf(const dtb::Node &node)
        {
            return node.type == dtb::kArray && !node.nodes.empty() ? node.nodes[0].text : node.text;
        }

        dtb::Node *child(dtb::Node &parent, const std::string &key)
        {
            for (dtb::Node &n : parent.nodes)
                if (n.type == dtb::kArray && keyOf(n) == key)
                    return &n;
            return nullptr;
        }

        bool ends(const std::string &s, const char *with)
        {
            const size_t n = std::strlen(with);
            return s.size() >= n && s.compare(s.size() - n, n, with) == 0;
        }

        // (key (price n))
        dtb::Node priced(const std::string &key, int32_t price)
        {
            return array({symbol(key), array({symbol("price"), dtb::integer(price)})});
        }

        int32_t priceOf(const dtb::Node &item)
        {
            const dtb::Node *price = dtb::find(item, "price");
            return price && price->nodes.size() > 1u ? price->nodes[1].integer : 0;
        }

        // Every symbol named `from` under `node`, as `to`.
        void replaceSymbol(dtb::Node &node, const std::string &from, const std::string &to)
        {
            if (node.type == dtb::kSymbol && node.text == from)
                node.text = to;
            for (dtb::Node &n : node.nodes)
                replaceSymbol(n, from, to);
        }

        // A #define's body, the array after it.
        void define(dtb::Node &root, const std::string &name, dtb::Node body)
        {
            for (size_t i = 0; i + 1u < root.nodes.size(); ++i)
                if (root.nodes[i].type == dtb::kDefine && root.nodes[i].text == name)
                    root.nodes[i + 1u] = std::move(body);
        }

        std::optional<dtb::Node> raw(const std::string &path)
        {
            const auto file = ark::readFile(0u, path);
            return file ? dtb::raw(*file) : std::nullopt;
        }

        // A Tex's size and bits a pixel, and where its bitmap starts: GH1's
        // Tex 8 has them from 4, GH2's 10 from 13 (texWith), then its file's
        // path and nine bytes.
        struct TexFile
        {
            uint32_t width = 0, height = 0, bpp = 0;
            size_t bitmap = 0;
        };
        std::optional<TexFile> texFile(const milo::Bytes &b)
        {
            const size_t at = u32(b, 0u) >= 10u ? 13u : 4u;
            if (b.size() < at + 16u)
                return std::nullopt;
            TexFile t;
            t.width = u32(b, at);
            t.height = u32(b, at + 4u);
            t.bpp = u32(b, at + 8u);
            size_t o = at + 12u;
            str(b, o);
            t.bitmap = o + 9u;
            if (t.bitmap > b.size())
                return std::nullopt;
            return t;
        }

        // A Mat's first texture, blend and colour: where GH1's Mat 21 has
        // them past its stages (each 60 bytes and a texture's name), and
        // where GH2's 27 has them past its name.
        struct MatLook
        {
            size_t blend = 0; // the blend, then the colour's four floats
            size_t texAt = 0; // its texture's name, GH2's
            std::string tex;
        };
        std::optional<MatLook> gh1Mat(const milo::Bytes &b)
        {
            MatLook m;
            size_t o = 4u;
            const uint32_t stages = u32(b, o);
            o += 4u;
            for (uint32_t i = 0; i < stages && o < b.size(); ++i)
            {
                o += 60u;
                const std::string tex = str(b, o);
                if (i == 0u)
                    m.tex = tex;
            }
            m.blend = o;
            return o + 20u <= b.size() ? std::optional(m) : std::nullopt;
        }
        std::optional<MatLook> gh2Mat(const milo::Bytes &b)
        {
            MatLook m;
            size_t o = 8u;
            str(b, o);
            if (o >= b.size() || b[o] != 0u)
                return std::nullopt;
            m.blend = o + 1u;
            m.texAt = m.blend + 4u + 16u + 2u + 4u + 2u + 4u + 4u + 48u;
            size_t end = m.texAt;
            if (end + 4u > b.size())
                return std::nullopt;
            m.tex = str(b, end);
            return m;
        }

        // A scene of GH2's highway or HUD, as the game gets it, with GH1's
        // art where GH1's scene has the same, or none where nothing changes.
        // A Tex of GH1's of the same name and size gives its pixels (gem.tex's
        // colours flat and bright where GH2's are shaded, the rock meter's
        // face, star power's bolts); a Mat of GH1's of the same name its
        // blend and colour, where it draws the same texture or one the scene
        // has, which it is then given.
        std::optional<milo::Bytes> withGh1(const milo::Dir &gh1, const std::string &path)
        {
            const auto file = ark::readFile(0u, path);
            auto scene = file ? milo::read(*file) : std::nullopt;
            if (!scene)
                return std::nullopt;
            // GH1's bitmaps are its own quantising of mostly the same
            // pictures, so most of them differ in their bytes alone.
            std::string changed;
            size_t texs = 0u;
            for (size_t i = 0; i < scene->entries.size(); ++i)
            {
                const auto &[cls, object] = scene->entries[i];
                const auto theirs = cls == "Tex" || cls == "Mat" ? milo::find(gh1, object) : std::nullopt;
                if (!theirs || gh1.entries[*theirs].first != cls)
                    continue;
                milo::Bytes &body = scene->bodies[i];
                const milo::Bytes &their = gh1.bodies[*theirs];
                if (cls == "Tex")
                {
                    const auto a = texFile(body), b = texFile(their);
                    if (!a || !b || a->width != b->width || a->height != b->height || a->bpp != b->bpp ||
                        std::equal(body.begin() + static_cast<std::ptrdiff_t>(a->bitmap), body.end(),
                                   their.begin() + static_cast<std::ptrdiff_t>(b->bitmap), their.end()))
                        continue;
                    milo::Bytes made =
                        texWith(body, milo::Bytes(their.begin() + static_cast<std::ptrdiff_t>(b->bitmap), their.end()), false);
                    if (made.empty())
                        continue;
                    body = std::move(made);
                    ++texs;
                    continue;
                }
                const auto a = gh2Mat(body), b = gh1Mat(their);
                if (!a || !b)
                    continue;
                // Another texture than GH1's: one the scene has, else not GH1's look.
                if (!a->tex.empty() && a->tex != b->tex)
                {
                    if (b->tex.empty() || !milo::find(*scene, b->tex))
                        continue;
                    size_t end = a->texAt;
                    str(body, end);
                    milo::Bytes named(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(a->texAt));
                    const uint32_t n = static_cast<uint32_t>(b->tex.size());
                    named.insert(named.end(), reinterpret_cast<const uint8_t *>(&n), reinterpret_cast<const uint8_t *>(&n) + 4);
                    named.insert(named.end(), b->tex.begin(), b->tex.end());
                    named.insert(named.end(), body.begin() + static_cast<std::ptrdiff_t>(end), body.end());
                    body = std::move(named);
                }
                else if (std::equal(body.begin() + static_cast<std::ptrdiff_t>(a->blend),
                                    body.begin() + static_cast<std::ptrdiff_t>(a->blend + 20u),
                                    their.begin() + static_cast<std::ptrdiff_t>(b->blend)))
                    continue;
                std::memcpy(body.data() + a->blend, their.data() + b->blend, 20u);
                changed += " " + object;
            }
            if (changed.empty() && texs == 0u)
                return std::nullopt;
            std::cerr << "[gh1] " << path << ": " << texs << " bitmaps," << changed << std::endl;
            return milo::write(*scene);
        }


        // `key` with a part of it that is a GH1 name (whole, or set off by
        // underscores) as GH2's for the same thing, or none if it has no
        // such part.
        std::optional<std::string> renamed(const std::string &key, const std::map<std::string, std::string> &names)
        {
            // Longest first: hair_metal before metal.
            std::vector<std::pair<std::string, std::string>> byLength(names.begin(), names.end());
            std::sort(byLength.begin(), byLength.end(),
                      [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
            for (const auto &[from, to] : byLength)
                for (size_t at = key.find(from); at != std::string::npos; at = key.find(from, at + 1u))
                {
                    const size_t end = at + from.size();
                    if ((at == 0u || key[at - 1u] == '_') && (end == key.size() || key[end] == '_'))
                        return key.substr(0, at) + to + key.substr(end);
                }
            return std::nullopt;
        }
    }

    void addCareer(size_t disc, const std::vector<Guitarist> &guitarists)
    {
        const dtb::Files theirs = [disc](const std::string &path) { return ark::readFile(disc, path); };
        const dtb::Files game = [](const std::string &path) { return ark::readFile(0u, path); };
        dtb::Macros none;
        auto campaign = dtb::read("config/campaign.dta", none, theirs);
        auto theirStore = dtb::read("config/store.dta", none, theirs);
        addUnlistedSongs(nullptr, theirStore ? &*theirStore : nullptr);
        const auto theirGuitars = dtb::read("config/guitars.dta", none, theirs);
        const auto theirTips = dtb::read("config/tips.dta", none, theirs);
        const auto strings = dtb::read("ghui/eng/locale.dta", none, theirs);
        const auto gameCampaign = dtb::read("config/campaign.dta", none, game);
        auto guitars = dtb::read("config/guitars.dta", none, game);
        auto tips = dtb::read("config/tips.dta", none, game);
        auto root = raw("config/gen/gh2.dtb");
        auto ui = raw("ui/gen/ui.dtb");
        auto locale = raw("ui/eng/gen/locale.dtb");
        if (!campaign || !theirStore || !theirGuitars || !theirTips || !strings || !gameCampaign ||
            !guitars || !tips || !root || !ui || !locale || guitarists.empty())
        {
            std::cerr << "[gh1] cannot read GH1's career" << std::endl;
            return;
        }

        // Campaign: the tiers in their stand-in venues, a count for the last
        // venue as GH2 keeps one, and what GH2's has that GH1's lacks.
        std::map<std::string, std::string> names; // GH1's to GH2's, for the text
        dtb::Node venues = array({symbol("venues")});
        if (dtb::Node *order = child(*campaign, "order"))
            for (size_t i = 1u; i < order->nodes.size(); ++i)
                if (!order->nodes[i].nodes.empty())
                {
                    std::string &tier = order->nodes[i].nodes[0].text;
                    names[tier] = venue(tier);
                    tier = venue(tier);
                    venues.nodes.push_back(symbol(tier));
                }
        if (dtb::Node *required = child(*campaign, "required_songs"))
            for (size_t d = 1u; d < required->nodes.size(); ++d)
                if (required->nodes[d].nodes.size() == 2u)
                    required->nodes[d].nodes.push_back(required->nodes[d].nodes[1]);
        for (const dtb::Node &n : gameCampaign->nodes)
            if (n.type == dtb::kArray && !dtb::find(*campaign, keyOf(n)))
                campaign->nodes.push_back(n);

        // Guitars: the bodies GH1 has, each with GH1's finishes of it in
        // GH1's order, and everything that is no body of either's (basses).
        std::map<std::string, dtb::Node> gameSkins; // GH2's, by key
        for (const dtb::Node &guitar : guitars->nodes)
            if (const dtb::Node *skins = dtb::find(guitar, "skins"))
                for (size_t i = 1u; i < skins->nodes.size(); ++i)
                    gameSkins[keyOf(skins->nodes[i])] = skins->nodes[i];
        // The Battle Axe under GH1's name for it: a guitar no store sells is
        // a band's from the start unless it is named battleaxe
        // (ProfileState::InitGuitars, 0x13a888), so it is locked as GH1's
        // is, until its career is won on expert (menus.dta).
        if (dtb::Node *axe = child(*guitars, "battleaxe_reward"))
        {
            axe->nodes[0].text = "battleaxe";
            // Outside a career it is a finish of GH2's (content/campaigns.h).
            axe->nodes.push_back(array({symbol("as"), symbol("battleaxe_reward")}));
            std::erase_if(axe->nodes, [](const dtb::Node &n) { return keyOf(n) == "require" || keyOf(n) == "difficulty"; });
        }
        std::set<std::string> bodies;
        for (const dtb::Node &guitar : theirGuitars->nodes)
        {
            dtb::Node *ours = child(*guitars, body(keyOf(guitar)));
            dtb::Node *skins = ours ? child(*ours, "skins") : nullptr;
            const dtb::Node *theirSkins = dtb::find(guitar, "skins");
            if (!skins || !theirSkins)
                continue;
            bodies.insert(keyOf(*ours));
            skins->nodes.resize(1u);
            for (size_t i = 1u; i < theirSkins->nodes.size(); ++i)
            {
                const Finish *f = finish(keyOf(theirSkins->nodes[i]));
                if (!f)
                    continue;
                if (f->outfit)
                    skins->nodes.push_back(array({symbol(f->key), array({symbol("outfit"), symbol(f->outfit)}),
                                                  array({symbol("mat"), symbol(f->mat)})}));
                else if (const auto own = gameSkins.find(f->key); own != gameSkins.end())
                    skins->nodes.push_back(own->second);
            }
        }
        for (const Unoffered &u : kUnoffered)
            if (dtb::Node *guitar = child(*guitars, u.guitar))
                if (dtb::Node *skins = child(*guitar, "skins"))
                    skins->nodes.push_back(array({symbol(u.finish.key), array({symbol("outfit"), symbol(u.finish.outfit)}),
                                                  array({symbol("mat"), symbol(u.finish.mat)})}));
        guitars->nodes.push_back(
            array({symbol(kExtra.guitar), array({symbol("type"), symbol("guitar")}),
                   array({symbol("skins"), array({symbol(kExtra.finish.key), array({symbol("outfit"), symbol(kExtra.finish.outfit)}),
                                                  array({symbol("mat"), symbol(kExtra.finish.mat)})})})}));
        bodies.insert(kExtra.guitar);
        std::erase_if(guitars->nodes, [&](const dtb::Node &guitar)
                      {
                          const dtb::Node *type = dtb::find(guitar, "type");
                          const bool isGuitar = type && type->nodes.size() > 1u && type->nodes[1].text == "guitar";
                          return guitar.type == dtb::kArray && isGuitar && bodies.count(keyOf(guitar)) == 0u;
                      });

        // Store.
        dtb::Node store = array({});
        dtb::Node list = array({symbol("guitar")});
        if (const dtb::Node *sold = dtb::find(*theirStore, "guitar"))
            for (size_t i = 1u; i < sold->nodes.size(); ++i)
                list.nodes.push_back(priced(body(keyOf(sold->nodes[i])), priceOf(sold->nodes[i])));
        store.nodes.push_back(list);
        list = array({symbol("skin")});
        if (const dtb::Node *sold = dtb::find(*theirStore, "skin"))
            for (size_t i = 1u; i < sold->nodes.size(); ++i)
                if (const Finish *f = finish(keyOf(sold->nodes[i])))
                    list.nodes.push_back(priced(f->key, priceOf(sold->nodes[i])));
        for (const Unoffered &u : kUnoffered)
            list.nodes.push_back(priced(u.finish.key, u.price));
        store.nodes.push_back(list);
        if (const dtb::Node *sold = dtb::find(*theirStore, "song"))
            store.nodes.push_back(*sold);
        // GH1's three videos, each a file in its archive (below).
        std::vector<std::string> videos;
        if (const dtb::Node *sold = dtb::find(*theirStore, "video"))
        {
            store.nodes.push_back(*sold);
            for (size_t i = 1u; i < sold->nodes.size(); ++i)
                if (const dtb::Node *file = dtb::find(sold->nodes[i], "file"); file && file->nodes.size() > 1u)
                    videos.push_back(file->nodes[1].text);
        }
        else
            store.nodes.push_back(array({symbol("video")}));
        list = array({symbol("character")});
        std::map<std::string, std::string> characters; // GH1's folder to GH2's character
        for (const Guitarist &g : guitarists)
            characters[g.folder] = g.character;
        dtb::Node soldCharacters = array({});
        if (const dtb::Node *sold = dtb::find(*theirStore, "character"))
            for (size_t i = 1u; i < sold->nodes.size(); ++i)
                if (const auto it = characters.find(keyOf(sold->nodes[i])); it != characters.end())
                {
                    list.nodes.push_back(priced(it->second, priceOf(sold->nodes[i])));
                    soldCharacters.nodes.push_back(symbol(it->second));
                }
        store.nodes.push_back(list);
        store.nodes.push_back(array({symbol("outfit")}));
        // The controller and the air guitar, cheats' on GH1's disc, are its
        // store's (content/hidden_guitars.h).
        offerHiddenGuitars(*guitars, store, true);

        // Tips: GH1's are the general ones.
        if (dtb::Node *general = child(*tips, "tips_general"))
        {
            general->nodes.resize(1u);
            general->nodes.insert(general->nodes.end(), theirTips->nodes.begin(), theirTips->nodes.end());
        }

        // Characters, in the root config and the UI's lists, in the order
        // GH1's hero screen steps through them (its career.dta's
        // navigator): its first two are the players' defaults (main.dta).
        static const char *const kOrder[] = {"metal", "classic", "alterna", "hair_metal",
                                             "punk",  "nu_metal", "hiphop",  "grim"};
        std::vector<Guitarist> ordered;
        for (const char *folder : kOrder)
            for (const Guitarist &g : guitarists)
                if (std::string(g.folder) == folder)
                    ordered.push_back(g);
        dtb::Node config = array({symbol("characters")}), all = array({}), outfits = array({});
        std::string first, second;
        for (const Guitarist &g : ordered)
        {
            config.nodes.push_back(array({symbol(g.character), array({symbol(g.name())})}));
            all.nodes.push_back(symbol(g.character));
            outfits.nodes.push_back(symbol(g.name()));
            names[g.folder] = g.character;
            if (first.empty())
                first = g.name();
            else if (second.empty())
                second = g.name();
        }
        if (dtb::Node *n = child(*root, "characters"))
            *n = config;
        if (dtb::Node *n = child(*root, "venues"))
            *n = venues;
        define(*ui, "CHARACTERS", array({all}));
        define(*ui, "LOAD_CHARACTERS", array({outfits}));
        define(*ui, "STORE_CHARACTERS", soldCharacters);
        define(*ui, "STORE_OUTFITS", array({}));

        // Text: GH1's for what it names, by GH2's names for them.
        std::map<std::string, std::string> text;
        std::set<std::string> songs;
        if (const dtb::Node *sold = dtb::find(*theirStore, "song"))
            for (size_t i = 1u; i < sold->nodes.size(); ++i)
                songs.insert(keyOf(sold->nodes[i]));
        // The store heads a song with the token of its name, which GH1
        // has no text for: its title is with the song.
        if (auto theirSongs = dtb::read("config/songs.dta", none, theirs))
            for (addUnlistedSongs(&*theirSongs, nullptr); const std::string &song : songs)
                if (const dtb::Node *entry = dtb::find(*theirSongs, song))
                    if (const dtb::Node *name = dtb::find(*entry, "name"); name && name->nodes.size() > 1u)
                        text[song] = name->nodes[1].text;
        for (const dtb::Node &entry : strings->nodes)
        {
            if (entry.type != dtb::kArray || entry.nodes.size() < 2u)
                continue;
            const std::string key = keyOf(entry);
            const std::string stem = key.substr(0, key.rfind("_shop_desc") == std::string::npos ? key.size() : key.rfind("_shop_desc"));
            // The tips, the videos, the store's songs, its headings and each
            // category's blurb keep their names.
            static const std::set<std::string> kStore = {"category_cost", "guitar_shop_desc", "skin_shop_desc",
                                                         "song_shop_desc", "character_shop_desc"};
            const auto starts = [&](const char *with) { return key.rfind(with, 0) == 0; };
            // A guitar's name or a finish's, and what the picker and the
            // store say of it, by its key here. The Battle Axe and the
            // scythe are named as both.
            const std::string of = stem != key ? stem : ends(key, "_desc") ? key.substr(0, key.size() - 5u) : key;
            const Finish *f = finish(of);
            const bool guitar = dtb::find(*theirGuitars, of) != nullptr && bodies.count(body(of)) != 0u;
            if (f)
                text[f->key + key.substr(of.size())] = entry.nodes[1].text;
            if (guitar)
                text[body(of) + key.substr(of.size())] = entry.nodes[1].text;
            if (f || guitar)
                continue;
            if (const auto as = renamed(key, names))
                text[*as] = entry.nodes[1].text;
            else if (starts("loading_tip") || starts("video") || starts("store_") || songs.count(stem) != 0u ||
                     kStore.count(key) != 0u)
                text[key] = entry.nodes[1].text;
        }
        // The disc has no blurb for a song it does not list: none, where
        // the store would show the token.
        for (const std::string &song : songs)
            text.try_emplace(song + "_shop_desc", "");
        const size_t layer = ark::addLayer(std::nullopt);
        // GH1's intro movie, in its archive, where GH2 plays its own
        // (splash.dta's CUT_SCENE_VIDEO in each).
        ark::lend(layer, "videos/intro.pss", disc, "videos/ghintro.pss");
        for (const std::string &video : videos)
            ark::lend(layer, "videos/" + video, disc, "videos/" + video);
        addSounds(layer, disc);
        const std::set<std::string> scenes = addMenus(layer, disc, text);
        for (dtb::Node &entry : locale->nodes)
            if (const auto it = text.find(keyOf(entry)); entry.type == dtb::kArray && entry.nodes.size() > 1u && it != text.end())
            {
                entry.nodes[1] = dtb::string(it->second);
                text.erase(it);
            }
        // What GH2's locale has no token for is GH1's alone, so every game's
        // has it: GH1's venue map shows in quickplay under any menus
        // (quickplay_pickers.dta).
        for (const auto &[key, value] : text)
        {
            locale->nodes.push_back(array({symbol(key), dtb::string(value)}));
            locale::add(key, value);
        }

        ark::addFile(layer, "config/gen/gh2.dtb", dtb::write(*root));
        // GH1 keeps a wallet and a store to each difficulty; here, as in
        // GH2, a band has one of each, paid for across the four.
        if (!scalePayouts(*campaign, store))
            std::cerr << "[gh1] cannot scale GH1's cash to its store" << std::endl;
        ark::addFile(layer, "config/gen/campaign.dtb", dtb::write(*campaign));
        ark::addFile(layer, "config/gen/store.dtb", dtb::write(store));
        ark::addFile(layer, "config/gen/guitars.dtb", dtb::write(*guitars));
        ark::addFile(layer, "config/gen/tips.dtb", dtb::write(*tips));
        // GH1's credits, which the credits screen reads as it opens
        // (CreditsPanel::Load, 0x143bd8).
        if (const auto credits = dtb::read("config/credits.dta", none, theirs))
            ark::addFile(layer, "config/gen/credits.dtb", dtb::write(*credits));
        // Menu music: GH1's loops, which its disc has under their own names
        // (sfx/streams), streamed as GH1 plays them: they are twice the size
        // of the loops GH2 holds in memory.
        auto synth = raw("config/gen/synth.dtb");
        const auto theirSynth = dtb::read("config/synth.dta", none, theirs);
        const dtb::Node *theirMusic = theirSynth ? dtb::find(*theirSynth, "metamusic") : nullptr;
        const dtb::Node *loops = theirMusic ? dtb::find(*theirMusic, "music") : nullptr;
        if (dtb::Node *music = synth ? child(*synth, "metamusic") : nullptr; music && loops)
        {
            if (dtb::Node *n = child(*music, "music"))
                *n = *loops;
            if (dtb::Node *n = child(*music, "play_from_memory"); n && n->nodes.size() > 1u)
                n->nodes[1] = dtb::integer(0);
            ark::addFile(layer, "config/gen/synth.dtb", dtb::write(*synth));
        }
        ark::addFile(layer, "ui/gen/ui.dtb", dtb::write(*ui));
        ark::addFile(layer, "ui/eng/gen/locale.dtb", dtb::write(*locale));
        // GH2's screens' scripts (ui/init.dta includes each), fitted to GH1's
        // screens, and with the outfits they name: the main menu's two
        // defaults and the difficulty screen's guitarist.
        if (const auto init = raw("ui/gen/init.dtb"))
            for (const dtb::Node &include : init->nodes)
            {
                if (include.type != dtb::kInclude)
                    continue;
                const std::string name = include.text.substr(0, include.text.rfind('.'));
                const std::string script = "ui/gen/" + name + ".dtb";
                auto file = raw(script);
                if (!file)
                    continue;
                const bool fitted = fitScript(*file, scenes);
                if (name == "career")
                    openEasyStore(*file);
                if (name == "main" || name == "career")
                {
                    replaceSymbol(*file, "punk1", first);
                    replaceSymbol(*file, "rockabill1", second.empty() ? first : second);
                }
                else if (!fitted)
                    continue;
                ark::addFile(layer, script, dtb::write(*file));
            }
        // The store shows a character it sells by the character's name, as
        // GH2's sold characters' outfits are named: the guitarist again.
        const dtb::Node *sold = dtb::find(store, "character");
        for (const Guitarist &g : guitarists)
            if (sold && dtb::find(*sold, g.character))
                for (const char *suffix : {"", "_ui"})
                    if (auto file = ark::readFile("char/" + g.name() + "/og/gen/" + g.name() + suffix + ".milo_ps2"))
                        ark::addFile(layer, std::string("char/") + g.character + "/og/gen/" + g.character + suffix + ".milo_ps2",
                                     std::move(*file));
        addVenues(layer, disc);
        campaigns::add("gh1", layer);
    }

    namespace
    {
        std::optional<size_t> s_highwayDisc; // the GH1 disc addHighway was given
    }

    void addHighway(size_t disc)
    {
        const std::pair<const char *, std::vector<std::string>> kScenes[] = {
            {"track/gen/track.rnd_ps2", {"track/gen/track.milo_ps2"}},
            {"hud/gen/hud.rnd_ps2", ark::paths(0u, "hud/gen/")},
        };
        for (const auto &[from, paths] : kScenes)
        {
            // GH1's scene, read the first time one of these is made.
            const auto gh1 = std::make_shared<std::optional<milo::Dir>>();
            for (const std::string &path : paths)
            {
                // Co-op's scenes stay GH2's: GH1 has no co-op.
                const std::string name = path.substr(path.find_last_of('/') + 1u);
                if (!ends(path, ".milo_ps2") || name.rfind("coop_", 0) == 0)
                    continue;
                ark::addMade(
                    0u, path,
                    [disc, from = std::string(from), path, gh1]() -> std::optional<ark::Made>
                    {
                        if (!*gh1)
                            *gh1 = loadScene(disc, from);
                        auto bytes = *gh1 ? withGh1(**gh1, path) : std::nullopt;
                        return bytes ? std::optional(ark::held(std::move(*bytes))) : std::nullopt;
                    },
                    [] { return campaigns::gh1Highway(); });
            }
        }
        s_highwayDisc = disc;
    }

    std::shared_ptr<const TextureData> highwayGemArt(bool fromGh1)
    {
        static std::shared_ptr<const TextureData> s_art[2];
        static bool s_tried[2] = {false, false};
        const size_t which = fromGh1 ? 1u : 0u;
        if (s_tried[which] || (fromGh1 && !s_highwayDisc))
            return s_art[which];
        s_tried[which] = true;
        // GH2's own, not what is served over it while the highway is GH1's.
        const auto file = ark::readOwn(0u, "track/gen/track.milo_ps2");
        const auto scene = file ? milo::read(*file) : std::nullopt;
        const auto at = scene ? milo::find(*scene, "gem.tex") : std::nullopt;
        if (!at)
            return nullptr;
        milo::Bytes body = scene->bodies[*at];
        if (fromGh1)
        {
            const auto theirs = loadScene(*s_highwayDisc, "track/gen/track.rnd_ps2");
            const auto theirAt = theirs ? milo::find(*theirs, "gem.tex") : std::nullopt;
            if (!theirAt)
                return nullptr;
            const milo::Bytes &their = theirs->bodies[*theirAt];
            const auto a = texFile(body), b = texFile(their);
            if (!a || !b || a->width != b->width || a->height != b->height || a->bpp != b->bpp)
                return nullptr;
            body = texWith(body, milo::Bytes(their.begin() + static_cast<std::ptrdiff_t>(b->bitmap), their.end()), false);
            if (body.empty())
                return nullptr;
        }
        s_art[which] = textures::decodeTex(body, scene->version, true);
        return s_art[which];
    }
}
