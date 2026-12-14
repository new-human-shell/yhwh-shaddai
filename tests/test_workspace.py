import errno
import os
from pathlib import Path
import pty
import re
import select
import signal
import subprocess
from tempfile import TemporaryDirectory
import termios
import time
import unicodedata
import unittest


BIN = Path(__file__).resolve().parents[1] / "bin"
LAUNCHER = BIN / "yhwh-shdi"
SHADDAI = BIN / "yhwh-shaddai"
ROWS, COLUMNS = 32, 112
CSI = re.compile(r"\x1b\[([0-?]*)([ -/]*)([@-~])")


def screen_from_output(output):
    """Read the absolute cursor moves used by the native renderer."""
    screen = [[" "] * COLUMNS for _ in range(ROWS)]
    x = y = 0
    text = output.decode("utf-8", errors="replace")
    i = 0
    while i < len(text):
        character = text[i]
        if character == "\x1b":
            instruction = CSI.match(text, i)
            if not instruction:
                break
            if instruction[3] == "H":
                row, _, column = instruction[1].partition(";")
                row, column = row or "1", column or "1"
                x, y = int(column) - 1, int(row) - 1
            i = instruction.end()
            continue
        if character == "\r":
            x = 0
        elif character == "\n":
            y += 1
        elif character >= " " and not unicodedata.combining(character):
            if 0 <= y < ROWS and 0 <= x < COLUMNS:
                screen[y][x] = character
            x += 2 if unicodedata.east_asian_width(character) in ("F", "W") else 1
        i += 1
    return ["".join(row) for row in screen]


class Terminal:
    def __init__(self, root, startup="", launcher=LAUNCHER, environment=None):
        self.output = bytearray()
        home = root / "home"
        home.mkdir()
        (home / ".bshrc").write_text(startup, encoding="utf-8")
        workspace = root / "workspace"
        workspace.mkdir()
        (workspace / "alpha-note.md").write_text("# Alpha\n", encoding="utf-8")
        self.workspace = workspace
        self.pid, self.fd = pty.fork()
        if not self.pid:
            termios.tcsetwinsize(0, (ROWS, COLUMNS))
            os.chdir(workspace)
            os.execve(launcher, [launcher], {
                **os.environ,
                "HOME": str(home),
                "PATH": str(BIN) + os.pathsep + os.environ.get("PATH", ""),
                "TERM": "xterm-256color",
                "LC_ALL": "C.UTF-8",
                "XDG_CONFIG_HOME": str(home / ".config"),
                "XDG_DATA_HOME": str(home / ".local/share"),
                "XDG_STATE_HOME": str(home / ".local/state"),
                "YHWH_CONFIG_HOME": str(home / ".config/yhwh"),
                "YHWH_SYSTEM_CONFIG": str(root / "system"),
                "YHWH_USER_PREFIX": str(home / ".yhwh"),
                **(environment or {}),
            })

    def send(self, data):
        os.write(self.fd, data)

    def wait_for(self, predicate):
        end = time.monotonic() + 5
        rows = screen_from_output(self.output)
        while not predicate(rows):
            timeout = end - time.monotonic()
            if timeout <= 0 or not select.select([self.fd], [], [], timeout)[0]:
                raise AssertionError("\n".join(rows))
            try:
                data = os.read(self.fd, 65536)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                raise AssertionError(self.output.decode("utf-8", errors="replace")[-1200:]) from error
            self.output.extend(data)
            rows = screen_from_output(self.output)
        return rows

    def finish(self):
        self.send(b"\x1b[21~")
        end = time.monotonic() + 5
        while time.monotonic() < end:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.pid = None
                if status:
                    raise AssertionError(f"shdi exited with status {status}")
                return
            time.sleep(0.02)
        raise AssertionError("shdi stayed open after F10")

    def close(self):
        if self.pid:
            os.kill(self.pid, signal.SIGTERM)
            end = time.monotonic() + 2
            while time.monotonic() < end:
                waited, _ = os.waitpid(self.pid, os.WNOHANG)
                if waited:
                    self.pid = None
                    break
                time.sleep(0.02)
            if self.pid:
                os.kill(self.pid, signal.SIGKILL)
                os.waitpid(self.pid, 0)
        os.close(self.fd)


