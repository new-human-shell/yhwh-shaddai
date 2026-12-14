# The terminal workspace

Use `yhwh shdi` for the graphical YHWH layout. Use `yhwh shaddai` for
the framed layout and navigation grid described below. Both commands use
the native C workspace from this repository. `make build` compiles it
and `make check` tests both layouts.

**F1 Help** opens the scrollable key guide from any pane. In Files, `:help`
and `:keys` open the same guide. F12 opens the searchable Hotkeys list. Esc returns
to where you were.
**Alt+P Commands** searches workspace actions from any pane. Type part of an
action's name, choose with the arrow keys, and press Enter. **Ctrl+,** opens
**/etc**, which uses the shell's `LS_COLORS` for directories and files.
**F10**, **Ctrl+Q**, or **Quit** in the header exits Shaddai. In
Files, `q` and `:quit` also work.

In an empty document pane, start typing to open **sh** over the welcome artwork.
Ctrl+/ opens **sh** over the current view, and Ctrl+Alt+I does the same in
terminals that report extended keys. Esc returns to the previous pane after
an overlay. Type `cd` and use Tab to complete directories from the current
folder and Bash's `CDPATH`. Enter runs the command. Short Bash aliases from
your workspace rc work here, for example `alias nd='cd -- "$HOME/Documents"'`.
Plain `ls` takes you to Files. PgUp and PgDn page the output.
`clear` or Ctrl+L clears it, and `/stop` stops the current command. Ctrl+L
clears a still image and asks before leaving a video. An embedded terminal or
pane program receives its own Ctrl+L.

Set `yhwh_workspace_shell=false` in `~/.rc` to keep the traditional welcome
and separate PTY. F4 still opens **/dev/tty**.

- **Files.** Shaddai starts with Files focused when visible. Shdi starts at the
  welcome pane and routes Up, Down, and paging keys to Files. The
  `shell_first` setting takes precedence in both layouts. Use the arrow keys or `h/j/k/l` to browse, Enter to open a file or
  enter a directory, Space to unfold a folder, and `/` to filter the listing.
  F2 renames the selected row in place. The basename is selected so you
  can type a name and keep the existing extension. Use Esc to cancel.
  Browsing previews text and still images in the main pane. Ctrl+L clears
  a preview back to **sh**. Set `yhwh_workspace_previews=false` in `~/.rc`
  to open these files explicitly with Enter or double-click.
  Use Ctrl+Z/Ctrl+Y or the arrows beside **/lib** to undo and redo directory
  navigation across tabs. `-` returns to this tab's previous directory.
  Choose **Files: Icon view** or **Files: List view** from Commands. Ctrl+A selects visible
  files and folders. Enter opens a multiple selection in separate tabs.
  Press `e` to open the selected file in Vim in Files. The built-in editor
  opens in Vim Normal mode by default. Press `i` to insert text and Esc to
  return to Normal. Use `v` to select, `/` to search, `u` to undo, and Ctrl+R
  to redo. Set `yhwh_editor_mode=plain` in your shell rc for direct typing
  with workspace shortcuts.
- **Focus.** Ctrl+H/J/K/L moves within Files and the default editor.
  Alt+H/J/K/L moves between panes. F6 and Shift+F6 cycle visible panes.
  Ctrl+Alt+1/2/3 opens Editor, Files, or Terminal. Plain Tab completes
  commands and paths in the shell.
- **Tabs and editing.** Workspace tabs sit just below the Shaddai header,
  above Files and the main pane, even when a pane is maximized. Ctrl+1–9 and
  Alt+1–9 select them from left to right. Click **+** to open a tab and **×**
  to close the tab beside it. Middle-click also closes a tab. Drag a tab to the
  marked gap to reorder it when mouse input is enabled. Press Esc or release
  outside the tab bar to cancel. Ctrl+T opens a tab, Ctrl+W closes it, and
  Ctrl+Shift+T reopens a closed document tab. Ctrl+O opens a file into the
  active tab. Ctrl+S saves and Ctrl+Shift+S opens Save As. In Markdown,
  Ctrl+E switches Source and Live Preview and Alt+R opens or leaves Reading.
  Markdown formatting and line movement use the desktop's CodeMirror
  commands when the shared JavaScript dependencies are installed.
- Ctrl+Shift+E and Ctrl+F cycle Files through hidden, a small left pane, and
  maximized. With Ctrl+Shift or Alt+Shift, Right and Left widen or narrow Files.
  Up and Down raise or lower the terminal between hidden, split, and full
  height. A host terminal or console must report the modifiers for those
  chords. Ctrl+F, F3, F4, and Alt+Enter also work on basic consoles.
  Ctrl+Shift+B shows or hides the maximized terminal. Ctrl+Shift+F hides both
  panes and restores their previous layout on the next press. F3 toggles Files,
  F4 toggles the terminal at its split height, and Alt+Enter maximizes or restores
  the focused pane. A hidden shell keeps running. Alt+Shift+T opens another shell,
  and Alt+`[` and Alt+`]` switch shell tabs while Terminal has focus.
