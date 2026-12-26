# iortcw for SGI IRIX

Return to Castle Wolfenstein's single player game running natively on an SGI Octane: fullscreen, with
sound, and drawing on the second processor.

This is an unofficial port of [iortcw](https://github.com/iortcw/iortcw), tuned for the
**Octane with VPro (Odyssey) graphics**. It isn't made or supported by the iortcw project, so
please report problems here and not to them. It builds on the same work as the
[Quake III Arena port](https://github.com/mzryz/ioq3/tree/irix).

**Contents:** [Install the package](#install-the-package) · [What it does](#what-it-does) · [Speed](#speed) · [What you need](#what-you-need) ·
[Quick start](#quick-start) · [Where files go](#where-files-go) ·
[What makes it fast](#what-makes-it-fast) · [Settings](#settings) · [Quirks](#quirks) ·
[Troubleshooting](#troubleshooting) · [For developers](#for-developers) · [Thanks](#thanks)

## Install the package

You don't need to build anything: **[download iortcw-1.0-irix.tardist](https://github.com/mzryz/iortcw/releases/download/irix-1.0/iortcw-1.0-irix.tardist)**
(3 MB). The [release page](https://github.com/mzryz/iortcw/releases/tag/irix-1.0) has more details.

It needs IRIX 6.5, OpenGL graphics, an R5000, R8000, R10000 or later processor, and the files of
**your own copy of Return to Castle Wolfenstein**.

1. Open the file with Software Manager, or as root:

       inst -a -f iortcw-1.0-irix.tardist

2. Copy the game's files to one of these places. If your game has a `scripts` folder in `main`, copy that too.

   **Only for you**, in your home folder. You don't need to be root:

       mkdir -p ~/.iortcw/main
       cp pak0.pk3 sp_pak*.pk3 ~/.iortcw/main

   **For everyone who uses the machine**, as root:

       cp pak0.pk3 sp_pak*.pk3 /usr/local/games/iortcw/main
       chmod 644 /usr/local/games/iortcw/main/*.pk3

   If they're already somewhere else, you can leave them there. Start the game once in a terminal with `RTCW` set to
   the folder that *contains* `main`, and it remembers that: `env RTCW=/usr/games/rtcw /usr/local/bin/iortcw`

3. Log out of the desktop and in again. Then choose **Find > Games** on the Toolchest and open **Wolfenstein**,
   or run `/usr/local/bin/iortcw`.

It starts in a window. `/usr/local/bin/iortcw +set r_fullscreen 1` fills the screen, and it's remembered.
Settings and saved games are in `~/.iortcw/main`, and the log is `~/.iortcw/log`.

The sections on building, and on where files go, are for building it yourself with the scripts in `SP`.

## What it does

- **Runs without SDL.** Video, input and sound use GLX, X11 and the SGI Audio Library directly.
- **Draws on the second processor** while the first runs the game and prepares the next frame.
- **Leaves out what you can't see**: rooms behind walls, and skies that are out of sight.
- **Fills the screen** by switching the video output, then puts your desktop back when you quit, or if
  the game crashes.
- **Runs the game code natively** instead of as interpreted bytecode.

It has been tested on **one machine**: an Octane with two 400 MHz R12000 processors and V12 graphics,
running IRIX 6.5.30 and built with MIPSpro. So far that means the first level, the opening scenes and
three recorded walks through other levels, not the whole game. Reports are very welcome.

**Multiplayer hasn't been ported yet.** Its code is in `MP`, unchanged.

## Speed

Recorded walks at 640x480 on that machine, not waiting for the monitor, in frames per second:

| Version | village1 | escape2 | forest |
|---|---|---|---|
| First working version, one processor | 55 | 37 | 50 |
| + drawing on the second processor | 71 | 52 | 64 |
| + leaving out what's behind walls | 80 | 56 | 59 |
| + handling the sky better | **103** | **64** | **64** |

Forest is open country, so there's nothing to leave out, and checking for it cost a little at first.
These use the [lighter graphics](#lighter-graphics) settings. Results vary by a frame or two between runs.

In play at 60 Hz, the first level averages about 44 frames per second. Its first room holds 60, and
busier places drop to 30.

## What you need

- **IRIX 6.5** and an SGI with OpenGL. Only VPro has been tested.
- **MIPSpro** with its C99 and C++ compilers, `/usr/bin/c99` and `/usr/bin/CC`. The makefile has GCC
  settings too, but they haven't been tested on IRIX.
- **GNU make.** The `b` script expects `/usr/sgug/bin/gmake`, so edit that line if yours is somewhere
  else.
- **Your own copy of Return to Castle Wolfenstein**: `pak0.pk3` and `sp_pak1.pk3` to `sp_pak4.pk3`. The
  game's files aren't included and can't be shared here.

## Quick start

Start in the folder that this repository is in.

1. Copy your game files into a folder called `rtcw/main`, next to this repository's folder. If your game
   has a `scripts` folder in `main`, copy that too:

       mkdir -p ../rtcw/main
       cp /where/they/are/*.pk3 ../rtcw/main

2. Build it. This takes a few minutes and shows nothing until it ends with `BUILD OK`:

       cd SP
       ./b

3. Play, at 640x480 fullscreen:

       ./play +set r_mode 3 +set r_fullscreen 1

The game remembers those settings, so from then on it's just `./play`. The first run also turns on drawing
and sound on the second processor.

**To go straight into the first level**, without the menu, briefing and opening scenes, use `./first`.

You need to be logged in to the desktop on the machine itself. You can start the game over SSH, and it
will appear on the machine's own screen. If it isn't allowed to, run `xhost +localhost` in a terminal on
that desktop first.

## Where files go

| What | Where |
|---|---|
| Wolfenstein's `.pk3` files | `rtcw/main`, next to this repository's folder |
| Your settings | `SP/home/main/wolfconfig.cfg` |
| Your own `autoexec.cfg`, saved games and screenshots | `SP/home/main` |
| The game's log | `SP/play.log`; the three before it are `play-1.log` to `play-3.log` |
| The build's log | `SP/build.log` |

- **To keep the game files elsewhere**, set `RTCW` to the folder that *contains* `main`. For
  `/usr/games/rtcw/main`, in `sh` or `ksh`:

      RTCW=/usr/games/rtcw ./play

  In `csh` or `tcsh`, use `env RTCW=/usr/games/rtcw ./play`.
- **Use `./play`, not the program itself.** It sets these folders up and turns on the native game code.

## What makes it fast

An Octane has little time to spare: at 60 Hz, each frame has to be ready in 16.7 ms. This is what helped.

### Two processors

With `r_smp 1`, one processor runs the game and works out what to draw, while the other draws the frame
before. That raised the frame rate by about a quarter to 40 per cent. With `s_mixThread 1`, sound can be
mixed in its own thread too, for when the second processor isn't busy drawing.

### Leaving out what's behind walls

The game's own visibility data covers whole areas of a level. In the first room, it had everything around
that room drawn as well, and then painted over by the walls.

Here the nearest walls are first drawn into a tiny picture in memory that only holds distances. Anything
that is completely behind them isn't sent to the graphics card. In the first room, that leaves out 267 of
370 surfaces. It costs 1 to 3 ms on the processor that has time to spare, and rests in open country, where
it wouldn't find anything.

The code is in [`tr_occlude.c`](SP/code/renderer/tr_occlude.c).

### Skies

Some levels have a sky with scenery in it, which is a second small scene that is drawn first in each frame.

- Switching between the two scenes made the game work out twice a frame what is visible from where you are.
  In the first room, that was 7.5% of all processor time. It now remembers the answer for both.
- The sky's scene was drawn even where no sky can be seen, such as indoors. Now it isn't.

### Longer strips of triangles

At 640x480, the number of triangles matters far more than the number of pixels. In a recorded walk through the
first level, drawing took 17.5 ms a frame, and still 16 ms with only a quarter of the pixels.

Triangles that share edges can be sent as a strip, where each one needs a single new corner instead of three. The
game's files hold them in an order that kept breaking the strips, and characters had almost none. They are now
sorted once, when they are loaded. Characters send about half as many corners, and that walk 19% fewer in all,
which made it about 6% faster. The code is in [`tr_strips.c`](SP/code/renderer/tr_strips.c).

### Keeping frames even

- **Sleeping for 1 ms takes 20 ms on this machine.** The game's own limit of frames per second relies on
  short sleeps, so it made frames late. The game now measures this when it starts, and only sleeps when
  there's enough time.
- **Sound has its own feeding thread**, so a slow frame doesn't make it crackle.

### Loading levels

From starting the game to playing the first level takes about 20 seconds. Before the last four changes below it
was 32. The main part, from the loading screen on, went from 22 seconds to 10. The game used to:

- open a `.pk3` file afresh for every sound, and search it for its index each time: 1,328 times for one level. Now
  it keeps the file open.
- look for every file outside the `.pk3` files first, mostly in folders that don't exist. Now it remembers for two
  seconds that a folder is missing.
- compare every texture with a smaller copy of itself twice, once for nothing.
- read the `.pk3` files in thousands of tiny pieces, and each read has a fixed cost on IRIX. Now it reads larger ones:
  4,400 for the first level instead of 13,100.
- search the whole level again for every curved surface, to match up the edges. Now it only looks at the ones that
  belong together.
- work out the same table for compressing network messages at every start. Now the table is stored in the game.
- clear and copy a full kilobyte for every word in a script or menu. Now it only copies the word.

### Walls in layers

Without multitexture, a wall is drawn twice: once for its light and once for its texture. Changing textures and
settings costs VPro's driver more than the walls themselves. So the game now draws the light of all simple walls
first, then all their textures, and then any fog, with walls that share an image together. That halves the changes
for walls. In the torture room it saves about 0.5 ms a frame.

The original game also marked every wall as lit by a moving light, even without any lights, which kept walls from
being drawn together. The code is in [`tr_layers.c`](SP/code/renderer/tr_layers.c).

### Less work for nothing in every frame

- The game and its display code asked for all their settings again in every step and frame, about 520 times a frame.
  Now they only look when a setting has changed.
- To predict your movement, the display code tested every move against every door and person around. Now it skips
  those that are out of reach.
- Collision checks go through many walls and objects, and mostly wait for memory. The few numbers that rule most
  of them out are now kept close together, and a line of sight no longer looks for objects behind the wall that
  stops it. These checks take 30 to 40% less time, with the same results.

In a replay of the first level, with a fight, all this makes the frames in which the game's logic runs 1.7 ms
shorter (20.2 to 18.5 ms), the ones after 1.3 ms, and the others 0.3 ms.

### Smaller things

- The enemies' code reset 2,048 records several times for each step of the game, but only used a few.
- Fog and other drawing settings are only sent to the graphics card when they change.
- Hidden parts of cloudy skies aren't drawn.
- To place a head or a weapon on a character, only the few bones it needs are copied, not all 70. This saves about
  0.1 ms a frame.
- To see whether a lamp's glow is hidden, the game reads a point back from the graphics card, which has to finish
  everything else first. That now happens five times a second for each lamp instead of in every frame.

### What didn't help

**Drawing walls once instead of twice.** VPro can't draw two textures at once, so walls with light on them
are drawn in two passes. In the Quake III port, combining the two when a level loads was a clear gain. Here it
was slower, unless the walls were made noticeably blurry. It's still available as `r_bakeLight 1`, but off
by default.

## Settings

Set these in the game's console, in `autoexec.cfg`, or after `./play`, such as `./play +set r_smp 0`.

| Setting | Default | What it does | To apply it in the game |
|---|---|---|---|
| `r_smp` | 0, but the first `./play` turns it on | Draws on the second processor | `/vid_restart` |
| `s_mixThread` | 0, but the first `./play` turns it on | Mixes sound in its own thread | `/snd_restart` |
| `r_occlude` | 1 | Leaves out what's behind walls, and skies that are out of sight | At once |
| `r_strips` | 1 | Sorts triangles into [long strips](#longer-strips-of-triangles) when loading | `/vid_restart` |
| `r_layers` | 1 | Draws [walls in layers](#walls-in-layers). Try 0 if walls look wrong | At once |
| `r_copyFrame` | 0 | Shows frames without waiting for the monitor. The picture can tear | At once |
| `r_videoSwitch` | 1 | Switches the video output so that fullscreen fills the screen. 0 centres the picture on black | `/vid_restart` |
| `r_bakeLight` | 0 | 1 draws walls once. See [above](#what-didnt-help) | `/vid_restart` |
| `com_maxfps` | 76 | The most frames per second. 60 suits a 60 Hz monitor | At once |

**Screen modes:** `r_mode 3` is 640x480, `4` is 800x600 and `6` is 1024x768. In a first try at 800x600,
the first level mostly ran at 30 frames per second, so 640x480 is the smoother choice.

**How it fills the screen.** The game asks IRIX which video formats suit your graphics card and monitor, loads
the one that matches the size, such as `800x600_60`, and your monitor stretches the picture. It prefers 60 Hz, then
75, then 72; `r_displayRefresh` asks for another rate. If there isn't a format, you get a centred picture with black
borders. This isn't tied to one kind of graphics card, but only V12 has been tested.

**Why it drops straight from 60 to 30.** IRIX waits for the monitor to swap pictures. A frame that just
misses one refresh has to wait for the next. `r_copyFrame 1` avoids that.

### Lighter graphics

These lower the quality a little to make things faster, and are what the speeds above were measured with:

    seta r_picmip 1          // slightly softer textures (the default; 0 is sharpest)
    seta r_picmip2 2         // the same for characters (also the default)
    seta r_dynamiclight 0    // no moving light, such as from gunfire

## Quirks

- **A thin sliver of a wall can be missing for a single frame.** The picture used to decide what's hidden is
  coarse. In tests it happened in about 1 of 2,000 frames, and covered 66 pixels at most. If you notice
  flickering, use `r_occlude 0`.
- **The first two seconds of a level are uneven**, while the enemies get started.
- **Online features, OpenAL, voice chat and the newer renderer aren't built in.**

## Troubleshooting

| Problem | What to try |
|---|---|
| `No .../main/pak0.pk3` | The game files aren't where `play` looks. See [Where files go](#where-files-go) |
| `BUILD FAILED` | Look for the first error in `build.log` |
| Can't open the display | Log in to the desktop on the machine, and run `xhost +localhost` there |
| Black borders in fullscreen | `play.log` says why. There may be no video format for that size, or a damaged one. On VPro, they are in `/usr/gfx/ucode/ODSY/vof` |
| Desktop stuck at the wrong size | `/usr/gfx/setmon -n 1600x1200_60`, with your own desktop's format |
| Flicker or missing graphics | Try `r_occlude 0`, then `r_smp 0` |
| Monitor shows nothing, or "out of range" | Start with `./play +set r_videoSwitch 0` |

## For developers

| Script in `SP` | What it does |
|---|---|
| `b` | Builds everything with MIPSpro |
| `package` | Builds, and makes a package for Software Manager in `SP/dist`. It needs `/usr/sbin/gendist` from SGI's `inst_dev`. What goes in it is in `misc/irix/package`. The installed game starts with `/usr/local/bin/iortcw`, and keeps settings and saved games in `~/.iortcw` |
| `play` | Starts the game. Anything you add is passed on, such as `./play +spmap escape2` |
| `first` | The same, straight into the first level |
| `record` | The same, and records a demo of it until you quit |
| `timed` | Like `first`, and keeps everything you do, for `./bench game` |
| `bench` | Builds, then measures the speed of two scenes. `./bench full` runs all of them, `./bench forest` only that one, `./bench mine` your newest recording, `./bench load` times loading the first level, `./bench parts` shows what the drawing time goes on, and `./bench game` plays your last `./timed` again, enemies and all, and shows what the main processor does |

- **The logs say where the time goes.** When you quit, `play.log` shows how long drawing took, how even the
  frames were, what was left out, and how the first processor spent its time.
- **A game can be replayed exactly**, with `+set com_input record` and later `replay`. Demos only show what was seen,
  but this runs the server and the enemies too. It says at the end whether everything went as recorded, so it's also
  a good check that a change to the game's logic changes nothing else.
- **There's a small profiler**, for finding slow functions. Set `IORTCW_PROFILE` to a file name; `bench` does this. With
  `IORTCW_PROFILE_LOADING` set as well, it covers starting and loading instead of play.
- **The IRIX code** is in `SP/code/irix`, and the drawing thread in `SP/code/renderer/tr_smp.c`.
- **After changing a header**, run `gmake -f Makefile.irix clean` first. With MIPSpro, the makefile doesn't
  notice which files use it.
- **The same code builds on Linux**, without sound, which is handy for testing:
  `make -f Makefile.irix`. Add `+set r_ext_multitexture 0` when you run it, to draw the way VPro does.
- **Only list video formats that match the monitor.** Asking `XSGIvcListVideoFormats` for all of them has brought
  down the X server on VPro.

## Thanks

- **id Software** and **Gray Matter Interactive** for Return to Castle Wolfenstein, and the
  [iortcw project](https://github.com/iortcw/iortcw) for keeping it alive.
- **Technomancer**, whose [SDL2 for IRIX](https://github.com/techomancer/SDL/tree/SDL2-irix) showed how to
  find and switch video formats on any card.

Developed with help from Claude, Anthropic's AI model.

Licensed under the GPL, version 3 or later, with additional terms, like iortcw: see
[SP/COPYING.txt](SP/COPYING.txt). The original README, which covers the engine's many other settings, is in
[docs/iortcw-readme.md](docs/iortcw-readme.md).
