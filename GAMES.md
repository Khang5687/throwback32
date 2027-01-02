# Games and apps we tested

These are our own tests, except "Measured by players". More of what players
report is in the [game list](https://throwback32.netlify.app/works/) on the
website.

The tables below come from a OnePlus 13 (Android 16) with old 32-bit APKs,
November 2026.

## On a Pixel 9 Pro XL

This phone has a Tensor G4 chip and Android 15, and lists no 32-bit support.
We tested one game on it in December 2026, with a build newer than 0.1.3.

| Game | What the test did | FPS | First frame |
|---|---|---|---|
| Angry Birds 8.0.3 | Cleared levels 1-1 and 1-2, 6 minutes, no crash | 58 on average | 5.5 s after launch |

## Second start

Throwback32 saves the code it translates, so the next start has less to do.
Helix Jump on the OnePlus 13:

| | First start | Second start |
|---|---|---|
| First frame | 16.1 s | 11.5 s |
| Time spent translating | 15.6 s | 0.1 s |

## Plays for an hour

A test tapped through each game for 60 minutes. None crashed.

| Game/app | Gets to | FPS |
|---|---|---|
| Helix Jump | In the game | 56 |
| Hill Climb Racing | In the game | 60 |
| PPSSPP (PSP emulator) | Runs a PSP demo | 60 |
| Stack Ball | In the game | 60 |
| Subway Surfers | In the game | 60 |

## Opens to its menu or login

A test opened each one for 90 seconds. It only tapped safe first-run
buttons. It did not log in or play.

| Game/app | Gets to |
|---|---|
| Adobe Acrobat Reader | Sign-in screen |
| Angry Birds | In a level, with the "how to play" box |
| Angry Birds Go 1.0.1 | In a race, with the data file added and **Play offline** on |
| Angry Birds Rio | Main menu |
| Angry Birds Star Wars | Main menu |
| Asphalt 8: Airborne | In a race, with **Play offline** on |
| Candy Crush Saga | Main menu |
| Candy Crush Soda Saga | Main menu |
| Chrome | Welcome screen |
| Create Your Frisk | In a fight, with a mod |
| Dropbox | Sign-up screen |
| Epic Citadel | In the town, with the data file added |
| ES File Explorer | File list |
| Facebook | Login |
| Facebook Lite | Login |
| Firefox | Welcome screen |
| Flappy Bird | Main menu |
| Fruit Ninja | Main menu, with an "update" box |
| Geometry Dash Lite | Main menu |
| Good Pizza, Great Pizza | Title screen |
| Granny | Main menu |
| Hungry Shark Evolution | Title screen |
| Instagram | Login |
| Jetpack Joyride | Title screen, with an "update" box |
| Messenger | Login |
| Minion Rush | In the game (a cutscene) |
| MX Player | File list |
| My Talking Tom | Age screen |
| Opera Mini | Setup screen |
| PicsArt | Explore tab |
| Pixel Gun 3D | Loading screen, still loading at 90 s |
| Plants vs. Zombies 2 | Welcome screen, with the data file added |
| Pokémon GO | Sign-in screen |
| Roblox | Login |
| Rolling Sky | Main menu, with the Google Play services box closed |
| Shadow Fight 2 | Intro, still playing at 90 s |
| Shazam | Welcome screen, with a "no connection" box |
| Skype | Sign-in screen |
| Smash Hit | Main menu |
| Sonic Dash | Age screen |
| Soul Knight | Title screen. Plays with a Google box |
| Speedtest | Welcome screen, privacy options |
| Stack | In the game |
| Telegram | Welcome screen |
| Temple Run | Main menu |
| Temple Run 2 | Main menu |
| The Blockheads | In a world. Digging works, and the world is still there after a restart |
| TikTok | Feed, with the terms box |
| UC Browser | Terms screen |
| Vector | Terms screen |
| Viber | Phone number screen |
| VLC | Plays a video |

## Old games, played for a few minutes

OnePlus 13, December 2026, test build, at 1080 with widescreen on and **Play
offline** on. Each game was played up to its first real play, not longer.

| Game | What happened | FPS | Needs |
|---|---|---|---|
| Assassin's Creed Pirates | Ship fights and story scenes | 30, the game's own limit | data file |
| Frontline Commando 2 | First lesson | 60 | |
| Frontline Commando: D-Day | First fight | 60 | data file |
| Frontline Commando 1.1.1 | First fight, at 800x480 without widescreen | about 46 | data copied by hand |
| Batman: Arkham Origins | A fight | 60 | data file |
| RoboCop | First lesson | 59 | data file |
| Deer Hunter Reloaded | A hunt | 59 | data file |
| Samurai vs Zombies Defense 2 | Won wave 1 | 58 | data file |
| Samurai vs Zombies Defense | A fight | about 44, jumps between 30 and 60 | |
| Gun Bros 2 | A level | 59 | data file |
| Punch Quest | A run | 60 | |
| Defenders & Dragons | A battle | 60 | |

## Not yet

| Game/app | Gets to |
|---|---|
| Angry Birds Go 2.9.1 | Closes back to the game list |
| Clash of Clans | "Update is available" box on a black screen |
| FIFA Mobile | "No network" box on a black screen |
| Netflix | "Can't reach the Netflix service" box, then closes |
| WhatsApp | "Phone date is inaccurate" box |
| YouTube | Won't run: needs Google, use the root module |

## Deeper tests

A second list of 43 checks does one real thing in each app: plays a level,
plays a file, runs a JIT. 38 of 43 pass. The app rows:

| Game/app | What the test did | Result |
|---|---|---|
| Apple Flinger | Flings and scores points | Pass |
| Cops N Robbers (Unity, Mono) | Plays a 3D level | Pass |
| Firefox 144 | Runs a JIT and WebAssembly test page | Pass |
| Firefox 144 | Crashes one tab on purpose | Partial: the browser lives on, the page stays grey |
| Flick It | Flicks a puck across the table | Pass |
| GreenAddress | Loads its web pages (WebView) | Pass |
| Minetest | Walks in a 3D world | Pass |
| OGRE sample browser | Runs a 3D sample at 60 FPS | Pass |
| PPSSPP 1.1.1 and 1.19.3 | Runs a PSP demo (GLES and Vulkan) | Pass |
| PrBoom | Plays a Doom level | Pass |
| RetroArch | Runs PS1 and N64 demos with their JIT | Pass |
| ShootAR (Unity) | Plays to Game Over with the camera on | Partial: the camera picture is black |
| Spider-Man Unlimited | Runs a 3D level with swipes and sound | Pass |
| SuperTuxKart | Races for 40 minutes, screen off and on mid-race | Pass |
| Tiny Wings remake | Hills scroll, the bird flies | Pass |
| VLC | Plays a test video | Pass |
| Xmp | Plays music, also in the background with its notification | Pass |

The other rows are self-tests: JNI, threads, GLES, audio, network, WebView,
storage, touch, sensors, crash handling and JIT probes. Two fail by design: the
game runs in a 64-bit process, and Google Play billing is not there.

Tried a game that is not here? [Tell us how it went](https://github.com/Khang5687/throwback32/issues/new?template=game_report.yml).

## Measured by players

We did not repeat these.

| Game | Phone | What the player saw | FPS | Player |
|---|---|---|---|---|
| Minecraft Pocket Edition 1.1.4.51 | Nothing Phone (3a), Snapdragon 7s Gen 3, Android 16, no 32-bit support | In a world at 22 chunks. Touch, vibration, widescreen and typing work, with 0.1.8 and [his own changes](https://github.com/Khang5687/throwback32/pull/2) | About 46 standing, 34 to 41 moving | [@CoolestEnoch](https://github.com/CoolestEnoch), December 2026 |

## Issues with one game

- **Asphalt 8** hangs after its age question while its old server does not
  answer. Let it download its files first, then close it and start it again:
  version 3.9.0 now turns on **Play offline** by itself once the files are
  there. In another version, turn it on yourself on the details screen.
- **Asphalt 8** draws 30 frames a second. Its details screen has a **60 fps**
  switch: smoother, but races run about 5% slower than real time and the phone
  may get warmer. In version 3.9.0 it is on by itself on a fast phone; you can
  turn it off.
- **Plants vs. Zombies 2** and **Epic Citadel** cannot download their game files
  anymore. Add the `.obb` data file together with the APK.
- **Angry Birds Go** 1.0.1 stops at "Download failed" when it is online: a
  file it downloads arrives empty. Add the `.obb` data file; **Play offline**
  then turns on by itself.
- **Netflix** says it cannot reach its service, then closes. We do not know why
  yet.
- **Batman: Arkham Origins** can stay on a loading film when a level loads very
  fast. Press Home, go back into the app and tap Resume.
- **Asphalt 8** can download only three tracks today: Nevada, Iceland and Tokyo.
  Its server no longer gives out the others. If you still have their files, see
  [how to play the other tracks](guides/asphalt8-maps.md).
- **Soul Knight** closes the first time you start it, also with the root module.
  An add-on inside the game looks for a file it has not unpacked yet. Start it
  again and it works.
- **ShootAR**: the game plays, but the camera picture behind it is black.
- **N.O.V.A. 3** 1.0.1d needs both of its `.obb` data files, `main` and `patch`.
  Without `patch` it closes at its start.
- **Larva Heroes** 2.7.6 closes when you tap its button for the maker's other
  games on the map and the list has not come from the maker's server. The fault
  is in the game. Do not tap that button.
- **Tekken** 1.5 closes at its start. Its copy protection does not run here, and
  its servers were switched off on 15 February 2019.
- **VLC** stays black for about 2 minutes before its very first video, while it
  makes a list of the phone's fonts. Leave it open. Later videos start at once.

[English](GAMES.md) · [中文](GAMES.zh.md)