- **Programs.** Press Alt+X to run a command in whichever pane has focus.
  In Files, `:run COMMAND` does the same. The program can be interactive or
  use pipes and redirects. Switch panes with Alt+H/J/K/L while it runs. Alt+W
  closes the program and restores the pane. Completed commands leave their
  output visible until you press Enter or `q`. Full-screen programs such as Vim
  return to the pane on a successful exit.

The file manager stays on the left and the terminal docks under the editor.
The expanded file manager shows a Ranger-style listing with a file preview and
a Places column when the terminal is wide enough. Use Alt+Shift+H/J/K/L to
move an open divider. The `yhwh_panel_resize_pixels` assignment specifies the step in pixels,
which Shaddai rounds to cells. The outer terminal supplies the actual key
sequences. Ctrl+number requires distinct modified key sequences, such as
CSI-u or modifyOtherKeys. The project's NixOS console keymap sends CSI-u for
Ctrl+Shift+B, E, and F. With other Linux console keymaps, F3 and F4 toggle the
individual panes and Alt+P opens the command palette for the focus area toggle.
A mouse click previews a file or selects and unfolds a directory. Double-click or Enter
opens the file or enters the directory. Ctrl-click toggles a selection,
Shift-click selects a range, and right-click opens the row menu. The editor
and shell support drag selection. A numbered console uses the host's GPM
service. A PTY uses the outer terminal's mouse protocol. Set `yhwh_mouse=false`
or `yhwh_theme=light` in your shell rc.

The Terminal pane header contains **Terminal**, **Initial**, and **/dev/llm**.
In a narrow pane, choose the mode from the current mode's menu. Shell tabs
sit below the header. Use **+** to start a shell or **×** to close a shell.
**Initial** opens the shared interpreter with a typed command prompt.
`:initial` opens it from Files. It
reads `~/.initialrc` and Logos in `~/bin`, and runs the same pipelines as the
graphical Initial.
PDFs can open in the system viewer or show selectable text through `pdftotext`.

## Video and pixel demos

Open **YHWH songs** from Commands or the arrow beside the play button. The
playlist opens in the main pane. Use `j`/`k` or the arrow keys and Enter to
play a track. Online songs require mpv and yt-dlp. **Astounding** is bundled
and plays offline through mpv.

Choose **Video** in Shaddai's header for playback help. Enter on a local video
or image to open it, or enter `:play "first clip.mp4" second.mkv` in Files. From
a shell, put `yhwh shaddai` on `PATH` and pass as many paths as you want.

```sh
yhwh shaddai play -- first.mp4 second.mkv
find . -name '*.mp4' -print0 | xargs -0 -r yhwh shaddai play --
```

In a Shaddai shell, another `yhwh shaddai play` command appends files while the
player is open. Video uses `mpv` and `ffmpeg`. Images and video use bitmap
graphics on Linux consoles with DRM/KMS and in Kitty-capable terminals such as
Ghostty. Other terminals display media in colored cells.

Press Space to pause, `n` or `p` to change files, and `q` or Esc to close the
player. Left and Right seek by 5 seconds. Add Shift for 3 seconds, Alt for 10
seconds, Ctrl for 60 seconds, or Ctrl+Alt for 5 minutes. Use `h/l`, `j/k`, or
`H/L` for the 3, 10, and 60 second jumps if your console keymap limits modified
arrows. Ctrl+Up/Down adjusts volume. Set custom shortcuts in the `yhwh_keys` array with the `video` scope.

## Graphical console

From an active Linux virtual console, `yhwh shaddai` draws the workspace directly
through DRM/KMS at the display's current resolution, with antialiased text
and a smooth cursor. Files, editing, shell tabs, mouse input, and the usual
shortcuts work in this mode. The cursor moves in pixels and clicks use its
visible position. `vision` from the embedded shell borrows the display and
returns it on exit.

Set `yhwh_mouse_sensitivity` to a percentage from 50 to 400 in your shell
startup file. The default is 200. Terminal emulators control their own
pointer speed.

Both native clients select DRM/KMS for an active numbered Linux console when
the device and FreeType renderer are available. A PTY draws the workspace in
character cells and uses Kitty graphics for media when the host terminal
supports it. Use `--text` to force the cell renderer or `--drm` to require
graphics and report a device error. On NixOS, checkout launches can build the
renderer through the bundled Nix shell when the system profile lacks the
FreeType development files.

