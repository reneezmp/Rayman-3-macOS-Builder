<!-- From PortKit, the shared part of our ports. There, the folder kit/ is the root. -->
# How PortKit works

A Windows game of about 2000 is a file of x86 instructions that asks Windows for everything else. The kit replaces both halves:

1. **Translate the program.** `tools/x86dis.py` reads the instructions, `tools/decode.py` follows them and finds the functions,
   `tools/recomp.py` writes each function as C. The Mac's own compiler turns that into Apple silicon or Intel code.
2. **Answer for Windows.** `runtime/` contains our own versions of the Windows functions that games ask for. The files directly in it are
   the core, which every game gets. Its folders are parts that a game picks, such as one for DirectDraw or one for Direct3D 9.

There is no emulator, and nothing of the game is in the kit: the translation is made on the player's Mac from the player's copy.

## Running
- The game sees a private 4 GB of memory (`M`), laid out as in the table below. Address `a` of the game is `M + a` on the Mac.
- Each translated function works on a `C`: the eight registers, the floating-point stack, the control word.
  While it runs it keeps the registers in variables of its own, which is much faster (4 to 6 of 10 cycles are left in a Direct3D 9 game).
  It hands the changed ones back (`PUT`) before every call and at its end, and fetches them again (`GET`) after a call. So code of the kit
  that a translated function calls sees and changes `c->r` as always, but a helper inside `cpu.h` must not touch `c->r` unless `CALL` in `recomp.py` names it.
  `tests/registers.sh` lets the compiler prove that no changed register is forgotten.
- A Windows function is a made-up address ("token") at 0x7F000000 or above. `main.c` puts tokens where the program expects Windows'
  own addresses, and `win_dispatch` finds the C function for a token. One that does not exist yet stops the game with its name.
- Objects such as DirectDraw's are guest memory that starts with a table of tokens (`com.h`). One function, `com_call`, runs their
  methods and can write each call into a log.
- Threads of the game take turns, so only one runs at a time.

| Guest address | What |
|---|---|
| 0x00400000 (usually) to 0x08000000 at most | the program: code and fixed data |
| 0x08000000 | thread blocks |
| 0x08100000 to 0x0C000000 | stacks of other threads, 2 MB each |
| 0x0C000000 to 0x10000000 | the main thread's stack |
| 0x10000000 to 0x11000000 | room for the game's own libraries |
| 0x11000000 to 0x50000000 | ordinary memory (HeapAlloc, GlobalAlloc) |
| 0x50000000 to 0x70000000 | VirtualAlloc |
| 0x7F000000 | tokens |

## The window
The first thread belongs to the Mac (window, mouse, keys), the game runs on its own. `common.m` makes the menus and the message when the
game stops, in English, French or Portuguese. Each drawing part brings its own window.

With DirectDraw (`ddraw/window.m`):
- It keeps the newest picture and draws it when it can, so the game never waits for the screen.
- Mouse places are turned into the game's own pixels. The outermost 3 points of the picture count as its edge, because games scroll there.
- Letters come from the player's keyboard layout, other keys from their place on the keyboard. Typed characters come from the Mac (é, ç...).
- Mouse pointers are read from the program's own resources.
- A game that shows small menus in a black frame can say how large they are (`inner_w`, `inner_h`); the window then shows only them.
- A window that nobody can see is not drawn.

