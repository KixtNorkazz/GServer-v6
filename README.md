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

A fork of GServer-v2 with server-side GS2. A VM runs compiled GS2 on the server, and the gs2parser in
`third_party/gs2parser` adds GS1 compatibility for v6 clients.

Inspired by Thomas Young and Jean-François Champollion, who read the hieroglyphs from the Rosetta Stone:
server-side GS2, made possible by Kixt whipping Claude. The project is still ongoing. Its method is linguistic:
trace the logic in the open-source scripts, then work out how the server has to act for them to run.

### What has been added

Compared with GServer-v2 `beta4` (merged up to `fd46f2b7`).

**Server-side GS2**

- A bytecode VM (`server/src/scripting/gs2/vm`) and its host (`GS2ServerHost.cpp`) run compiled GS2 on the server.
  Turn it on with `serverside_gs2 = true` in `serveroptions.txt`.
- The VM's built-ins follow the v6 client (6.0.3.7) where they were measured: numbers as text, `int()`, `format()`,
  `type()`, and the case rules of `pos`, `in` and `strequals`.
- `makevar()` reads and writes a full dotted name (`makevar("clientr.test.a")`).
- `params` inside a function called from an event holds the event's arguments.
- A call to a function that does not exist answers 0 and is reported in RC chat, unless the script sets
  `this.scriptlogmissingfunctions = false`.
- A server part the GS1 engine refuses, and that holds quoted GS2 text, runs in the GS2 VM instead.
- On a gmap, `x` and `y` of players and NPCs are whole-map tiles in a server script, as in the v6 client: the gmap
  is one big level. `putnpc2`, `onwall`, `onwater` and an NPC's `triggeraction` take the same tiles. An NPC that
  warps takes the map part of its new level, and loses it when it leaves the gmap.

**Server functions**

- `TSocket`, `requesturl`, `urlencode`, `urldecode`, `findfiles` and `fileexists`.
- `savelog2(file, text)` writes to `logs/`; `serveroptions.<name>` reads a line of `serveroptions.txt`.
- Server-side `TDrawingPanel`: `setsize`, `clearall`, `clearrectangle`, `drawimage`, `drawimagerectangle`,
  `drawimagestretched`, `maskimage`, `saveimage`, `saveimage2`, and the properties `width`, `height`, `isclear`.
- `setcharani(gani, params)` sends the parameters along with the animation name as `gani,params`, so a gani that
  draws from its first parameter (`SPRITE n PARAM1 ...`) gets its picture.

**Compiler** (`third_party/gs2parser`, upstream `73e7ea8` plus our changes)

- GS1 inside scripts compiled for v6 clients: GS1 commands, event flags (`on<Flag>`, `onAction<Name>`), message
  codes, text arguments, the old string functions, `tokenize`, `set` / `unset`, and the empty list `{}` as an
  expression.
- GS1 forms are accepted and refused the way Graal's own compiler did. Checked against Graal's compiler log: of 130
  script parts with a reported error 126 are refused, and of 2 929 parts without one 1 is refused.
- A function call may stand without `;` before `}` (the GS1 to GS2 rule); an assignment still needs it.
- `_` is a valid name, and numbers may have an exponent (`1e5`).
- `^` binds tighter than `%`, and `%` tighter than `*` and `/`.
- `return a = b;` returns the assigned value.
- Line breaks inside text fields are written as 0xA7.

**GS1 engine**

- Reader: `elseif`, `#P(n)`, `dontblock()`, empty arguments, trailing commas, and a dash, `*` or `/` inside a
  variable name (`clientr.*Foods/Runt.ammount`). `#ATTRn` is taken as `#Pn` (an assumption).
- `#c`, `#g` and the other character codes are read from the player who started the event.
- `sleep` is kept per NPC.
- `setimgpart` with a 0x0 part keeps the image size as the touch area.
- `blockagain` also ends `drawoverplayer` / `drawunderplayer`.
- `drawaslight` in a server part sets the draw-over flag.

