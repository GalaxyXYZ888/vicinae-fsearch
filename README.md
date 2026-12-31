# FSearch for Vicinae

Search every file on your computer from [Vicinae](https://github.com/vicinaehq/vicinae), using the index of [FSearch](https://github.com/cboxdoerfer/fsearch).

![Searching for "garden" in Vicinae](docs/screenshot.png)

Vicinae has its own file search, but it skips places like `node_modules`, `.git` and caches, and you can't change that list. FSearch indexes whatever folders you give it, much like Everything on Windows. This extension shows its results inside Vicinae.

FSearch can't share its results with other programs yet, so this repo has two parts that only work together:

- a patch for FSearch 0.3.3 that answers searches over D-Bus and can run without a window
- the Vicinae extension that asks it

There's also an optional plugin that shows [folder sizes in Thunar](#folder-sizes-in-thunar).

I made this for my own CachyOS laptop with Hyprland, and that's the only computer I've used it on. It isn't an official part of FSearch or Vicinae.

## Install

You need Vicinae (I use 0.31.3), systemd for `busctl`, and the tools to build FSearch. On Arch:

```sh
sudo pacman -S --needed base-devel meson gtk3 icu pcre2 npm
```

Then:

```sh
git clone https://github.com/GalaxyXYZ888/vicinae-fsearch
cd vicinae-fsearch
./install.sh
```

The script downloads the FSearch source, checks it, applies the patch and builds it. Everything goes into your home folder, so a packaged FSearch stays as it is. Your existing FSearch settings and index are used.

If FSearch is already open, quit it with Ctrl+Q, because only one copy can run at a time. If the command doesn't show up in Vicinae, restart it with `vicinae server --replace`.

If you've never used FSearch, open it and choose the folders to index under Edit > Preferences > Database.

### Start it at login

The extension starts FSearch when it needs it, but the first search is faster if it's already running. Add this to your autostart:

```sh
~/.local/lib/vicinae-fsearch/start.sh
```

In a Hyprland Lua config, that's:

```lua
hl.exec_cmd("~/.local/lib/vicinae-fsearch/start.sh")
```

## Use

Open Vicinae and run **FSearch**. You can give it a shortcut and an alias in Vicinae's settings.

Type part of a name, or use FSearch's own syntax:

| Search | Finds |
|---|---|
| `report` | names that contain "report" |
| `*.pdf` | PDF files |
| `pic: garden` | pictures with "garden" in the name |
| `Documents/notes` | matches in the whole path |

Your own files come before system files, caches and game files. With an empty search box you see the files you changed last.

| Key | Action |
|---|---|
| Enter | Open |
| Shift+Enter | Show in folder |
| Ctrl+D | Show or hide the preview |
| Ctrl+Shift+C | Copy the path |
| Ctrl+Shift+N | Copy the name |
| Ctrl+Shift+F | Open the same search in the FSearch window |
| Ctrl+B | All actions |

The FSearch app icon still opens the normal window. Closing the window leaves the search running. Ctrl+Q quits it.

## Folder sizes in Thunar

Thunar leaves the Size column empty for folders. FSearch already knows how big they are, so this plugin fills the column in, and sorting by size works for folders too:

```sh
./install.sh thunar
thunar -q
```

It asks for your sudo password because Thunar only loads plugins from `/usr/lib/thunarx-3`. `thunar -q` closes all Thunar windows. The plugin is there the next time you open it.

Sizes update every few seconds while a Thunar window has the focus. A folder that FSearch doesn't index, a network folder or a link to a folder stays empty. If the column shows a number of items instead, open View > Configure Columns and set "Show number of containing items" to "Never".

The plugin also lets you put Size last without the numbers ending up at the far right of the window. For that, turn off "Automatically expand columns as needed" in View > Configure Columns and drag the columns to the width you want.

Thunar has no official way for a plugin to change a column, so this one changes how Thunar's list works while it runs. I wrote it for Thunar 4.20. With any other series it does nothing, and the column is empty again until the plugin is updated.

## Speed and memory

With 2.85 million files and folders on my laptop, most searches take about 0.05 s and a single letter takes about 0.3 s. FSearch uses around 480 MB of memory without a window.

## New files don't show up

Right after it starts, FSearch uses its saved index and scans your folders again in the background. On my laptop that takes less than a minute. If new files still don't show up after that:

Turn on monitoring for the folder in FSearch's database settings. FSearch then watches every folder inside it, and Linux limits how many folders a user can watch. A rescan briefly needs twice as many. I have about 347,000 folders, so I raised the limit to 1,048,576:

```sh
echo 'fs.inotify.max_user_watches=1048576' | sudo tee /etc/sysctl.d/99-fsearch-inotify.conf
sudo sysctl --system
```

Restart FSearch afterwards.

## Network and cloud drives

A mounted drive, such as Google Drive through `rclone mount`, can't report changes made elsewhere. Add it in FSearch as a folder of its own with a rescan time, and exclude its path so that scanning `/` or your home folder skips it. I rescan mine every hour.

If the drive isn't connected yet when FSearch starts, you still see the files from last time. FSearch scans it once it's there. For this to work the folder has to be missing while the drive is disconnected, not empty.

## Updates

Your package manager doesn't update this copy of FSearch. If a system update replaces a library it needs, `start.sh` notices and builds it again the next time it runs.

To get a newer version of this repo, run `git pull` and `./install.sh`, then quit FSearch and start it again.

## Remove

```sh
./install.sh uninstall
```

This keeps your FSearch settings and index. Take `start.sh` out of your autostart yourself.

## Using the search service from other programs

The patch adds two D-Bus methods, so you can use them in scripts too. `Query` searches:

```sh
busctl --user --json=short -- call io.github.cboxdoerfer.FSearch \
  /io/github/cboxdoerfer/FSearch/Search io.github.cboxdoerfer.FSearch.Search \
  Query sus "report" 20 all
```

You pass the search text, the number of results you want (up to 1000) and `all`, `files` or `folders`. You get back the total number of matches and a list with the path, whether it's a folder, the size in bytes and the time it was last changed. A new search cancels the one before it, so two programs searching at the same moment can interrupt each other.

`FolderSizes` takes a list of folder paths as byte strings (`aay`) and returns their sizes in bytes, in the same order. A folder that isn't in the index gets -1. It doesn't interrupt searches.

The patch also fixes a bug in FSearch's folder sizes: changing a folder's permissions replaced its size with that of the empty folder. It saves the index while FSearch runs in the background and scans folders one at a time at startup so that an offline drive keeps its results.

It turns off fanotify, FSearch's other way of watching folders, because I've only tested this with inotify. The help pages aren't built.

## Related work in FSearch

People have asked for this kind of access in [#78](https://github.com/cboxdoerfer/fsearch/issues/78), [#708](https://github.com/cboxdoerfer/fsearch/issues/708) and [#393](https://github.com/cboxdoerfer/fsearch/issues/393). [#717](https://github.com/cboxdoerfer/fsearch/pull/717) is an open pull request for a command-line mode. If FSearch gets its own way to share results, the extension could use that and the patch could go.

## Licence

The patch and the Thunar plugin are GPL-2.0-or-later, the same as FSearch ([LICENSE-GPL-2.0](LICENSE-GPL-2.0)). The extension and the scripts are MIT ([LICENSE-MIT](LICENSE-MIT)). The icon comes from FSearch.
