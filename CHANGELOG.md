# Changelog

## v0.10.1

### Changes
- Boot logos are now enabled by default
- Loading setting has been added to RecompLauncher
- Leaderboard ladder options now show a sample ladder in game to make it more obvious what's changing
- Tap notes now have a unique appearance to match GH1's flat style gems

### Bugs
- Streak sounds would play when the streak itself was not visible in attract mode
- Names on the ladder could not render digits from 5 to 9
- Fixed grey blocks appearing from a stage light in the GH2 Battle venue

## v0.10

### New
- Online leaderboards are here!
  - Sign in with a Discord account to submit your runs from career, quickplay and Pro Face-Off. This is found in the profile->leaderboards options menu, accessed by pressing select when not in a song
  - Watch as your rank rises while you play (Quickplay only)
  - Supports all official game sets, plus any customs you throw in
  - Runs are deemed invalid if you pause, lose connection, or the game stutters mid-song. The server will also reject runs it suspects of modifying the client to ensure a fair experience
  - **Don't cheat or name yourself something offensive or I WILL ban you!**
- Parts are now directly selectable in quickplay and practice (more to come)
- The customs setlist can now be text searched by title, artist or album
- Judgements (optional for the sweaties)
  - Every note hit gets rated by your precision against the exact timing, with some fun DDR inspired popups
- Player profiles have been revamped
  - Leaderboard settings to change how ladders appear in game
  - Highway settings now include color profiles, star power effects, note appearance, and more
  - HUD settings in case you prefer a more stock experience
  - Highway and HUD settings are synced when signed in, and the client downloads any scores and FCs from the server
- No fail has been expanded to offer FC Only mode, where a single miss or overstrum ends your run (for the masochists out there)
- In Pro Face-Off players can now choose their own difficulties
- Custom songs now show your best percent or a crown in the song list
- Added optional Discord RPC status that shares the song you're playing
- Band and profile name inputs can now be typed directly if you prefer
- Added RecompLauncher support (thanks @leinrohj)

### Changes
- Hit detection has been majorly reworked to judge inputs based on real-time rather than frame-time, so control inputs are now consistently read every 1ms no matter your framerate
  - This removes an average delay of about 8 ms at 60 fps, but likely requires recalibrating
  - Should fix an issue where during frame stutters notes that should hit would instead miss
- Removed all loading screens, but feel free to set loading to authentic if you miss them <3
- The GH1 note engine now fully matches retail behaviour rather than the debug build it was originally referenced from
- Quickplay now remembers your previous picks for character, guitar, venue, and difficulty (thanks @AlvaroUrtubia)
- Hitting every note in a chart now guarantees five stars
- The streak counter is now gold to indicate an FC run. With judgements on, it turns pearl for PFC, or rainbow for an MFC
- Mute on miss can now be set to only apply to songs with stems, since muting without stems completely drops the entire song audio
- The client now reopens at the size and position it was closed at
- Settings have been regrouped and shuffled a bit
- The update prompt can now download new builds directly

### Bugs
- The game would freeze when a drive was slow to respond (this has been a common issue)
- Strums after the final note in a chart could overstrum an FC
- Whammying on SP phrases while activated didn't add any star power (thanks @AlvaroUrtubia)
- GH1's Cash Award letter showed GH2's fees instead of its own (fixed by @anpage)
- Chords on gamepad could count as a miss with the GH1 note engine
- Very long charts would fail to load
- Some menu lists would fail to wrap around from top to bottom
- Tap rope could appear on the wrong player's highway in Face-Off modes
- A full disk could corrupt your old save
- 1s were missing from the high score screen fonts

## v0.9.2

### New
- No Fail is now a quickplay modifier. Failed runs still save your score but won't be recorded in the high score screen. Fail a run and watch the crowd walk out
- Tap rope can now be set to `rails`, `line` or `off` (`tap_rope` in settings.ini)
- Europe/Australia copies of GH2 (SLES-54442) should now work as the primary game disc. Note that alternative languages are not supported yet

### Changes
- Fullscreen mode is now remembered between launches
- Enter now works as Start on the title screen
- Song folders in settings.ini can now include quotes or escaped spaces
- GHClassic.log now keeps your last several runs (up to 5 MB) and says more about each song's performance and load time, to make debugging more useful
- Repositioned score meters and popup text in faceoff
- Popup messages now queue rather than replace an existing notification

