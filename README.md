# GServer-v2
[![Build Status](https://jenkins.amigadev.com/job/GServer-v2/job/master/badge/icon)](https://jenkins.amigadev.com/job/GServer-v2/job/master/)

Created by: Joey, Nalin, dufresnep, Codr, Marlon.
Based off the original work by 39ster.
For their additional work on the old gserver, special thanks go to:
	Agret, Beholder, Joey, Marlon, Nalin, and Pac.
	
## Building

### Required dependencies
- C++23 compiler (min supported: GCC 14, Clang 18, MSVC 2022 17.7)
- Java JRE
- CMake 3.28
- Ninja build system
- vcpkg (https://vcpkg.io/en/getting-started)

Linux users can install `openjdk-21-jre` or similar via their package manager, Windows users can install from [Microsoft](https://learn.microsoft.com/en-us/java/openjdk/download) or via `winget`.

vcpkg needs to be installed and the `VCPKG_ROOT` environment variable needs to be set to the location where it exists.
The directory should be writable by the user running the build (unless you want to spend extra time reading documentation and configuring the software).

### Build with CMake

If using command-line cmake, you would start a build like so:
```
cmake --preset "Windows Release" -G Ninja -B build
cmake --build build
```

On a Linux build, you would use `Linux Release` as the preset.

IDEs such as Visual Studio and CLion have CMake support built-in and can be used to easily build and configure the projects.

## Quick Start Instructions

How-to setup a server:

1. Under the accounts folder, rename the text file `YOURACCOUNT.txt` to your account name.  For example: `KuJi.txt`
2. Modify `(defaultaccount).txt` to your liking.  This is the default settings new players will start with.  It can also be modified via RC.
3. Open `config/serveroptions.txt` and edit it to your liking (like selecting a server generation).  Be sure to modify the settings under "Private server options".
4. Find the line that starts with `staff=` in `config/serveroptions.txt`.  Replace `YOURACCOUNT` with your account name.  Anybody who needs RC access must be added to this line with their account names separated by commas.  Additionally, RC users must have their IP range changed to at least `*.*.*.*` in their account to connect.
5. Run `gs2emu.exe` -- enjoy.

Next steps:

[Start here](bin/docs/start-here.md) for more detailed instructions on how to set up and configure your server.

## Documentation

Documentation is available in the `/docs/` folder.

## GServer-v6

A fork of GServer-v2 with server-side GS2: a VM runs compiled GS2 on the server,
and the gs2parser in `third_party/gs2parser` adds GS1 compatibility for v6 clients.

Inspired by Thomas Young and Jean-François Champollion, who read the hieroglyphs
from the Rosetta Stone: GS2 on serverside made possible by Kixt whipping Claude.
This is still an ongoing project, all based on a linguistic method to trace the logic
in the open-source scripts and guessing how the serverside has to act to make this possible.

### What has been added

Compared with GServer-v2 `beta4` (merged up to `fd46f2b7`):

- **Server-side GS2:** a bytecode VM (`server/src/scripting/gs2/vm`) and its host (`GS2ServerHost.cpp`) run compiled GS2 on
  the server. Turned on with `serverside_gs2 = true` in `serveroptions.txt`.
- **VM built-ins follow the v6 client (6.0.3.7)** where they were measured: numbers as text, `int()`, `format()`, `type()`,
  and the case rules of `pos`, `in` and `strequals`.
- **Compiler** (`third_party/gs2parser`, upstream `73e7ea8` plus our changes): GS1 inside scripts compiled for v6 clients.
  GS1 commands, event flags (`on<Flag>`, `onAction<Name>`), message codes, text arguments, the old string functions,
  `tokenize`, `set`/`unset`, the empty list `{}` as an expression. GS1 forms are accepted and refused the way Graal's own
  compiler did.
- **GS1 engine, reader:** `elseif`, `#P(n)`, `dontblock()`, empty arguments, trailing commas, a dash, `*` or `/` inside a
  variable name (`clientr.*Foods/Runt.ammount`), and `#ATTRn` taken as `#Pn` (an assumption).
- **GS1 engine, behaviour:** `#c`, `#g` and the other character codes are read from the player who started the event;
  `sleep` is kept per NPC; `setimgpart` with a 0x0 part keeps the image size as the touch area; `blockagain` also ends
  `drawoverplayer` / `drawunderplayer`.
- **Server functions:** `TSocket`, `requesturl`, `urlencode` and `urldecode`. `savelog2(file, text)` writes to `logs/`, and
  `serveroptions.<name>` reads a line of `serveroptions.txt`.
- **Unknown functions:** a call to a function that does not exist answers 0 and is reported in RC chat, unless the script
  sets `this.scriptlogmissingfunctions = false`.
- **GS1 to GS2 fallback:** a server part the GS1 engine refuses that holds quoted GS2 text runs in the GS2 VM.
- **Events:** `playertouchsme` uses the NPC's event box; `triggeraction` names are matched in lower case, and `serverside`
  actions also reach the NPCs at the position.
- **Weapons at login:** every `PLO_NPCWEAPONADD` is sent first, then the scripts; a weapon the player already has is not sent
  again. `GS2_WEAPONS_ONE_BY_ONE=1` restores the old order.
- **Levels and NPCs:** leftover NPCs after a level unload, gmap edge links, NPC timers after an unload, saved NPC IDs, and
  `#c#` for database character NPCs without an `IMAGE` line.
- **Attached players (ladders):** links and NPC touch are tested at the NPC's position plus the player's offset, and the
  attachment ends at a level change.
- **RC / NPC-server:** `/disconnect`, NPC-server rights from the `(npcserver)` account, folder rights
  (`gs2_folderrights = log|on`).
- **Debugging:** `GS2_DEBUG=1` in the environment writes debug lines.

### What is missing

- **Server functions:** about 40 names that scripts call do not exist yet. The largest are `requestsql` / `requestsql2`,
  server-side `TDrawingPanel` and `loadini2` / `saveini`.
- **Server options read by scripts:** an option the original server had and `serveroptions.txt` does not (for example a log
  file name) reads as empty, so `savelog2` with it writes nothing. Such lines must be added by hand.
- **`savelog2`:** writes the time in front of the text on the same line; Graal's own log files have a time line of their own
  before each entry.
- **VM against the v6 client:** 24 of 866 comparison tests differ (text used as a list, `type()`, the power operator).
- **GS1 engine:** behaviour has only been checked for events, functions and message codes; the commands are not done.
  Open points: `int()` truncates where the v6 client rounds down, `onwall` / `onwater` depend on `newtilesetlevels`, and an
  RC has the level name `" "`, so `#F` is never empty.
- **Compiler:** a few old GS1 forms are parked because it is not known whether Graal accepted them. One that Graal did accept
  is still refused: a `triggeraction` whose weapon name starts with `*` or holds a space
  (`triggeraction 0,0,serverside,*Tools/Miners Pick,...;`), which drops the whole client part of that script.
- **Security:** the rights checks around script-driven file, weapon and database access are not finished. Run it for
  trusted players only.
- **Play testing:** not all changes has been seen in play.
