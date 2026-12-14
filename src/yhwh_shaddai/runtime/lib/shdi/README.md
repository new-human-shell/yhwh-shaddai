# Shdi and Shaddai

`yhwh shdi` keeps the graphical YHWH layout, including the Wadi el-Hol backdrop
in Genesis. `yhwh shaddai` keeps its science-fiction frame and navigation grid.
Both commands use the same C file browser, editor, shell PTYs, and media
workspace. Use **F1** for Help, **F5** to reload settings, and **F10** to quit.

```sh
yhwh shdi ~/Documents
yhwh shaddai ~/Documents
make check
```

An active numbered Linux virtual console uses DRM/KMS when it can open the
display. FreeType renders antialiased text and GPM supplies pointer events.
A PTY draws text in cells, uses the host’s mouse protocol, and displays media
as bitmaps in Kitty-capable terminals. `--text` selects cells explicitly and
`--drm` requires direct
graphics. On NixOS, the checkout launchers use the bundled Nix shell when
they need graphics and the system profile lacks FreeType headers. For a
preview, either command accepts `--snapshot 112x32` and an optional
`--ppm preview.ppm` to render pixels with FreeType.

Video uses `mpv` and `ffmpeg`. Online YHWH songs also use `yt-dlp`. PDF
preview and search use Poppler. **Ctrl+Shift+Alt+R** records the workspace
in a graphics build with FFmpeg. Recordings go to `~/Videos` or the
directory set by `yhwh_recordings_directory`.

## Shared shell startup

Put shared shell settings and keybindings in `~/.rc`. Run `yhwh rc --rc-only`
to create the managed link to `~/.global/etc/rc`. Both clients read the host
Bash startup files and active prefix profiles before `~/.rc`. They source
an additional `YHWH_RC` or `--rc FILE` last. These files can define aliases
and functions for the embedded Bash. The app reads `yhwh_` variables and
the `yhwh_keys` Bash array, including values computed at startup.

```bash
yhwh_theme=light
yhwh_terminal=true
yhwh_shell_first=true
yhwh_terminal_font_size=18
yhwh_terminal_scrollback=5000
yhwh_mouse_sensitivity=175
yhwh_editor_mode=vim
yhwh_keys+=(
  'ctrl/alt/k hotkeys'
  'ctrl/shift/e cycle-files'
  'alt/up parent files'
)
```

`yhwh_editor_mode` accepts `vim`, `plain`, and `auto`. Older `emacs` and `nano`
settings open in Plain, including when `auto` finds either editor in `$EDITOR`.
Assign `yhwh_terminal_font` to a font file or `yhwh_mouse=false` to disable
mouse events. Set `yhwh_keys_directory=etc/keys` in your rc if you already
keep executable bindings in prefix key directories. See the
[keyboard reference](https://github.com/the-third-mountain/yhwh-shaddai/blob/master/doc/keys.md) for bindings
and [workspace guide](https://github.com/the-third-mountain/yhwh-shaddai/blob/master/doc/tty.md) for workspace controls.
