# How it works

    Rayman3.exe --decode.py--> instruction map --recomp.py--> C files --clang--> one Mac app
                                                                 |               (arm64 + x86_64)
                                                           kit/runtime/ (CPU state, Windows replacement) + game/ (what only Rayman needs)

## Folders
| Folder | What |
|---|---|
| `start.sh` | checks the Mac, compiles the builder's window and opens it |
| `builder/` | what the builder must know about this game: its files, its colours, its tests |
| `game/` | what only Rayman 3 needs: names, folders, widescreen, settings, trophies ([more](KIT.md)) |
| `kit/` | PortKit, which our other ports use too: the translator, the builder, and everything a game expects from Windows, written again for macOS |
| `tools/` | `build.sh` compiles, `app.sh` and `icons.*` make the app |

The original game was recorded with a fixed clock, and the port was compared with it call by call and picture by picture
("the comparison" below). The recordings contain pieces of the game, so they are not here.

## Decisions
1. **Memory.** The game sees 32-bit addresses. We reserve 4 GB; guest address `a` is at `M + a`. The exe is loaded
   at 0x400000, its real address. Pointers stay 32-bit guest values in translated code, always.
2. **One C function per game function:** `void f_<address>(C *c)`. All registers live in `C`. The guest stack is in
   guest memory, so arguments and return addresses are where the original code expects them.
3. **Calls.** The caller pushes the real return address, then calls the C function. `ret` removes it (plus its
   argument bytes) from the guest stack and returns from the C function. The value is never used to jump, but the caller checks it
   (`BACK`): a wrong one means that somebody removed the wrong number of bytes, and the program stops with "crooked stack".
4. **Calls decided at run time** go through `pk_call(c, address)`, which looks the address up in `pk_table`.
5. **Windows functions** go through `pk_import(c, slot)`, where `slot` is the address in the import table
   (0x597000 to 0x597374). The game runs our replacement.
6. **Flags** are local ints in each function. They do not survive calls. The C compiler removes unused ones.
7. **x87 floats** are C doubles. The comparison runs the original in 53-bit mode so results can match exactly. Build with
   `-ffp-contract=off`, never `-ffast-math`. Direct3D 8 puts the game's main thread in single precision; `pk_fp` rounds every
   `+ - * /` and `sqrt` accordingly, in the current rounding mode.
8. **MMX is translated** (`c->mm`), because the game uses it without asking the CPU. **SSE and 3DNow! stay stubs:** they are
   only used after a CPU test. `pk_cpuid` and `IsProcessorFeaturePresent` must say the CPU has no MMX, SSE or 3DNow!.
9. **Thread block.** Windows keeps per-thread data at `%fs:X`, mostly for error handling. Code gets its address from
   `pk_fs(c, X)`. 
10. **Untranslated functions** are stubs that stop the program with a clear message. Never guess.

11. **Guest memory map.**

    | Guest address | What |
    |---|---|
    | 0 to 0xFFFF | never mapped, so null pointers are caught |
    | 0x400000 | the exe |
    | 0x08000000 to 0x0FFFFFFF | thread blocks and guest stacks |
    | 0x10000000 to 0x10FFFFFF | room for translated libraries |
    | 0x11000000 to 0x4FFFFFFF | heaps and GlobalAlloc; the video library lies inside, at 0x30000000 |
    | 0x50000000 to 0x6FFFFFFF | VirtualAlloc |
    | 0x7F000000 and up | tokens: numbers that stand for our own C functions. Nothing is stored there |

    Nothing is ever placed at 0x80000000 or above.
12. **Tokens.** The game calls Windows in two ways: `call *slot`, which becomes `pk_import`, and through a pointer it read
    earlier, which becomes `pk_call`. So every import slot in guest memory holds a token, and `pk_call` sends tokens to the
    same C function. `GetProcAddress` returns tokens too, and the method tables of Direct3D objects hold them.
13. **Guest threads take turns.** Each has its own Mac thread, `C`, guest stack and thread block, but only the holder of one
    baton runs guest code. The baton is handed over strictly in order of arrival, and only inside Windows calls: when a call waits,
    or when the holder has had it for more than 1 ms and somebody else wants it. This avoids rare bugs from the different memory
    ordering of Apple silicon, and it makes `lock` a no-op.
14. **The process's main thread belongs to macOS** (window and events). The guest's main thread is a separate Mac
    thread with a stack of its own.
15. **Missing things stop loudly.** A Windows function that is not written yet stops the program and prints its name. It never
    returns a made-up value.
16. **Build flags for generated code:** `-O2 -ffp-contract=off -fno-strict-aliasing`, and on Intel also
    `-mllvm -fixup-byte-word-insts=0` (it avoids a compiler bug).