`shdi terminal -- COMMAND` and `shaddai terminal -- COMMAND` give a program
the full display and return its exit status. Programs in a graphics-capable
pane receive its pixel size and can use Kitty's direct RGB or RGBA transfers.

## Screen recording

Press **Ctrl+Shift+Alt+R** to record the whole Shaddai workspace and its
embedded programs. A red dot appears at the lower left while recording.
Press the shortcut again to save the MP4 in the XDG Videos directory or
`~/Videos`. Shaddai also saves when it exits or hands the console to a
foreground program. Text mode records a rendering of the character grid.
Recording uses FFmpeg with PulseAudio or PipeWire's PulseAudio-compatible
server and captures the default audio output.

A numbered Linux console needs a keymap that sends `ESC [ 114 ; 8 u` for
the chord. The project's NixOS console keymap includes this binding. Use
`:record` or **Toggle screen recording** in Commands on other keymaps or
terminals that consume the chord.

## Console fonts

Set `yhwh_terminal_font` to a font file and `yhwh_terminal_font_size` to
its pixel size. For the Linux kernel’s bitmap console, `shaddai-fonts`
previews the available fonts. With FbTerm and an accessible framebuffer,
`yhwh shaddai --smooth --font-size 18` opens the cell workspace in FbTerm.

## Directories and configuration

The file bar shows `~`, `@`, and `/`, alongside the menu for assigning
directories. **Add name** creates places and things from Files or the Initial.
Ctrl+N creates and opens `Nameless` in the current directory, with a number if
that name is taken. **Places** opens or changes the enabled prefix list. The `/` action opens an
ordinary directory as a folder root. Type `:` in Files or in Vim Normal mode
for a command line. Tab completes names and paths in commands such as `:open`,
`:cd`, and `:edit`. Shift+Tab steps backward through matches. Try `:commands`
or `:settings` for workspace controls. In the editor, `:w` saves, `:q` closes
the tab, and `:wq` saves and closes. `:!COMMAND` runs in
the embedded shell, so aliases, functions and exports remain in that shell.
Bash reads `~/.rc`, the host's Bash startup files, and the Root Enterprise
setup when available. If a shell shortcut changes directory, Files follows it. Browsing
to a folder in Files updates Bash at its prompt.
The **--prefix** menu opens the
real `bin`, `lib`, `etc`, `etc/profile`, and `~/.bashrc`, or prints
`PATH`. Set `yhwh_terminal=true` and `yhwh_shell_first=true` in an rc file to
land directly in the shell.

A normal launch uses your current directory. Use `yhwh shaddai --launcher` for
launcher shortcuts. It opens `yhwh_default_directory` from your shell rc,
which defaults to your home directory.

Use **YHWH-ness · levels and upgrades** in the command palette to switch levels,
read the welcome passages, or try the Pro and Elite previews. The terminal
reader links to the original Nietzsche Family Circus. The palette uses the
same level copy and Stripe guide as the desktop.

Choose **/dev/llm** in the Terminal header or command palette, or type
`:llm` from Files. It opens the configured agent in the current folder.
Type `:man /dev/llm` to open the manual from Files or `man yhwh-llm` to read
the installed manual in a shell.
Press `Ctrl+?` for shortcuts and key configuration when your terminal sends
the chord, or use F1 for the key guide. Press `/` at an empty prompt or
`Ctrl+/` for `/name` and `/place`. A name opens a skill in the editor.
A place can be an ordinary directory or a Unix prefix.
Choose **Terminal** to return to the shell while the agent keeps running.
Alt+Enter maximizes the pane and Alt+W closes the session.
Set `yhwh_backend_agent` in `~/.rc` to select an agent. The native workspace
defaults to Codex and starts the chosen program with its own configuration.
**Saved conversations** opens older Shaddai transcripts from the current folder.

The package provides `yhwh-shdi` and `yhwh-shaddai`.

Both native clients read shared settings from `~/.rc`, which links to
`~/.global/etc/rc` in a managed setup. Put workspace preferences and keybindings
there with your ordinary shell aliases, functions, and exports. Use `YHWH_RC`
or `--rc FILE` to source one more shared file. Use F5 to reload workspace
settings. See [shared shell startup](../src/yhwh_shaddai/runtime/lib/shdi/README.md#shared-shell-startup)
for sources, precedence, and examples.

From a Shaddai shell, `yhwh shaddai PATH` sends the path back
to the current tab through `YHWH_TTY_SOCKET`. With YHWH available, `yhwh open PATH`
uses the same route.

To try another client, put an executable `yhwh-NAME` on `PATH` and run
`YHWH_INTERFACE=NAME yhwh open PATH`. The client receives the arguments and
uses the caller's working directory and standard streams.

Earlier TTY recovery buffers and word edits are in `state-tty/session.json`
under your YHWH config directory, or in `$YHWH_TTY_DATA_DIR/session.json`.
