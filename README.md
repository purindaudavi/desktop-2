# Desktop 2

A second desktop for Windows 11. Double-click the **Desktop 2** icon and a clean desktop opens full screen, with your own wallpaper and only the things you saved in it.

![Demo: files are dragged onto the Desktop 2 icon, Desktop 2 opens, two icons are moved, the wallpaper changes, and Back to Desktop closes it](docs/demo.gif)

*Made from real pictures of the program with sample files. The normal desktop is a stand-in, and the pointer, dragging and captions are drawn on.*

## What it does

- Looks like your real desktop: same wallpaper, icon size, spacing and labels.
- Drop files, folders or shortcuts on the icon, or into the open Desktop 2, to **move** them there. To copy instead, hold Ctrl while you drop into the open Desktop 2.
- Icons stay where you put them.
- Right-click menus, rename and thumbnails are Windows' own.
- The wallpaper follows changes by itself, including a different picture on each Win+Tab desktop.
- Press Esc or double-click **Back to Desktop** to close it. Drop files on that icon to send them back to your normal desktop.

Your files are kept in a normal folder: `C:\Users\<you>\Desktop 2`.

![Desktop 2 with a few sample files](docs/screenshot.png)

## Set it up

**Easy way:** if there is a `Desktop2.zip` on the Releases page, download it, extract it to a folder you will keep, and run `install.bat`. The program is not signed, so Windows may show a warning the first time.

**Build it yourself:** you need Visual Studio 2022 or its Build Tools, with **Desktop development with C++**.

1. Download or clone this project into a folder you will keep.
2. Run `build.bat`.
3. Run `install.bat` to put the icon on your desktop.

## Remove it

Delete the icon and this folder. Your files stay in `C:\Users\<you>\Desktop 2` until you move or delete them yourself.

## Good to know

- Win+D shows your normal desktop, not Desktop 2.
- Animated wallpapers show as a still picture or not at all.
- Notifications may stay quiet if you open it right after Win+D.
- Made and tested on one Windows 11 PC with one screen.

## How it works

One small C++ program, `src/main.cpp`, with no extra libraries. It shows the `Desktop 2` folder with the same Windows icon view the real desktop uses and draws the wallpaper behind it. Icon positions are saved in `layout.txt` next to the program.

For testing without touching your real files:

```
Desktop2.exe --windowed --store C:\some\test\folder --log C:\some\log.txt
```

## License

[MIT](LICENSE): free to use, change and share.