**Events, levels and players**

- `playertouchsme` uses the NPC's event box. `triggeraction` names are matched in lower case, and `serverside`
  actions also reach the NPCs at the position.
- Weapons at login: every `PLO_NPCWEAPONADD` is sent first, then the scripts, and a weapon the player already has
  is not sent again. `GS2_WEAPONS_ONE_BY_ONE=1` restores the old order.
- A client that asks for a class without a client part gets the same empty answer as for an unknown class. Before,
  it got none, and the v6 client reported `Events number overrun` for the NPCs that join such a class.
- Levels and NPCs: leftover NPCs after a level unload, gmap edge links, NPC timers after an unload, saved NPC IDs,
  and `#c#` for database character NPCs without an `IMAGE` line.
- Attached players (ladders): links and NPC touch are tested at the NPC's position plus the player's offset, and
  the attachment ends at a level change.
- `showimg` from a server part: the images are no longer erased in the client at a level entry, at a login into a
  level that is already loaded, or at a gmap cell change. An image on layer 3 (`changeimgvis index,3`, the light
  layer) is sent as 9, the value the v6 client reads as that layer, so it is drawn above the darkness.
- NPC properties 48 to 52 are not sent to game clients. The v6 client stops reading the packet at any of them, and
  after an NPC had changed level its class, `GATTRIB10` to `GATTRIB30` and pixel position never arrived.

**RC, NPC-server and debugging**

- `/disconnect`, NPC-server rights from the `(npcserver)` account, and folder rights (`gs2_folderrights = log|on`).
- `GS2_DEBUG=1` in the environment writes debug lines.

### What is missing

Counts are from December 2026.

- **Server functions:** scripts call names the server does not have. The largest are `requestsql` / `requestsql2`
  and `loadini2` / `saveini`.
- **`setcharani`:** the NPC-server function list has `ani` and `aniparams` as two fields. Here the parameters travel
  inside `ani`, and `aniparams` does not exist. In the GS1 form (`setcharani gani,text;`) the compiler reads what
  follows the comma as an expression, not as plain text; whether Graal did the same is not known.
- **Server options read by scripts:** an option the original server had and `serveroptions.txt` lacks (a log file
  name, for example) reads as empty, so `savelog2` with it writes nothing. Such lines must be added by hand.
- **`savelog2`:** writes the time in front of the text on the same line. Graal's own log files have a separate time
  line before each entry.
- **VM against the v6 client:** 24 of 866 comparison tests differ: text used as a list (14), `type()` (6) and the
  power operator with a fraction (4). Also open: `5 == "5abc"` is 1 in the client and 0 here, `subarray`, and
  `objecttype()` called without an object.
- **GS1 engine:** behaviour has been checked for events, functions and message codes only; the commands are not
  done. The reader refuses about 270 of 6 600 different server parts. Graal's own log reports an error for 79 of
  them, and most of the others are in levels that log does not cover. Open points: `int()` truncates where the v6
  client rounds down, `onwall` / `onwater` depend on `newtilesetlevels`, and an RC has the level name `" "`, so
  `#F` is never empty.
- **Light layer:** `drawaslight` in a server part draws the NPC over the player, not on the light layer; how
  Graal's server passed that layer on for the NPC's own image is not known. `showimg` layers 4 and up from a server
  part are sent unchanged.
- **Compiler:** a few old GS1 forms are parked because it is not known whether Graal accepted them, among them
  numbers such as `2.3.8`, `..9` and `.0.5`. One form that Graal did accept is still refused: a `triggeraction`
  whose weapon name starts with `*` or holds a space (`triggeraction 0,0,serverside,*Tools/Miners Pick,...;`).
  It drops the whole client part of that script.
- **Security:** the rights checks around script-driven file, weapon and database access are not finished. Run the
  server for trusted players only.
- **Play testing:** not every change has been seen in play.
