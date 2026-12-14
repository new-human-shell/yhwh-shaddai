# Shdi and Shaddai · שדי

Shdi brings the graphical YHWH layout into the terminal, including the Wadi
el-Hol backdrop in Genesis. Shaddai uses a framed layout with a navigation grid.
Both share Files, the editor, shell tabs, and the Inbox.

```sh
pip install yhwh-shaddai
yhwh-shdi --help
yhwh-shdi --snapshot 112x32
yhwh shdi ~/Documents
yhwh shaddai ~/Documents
```

The first workspace launch builds its C runtime using GNU Make and a C
compiler. Bash supplies the prefix and shell configuration. FreeType headers
enable antialiased text on numbered Linux consoles with DRM/KMS. GPM supplies
console mouse input. In a PTY, Kitty and Ghostty can display the same media
bitmaps in the workspace. Use `--text` for character cells. FFmpeg and mpv
provide video and recording, yt-dlp provides online songs, and Poppler
provides PDF previews.

Use `shdi terminal -- COMMAND` or `shaddai terminal -- COMMAND` to give a
program the whole display. Embedded programs receive the pane's pixel
dimensions and can draw with direct Kitty graphics.

Run `make check` to build and test both terminal layouts. `make install` and
`make develop` honor `PREFIX`, which defaults to `~/.global`. See the
[workspace guide](doc/tty.md) and [keyboard reference](doc/keys.md).

The terminal workspace and its resources come from
[the YHWH monorepo](https://github.com/yhwhs-sacred-landfill/yhwh-monolith/tree/e1df310/lib/shdi).
Bundled fonts retain their original license files.
