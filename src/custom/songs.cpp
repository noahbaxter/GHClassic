#include "custom/songs.h"

#include "custom/gh2_chart.h"
#include "save/save.h"

namespace gh2::custom
{
    namespace
    {
        Part s_listed = Part::Guitar, s_instrument = Part::Guitar;

        const char *nameOf(Part part) { return kPartNames[static_cast<int>(part)]; }
        bool s_leads = false;
    }

    Catalog &catalog()
    {
        static Catalog &s_catalog = *new Catalog;
        return s_catalog;
    }

    void setInstrument(Part part)
    {
        s_listed = s_instrument = part;
        sortBy(catalog().sort());
    }

    void sortBy(Sort sort) { catalog().sortBy(sort, s_leads ? nameOf(Part::Guitar) : listedName()); }

    void listLeads(bool leads)
    {
        s_leads = leads;
        sortBy(catalog().sort());
    }

    const char *listedName() { return nameOf(s_listed); }

    void play(Part part) { s_instrument = part; }

    const char *instrumentName() { return nameOf(s_instrument); }

    Part instrumentNamed(const std::string &name)
    {
        return name == "bass" ? Part::Bass : name == "rhythm" ? Part::Rhythm : Part::Guitar;
    }

    void keepListing()
    {
        save::keepState("custom", "instrument", listedName());
        save::keepState("custom", "sort", kSortNames[static_cast<int>(catalog().sort())]);
    }

    Part playedPart(uint8_t parts) { return leadPart(parts).value_or(Part::Bass); }

    Part played(const Song &song)
    {
        return s_instrument != Part::Guitar && hasPart(song.parts, s_instrument) ? s_instrument : playedPart(song.parts);
    }

    std::string playedStem(Part part)
    {
        return part == Part::Guitar || part == Part::Coop ? "guitar" : part == Part::Rhythm ? "rhythm" : "bass";
    }

    bool oneStem(const std::string &id)
    {
        const auto song = id.rfind("cs_", 0u) == 0u ? catalog().find(id) : nullptr;
        return song && song->stems.size() == 1u;
    }

    std::string base(const std::string &id, uint8_t parts, Part part)
    {
        const std::string dir = "songs/" + id + "/" + id;
        return part != playedPart(parts) ? dir + '_' + nameOf(part) : dir;
    }
}