def shows(rows, text):
    return any(text in row for row in rows)


def terminal_row(rows):
    return next((index for index, row in enumerate(rows) if "Terminal ▾" in row
                 or ("Terminal" in row and "Initial" in row and "/dev/llm" in row)), -1)


class WorkspaceKeys(unittest.TestCase):
    def launch(self, startup="", launcher=LAUNCHER):
        directory = TemporaryDirectory(prefix="shdi-test.")
        self.addCleanup(directory.cleanup)
        terminal = Terminal(Path(directory.name), startup, launcher)
        self.addCleanup(terminal.close)
        terminal.wait_for(lambda rows: shows(rows, "alpha-note.md") and "logos" in rows[-1])
        return terminal

    def test_plain_source_and_default_application_in_both_layouts(self):
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name), TemporaryDirectory() as directory:
                root = Path(directory)
                opener = root / "xdg-open"
                receipt = root / "opened"
                opener.write_text('#!/bin/sh\nprintf "%s" "$1" > "$YHWH_TEST_OPENED"\n')
                opener.chmod(0o755)
                terminal = Terminal(root, "yhwh_editor_mode=plain\n", launcher, {
                    "PATH": str(root) + os.pathsep + os.environ["PATH"],
                    "YHWH_TEST_OPENED": str(receipt),
                })
                try:
                    terminal.wait_for(lambda rows: shows(rows, "alpha-note.md"))
                    source = terminal.workspace / "Makefile"
                    encoding, bom = ("utf-16le", b"\xff\xfe") if launcher == LAUNCHER else (
                        "utf-32be", b"\0\0\xfe\xff")
                    source.write_bytes(bom + "rule: first\n".encode(encoding))
                    image = terminal.workspace / "binary file.sh"
                    image.write_bytes(b"\x89PNG\r\n\x1a\n\0")
                    terminal.send(b"\x0f")
                    terminal.wait_for(lambda rows: shows(rows, "Open file"))
                    terminal.send(b"Makefile\r")
                    terminal.wait_for(lambda rows: shows(rows, "rule: first") and shows(rows, "Ln 1, Col 1"))
                    terminal.send(b"first-\x13")
                    terminal.wait_for(lambda rows: shows(rows, "Saved Makefile"))
                    self.assertEqual(source.read_bytes(), bom + "first-rule: first\n".encode(encoding))
                    terminal.send(b"\x0f")
                    terminal.wait_for(lambda rows: shows(rows, "Open file"))
                    terminal.send(b"binary file.sh\r")
                    end = time.monotonic() + 5
                    while time.monotonic() < end and not (receipt.exists() and receipt.stat().st_size):
                        time.sleep(0.02)
                    self.assertEqual(receipt.read_text(), str(image))
                    terminal.finish()
                finally:
                    terminal.close()

    def test_new_tab_shell_completes_and_pages_then_focusses_files(self):
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch("CDPATH=places\n", launcher)
                directory = terminal.workspace / "places" / "space name"
                directory.mkdir(parents=True)
                (directory / "handoff.md").write_text("handoff\n")
                terminal.send(b"\x1b[47;5u")  # Ctrl+/ opens sh without shifting to a PTY.
                terminal.wait_for(lambda rows: shows(rows, "$"))
                terminal.send(b"cd spa\t")
                terminal.wait_for(lambda rows: shows(rows, r"cd space\ name/"))
                terminal.send(b"\r")
                terminal.wait_for(lambda rows: shows(rows, "handoff.md"))
                terminal.send(b"for ((i=1; i<=60; ++i)); do printf 'pager-row-%03d\\n' \"$i\"; done\r")
                terminal.wait_for(lambda rows: shows(rows, "pager-row-001"))
                terminal.send(b"\x1b[6~\x1b[6~")
                terminal.wait_for(lambda rows: shows(rows, "pager-row-060"))
                terminal.send(b"\x0c")
                terminal.wait_for(lambda rows: not shows(rows, "pager-row-") and shows(rows, "$"))
                terminal.send(b"ls\r")
                terminal.wait_for(lambda rows: not shows(rows, "$") and shows(rows, "handoff.md"))
                terminal.send(b"\x1b[B\r")
                terminal.wait_for(lambda rows: shows(rows, "handoff") and shows(rows, "Ln 1, Col 1"))
                terminal.finish()

    def test_workspace_shell_overlay_keeps_the_open_editor(self):
        for launcher, shortcut in ((LAUNCHER, b"\x1b[47;5u"), (SHADDAI, b"\x1b[105;7u")):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch("yhwh_editor_mode=plain\nalias nd='cd -- dest-folder'\n", launcher)
                source = terminal.workspace / "alpha-note.md"
                terminal.send(b"\x1b[B\r")
                terminal.wait_for(lambda rows: shows(rows, "# Alpha") and shows(rows, "Ln 1, Col 1"))
                destination = terminal.workspace / "dest-folder"
                destination.mkdir()
                (destination / "destination.txt").write_text("destination\n")
                terminal.send(b"before-")
                terminal.wait_for(lambda rows: shows(rows, "before-# Alpha"))
                terminal.send(shortcut)
                terminal.wait_for(lambda rows: shows(rows, "Workspace shell"))
                terminal.send(b"cd de\t")
                terminal.wait_for(lambda rows: shows(rows, "cd dest-folder/"))
                terminal.send(b"\x0cnd\r")
                terminal.wait_for(lambda rows: shows(rows, "Workspace shell") and shows(rows, "destinatio"))
                terminal.send(b"\x1b")
                terminal.wait_for(lambda rows: not shows(rows, "Workspace shell") and shows(rows, "before-# Alpha")
                                  and shows(rows, "destination.txt"))
                terminal.send(b"after-\x13")
                terminal.wait_for(lambda rows: shows(rows, "Saved alpha-note.md"))
                self.assertEqual(source.read_text(), "before-after-# Alpha\n")
                terminal.finish()

    def test_workspace_navigation_undo_and_redo_cross_tabs(self):
        terminal = self.launch()
        for folder, filename in (("first", "first-marker.txt"), ("second", "second-marker.txt"),
                                 ("third", "third-marker.txt")):
            directory = terminal.workspace / folder
            directory.mkdir()
            (directory / filename).write_text(filename)
        terminal.send(b"cd first\r")
        terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
        terminal.send(b"\x14cd ../second\r")
        terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
        terminal.send(b"\x1a")
        terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
        terminal.send(b"\x1a")
        terminal.wait_for(lambda rows: shows(rows, "alpha-note.md"))
        terminal.send(b"\x19")
        terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
        terminal.send(b"\x19")
        terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
        terminal.send(b"\x1acd ../third\r")
        terminal.wait_for(lambda rows: shows(rows, "third-marker.txt"))
        terminal.send(b"\x19pwd\r")  # The new branch replaced the old forward direction.
        rows = terminal.wait_for(lambda rows: not shows(rows, "Running · /stop") and
                                 any(row.strip().endswith("/third") for row in rows))
        self.assertTrue(shows(rows, "third-marker.txt"))
        terminal.finish()

    def test_nemo_navigation_and_directory_history_in_each_files_tab(self):
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch(launcher=launcher)
                first = terminal.workspace / "first"
                second = first / "second"
                third = second / "third"
                third.mkdir(parents=True)
                (first / "first-marker.txt").touch()
                (second / "second-marker.txt").touch()
                (third / "third-marker.txt").touch()
                (terminal.workspace.parent / "home" / "home-marker.txt").touch()
                terminal.wait_for(lambda rows: any(re.search(r"一\s+十\s+\.\.\s+～\s+＠\s+/", row) for row in rows))
                terminal.send(b"\x1b[50;7u")  # Ctrl+Alt+2 focuses Files.

                def location(target, marker):
                    terminal.send(b"\x0c")  # Ctrl+L edits the location.
                    terminal.wait_for(lambda rows: shows(rows, "Open directory"))
                    terminal.send(b"\x15" + os.fsencode(target) + b"\r")
                    terminal.wait_for(lambda rows: shows(rows, marker) and not shows(rows, "Open directory"))

                location(first, "first-marker.txt")
                terminal.send(b"\x1b[B\x1b[1;3B")  # Select second, Alt+Down enters it.
                terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
                location(third, "third-marker.txt")
                terminal.send(b"\x1b[1;3D")  # Alt+Left travels to second.
                terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
                terminal.send(b"\x7f")  # Backspace travels to first.
                terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
                terminal.send(b"\x1b[1;3D")
                terminal.wait_for(lambda rows: shows(rows, "alpha-note.md"))

                terminal.send(b"\x14\x1b[50;7u\x1b[1;3C")  # New tab has no Forward history.
                terminal.send(b"\x1b[1;3H")  # Alt+Home opens Home.
                terminal.wait_for(lambda rows: shows(rows, "home-marker.txt"))
                terminal.send(b"\x1b[1;3D")
                terminal.wait_for(lambda rows: shows(rows, "alpha-note.md"))
                terminal.send(b"\x1b1\x1b[1;3C")  # Return to the first tab and advance.
                terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
                terminal.send(b"\x1b[1;3C")
                terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
                terminal.send(b"\x1b[1;3A\x1b[1;3C")  # Alt+Up creates a new branch to first.
                rows = terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
                self.assertFalse(shows(rows, "third-marker.txt"))

                removed = terminal.workspace / "removed"
                removed.mkdir()
                removed_marker = removed / "removed-marker.txt"
                removed_marker.touch()
                location(removed, "removed-marker.txt")
                location(second, "second-marker.txt")
                removed_marker.unlink()
                removed.rmdir()

                def click_directory_button(glyph):
                    rows = terminal.wait_for(lambda rows: any("一" in row and "十" in row for row in rows))
                    row = next(index for index, text in enumerate(rows) if "一" in text and "十" in text)
                    column = rows[row].index(glyph) + 1
                    terminal.send(f"\x1b[<0;{column};{row + 1}M\x1b[<0;{column};{row + 1}m".encode())

                click_directory_button("一")
                terminal.wait_for(lambda rows: shows(rows, "first-marker.txt"))
                click_directory_button("十")
                terminal.wait_for(lambda rows: shows(rows, "second-marker.txt"))
                terminal.finish()

    def test_files_rename_in_place_keeps_extension_and_protects_existing_file(self):
        terminal = self.launch()
        source = terminal.workspace / "alpha-note.md"
        taken = terminal.workspace / "taken.md"
        taken.write_text("already here\n")
        terminal.send(b"\x1b[B\x1bOQtaken\r")  # Down, F2, replace the basename.
        terminal.wait_for(lambda rows: shows(rows, "Could not rename"))
        self.assertEqual(taken.read_text(), "already here\n")
        self.assertTrue(source.is_file())
        terminal.send(b"\x1b\x1bOQrenamed\r")
        terminal.wait_for(lambda rows: shows(rows, "renamed.md"))
        self.assertFalse(source.exists())
        self.assertEqual((terminal.workspace / "renamed.md").read_text(), "# Alpha\n")
        terminal.finish()

    def test_passive_file_preview_clears_to_the_shell(self):
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch(launcher=launcher)
                terminal.send(b"\x1b[B")
                terminal.wait_for(lambda rows: shows(rows, "# Alpha"))
                terminal.send(b"\x1b[49;7u\x0c")  # Focus the document before clearing the preview.
                terminal.wait_for(lambda rows: shows(rows, "$") and not shows(rows, "# Alpha"))
                terminal.send(b"ls\r\r")
                terminal.wait_for(lambda rows: shows(rows, "# Alpha") and shows(rows, "Ln 1, Col 1"))
                terminal.finish()

    def test_etc_uses_shell_directory_and_file_colors(self):
        terminal = self.launch("export LS_COLORS='di=38;2;12;34;56:fi=38;2;21;43;65'\n")
        terminal.send(b"\x1b[44;5u")  # Ctrl+, opens /etc.
        rows = terminal.wait_for(lambda rows: shows(rows, "/etc") and shows(rows, "appearance"))
        self.assertFalse(shows(rows, "appearance/"))
        self.assertIn(b";38;2;12;34;56", terminal.output)
        self.assertIn(b";38;2;21;43;65", terminal.output)
        terminal.send(b"\x1b")
        terminal.finish()

    def test_llm_pane_and_manual_use_the_device_name(self):
        note = "Scholars believe the name arose from a defective spelling of אל עלם."
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch(launcher=launcher)
                terminal.send(b"\x1b[B:man /dev/llm\r")
                terminal.wait_for(lambda rows: shows(rows, "Man /dev/llm") and shows(rows, note))
                terminal.send(b"\x1b")
                terminal.wait_for(lambda rows: not shows(rows, "Man /dev/llm"))
                terminal.send(b":llm\r")
                rows = terminal.wait_for(lambda rows: shows(rows, "Start a new session") and shows(rows, "/dev/llm"))
                self.assertFalse(shows(rows, "Eternal"))
                terminal.finish()

    def test_resize_focus_and_cycle_terminal(self):
        terminal = self.launch("yhwh_shell=/bin/sh\n")
        terminal.send(b"\x1b[B\r")  # Down selects the file, Enter opens it.
        terminal.wait_for(lambda rows: shows(rows, "# Alpha"))

        terminal.send(b"\x1bOR")  # F3 toggles Files even without modified keys.
        terminal.wait_for(lambda rows: 0 <= rows[5].rfind("│") < 10)
        terminal.send(b"\x1bOR")
        rows = terminal.wait_for(lambda rows: rows[5].rfind("│") > 10)
        divider = rows[5].rfind("│")
        terminal.send(b"\x1b[108;4u")  # Alt+Shift+L
        terminal.wait_for(lambda rows: rows[5].rfind("│") > divider)

        terminal.send(b"\x1b[50;7u")  # Ctrl+Alt+2 gives Files keyboard focus.
        terminal.wait_for(lambda rows: any(row.index("▏") < 12 for row in rows[5:-1] if "▏" in row))
        terminal.send(b"\x1b[17~")  # The terminal follows Files in the GUI.
        split = terminal_row(terminal.wait_for(lambda rows: terminal_row(rows) > 0))
        terminal.send(b"\x02")  # Ctrl+B maximizes the split terminal.
        terminal.wait_for(lambda rows: 0 <= terminal_row(rows) < split)
        terminal.send(b"\x02")
        terminal.wait_for(lambda rows: terminal_row(rows) < 0)
        terminal.send(b"\x1bOS")  # F4 toggles the split terminal from any pane.
        terminal.wait_for(lambda rows: terminal_row(rows) > 0)
        terminal.send(b"\x1bOS")
        terminal.wait_for(lambda rows: terminal_row(rows) < 0)
        terminal.finish()

    def test_bash_array_override_is_shared_and_tabs_keep_their_panes(self):
        terminal = self.launch("yhwh_keys=(\n 'f5 toggle-files'\n)\n")
        terminal.send(b"\x14")  # Ctrl+T
        terminal.wait_for(lambda rows: rows[3].count("×") == 2)
        terminal.send(b"\x1b[15~")  # F5 invokes the action from .bshrc.
        terminal.wait_for(lambda rows: not shows(rows, "alpha-note.md"))
        terminal.send(b"\x1b1")
        terminal.wait_for(lambda rows: shows(rows, "alpha-note.md"))
        terminal.send(b"\x1b2")
        rows = terminal.wait_for(lambda rows: not shows(rows, "alpha-note.md"))
        logos = rows[-1].index("logos") + 1
        terminal.send(f"\x1b[<0;{logos};{ROWS}M\x1b[<0;{logos};{ROWS}m".encode())
        terminal.wait_for(lambda rows: shows(rows, "Run a shell command"))
        terminal.send(b"\x1b")
        terminal.wait_for(lambda rows: not shows(rows, "Run a shell command"))
        terminal.finish()

    def test_layout_chords_share_three_states_in_both_terminal_clients(self):
        for launcher in (LAUNCHER, SHADDAI):
            with self.subTest(launcher=launcher.name):
                terminal = self.launch("yhwh_shell=bash\nPS1='pane-test> '\n", launcher)
                (terminal.workspace / "file-list-marker.txt").touch()
                terminal.send(b"\x1b[15~")  # Reload Files.
                terminal.wait_for(lambda rows: shows(rows, "file-list-marker.txt"))
                terminal.send(b"\x1b[B\r")
                terminal.wait_for(lambda rows: shows(rows, "Ln 1, Col 1"))

                def files_state(files, editor):
                    return terminal.wait_for(lambda rows: shows(rows, "file-list-marker.txt") == files
                                             and shows(rows, "/alpha-note.md") == editor)

                terminal.send(b"\x1b[27;6;69~")  # Ctrl+Shift+E (xterm modifyOtherKeys).
                files_state(True, False)
                terminal.send(b"\x06")  # Ctrl+F.
                files_state(False, True)
                terminal.send(b"\x06")
                files_state(True, True)
                terminal.send(b"\x1b[1;4C")  # Alt+Shift+Right.
                files_state(True, False)
                terminal.send(b"\x1b[1;6D")  # Ctrl+Shift+Left.
                files_state(True, True)
                terminal.send(b"\x1b[1;4D")  # Alt+Shift+Left.
                files_state(False, True)
                terminal.send(b"\x1b[1;6C")  # Ctrl+Shift+Right.
                files_state(True, True)

                terminal.send(b"\x1b[1;6A")  # Ctrl+Shift+Up.
                split = terminal_row(terminal.wait_for(lambda rows: terminal_row(rows) > 4))
                terminal.send(b"layout_marker=kept\r")
                terminal.send(b"\x1b[1;4A")  # Alt+Shift+Up.
                terminal.wait_for(lambda rows: 0 <= terminal_row(rows) < split)
                terminal.send(b"\x1b[1;6B")  # Ctrl+Shift+Down.
                terminal.wait_for(lambda rows: terminal_row(rows) == split)
                terminal.send(b"\x1b[1;4B")  # Alt+Shift+Down.
                terminal.wait_for(lambda rows: terminal_row(rows) < 0)
                terminal.send(b"\x1b[1;4A")
                terminal.wait_for(lambda rows: terminal_row(rows) == split)
                terminal.send(b"printf 'pane %s\\n' \"$layout_marker\"\r")
                def shell_ready(rows):
                    lines = [row.rstrip(" ┘") for row in rows[terminal_row(rows) + 1:]]
                    return any(output.endswith("pane kept") and prompt.endswith("pane-test>")
                               for output, prompt in zip(lines, lines[1:]))

                terminal.wait_for(shell_ready)
                terminal.send(b"\x04")  # Ctrl+D reaches the shell.
                terminal.wait_for(lambda rows: any(row.rstrip(" ┘").endswith("exit") for row in rows))
                terminal.finish()

    def test_open_edit_and_save_an_existing_document(self):
        terminal = self.launch()
        terminal.send(b"\x0f")  # Ctrl+O
        terminal.wait_for(lambda rows: shows(rows, "Open file"))
        terminal.send(b"alpha-note.md\r")
        terminal.wait_for(lambda rows: shows(rows, "# Alpha") and shows(rows, "Ln 1, Col 1"))
        terminal.send(b"\x1b[F revised\x13")  # End, type, and Ctrl+S.
        terminal.wait_for(lambda rows: shows(rows, "Saved alpha-note.md"))
        self.assertEqual((terminal.workspace / "alpha-note.md").read_text(), "# Alpha revised\n")
        terminal.finish()

    def test_shaddai_vim_and_pane_program_share_shell_config(self):
        terminal = self.launch("yhwh_shell=bash\nmarker() { printf 'native pane result\\n'; }\n", SHADDAI)
        terminal.wait_for(lambda rows: "Shaddai" in rows[0])
        terminal.send(b"\x1bx")
        terminal.wait_for(lambda rows: shows(rows, "Run a shell command"))
        terminal.send(b"marker\r")
        terminal.wait_for(lambda rows: shows(rows, "native pane result"))
        terminal.send(b"\r:op\t")
        terminal.wait_for(lambda rows: shows(rows, "open"))
        terminal.send(b" alpha\t\r")
        terminal.wait_for(lambda rows: shows(rows, "# Alpha"))
        terminal.send(b"A revised\x1b")
        terminal.wait_for(lambda rows: shows(rows, "Alpha revised") and shows(rows, "Vim normal"))
        terminal.send(b":w\r")
        terminal.wait_for(lambda rows: shows(rows, "Saved alpha-note.md"))
        self.assertEqual((terminal.workspace / "alpha-note.md").read_text(), "# Alpha revised\n")
        terminal.finish()

    def test_shaddai_shell_opens_a_path_with_spaces_in_the_running_workspace(self):
        terminal = self.launch("yhwh_shell=bash\nPS1='native-prompt> '\n", SHADDAI)
        (terminal.workspace / "another note.md").write_text("# Opened in the workspace\n")
        terminal.send(b"\x1bOS")
        terminal.wait_for(lambda rows: shows(rows, "native-prompt> "))
        terminal.send(b"shaddai -- 'another note.md'; printf '\\n%s%s\\n' native- finished\r")
        terminal.wait_for(lambda rows: shows(rows, "# Opened in the workspace") and any(
            "native-finished" in row and shows(rows[index + 1:], "native-prompt>")
            for index, row in enumerate(rows)
        ))
        terminal.finish()

    @unittest.skipIf(os.environ.get("SHDI_CHECK_PRESENTATION", "text") == "text", "FreeType is optional")
    def test_default_pixel_preview_has_the_workspace_palette(self):
        with TemporaryDirectory(prefix="shdi-preview.") as directory:
            home = Path(directory)
            snapshot = home / "preview.ppm"
            environment = {**os.environ, "HOME": directory, "XDG_STATE_HOME": str(home / "state"),
                           "YHWH_CONFIG_HOME": str(home / "config"), "YHWH_SYSTEM_CONFIG": str(home / "system"),
                           "YHWH_USER_PREFIX": str(home / ".yhwh")}
            environment.pop("yhwh_theme", None)
            subprocess.run([LAUNCHER, "--snapshot", "60x24", "--ppm", snapshot], cwd=home,
                           env=environment, capture_output=True, check=True, timeout=20)
            magic, dimensions, depth, pixels = snapshot.read_bytes().split(b"\n", 3)
            width, height = map(int, dimensions.split())
            self.assertEqual((magic, depth, len(pixels)), (b"P6", b"255", width * height * 3))
            colors = {pixels[index:index + 3] for index in range(0, len(pixels), 3)}
            self.assertGreater(len(colors), 100)
