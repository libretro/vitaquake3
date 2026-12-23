# embedded_ui_qvm.h

`embedded_ui_qvm.h` contains a baseq3 `ui.qvm` baked into the core, stored
**zlib-compressed** to keep the binary small (~95 KB compressed vs ~312 KB
raw). `vm.c` inflates it once at load with libretro-common's rinflate (`VM_ArmEmbeddedUI`).

At runtime the engine uses this embedded copy for the `ui` VM **unless** a loose
`baseq3/vm/ui.qvm` is present in a real game directory on disk, in which case
that file overrides the embedded copy (see `VM_Create` / `VM_Restart` in
`vm.c`, gated by `FS_LooseFileExists`).

## What it is

Stock-format (vq3) bytecode of ioquake3's `q3_ui`, at the revision
`embedded_ui_qvm_build.sh` names, with `embedded_ui_qvm.patch` applied:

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
- **Head to head** (`ui_link.c`, new; `ui_menu.c`): one more item in the main
  menu when the frontend has a link bus (the `link_present` cvar, which the
  core's `code/libretro/net_link.c` sets). It shows who is on the link, sets
  up a match against them, and joins one that another console starts.

The image before the arrow-key change had no recorded source. The patch's
other edits rebuild it so that every string and its data match, and the
System menus it changes draw pixel for pixel the same (checked headless with
OpenArena's assets under baseq3).

## Regenerating the header

```sh
sh embedded_ui_qvm_build.sh
```

It fetches ioquake3 and the OpenArena game code (for its QVM tools,
`q3lcc`/`q3asm`, the same revision `tests/oa_qvms.sh` uses), applies the
patch, compiles each `q3_ui` file with `q3lcc -DUI` in ioquake3's own order,
links them with `q3asm -vq3` (the 1.32b-compatible format, magic
`0x12721444`) and writes the header with `embedded_ui_qvm_gen.py`. To change
the menus, change the patch and run it again.