With Direct3D 8 or 9 (`window3d/window.m`):
- Showing a picture waits for the screen (the game's settings can turn that off).
- Keys reach the game through DirectInput, by their place on the keyboard. A very short press stays down for one picture, so it is seen.
- The mouse arrow hides in full screen, or when it rests for two seconds.
- The window's place and full screen are remembered in the player's folder.
- `PkGame.most_pictures`: a game of the time of 60 Hz screens may go wrong when it runs faster. The kit then shows no more pictures a second than this.
- `pk_screen_room` tells how many dots a full-screen picture has on this Mac, `pk_add_mode` puts one more size into the list that the game shows. A size that the
  player chose has to stay in the list when its screen is gone (`pk_reg_number`), or the game may refuse to start.

A game that looks for messages without a pause rests 5 ms when nothing came and it had little to do (`idle` in `user32.c`).

## Sound
Each sound part mixes by itself and plays through Core Audio.
- `miles/`: `audio.c` mixes on a thread of its own, a little ahead, into a ring; Core Audio's callback only copies from it, so it never
  waits. Streamed files are read and decoded by another thread. `miles.c` answers for `mss32.dll`: volume and pan follow Miles' own
  curves, a double buffer's end calls the game back on a thread of the game's, as Miles' timer did.
- `dsound/`: `dsound.c` keeps the game's DirectSound buffers, `mixer.c` mixes them. A game with a sound library inside (FMOD) asks for the list of sound cards
  first, and stays silent without a word if it finds none. So listen (`PK_WAV`) before believing that sound works: two films with sound had hidden this.

## Files
- `C:\<game>` is the game's folder on the Mac, and it is **never written to**. What the game writes goes to the player's own folder,
  which lies over it: reads look there first. `C:\windows` and `C:\temp` are pretend folders too.
- Capital and small letters do not matter in names, as on Windows.
- "My Documents" is the game's own folder, so saves of games that write there also land in the player's folder.
- Names come in the old Western letters, in UTF-8 or in 16 bits. On the Mac they are always UTF-8.
- Overlapped reading and writing is done at once; the game then asks how much it was and must get the right number (`GetOverlappedResult`).

## What a game brings
A folder `game/` with its own code, among it one `const PkGame pk_game`: names, the game's own libraries, where the saves are, and
functions that the kit calls at certain moments. `runtime/game.h` explains every field. Call sites that need special treatment go in a small
JSON file, `game/hooks.json`:
- a call: our function runs in place of the original, which it may call itself
- `{"site", "constant", "name"}`: a number inside an instruction, or one that an instruction reads, comes from our function. Good for the shape of the picture


Its `tools/build.sh` is a few lines: it sets `NAME` (the program to make), `EXE` (the game's program), `LIBS` (the game's own libraries to
translate), `PARTS` (the kit's folders it needs) and `FRAMEWORKS` (the Mac's frameworks for them), then reads the kit's `tools/build.sh`.

Parts of the kit join in through three lists (`win.h`): `pk_at_start`, `pk_at_picture` and `pk_at_end`. `pk_leave` is the normal end of the
program: it sends the saves first.

## Looking inside
| Variable | Does |
|---|---|
| `PK_LOG=<file>` | writes every Windows call, its arguments and its answer |
| `PK_COMLOG=<file>` | writes the calls of objects into a compact file, to compare with a recording of the original (`com.h`) |
| `PK_STOP=<name>` | ends at the first call of that function |
| `PK_CLOCK=17` | a clock that moves 17 ms a picture, so runs can be compared (with `PkGame.waits` also in long waits) |
| `PK_PICTURES=<n>` | ends after n pictures |
| `PK_HIDDEN=1` | no window, and no sound |
| `PK_SHOTS=<folder>` | saves pictures there (which ones: see below) |
| `PK_WAV=<file>` | writes the sound into a WAV file instead of playing it; with `PK_CLOCK` in step with the pretend clock |
| `PK_OWNER=<folder>` | the player's folder for this run. Set but empty: none, the game writes into its own folder (only for a throwaway copy) |

With DirectDraw and Miles:

| Variable | Does |
|---|---|
| `PK_SHOT_EVERY=<n>` | `PK_SHOTS` keeps every n-th of the pictures that differ from the one before |
| `PK_INPUT="60 click 320 240; +500 text Name; +100 key 13; +900 shot a"` | plays mouse and keys, at a picture or so many ms after the last; all commands are in `runtime/ddraw/nowindow.c` |
| `PK_SHAPE=<w>x<h>` | a hidden run: the room that a window would have (for games with `shape`) |
| `PK_MUTE=1` | the sound goes to the Mac's output as silence, and the program says at the end how that went |
| `PK_AWAKE=1` | the game goes on while another program is in front |

With Direct3D 8 or 9, DirectSound and DirectInput:

| Variable | Does |
|---|---|
| `PK_SHOT_AT=<n>,<n>` | the pictures that `PK_SHOTS` saves; `100+50` = picture 100 and every 50 after it (Direct3D 9) |
| `PK_KEYS=<file>` | plays keys: lines of "picture key down", "picture mouse dx dy", "picture button n down", "picture pad name value" |
| `PK_PAD_STYLE=nintendo` or `xbox` | the controller's style for this run |
| `PK_SOUNDLOG=1` | what the game asks of its DirectSound buffers |
| `PK_PACE=1` | `most_pictures` also in a hidden run (without `PK_CLOCK`) |
| `PK_DRAWLOG=<n>,<m>`, `PK_TARGETS=<n>` | every drawing of these pictures as text; every picture that the game draws into, as files (Direct3D 9) |
| `PK_TRACE=1` | a stop also shows where in the kit's own code it happened |
| `PK_DISPLAY=classic` | Direct3D 8: 4:3 at the game's own size, as the original drew |
| `PK_WINDOW=<w>x<h>` | the window's size in pixels |
| `PK_FOCUS=<n>`, `PK_CLOSE=<n>` | the window loses the focus every n pictures; closes at picture n |
| `PK_SOUND=1`, `PK_VOLUME=<n>` | the real sound device even without a window; how loud |
| `PK_STATS=1` | times, printed at the end |

When something goes wrong the game stops loudly and leaves a report in the Mac's Logs folder (`~/Library/Logs`): the last 50 Windows calls,
the registers, and return addresses. Your name and folders are taken out of it.

## A game's own libraries
Some games bring libraries that no Mac part can replace, such as a video player. They are translated like the game: `decode.py`, then
`recomp.py --table NAME`, and listed in `PkGame.libs`. The runtime puts them at the address they were made for (from 0x10000000), runs
their start function before the game's, and gives the game their real functions. What they export wins over a Windows part of the same name.
A library may lie in the middle of the ordinary memory; that place is then left out of it. Two libraries that were made for the same address
cannot be used together yet.

## Libraries inside data files
A game can keep small libraries in its levels: load one with the room, move it to where there is place, call it. `MODULES=(marker 'pattern')` in `tools/build.sh`
finds them all by a name that they export. Each is translated once, in a way that does not care where it lies (`recomp.py --moving`). When the game has one in memory,
just before it moves it, the game's code calls `pk_module(address)`: the kit knows it by the hash of its content (the headers can be the same in all) and remembers
where its functions are now.

## Wide screens and zoom
With Direct3D 8, `window3d/display.c` works out a wider picture at the screen's own size. The game's code passes on the player's choice
(`pk_display_settings`) and changes what only it can know, such as which things count as out of view.

With DirectDraw, for a game that can be taught any picture size. Three things, all optional:
- `pk_game.shape(w, h)`: the kit tells the room for the picture, before the program runs and after each change of the window. The window is then
  free in its shape and opens in the shape of the screen; without it the window keeps the picture's shape.
- `pk_game.zoom(by, pinching)`: the player wants the view larger or smaller (View menu, Cmd + and -, Cmd 0, the - and + buttons, a pinch on the trackpad). 0 = the
  usual size. It gives back the new zoom.
- The view (`pk_view`, gfx.h) is the part of the picture that zooms: the game draws it into pixels of its own and puts a copy at its place in the picture. Where the
  picture still shows the copy, it is transparent, and the window draws the view behind it. Menus and boxes on it keep their size and need no list.
- The window glides from one zoom to the next. `pk_view_spot` is the spot that has to stay, `dx, dy` how far the view moved.
- `pk_game.pan(dx, dy)`: two fingers on the trackpad, or a wheel. The game adds the parts up and moves its camera between two pictures. If its camera knows only whole
  tiles, let it draw a little more than is seen; `seen_x, seen_y` are the exact place, parts of a pixel too. Look at how often the game shows a picture: 20 a second
  is enough for a game of 1999, not for a view that follows fingers. `PK_INPUT` knows `pan <dx> <dy>`.
- `zoom_x`, `zoom_y`: where the buttons go. `PK_INPUT` knows `pinch <percent>`; 0 lifts the fingers.
- `pk_add_mode(w, h)`: one more size that DirectDraw accepts.

Both callbacks come from the window's thread, so the game's code only notes the wish and changes its size itself, between two pictures.
A picture whose shape is within 2% of the window's fills it. After a change of size the resting pointer is told its new place.
`inner_w`/`inner_h` and `full_w`/`full_h` are the smaller pictures in a black frame that the window should fill itself with (menus, whole-screen pictures).

## In front, behind, leaving
With Direct3D 8 or 9, the game hears at once that its window lost the focus. Quit and the red button ask it to close; after three seconds
the program is ended. A game whose code cannot bear the news at some moment can hold it back (`PkGame.looks`).

With DirectDraw:
- The game stops when its window has been behind for a third of a second; a shorter loss, as can happen around a click, does not count. The click that brings the
  window in front reaches the game too.
- Quit and the red button ask the game to close itself (`pk_ask_to_leave`). A game can lose its window where it does not notice, such as in the loop around a film,
  and then plays on, deaf to clicks. A second after its window went, the kit ends the program.
- `window.txt` in the player's folder is a small diary of the last run: in front, behind, buttons, asked to leave.
- `PK_INPUT` knows `away` and `back`. A window that others cover is not repainted, so a picture of it can be old (`PK_AWAKE=1` prevents that).
