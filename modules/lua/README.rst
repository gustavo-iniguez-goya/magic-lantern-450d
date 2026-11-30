Lua scripting
=============

Module for running Lua scripts on the camera.

The scripting engine looks for scripts (.LUA) in ML/SCRIPTS.

Scripts are listed under **Scripts**.  Only scripts with a matching
`ML/SCRIPTS/<name>.en` file are loaded; use the Scripts entry for a script to
create or remove its `.en` file, then reboot.

Loading stops when the malloc or AllocateMemory pool falls below
`lua.min_free_kb` (default 192 KB, adjustable as **Scripts -> Lua min free
(KB)**).  The startup console reports how many scripts were loaded, skipped or
disabled.  Up to 16 scripts are listed.
Any scripts found get "loaded" at startup by the scripting engine simply running them.
Therefore the main body of the script should simply *define* the script's menu and behavior,
not actually *execute* anything.

The scripting engine will maintain your script's global state from run to run,
so any global variables you declare will persist until the camera is turned off.

API documentation: http://davidmilligan.github.io/ml-lua/

### Port-specific card properties

On VxWorks ports (for example the 450D) the Lua `property` names are
`FOLDER_NUMBER`, `FILE_NUMBER`, `CLUSTER_SIZE`, `FREE_SPACE` and
`CARD_RECORD`.  The DryOS `CARD_SELECT` and `_A`/`_B`/`_C` variants are not
available there.

### 450D module budget

`lua.mo` is about 323 KB. Disable any large module
before loading Lua, especially if the menu, screenshots or module config saves
must keep working.

:Authors: dmilligan
:License: GPL
:Summary: Lua scripting
:Forum: http://www.magiclantern.fm/forum/index.php?topic=14828.0
