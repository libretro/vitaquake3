# The core's own menus

`embedded_ui_qvm.h` (Quake III: Arena) and `embedded_ui_oa_qvm.h` (OpenArena
0.8.8) each contain a `ui.qvm` baked into the core, stored
**zlib-compressed** to keep the binary small (~95 KB and ~110 KB, a third of what
they are inflated). `vm.c` inflates the one it needs at load with libretro-common's
rinflate (`VM_ArmEmbeddedUI`).

At runtime (`VM_UseEmbeddedUI` in `vm.c`) the engine uses one for the `ui` VM

- in `baseq3`;
- in `baseoa`, when the game's own menus are those of OpenArena 0.8.8, which is
  told by the text in them: another version's go with another game, and a mod's or a
  newer build's are there for a reason;

**unless** a loose `vm/ui.qvm` is present in a real game directory on disk
(`FS_LooseFileExists`), which overrides it, or the player is on somebody else's
pure server, which expects the menus of the game's pak.

It also uses one, in any game directory but Elite Force's, where the game's own
menus do not work: there are none, the file is damaged, they are of a version
the engine does not know, or they end in an error as they start or one after
another as they run (`VM_FallBackUI`).

## What they are

Stock-format (vq3) bytecode of ioquake3's `q3_ui` and of OpenArena's, at the
revisions `embedded_ui_qvm_build.sh` names, with `embedded_ui_qvm.patch` and
`embedded_ui_oa_qvm.patch` applied. OpenArena's revision gives the released
`ui.qvm` text for text. Both patches make the same changes, where the menus have
the item in question (OpenArena's has no "Sound System:" but "OpenAL:", and no
"Color Depth:"):

- *System > Graphics*: the **"Fullscreen:"** item removed, its value held at
  on (the core always renders into the frontend's framebuffer); the
  **"Voodoo"** entry removed from the **GL Driver** list (no 3dfx/glide
  path); the **"Color Depth:"** and **"Texture Quality:"** items removed, and
  the colour depth no longer written to `r_colorbits`/`r_depthbits`/
  `r_stencilbits` (the core is 32-bit only; "Texture Detail:" / r_picmip is
  kept);
- *System > Sound*: the **"Sound System:"** (SDL/OpenAL) selector and the
  **"SDL Sound Quality:"** control removed, with the sound restart they
  triggered (the engine has a single sound backend);
- the menu framework (`ui_qmenu.c`): the **arrow keys** that the item with
  focus has no use for (sliders, spin controls, lists and text fields keep
  theirs) move the focus by where things are on the screen: to the nearest
  item that way, one in the same row or column first; up or down from the
  end of a column round to its other end, and the list's order only when
  nothing else lies that way (Tab keeps the list's order). A gamepad's
  D-pad then goes across a row, such as the single player level pictures
  or the buttons under them, and up and down a column. When the pointer has
  put the focus on a mouse-only item (some menus have one covering the
  whole screen), a move starts from the item that had the focus before.
- the pointer (`ui_atoms.c`): drawn only while the mouse is in use. It is
  hidden until the mouse first moves, stays 3 seconds after the mouse
  stops, then fades out over half a second; a keyboard or gamepad never
  shows it.
- **Link Play** (`embedded_ui_link.inc`, shared by both; `ui_menu.c`): one more
  item in the main menu when the frontend has a link bus (the `link_present` cvar,
  which the core's `code/libretro/net_link.c` sets). It shows who is on the link,
  sets up a match against them, and joins one that another console starts.
  OpenArena's has its other game types as well.

The baseq3 image before the arrow-key change had no recorded source. The patch's
other edits rebuild it so that every string and its data match, and the
System menus it changes draw pixel for pixel the same (checked headless with
OpenArena's assets under baseq3).

## Regenerating the headers

```sh
sh embedded_ui_qvm_build.sh
```

It fetches ioquake3 and the OpenArena game code (0.8.8's for the menus, and the
revision `tests/oa_qvms.sh` uses for its QVM tools, `q3lcc`/`q3asm`), applies the
patches, compiles each `q3_ui` file in the game's own order, links them with
`q3asm -vq3` (the 1.32b-compatible format, magic `0x12721444`) and writes the
headers with `embedded_ui_qvm_gen.py`. To change the menus, change the patches or
`embedded_ui_link.inc` and run it again.
