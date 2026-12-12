Iron Man 2 Recompiled @VERSION@ (Linux x86_64)

The Linux build is experimental: it is built and checked headlessly, but it has not been tested in gameplay or on a
Steam Deck.

No game files are included. You need your own copy of Iron Man 2 for Xbox 360 (Title ID 53450836, Media ID 2DF670B9).

Requirements
  - Linux x86_64 with glibc 2.31 or newer
  - A processor with SSE4.2 and POPCNT
  - A graphics driver with Vulkan
  - curl, for the in-program update
  - A desktop file chooser (the XDG portal, zenity or kdialog), to select the disc image or folder

Running
  1. Put the AppImage in a folder of its own.
  2. Make it executable and run it:
       chmod +x IronMan2Recompiled-v@VERSION@-x86_64.AppImage
       ./IronMan2Recompiled-v@VERSION@-x86_64.AppImage
     FUSE is not required: without it the AppImage extracts itself for that run.
  3. On the Play page choose "Install from ISO..." and select your disc image or extracted folder.
  4. When the page shows "Ready to play", press PLAY.

Files
  The installed game, saves, settings and logs are kept beside the AppImage, never inside it. If that folder is
  read-only, saves and settings go to the system user data folder.

The licenses are in usr/share/doc/iron_man_2 inside the AppImage
(--appimage-extract unpacks it without running it).