17. **Windows objects** (Direct3D, DirectInput, DirectSound) are blocks in guest memory. The first value points to a method table
    in guest memory, filled with tokens. The parts in `kit/runtime/` list every method with its argument count. One dispatcher serves them all.
18. **The graphics layer has two halves.** `d3d8.c` keeps the state and the contents of buffers and textures, and knows nothing about
    Metal. The Metal half only draws. The first half can then be checked without a screen.
19. **Fixed clock for checks.** With `PK_CLOCK=17`, every clock moves 17 ms per picture. The original, recorded with such a clock,
    makes exactly the same calls and the same pictures on every run, so ours can be compared call by call and pixel by pixel.
20. **Drawing.** One offscreen picture of the size the game asked for, plus one depth and stencil texture. The window only shows that
    picture, scaled, with black bars. So checks, screenshots and any window size give the same picture.
21. **Nothing unseen is drawn quietly.** A render state, texture operation, format or primitive that the renderer does not know stops
    the program with its name and value.
22. **Vertices of several passes must land on exactly the same depth** (depth function EQUAL is used). The shader's position is
    `[[position, invariant]]`, and all variants compute it in the same way from the same matrix.

23. **A new Direct3D device starts with the documented default state**, and the game makes one every time its window becomes active again. The
    Metal half keeps its pipelines and forgets only textures and buffers.
24. **Nothing that the graphics chip may still read is overwritten.** Up to three pictures are on their way. The game promises "no overwrite" (0x1000) for
    whole buffers and does not keep the promise, so we compare and find out what really changed.
25. **Clocks stand still while the Mac sleeps** (`CLOCK_UPTIME_RAW`). Waiting for the screen gives the baton to the other threads (`pk_rest_begin`).
26. **One sound path.** Positions, status and refill signals come from the mixer, with the real device and with `PK_WAV`. Only the fixed clock without `PK_WAV` simulates them, because the
    recorded references need that. The game's side remembers what it has told the mixer, so an answer is right before the next callback.
27. **The video library is translated too**, at its own address 0x30000000, instead of writing a decoder.
28. **Objects that the device uses live on.** The game releases textures until the answer is 0, also those that are still set. `refs` counts the game, `bound` the device
    (textures, streams, indices); an object ends when both are 0. The answer of Release shows only `refs`.
29. **Controller buttons go by place, except in menus.** With Nintendo buttons, A (right) confirms and B (below) goes back in menus (`MenuSwapAB` in `controller.ini`: 0 never, 1 always, 2 automatic).

## How the game uses Direct3D (measured over 900 pictures)
- The old fixed pipeline only. There are no pixel shaders. The one "vertex shader" has no code; it only describes a vertex
  layout with two streams: (position, normal, three texture coordinates; 48 bytes) and (one colour; 4 bytes).
- About 450 draws and 4,500 calls per picture, all `DrawIndexedPrimitive`, as triangle lists or strips.
- Seven places use `DrawPrimitive`: triangle lists, and one fan (the combo meter). Cutscenes clear only the part between the black bars.
- Textures are 32-bit (A8R8G8B8, managed, with mipmaps). Only the water ripples (0x492090) use 8-bit textures with palettes: one texture, two palettes, first added, then subtracted. Two texture stages. In the menu one directional light; in levels up to 8, also point lights.
- Lighting: normals by the inverse of the world matrix, not normalised, each light `saturate(N . -L)`. Objects are squashed and stretched.
- Directional lights contain old stack memory in the fields that they do not use.
- The game limits its own speed to 1.2 times the slowest of the last 59 pictures (46fed0).
- The stencil buffer is used for shadows: shapes without colour count up and down, then one full-screen quad darkens.
- Buffers are dynamic. `Lock` is called with NOOVERWRITE (0x1000: only adds) or DISCARD (0x2000: starts again).
- `CopyRects` copies between the back buffer and images while loading, in both directions.
- All graphics calls come from the main thread. Sound calls come from a second thread.
- A missing video, or one that cannot be opened, makes the game stop with a fatal error.

## Facts about the game's code
- 7,351 known functions, about 513,000 instructions.
- Between functions there are junk bytes that look like code. `decode.py` already deals with them. Never assume that
  the next address after a `ret` or `jmp` is real code.
- Functions marked `imm` in the map are guesses from constants, and some are not functions. `call` ones are certain.
- A switch table can run on into the next table, so it may list a few extra targets. That is harmless.
- `kit/tools/x86dis.py` reads the machine code itself (Apple's `objdump` differs between versions) and prints AT&T syntax: source first, destination last. For x87 instructions that store into st(i),
  AT&T swaps `fsub`/`fsubr` and `fdiv`/`fdivr`. `recomp.py` handles that.