### Bugs
- Custom songs and speedups would sometimes stutter, especially on slower drives
- GPU memory leaked with every song played
- Open notes, taps and cyan stars wouldn't show on the 80s highway
- Some kicks in custom songs wouldn't animate when overlapped
- Some .chart vocal phrases wouldn't animate correctly
- Open notes are now hittable in pad mode using strum up/down
- Face-Off would show the other player's sections as a series of open notes
- Player 2's streak counter would position poorly in Face-Off

## v0.9.1

### Changes
- GHClassic.log now tracks more detailed system information, settings, and song runs (frame times, hitches, audio sync, memory) to assist in debugging. Remember to attach your logs when reporting an issue. NO TELEMETRY, LOGS DON'T LEAVE YOUR COMPUTER UNLESS YOU SEND ME THEM.
- Custom songs now say "as performed by" instead of "as made famous by" (ty aaronfairest)
- GH1's loading screen knobs now turn and the light blinks on fast loads

### Bugs
- 360 campaign's main menu showed no options (#12)
- Deleting a band and making a new one in its slot would bring the old name back (#5)
- Various floating white cubes appeared in some GH1 venues (#6)
- Misplaced geo in GH1 Basement (#4)
- Some GH1 camera shots sat behind walls on widescreen (#7)
- A rare bad memory copy could clobber all of the game's memory
- GH1 song loads longer than 9 seconds would crash

## v0.9

**THIS IS UNFINISHED.** Expect bugs, missing features and things changing between releases.

This is the big one yall.

### Custom songs
- Point `[songs] folders = ` in settings.ini at your Clone Hero charts (sng or folders, `;` lets you include multiple folders) and they load as their own CUSTOM setlist in quickplay, multiplayer and Face-Off
- Taps, opens, open chords, extended sustains, star power overlap, trills and tremolos, all still played with base GH1 or GH2 engine rules
- Band, lighting and lip sync are generated from the chart, no authoring required
- New sidebar with album art, previews, instrument icons and your best scores, plus their own unique high score tables

### Practice and speedups
- Play songs faster (or slower) in quickplay without changing the pitch, using best in class signalsmith timestretching, with bests kept per speed
- Revamped practice mode for every song: select to restart instantly, faster section picking, metronome and note click for help with timing, automatic edrum backing tracks (if your chart has a drum part and stems), and a run evaluation display
- Practice mode can now be reached from the pause menu or after failing a song

### Player profiles
- Keep all your best scores under a single name in quickplay or career, with saved lefty swap, note speed and highway length (more polish to come)
- Profiles and Bands can now be renamed or deleted from their selection lists, so manage band has been removed
- Press START to jump in

### New
- Faster menus, and background autosaves so no more "would you like to save?" prompts
- Select menu inside quickplay to set speed, view high score tables, and pick a random song
- Hold yellow on the custom song list to sort by various fields or quickly jump between sections
- Whammy can now be bound to any controller button
- Quickplay remembers your last played song and preferred character, guitar, and venue
- Audio toggle to turn off song drops on missed notes
- FC crowns now show on the results screen and breakdown too
- GH1 songs now lip sync
- It's now possible to view all bonus videos from any theme

### Changes
- Main menu opens on Quick Play instead of Training on startup
- Gamepads under the GH1 engine play like GH1's DualShock, so holding a fret and pressing another replays them both
- Scroll hold on song lists should speed up slightly faster
- Faster startup so you're not stuck looking at a black window
- Added black outline to purple streak digits to help readability

### Bugs
- HD highway's far end didn't fade out
- Results breakdown would scroll with a jitter when holding up/down strum
- A miss before the first note would indicate an FC run when it shouldn't have
- GH1 loading poster now animates correctly
- Keyboard menu prompts wouldn't appear after a controller is connected and used
- Quickplay hub's row items would overlap the door frame when selected

## v0.8.8

### Bugs
- Whammy did nothing when bound to a keyboard key

## v0.8.7

### New
- Gamepads and keyboard once again have a dedicated set of controls for traversing menus separate from in game mappings. This was removed due to inconsistencies with how menus handled buttons but has been reimplemented by request. They can be rebound in input.ini under `[menu keyboard]` and `[menu gamepad]`

|            | Keyboard     | Gamepad           |
| ---------- | ------------ | ----------------- |
| Move       | Arrows       | D-pad, left stick |
| Select     | Space, Enter | A                 |
| Back       | Esc          | B                 |
| Yellow     | 3            | Y                 |
| Blue       | 4            | X                 |
| Orange     | 5            | LB                |
| Start      | Tab          | Start             |
| Star power | Shift        | Back              |

- Pad mode autostrumming is now available as a keyboard controller option (asjkl players rejoice!)
- Holding up/down now begins scrolling after about half a second rather than 2
- VSync can now be turned off with `vsync = false` in settings.ini, which in tandem with `frame_rate_cap = 0` now truly means as many frames as your gpu can spit out (Hazzah!)

### Bugs
- A controller set to guitar mode now gives the proper button mappings expected (A B Y X LB) for a guitar input, this should allow guitars that auto-detect as xinput gamepads (CRKD) to function properly
- Songs would sometimes freeze momentarily as their audio ended
- Game timings would drift when frames run late

## v0.8.6

### New
- Brought back calibration due to popular demand, right above separate video and audio latency controls

### Bugs
- Render engine issues on some AMD cards (fuck off black squares!)
- Frame rate cap defaults to 60, as above 60 can stutter on some setups (existing installs: set `frame_rate_cap = 60` in settings.ini)

## v0.8.5

**THIS IS UNFINISHED.** Expect bugs, missing features and things changing between releases.

### New
- **Local multiplayer is back!** Just press start to join as P2 on the Multiplayer screen, and yellow to reorder. Controllers are now matched by GUID from a catalogue of guitar families. Hotplug, replug and last run's seats should be remembered in input.ini, and keyboard controls should ALWAYS be available to P1 as a last resort.
- **Face-Off and Pro Face-Off** now show all unlocked content from all games including outfits, guitars, venues and setlists
- **Controllers screen** under Options > Settings, or the pause menu's Settings. Lets you easily check mappings and rebind controls for individual gamepads, guitar controllers, and keyboards. Gamepad mode is now a toggle defaulted on for gamepads, and the help bar shows glyphs for gamepads and keyboard controls now
- **PLAY A SHOW Hub** Quickplay now starts on a hub where you can pick your character, guitar, and venue more conveniently, with some nifty menu animations.
- **Quickplay songs unlocked** in any difficulty or note engine are available for everyone
- Added **crowns** to indicate FCs beside stars on career and quickplay. FCs done in quickplay are kept for progression. **Streak counter digits** are purple now to indicate a run is still a FC
- **Song map tube** under the rock meter to see roughly how much longer the song is
- **"Unlock all"** added to game settings if you don't wanna have to unlock shit

### Bugs
- Song caption shows again on restart
- Main menu's Quit readjusted to fit in each theme
- 80s finale flagged as a special encore, as retail does for Play With Me
- Campaign progress counts each song by the hardest difficulty passed instead of starting at 75% after beating a single song on expert
- Score and rock meters in the HUD slide-in at their correct height
- Setlists longer than the song list paper scroll a window at a time
- Track fade-out follows longer highways, so far gems and tails stay lit, and held, let-go and missed sustains survive note speed, highway length or lefty remaking the track

## v0.8

**THIS IS UNFINISHED.** Expect bugs, missing features and things changing between releases.

### New
- Brand new campaign hub with per game progress tracking, followed by FC tracking after you've already beaten all core campaign songs on expert
- GH1 note engine is now available to play with in quickplay or its own dedicated campaign, enjoy never hitting another HOPO again
- Added a strum limit toggle, just in case you really don't want to FC Trogdor (you can also set framerate to 50 limit with the limit on for the theoretically playable PAL experience)
- Added a simple "Classic" logo using the in game marker font underneath each game's logo, plus a redesigned icon
- Added a procedurally generated Zebra rug texture under the setlist wall for GH80s to differentiate from reused GH2 wall textures

### Bugs
- Reduced lag spikes worst with next gen lighting enabled due to textures reloading mid-song
- The streak counter would only appear in GH2 HUDs
- Some HUD themes would be missing certain digit glyphs for rok font
- The classic HOPO bug where a note would lock from a wrong fret and carry over even after restarts or practice skips

### Compatibility
- Dropped Vulkan version to 1.0 to enable older GPU support since GHC doesn't really use modern features anyways
- The renderer would break a Vulkan rule each frame that most drivers ignored, but may have caused instability on some GPUs

## v0.7.5

**THIS IS UNFINISHED.** Expect bugs, missing features and things changing between releases.

### New
- **Note Streaks** - Toggleable counter mesh appears under the score meter with streak popups at 50, every 100 to 500, then 750, 1000, 1500 and every 1000 after; easy to toggle off in the settings
- **HD Fonts** - All on-disc fonts have been retraced to make .otf vectors with a new toggle. Note that some number glyphs were missing on the PS2/360 sheets and so have been compressed to match the resolution/compression quality of other PS2/360 fonts.

### GH1 Improvements
- Campaign correctly indicates the number of completed songs needed to move onto the next tier/beat the game based on difficulty
- Setlist now uses the correct GH1 pen font
- Fixed a bug where GH1 setlist would scroll an extra line after each section pushing the text off screen by the bottom of the setlist
- Quickplay songs now choose the right default guitar
- Venues now have more accurate light and drum kit animations
- Fixed an issue where some pause screens would show GH2 menus in GH1 campaign
- Results screen now correctly shows GH1 hero images
- Added Continue and More Stats to the GH1 results screen for parity w GH2 songs
- Shop no longer plays GH2 shop gate opening sfx, nor does it prevent UI control until said sfx finished playing
- Fixed an issue where GH1 store guitars loaded in backwards

### Menus
- Settings screens cursor wrap when scroll above the first item or below the last item
- Standardized option menu rows across both GH1 and GH2 pause screens
- Confirm and Back sfx now play in pause settings, the lag screen and photo mode
- Fixed a consistency issue where GH80s menus spaced the same fonts further apart

### Graphics
- Fixed reflections on scaled meshes 
- Geometry is now clipped at the camera to prevent other meshes overlapping the note highway

## v0.7

**THIS IS UNFINISHED.** Expect bugs, missing features and things changing between releases.

### Imports
- GH1, GH80s and Xbox 360 GH2 roms load and play inside PS2 GH2 as their own campaigns and quickplay setlists; includes all original UIs, songs, career, store, venues, characters and guitars
- the primary game still requires a base SLUS-21447 GH2 rom, but additional content roms can be added from any region at any time and just bring their content with them
- All campaigns default to their authentic content. Quickplay allows the mixing and matching of characters, guitars, venues, and songs

### Xbox 360 graphics
- **REQUIRES** an xbox 360 rom of GH2!
- Characters, guitar and venue models, textures and art
- Authentic Xbox 360 rendering engine: per pixel lighting, specular and reflections, bloom, depth of field and character shadows

### New
- Photo mode: view all the venue's cameras, plus a noclip style free camera (WASD+mouse movement, Q+E roll, shift to go faster)
- Note speed per difficulty (replaces the hyperspeed cheat) and highway length, previewed live on any paused song
- Lefty flip makes your guitarist left-handed
- Graphics options: render scale (50-200%), MSAA, TAA, forcing high LOD models and a perf overlay

### Performance and latency
- Smoother frame pacing and no more shader stutter mid-song (thanks FelipeLuis)
- Dropped input latency by roughly 40 ms on Windows, 13 ms on Linux and 30 ms on Mac

## v0.6

- PS2 rendering parity: depth of field, spotlight beam smoke, fogged projections, flares, highway fading into the venue, hit glow on the track
- PS2's object culling as a setting (off by default)
- Holding the whammy bar down bends every sustain like in gh3 onward
- Letting go just before a sustain ends no longer cuts your guitar
- Echo and delay sound effects are now accurate
- Main menu lick fades out when you leave the menu
- Window opens widescreen when widescreen is on
- Version number on the main menu, and a prompt at launch when a newer release is out
- Linux builds run on more distros

## v0.5 and earlier

- Most of GH2's single player: career, quickplay, training, the store, encores, options and movies, running natively on macOS, Windows and Linux
- Native vulkan graphics renderer, audio and movie playback
- Any resolution, widescreen with the full crowd, uncapped frame rate (VSYNC is forced on), MSAA and mipmaps
- Keyboard, gamepad and guitar input, with built-in guitar profiles and remapping in `input.ini`
- Separate audio and video latency settings
- Saves in one file instead of a memory card, with PCSX2 memory card import and export
- Fast boot, a Quit button, menu music that cycles every loop, and your guitar track playing from the song's start
