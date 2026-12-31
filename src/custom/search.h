#pragma once

// The custom list's search box (ui/dta/shared/search.dta): text typed on the
// keyboard, the list only the songs with it in their title, artist or album
// as it is typed. Until the game closes.
//
//   {search_box open}    the keyboard types in it, from what it last had
//   {search_box shut}    the keyboard plays again; the search stays
//   {search_box clear}   the text gone, every song listed; TRUE if it had any
//   {search_box poll}    what was typed since: list (another list to show),
//                        text (its line alone), done (Enter), cancel (Esc)
//                        or none; as many as there are, asked until none
//   {search_box field}   what it looks in, Tab's next: TITLE, ARTIST, ALBUM
//   {search_box text}    what is typed
//   {search_box line}    both: TITLE: text
//   {search_box found}   how many songs have it, for beside it
//   {search_box on}      TRUE while the list is a search's
//   {search_box type <text>}, {search_box key tab|enter|escape|backspace}
//                        a scenario's typing

namespace gh2::custom
{
    void installSearch();
}
