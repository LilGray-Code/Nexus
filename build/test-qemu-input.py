#!/usr/bin/env python3
"""Exercise real USB HID keyboard and mouse input in the Nexus installer and desktop.

The test boots the supplied ISO or installed disk in QEMU, enumerates the USB
HID devices on xHCI, selects the USB mouse (not the emulated PS/2 fallback),
injects key/motion/button reports through QMP, and verifies that both the USB
HID decoder and the shared desktop input dispatcher observe them.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path


class QMP:
    def __init__(self, path: Path) -> None:
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(5)
        self.sock.connect(str(path))
        self.stream = self.sock.makefile("rwb", buffering=0)
        greeting = self._read()
        if "QMP" not in greeting:
            raise RuntimeError(f"unexpected QMP greeting: {greeting}")
        self.command("qmp_capabilities")

    def _read(self) -> dict:
        line = self.stream.readline()
        if not line:
            raise RuntimeError("QMP connection closed unexpectedly")
        try:
            return json.loads(line)
        except json.JSONDecodeError as exc:
            raise RuntimeError(f"invalid QMP response: {line!r}") from exc

    def command(self, name: str, arguments: dict | None = None) -> object:
        payload = {"execute": name}
        if arguments is not None:
            payload["arguments"] = arguments
        self.stream.write(json.dumps(payload).encode("utf-8") + b"\r\n")
        while True:
            response = self._read()
            if "event" in response:
                continue
            if "error" in response:
                raise RuntimeError(f"QMP {name} failed: {response['error']}")
            if "return" in response:
                return response["return"]

    def hmp(self, command: str) -> str:
        result = self.command(
            "human-monitor-command", {"command-line": command}
        )
        return str(result or "")

    def input(self, events: list[dict]) -> None:
        self.command("input-send-event", {"events": events})

    def close(self) -> None:
        try:
            self.stream.close()
        finally:
            self.sock.close()


def wait_for_log(path: Path, required: tuple[str, ...], timeout: int) -> str:
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        if path.is_file():
            last = path.read_text(encoding="utf-8", errors="replace")
            if all(item in last for item in required):
                return last
        time.sleep(0.25)
    missing = [item for item in required if item not in last]
    raise RuntimeError(
        "QEMU did not produce required boot/input markers: "
        + ", ".join(missing) + "\n--- serial log ---\n" + last[-12000:]
    )


def wait_for_predicate(path: Path, predicate, description: str,
                       timeout: int = 8) -> str:
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        if path.is_file():
            last = path.read_text(encoding="utf-8", errors="replace")
            if predicate(last):
                return last
        time.sleep(0.1)
    raise RuntimeError(
        f"no {description} observed after USB event injection\n"
        f"--- serial log ---\n{last[-12000:]}"
    )


def build_command(args: argparse.Namespace, qmp_socket: Path,
                  serial_log: Path, vars_copy: Path) -> list[str]:
    command = [
        args.qemu,
        "-machine", "q35",
        "-cpu", "qemu64",
        "-m", "1024M" if args.virgl else "512M",
        "-device", "qemu-xhci,id=xhci",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware_code}",
        "-drive", f"if=pflash,format=raw,file={vars_copy}",
        "-display", "none",
        "-serial", f"file:{serial_log}",
        "-qmp", f"unix:{qmp_socket},server=on,wait=off",
        "-monitor", "none",
        "-no-reboot",
        "-no-shutdown",
    ]
    if args.virgl:
        if args.mode != "desktop":
            raise RuntimeError("--virgl is only supported for installed-desktop mode")
        display_index = command.index("-display") + 1
        command[display_index] = "gtk,gl=on"
        command += [
            "-device", "virtio-gpu-gl-pci,id=nexus-virgl",
        ]

    if args.topology == "hub":
        # QEMU routes USB devices through hierarchical port paths on the
        # controller's bus. A hub on root port 1 exposes downstream ports
        # 1.1, 1.2, etc.; usb-hub does not create a "<id>.0" bus.
        command += [
            "-device", "usb-hub,id=nexus-usb-hub,bus=xhci.0,port=1",
            "-device", "usb-kbd,id=nexus-usb-keyboard,bus=xhci.0,port=1.1",
            "-device", "usb-mouse,id=nexus-usb-mouse,bus=xhci.0,port=1.2",
        ]
    elif args.topology == "multi-hub":
        # QEMU's usb-hub emulates USB 1.1 low/full-speed downstream ports.
        # The devices traverse two independently enumerated hub slots and
        # have physical QEMU paths 1.1.1 and 1.1.2.
        command += [
            "-device", "usb-hub,id=nexus-usb-hub-primary,bus=xhci.0,port=1",
            "-device", "usb-hub,id=nexus-usb-hub-secondary,bus=xhci.0,port=1.1",
            "-device", "usb-kbd,id=nexus-usb-keyboard,bus=xhci.0,port=1.1.1",
            "-device", "usb-mouse,id=nexus-usb-mouse,bus=xhci.0,port=1.1.2",
        ]
    elif args.topology == "direct":
        command += [
            "-device", "usb-kbd,id=nexus-usb-keyboard,bus=xhci.0",
            "-device", "usb-mouse,id=nexus-usb-mouse,bus=xhci.0",
        ]
    elif args.topology == "case-panel":
        # Model a rear-board port and a separate front-panel header port.
        # These are independent xHCI root ports, not a special HID transport.
        command += [
            "-device", "usb-kbd,id=nexus-usb-keyboard,bus=xhci.0,port=1",
            "-device", "usb-mouse,id=nexus-usb-mouse,bus=xhci.0,port=3",
        ]
    # "ps2" deliberately leaves USB input devices unattached so QEMU's
    # i8042 keyboard and mouse are the only active input peripherals.
    if args.mode == "installer":
        # An NVMe target makes the installer drive row and firmware controls
        # real, visible hit targets during the mouse UI regression test.
        if args.disk is not None:
            command += [
                "-drive", f"file={args.disk},if=none,id=installer-target,format=raw",
                "-device", "nvme,drive=installer-target,serial=NEXUSINPUT0002",
            ]
        command += ["-cdrom", str(args.iso), "-boot", "d"]
    else:
        command += [
            "-drive", f"file={args.disk},if=none,id=installed,format=raw",
        ]
        if args.disk_interface == "nvme":
            nvme_device = "nvme,drive=installed,serial=NEXUSINPUT0001"
            if not args.uefi_nvram_boot:
                nvme_device += ",bootindex=1"
            command += ["-device", nvme_device]
        else:
            command += [
                "-device", "usb-storage,bus=xhci.0,drive=installed,bootindex=1",
            ]
        if not args.uefi_nvram_boot:
            command += ["-boot", "order=c"]
    return command


def usb_mouse_click_dispatched(log: str) -> bool:
    return any(
        line.startswith("INPUT: mouse dx=")
        and "buttons=0x0000000000000001" in line
        for line in log.splitlines()
    )


def cursor_positions(log: str) -> list[tuple[int, int, int, int]]:
    """Return dot-cursor paints as (x, y, width, height)."""
    positions: list[tuple[int, int, int, int]] = []
    marker = "NEXUS CURSOR PAINTED "
    for line in log.splitlines():
        if marker not in line:
            continue
        payload = line.split(marker, 1)[1].split()
        # Do not mistake an older arrow-cursor diagnostic for the new dot.
        if "shape=dot" not in payload:
            continue
        fields: dict[str, int] = {}
        for token in payload:
            if "=" not in token:
                continue
            key, value = token.split("=", 1)
            try:
                fields[key] = int(value, 0)
            except ValueError:
                continue
        if all(key in fields for key in (
            "x", "y", "screen-width", "screen-height"
        )):
            positions.append((
                fields["x"], fields["y"],
                fields["screen-width"], fields["screen-height"],
            ))
    return positions


def wait_for_cursor_motion(
    serial_log: Path,
    baseline_positions: list[tuple[int, int, int, int]],
    description: str,
) -> tuple[int, int, int, int]:
    """Require a painted cursor to move on both axes and stay on-screen."""
    if not baseline_positions:
        raise RuntimeError("Nexus did not paint an initial framebuffer dot cursor")
    baseline = baseline_positions[-1]
    baseline_count = len(baseline_positions)

    def moved(log: str) -> bool:
        current = cursor_positions(log)
        # QMP injects a positive right-and-down relative movement here.
        # Both transports must produce the same screen-coordinate direction.
        return any(
            x > baseline[0] and y > baseline[1]
            for x, y, _width, _height in current[baseline_count:]
        )

    log = wait_for_predicate(
        serial_log, moved, description, timeout=8
    )
    current = cursor_positions(log)
    moved_positions = [
        position for position in current[baseline_count:]
        if position[0] > baseline[0] and position[1] > baseline[1]
    ]
    if not moved_positions:
        raise RuntimeError("cursor movement marker disappeared unexpectedly")
    x, y, width, height = moved_positions[-1]
    if width == 0 or height == 0 or x >= width or y >= height:
        raise RuntimeError(
            f"framebuffer cursor escaped screen bounds: "
            f"position=({x},{y}) screen=({width},{height})"
        )
    return x, y, width, height



def select_usb_mouse(qmp: QMP) -> dict:
    """Keep the active USB HID pointer selected across interaction boundaries."""
    mice = qmp.command("query-mice")
    if not isinstance(mice, list):
        raise RuntimeError(f"QEMU query-mice returned unexpected data: {mice!r}")
    usb_mice = [
        item for item in mice
        if isinstance(item, dict)
        and "ps/2" not in str(item.get("name", "")).lower()
        and (
            "usb" in str(item.get("name", "")).lower()
            or "hid" in str(item.get("name", "")).lower()
        )
    ]
    if not usb_mice:
        raise RuntimeError(
            "QEMU did not register a USB mouse in its input device list: "
            + json.dumps(mice, sort_keys=True)
        )

    # Prefer the USB pointer QEMU already marks current. Re-running mouse_set
    # at every click can switch away from a different active USB pointer (for
    # example, when a hub topology exposes more than one HID-capable pointer),
    # interrupting the button edge that the guest is meant to receive.
    current_usb = [
        item for item in usb_mice if item.get("current") is True
    ]
    selected = current_usb[0] if current_usb else usb_mice[0]

    if not current_usb:
        qmp.hmp(f"mouse_set {int(selected['index'])}")
        time.sleep(0.05)

    selected_after = qmp.command("query-mice")
    selected_index = selected.get("index")
    if not isinstance(selected_after, list) or not any(
        isinstance(item, dict)
        and item.get("index") == selected_index
        and item.get("current") is True
        and "ps/2" not in str(item.get("name", "")).lower()
        and (
            "usb" in str(item.get("name", "")).lower()
            or "hid" in str(item.get("name", "")).lower()
        )
        for item in selected_after
    ):
        raise RuntimeError(
            "QEMU did not keep the intended USB HID mouse selected: "
            + json.dumps(selected_after, sort_keys=True)
        )
    return selected

def move_cursor_to(qmp: QMP, serial_log: Path, target_x: int,
                    target_y: int, description: str) -> tuple[int, int, int, int]:
    """Move the pointer to a framebuffer target using bounded HID-sized steps."""
    select_usb_mouse(qmp)
    log = serial_log.read_text(encoding="utf-8", errors="replace")
    positions = cursor_positions(log)
    if not positions:
        raise RuntimeError("Nexus has not painted a dot cursor before UI hit testing")
    current = positions[-1]

    for _ in range(64):
        # The USB pointer was selected once above; keep it stable for the
        # complete relative-motion sequence instead of switching per report.
        dx = target_x - current[0]
        dy = target_y - current[1]
        if abs(dx) <= 7 and abs(dy) <= 7:
            return current

        # Keep each relative USB HID report in the signed 8-bit boot range.
        step_x = max(-48, min(48, dx))
        step_y = max(-48, min(48, dy))
        previous_count = len(positions)
        qmp.hmp(f"mouse_move {step_x} {step_y}")
        log = wait_for_predicate(
            serial_log,
            lambda text: len(cursor_positions(text)) > previous_count,
            description,
            timeout=4,
        )
        positions = cursor_positions(log)
        current = positions[-1]

    raise RuntimeError(
        f"cursor did not reach requested UI target ({target_x},{target_y}); "
        f"last painted position was ({current[0]},{current[1]})"
    )


def click_left_mouse(qmp: QMP) -> None:
    """Inject a complete left-button edge through QMP's input-event path."""
    select_usb_mouse(qmp)
    qmp.input([
        {"type": "btn", "data": {"button": "left", "down": True}},
    ])
    time.sleep(0.08)
    qmp.input([
        {"type": "btn", "data": {"button": "left", "down": False}},
    ])
    time.sleep(0.08)


def exercise_installer_mouse_controls(
    qmp: QMP, serial_log: Path, verify_firmware_option: bool = True
) -> None:
    """Click the actual installer drive selector and firmware controls."""
    positions = cursor_positions(
        serial_log.read_text(encoding="utf-8", errors="replace")
    )
    if not positions:
        raise RuntimeError("installer did not paint its cursor")
    _x, _y, width, height = positions[-1]
    if width < 700 or height < 500:
        raise RuntimeError(
            f"installer framebuffer is too small for UI test: {width}x{height}"
        )

    # The dedicated installer window begins at (8,8); its content origin is
    # offset by (32,48), shared by the draw and mouse-hit-test coordinates.
    dropdown_x = 8 + 32 + 70
    dropdown_y = 8 + 48 + 62
    move_cursor_to(
        qmp, serial_log, dropdown_x, dropdown_y,
        "cursor movement to the installer drive selector",
    )

    # The earlier, deliberate click outside the dropdown closed the
    # installer list. Verify that known state, then require fresh serial
    # markers for each subsequent click rather than accepting stale markers.
    close_marker = "NEXUS INSTALLER DROPDOWN CLOSED BY MOUSE"
    open_marker = "NEXUS INSTALLER DROPDOWN OPEN BY MOUSE"
    initial_log = serial_log.read_text(encoding="utf-8", errors="replace")
    close_count = initial_log.count(close_marker)
    if close_count == 0:
        raise RuntimeError(
            "installer dropdown was not observed closing after the initial "
            "outside click"
        )

    open_count = initial_log.count(open_marker)
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda log: log.count(open_marker) > open_count,
        "installer drive selector opened by a fresh left-click",
    )

    # move_cursor_to() reselects the USB HID pointer once for this new
    # interaction; do not issue a second mouse_set immediately before it.

    # Move far enough across both axes to make each HID report observable,
    # then click the first target row in the open dropdown.
    first_drive_x = 8 + 32 + 310
    first_drive_y = 8 + 48 + 96
    move_cursor_to(
        qmp, serial_log, first_drive_x, first_drive_y,
        "cursor movement to the first installer target-drive row",
    )
    selected_marker = "NEXUS INSTALLER DRIVE SELECTED BY MOUSE index="
    before_select_count = serial_log.read_text(
        encoding="utf-8", errors="replace"
    ).count(selected_marker)
    close_count = serial_log.read_text(
        encoding="utf-8", errors="replace"
    ).count(close_marker)
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda log: log.count(selected_marker) > before_select_count,
        "installer target drive selected by a fresh left-click",
    )
    wait_for_predicate(
        serial_log,
        lambda log: log.count(close_marker) > close_count,
        "installer drive selector closed after choosing a target",
    )

    if verify_firmware_option:
        firmware_x = 8 + 32 + 52
        firmware_y = 8 + 48 + 170
        move_cursor_to(
            qmp, serial_log, firmware_x, firmware_y,
            "cursor movement to the installer UEFI selection control",
        )
        click_left_mouse(qmp)
        wait_for_predicate(
            serial_log,
            lambda log: "NEXUS INSTALLER FIRMWARE SELECTED BY MOUSE: UEFI" in log,
            "installer UEFI option activated by left-click",
        )
        print("Installer firmware option activated by mouse")
    else:
        print("Installer drive dropdown and target selection verified; "
              "firmware-option mouse hit-test is covered by the standalone "
              "ISO release workflow")


def exercise_desktop_mouse_controls(
    qmp: QMP, serial_log: Path
) -> None:
    """Click Start and launch the first app through the desktop shell."""
    positions = cursor_positions(
        serial_log.read_text(encoding="utf-8", errors="replace")
    )
    if not positions:
        raise RuntimeError("desktop did not paint its cursor")
    _x, _y, width, height = positions[-1]
    if width < 700 or height < 500:
        raise RuntimeError(
            f"desktop framebuffer is too small for shell UI test: {width}x{height}"
        )

    taskbar_height = max(height // 11, 48)
    start_x = 55
    start_y = height - taskbar_height + 24
    move_cursor_to(
        qmp, serial_log, start_x, start_y,
        "cursor movement to the desktop Start button",
    )
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda log: "NEXUS START MENU OPEN BY MOUSE" in log,
        "desktop Start menu opened by left-click",
    )

    taskbar_top = height - taskbar_height
    top_limit = max(height // 16, 34) + 8
    menu_height = 294
    menu_y = taskbar_top - menu_height + 4 if taskbar_top > menu_height else top_limit
    if menu_y < top_limit:
        menu_y = top_limit
    # Keep both axes moving on the path from the taskbar to the launcher row.
    first_app_x = 270
    first_app_y = menu_y + 80 + 16
    move_cursor_to(
        qmp, serial_log, first_app_x, first_app_y,
        "cursor movement to the first desktop Start menu app",
    )
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda log: "NEXUS START MENU APP OPEN BY MOUSE index=" in log,
        "desktop app launched from the Start menu by left-click",
    )
    print("Desktop Start menu and first app activated by mouse")


def tap_qcode(qmp: QMP, key_name: str) -> None:
    # Hold each key long enough for a USB HID interrupt-IN poll to observe
    # the make report before the release report. Sending make/break back-to-back
    # can collapse a short Enter press before the xHCI keyboard is polled.
    qmp.input([{
        "type": "key",
        "data": {"down": True, "key": {"type": "qcode", "data": key_name}},
    }])
    time.sleep(0.12)
    qmp.input([{
        "type": "key",
        "data": {"down": False, "key": {"type": "qcode", "data": key_name}},
    }])
    time.sleep(0.04)


def type_qcode_text(qmp: QMP, serial_log: Path, text: str) -> None:
    """Type ASCII only after the guest observes each USB keyboard make/break."""
    scan_codes = {
        "0": 0x0B, "1": 0x02, "2": 0x03, "3": 0x04, "4": 0x05,
        "5": 0x06, "6": 0x07, "7": 0x08, "8": 0x09, "9": 0x0A,
        "a": 0x1E, "b": 0x30, "c": 0x2E, "d": 0x20, "e": 0x12,
        "f": 0x21, "g": 0x22, "h": 0x23, "i": 0x17, "j": 0x24,
        "k": 0x25, "l": 0x26, "m": 0x32, "n": 0x31, "o": 0x18,
        "p": 0x19, "q": 0x10, "r": 0x13, "s": 0x1F, "t": 0x14,
        "u": 0x16, "v": 0x2F, "w": 0x11, "x": 0x2D, "y": 0x15,
        "z": 0x2C, "-": 0x0C,
    }
    for index, original in enumerate(text):
        character = original.lower()
        code = scan_codes.get(character)
        if code is None:
            raise RuntimeError(
                f"installer confirmation contains unsupported key {original!r}"
            )
        key_name = "minus" if character == "-" else character
        make_marker = f"INPUT: keyboard scancode=0x{code:016X}"
        break_marker = f"INPUT: keyboard scancode=0x{(code | 0x80):016X}"

        before = serial_log.read_text(
            encoding="utf-8", errors="replace"
        ).count(make_marker)
        qmp.input([{
            "type": "key",
            "data": {"down": True, "key": {"type": "qcode", "data": key_name}},
        }])
        wait_for_predicate(
            serial_log,
            lambda log: log.count(make_marker) > before,
            f"installer character {index + 1}/{len(text)} {original!r} make",
            timeout=5,
        )

        before = serial_log.read_text(
            encoding="utf-8", errors="replace"
        ).count(break_marker)
        qmp.input([{
            "type": "key",
            "data": {"down": False, "key": {"type": "qcode", "data": key_name}},
        }])
        wait_for_predicate(
            serial_log,
            lambda log: log.count(break_marker) > before,
            f"installer character {index + 1}/{len(text)} {original!r} break",
            timeout=5,
        )


def exercise_full_install(qmp: QMP, serial_log: Path) -> None:
    """Drive the GUI's two destructive confirmations and install a disposable disk."""
    tap_qcode(qmp, "f3")
    wait_for_predicate(
        serial_log,
        lambda log: "NEXUS INSTALLER FIRMWARE SELECTED BY KEYBOARD: BOTH" in log,
        "installer switched to the dual UEFI + legacy-BIOS boot layout",
        timeout=8,
    )

    log = serial_log.read_text(encoding="utf-8", errors="replace")
    marker = "NEXUS INSTALLER TARGET SELECTED: "
    selected_lines = [
        line.split(marker, 1)[1].strip()
        for line in log.splitlines() if marker in line
    ]
    if not selected_lines or not selected_lines[-1]:
        raise RuntimeError("installer did not report a selected target-disk identity")
    stable_id = selected_lines[-1]
    if stable_id == "NONE" or " " in stable_id:
        raise RuntimeError(f"installer returned an unusable target ID: {stable_id!r}")

    move_cursor_to(
        qmp, serial_log, 378, 378,
        "cursor movement to the installer Continue button",
    )
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda text: "NEXUS INSTALLER TARGET ID CONFIRMATION READY" in text,
        "first destructive-install confirmation screen",
        timeout=8,
    )

    type_qcode_text(qmp, serial_log, stable_id)
    tap_qcode(qmp, "ret")
    wait_for_predicate(
        serial_log,
        lambda text: "NEXUS INSTALLER TARGET ID VERIFIED" in text,
        "exact disk identity confirmation accepted",
        timeout=12,
    )

    type_qcode_text(qmp, serial_log, "ERASE")
    tap_qcode(qmp, "ret")
    final_log = wait_for_predicate(
        serial_log,
        lambda text: "NEXUS INSTALLER RESULT: SUCCESS" in text,
        "complete GUI installation to the disposable NVMe target",
        timeout=150,
    )
    required = (
        "NEXUS INSTALLER PHASE: Nexus installation complete; "
        "BIOS stage and EFI fallback loader are installed",
    )
    missing = [item for item in required if item not in final_log]
    if missing:
        raise RuntimeError(
            "installer reported success but required boot evidence was missing: "
            + ", ".join(missing) + "\\n--- serial log ---\\n" + final_log[-12000:]
        )
    print(f"Interactive installation completed on selected target {stable_id}")
    print("USB keyboard accepted the full target ID and ERASE confirmation")
    print("Legacy BIOS stage and standard EFI fallback loader were deployed")


def exercise_virgl_triangle(qmp: QMP, serial_log: Path) -> None:
    """Run a real TGSI triangle through the Virgl command queue and readback."""
    try:
        wait_for_predicate(
            serial_log,
            lambda log: (
                "VIRTIO GPU: Virgl context and fence-backed command queue ready"
                in log
            ) or (
                "VIRTIO GPU: Virgl feature present but no usable 3D capset/context"
                in log
            ),
            "Virgl context initialization on the QEMU 3D adapter",
            timeout=20,
        )
    except RuntimeError as exc:
        diagnostic_log = serial_log.read_text(
            encoding="utf-8", errors="replace"
        ) if serial_log.is_file() else ""
        gpu_diagnostics = [
            line for line in diagnostic_log.splitlines()
            if any(marker in line for marker in (
                "VIRTIO GPU:", "VIRTIO PCI:", "GPU:",
            ))
        ]
        raise RuntimeError(
            str(exc) + "\n--- GPU startup diagnostics ---\n"
            + "\n".join(gpu_diagnostics[-100:])
        ) from exc
    log = serial_log.read_text(encoding="utf-8", errors="replace")
    if "VIRTIO GPU: Virgl context and fence-backed command queue ready" not in log:
        raise RuntimeError(
            "QEMU exposed the VirtIO GPU but Nexus could not initialize a Virgl context; "
            "triangle draw was not attempted"
        )

    tap_qcode(qmp, "f4")
    wait_for_predicate(
        serial_log,
        lambda text: "DESKTOP: view changed by keyboard shortcut" in text,
        "terminal open through the USB keyboard",
    )
    for key_name in (
        "g", "p", "u", "minus", "t", "r",
        "i", "a", "n", "g", "l", "e",
    ):
        tap_qcode(qmp, key_name)
        time.sleep(0.045)
    tap_qcode(qmp, "ret")

    result = wait_for_predicate(
        serial_log,
        lambda text: (
            "NEXUS VIRGL TRIANGLE FENCED DRAW AND GUEST READBACK READY" in text
            or "Virgl triangle render/readback failed; CPU desktop retained" in text
        ),
        "Virgl triangle fence completion and guest pixel readback",
        timeout=30,
    )
    if "NEXUS VIRGL TRIANGLE FENCED DRAW AND GUEST READBACK READY" not in result:
        raise RuntimeError(
            "Virgl triangle command completed without a verified pixel readback"
        )
    print("Virgl TGSI triangle draw, fence, and guest readback passed")


def exercise_workspace_mouse_selector(qmp: QMP, serial_log: Path) -> None:
    """Create another desktop by clicking the visible taskbar workspace control."""
    positions = cursor_positions(
        serial_log.read_text(encoding="utf-8", errors="replace")
    )
    if not positions:
        raise RuntimeError("desktop cursor is unavailable before workspace mouse test")
    _x, _y, width, height = positions[-1]
    if width < 960:
        print("Workspace taskbar selector test skipped below 960-pixel width")
        return

    created_before = serial_log.read_text(
        encoding="utf-8", errors="replace"
    ).count("NEXUS WORKSPACE CREATED index=")
    taskbar_height = max(height // 11, 48)
    target_x = width - 211
    target_y = height - taskbar_height + 24
    move_cursor_to(
        qmp, serial_log, target_x, target_y,
        "cursor movement to the virtual desktop taskbar selector",
    )
    click_left_mouse(qmp)
    wait_for_predicate(
        serial_log,
        lambda log: (
            log.count("NEXUS WORKSPACE CREATED index=") > created_before
            and "NEXUS WORKSPACE CREATED index=0x0000000000000002 "
                "count=0x0000000000000002" in log
            and "NEXUS WORKSPACE TASKBAR SELECT BY MOUSE" in log
        ),
        "taskbar click creates and selects a virtual desktop",
    )
    print("Mouse taskbar workspace selector created and selected a desktop")


def exercise_workspace_shortcuts(qmp: QMP, serial_log: Path) -> None:
    """Create, switch, and close independent desktops through USB keyboard input."""
    def shortcut(key_name: str) -> None:
        qmp.input([
            {"type": "key", "data": {
                "down": True, "key": {"type": "qcode", "data": "ctrl"}
            }},
            {"type": "key", "data": {
                "down": True, "key": {"type": "qcode", "data": "meta_l"}
            }},
            {"type": "key", "data": {
                "down": True, "key": {"type": "qcode", "data": key_name}
            }},
            {"type": "key", "data": {
                "down": False, "key": {"type": "qcode", "data": key_name}
            }},
            {"type": "key", "data": {
                "down": False, "key": {"type": "qcode", "data": "meta_l"}
            }},
            {"type": "key", "data": {
                "down": False, "key": {"type": "qcode", "data": "ctrl"}
            }},
        ])

    shortcut("d")
    wait_for_predicate(
        serial_log,
        lambda log: (
            "NEXUS WORKSPACE CREATED index=0x0000000000000002 "
            "count=0x0000000000000002"
        ) in log,
        "Win+Ctrl+D creates a second virtual desktop",
    )

    shortcut("left")
    wait_for_predicate(
        serial_log,
        lambda log: (
            log.count("NEXUS WORKSPACE SWITCH index=") >= 2
            and "NEXUS WORKSPACE SWITCH index=0x0000000000000001 "
                "count=0x0000000000000002" in log
        ),
        "Win+Ctrl+Left returns to the first virtual desktop",
    )

    shortcut("right")
    wait_for_predicate(
        serial_log,
        lambda log: (
            log.count("NEXUS WORKSPACE SWITCH index=") >= 3
            and "NEXUS WORKSPACE SWITCH index=0x0000000000000002 "
                "count=0x0000000000000002" in log
        ),
        "Win+Ctrl+Right restores the second virtual desktop",
    )

    shortcut("f4")
    wait_for_predicate(
        serial_log,
        lambda log: (
            "NEXUS WORKSPACE CLOSED index=0x0000000000000002 "
            "count=0x0000000000000001"
        ) in log,
        "Win+Ctrl+F4 closes the active virtual desktop",
    )
    print("USB keyboard virtual desktop create/switch/close shortcuts passed")
    exercise_workspace_mouse_selector(qmp, serial_log)


def exercise_context_menu(qmp: QMP, serial_log: Path, mode: str) -> None:
    """Verify right-click, keyboard navigation and Escape in both UI modes."""
    expected_kind = "INSTALLER" if mode == "installer" else "DESKTOP"
    qmp.input([
        {"type": "btn", "data": {"button": "right", "down": True}},
    ])
    wait_for_predicate(
        serial_log,
        lambda log: any(
            line.startswith("INPUT: mouse dx=")
            and "buttons=0x0000000000000002" in line
            for line in log.splitlines()
        ),
        "USB/PS2 right-button press in the shared mouse event dispatcher",
    )
    time.sleep(0.12)
    qmp.input([
        {"type": "btn", "data": {"button": "right", "down": False}},
    ])
    time.sleep(0.12)
    wait_for_predicate(
        serial_log,
        lambda log: f"NEXUS CONTEXT MENU OPEN kind={expected_kind}" in log,
        f"{expected_kind.lower()} context menu opened by right-click",
    )
    qmp.input([
        {"type": "key", "data": {
            "down": True, "key": {"type": "qcode", "data": "down"}
        }},
        {"type": "key", "data": {
            "down": False, "key": {"type": "qcode", "data": "down"}
        }},
    ])
    wait_for_predicate(
        serial_log,
        lambda log: "NEXUS CONTEXT MENU KEYNAV index=" in log,
        "context menu keyboard navigation",
    )
    qmp.input([
        {"type": "key", "data": {
            "down": True, "key": {"type": "qcode", "data": "esc"}
        }},
        {"type": "key", "data": {
            "down": False, "key": {"type": "qcode", "data": "esc"}
        }},
    ])
    wait_for_predicate(
        serial_log,
        lambda log: "NEXUS CONTEXT MENU CLOSED" in log,
        "context menu closed with Escape",
    )
    print(f"{expected_kind} right-click menu, keyboard navigation and Escape passed")


def exercise_usb_inputs(
    qmp: QMP, serial_log: Path, topology: str, mode: str,
    verify_firmware_option: bool = True,
    verify_virgl: bool = False,
) -> None:
    selected = select_usb_mouse(qmp)
    index = selected.get("index")

    # Send an actual USB keyboard usage-4 ("A") press and release.
    qmp.input([{
        "type": "key",
        "data": {
            "down": True,
            "key": {"type": "qcode", "data": "a"},
        },
    }])
    time.sleep(0.12)
    qmp.input([{
        "type": "key",
        "data": {
            "down": False,
            "key": {"type": "qcode", "data": "a"},
        },
    }])
    wait_for_predicate(
        serial_log,
        lambda log: (
            (
                "INPUT: USB HID keyboard scancode=0x000000000000001E" in log
                or "INPUT: USB HID NKRO scancode=0x000000000000001E" in log
            )
            and (
                "INPUT: USB HID keyboard scancode=0x000000000000009E" in log
                or "INPUT: USB HID NKRO scancode=0x000000000000009E" in log
            )
            and "INPUT: keyboard scancode=0x000000000000001E" in log
            and "INPUT: keyboard scancode=0x000000000000009E" in log
        ),
        "USB keyboard make/break in the desktop event dispatcher",
    )

    # Move the device and require the cursor to be repainted at new X/Y
    # framebuffer coordinates. This tests the complete HID -> input queue ->
    # desktop pointer state -> rasterized cursor path.
    before_cursor = cursor_positions(
        serial_log.read_text(encoding="utf-8", errors="replace")
    )
    qmp.hmp("mouse_move 48 24")
    cursor = wait_for_cursor_motion(
        serial_log, before_cursor,
        "USB mouse movement to repaint the cursor at a new framebuffer position",
    )
    print(
        "USB cursor moved to framebuffer position "
        f"({cursor[0]},{cursor[1]}) within {cursor[2]}x{cursor[3]}"
    )
    qmp.hmp("mouse_button 1")
    time.sleep(0.12)
    qmp.hmp("mouse_button 0")
    wait_for_predicate(
        serial_log,
        lambda log: (
            "INPUT: USB HID mouse first report" in log
            and usb_mouse_click_dispatched(log)
        ),
        "USB mouse motion and left-button events in the desktop event dispatcher",
    )
    exercise_context_menu(qmp, serial_log, mode)
    select_usb_mouse(qmp)

    # QMP models a wheel notch as a wheel-up button press and release.
    qmp.input([
        {"type": "btn", "data": {"button": "wheel-up", "down": True}},
        {"type": "btn", "data": {"button": "wheel-up", "down": False}},
    ])
    wait_for_predicate(
        serial_log,
        lambda log: any(
            line.startswith("INPUT: mouse ")
            and "wheel=0x0000000000000001" in line
            for line in log.splitlines()
        ),
        "USB mouse wheel-up event in the desktop event dispatcher",
    )

    # Go beyond raw event delivery: left-click real controls in each UI mode.
    if mode == "installer":
        exercise_installer_mouse_controls(
            qmp, serial_log, verify_firmware_option=verify_firmware_option
        )
    else:
        exercise_desktop_mouse_controls(qmp, serial_log)
        exercise_workspace_shortcuts(qmp, serial_log)

    print(f"USB HID mouse selected: {selected.get('name')} (index {index})")
    print("USB keyboard A make/break reached Nexus input dispatcher")
    print("USB mouse motion/click/wheel reached Nexus input dispatcher")

    # Exercise USB hot-unplug/replug, not just boot-time enumeration. The
    # kernel must release device state and discover the reinserted peripherals.
    qmp.command("device_del", {"id": "nexus-usb-keyboard"})
    wait_for_predicate(
        serial_log,
        lambda log: (
            "USB: HID keyboard disconnected from xHCI port" in log
            or "USB: HID keyboard disconnected from hub slot=" in log
            or "xHCI: USB keyboard transfer failed; code=" in log
        ),
        "USB keyboard disconnect after QMP hot-unplug",
    )
    qmp.command("device_del", {"id": "nexus-usb-mouse"})
    wait_for_predicate(
        serial_log,
        lambda log: (
            "USB: HID mouse disconnected from xHCI port" in log
            or "USB: HID mouse disconnected from hub slot=" in log
            or "xHCI: USB mouse transfer failed; code=" in log
        ),
        "USB mouse disconnect after QMP hot-unplug",
    )

    keyboard_port = (
        "1.1.1" if topology == "multi-hub"
        else "1.1" if topology == "hub"
        else "1" if topology == "case-panel" else None
    )
    mouse_port = (
        "1.1.2" if topology == "multi-hub"
        else "1.2" if topology == "hub"
        else "3" if topology == "case-panel" else None
    )
    qmp.command("device_add", {
        "driver": "usb-kbd", "id": "nexus-usb-keyboard-replugged",
        "bus": "xhci.0",
        **({"port": keyboard_port} if keyboard_port else {}),
    })
    qmp.command("device_add", {
        "driver": "usb-mouse", "id": "nexus-usb-mouse-replugged",
        "bus": "xhci.0",
        **({"port": mouse_port} if mouse_port else {}),
    })
    wait_for_predicate(
        serial_log,
        lambda log: (
            log.count("NEXUS USB HID KEYBOARD READY") >= 2
            and log.count("NEXUS USB HID MOUSE READY") >= 2
        ),
        "USB keyboard and mouse re-enumeration after hot-replug",
        timeout=20,
    )
    print("USB keyboard and mouse hot-unplug/replug recovered")
    if verify_virgl:
        exercise_virgl_triangle(qmp, serial_log)


def exercise_ps2_inputs(qmp: QMP, serial_log: Path, mode: str) -> None:
    """Exercise the i8042 keyboard and auxiliary PS/2 mouse end to end."""
    mice = qmp.command("query-mice")
    if not isinstance(mice, list):
        raise RuntimeError(f"QEMU query-mice returned unexpected data: {mice!r}")
    ps2_mice = [
        item for item in mice
        if isinstance(item, dict)
        and ("ps/2" in str(item.get("name", "")).lower()
             or "ps2" in str(item.get("name", "")).lower())
    ]
    if not ps2_mice:
        raise RuntimeError(
            "QEMU did not register a PS/2 mouse in its input device list: "
            + json.dumps(mice, sort_keys=True)
        )
    selected = ps2_mice[0]
    index = selected.get("index")
    qmp.hmp(f"mouse_set {int(index)}")
    selected_after = qmp.command("query-mice")
    if not any(
        isinstance(item, dict) and item.get("current") is True
        and ("ps/2" in str(item.get("name", "")).lower()
             or "ps2" in str(item.get("name", "")).lower())
        for item in selected_after
    ):
        raise RuntimeError(
            "QEMU did not select the PS/2 mouse: "
            + json.dumps(selected_after, sort_keys=True)
        )

    # No USB keyboard is attached in this topology, so the ordinary QEMU
    # keyboard injection reaches the firmware-compatible i8042 path.
    qmp.input([{
        "type": "key",
        "data": {"down": True, "key": {"type": "qcode", "data": "a"}},
    }])
    time.sleep(0.12)
    qmp.input([{
        "type": "key",
        "data": {"down": False, "key": {"type": "qcode", "data": "a"}},
    }])
    wait_for_predicate(
        serial_log,
        lambda log: (
            "INPUT: keyboard scancode=0x000000000000001E" in log
            and "INPUT: keyboard scancode=0x000000000000009E" in log
        ),
        "PS/2 keyboard make/break in the common input dispatcher",
    )

    before_cursor = cursor_positions(
        serial_log.read_text(encoding="utf-8", errors="replace")
    )
    qmp.hmp("mouse_move 48 24")
    cursor = wait_for_cursor_motion(
        serial_log, before_cursor,
        "PS/2 mouse movement to repaint the cursor at a new framebuffer position",
    )
    print(
        "PS/2 cursor moved to framebuffer position "
        f"({cursor[0]},{cursor[1]}) within {cursor[2]}x{cursor[3]}"
    )
    qmp.hmp("mouse_button 1")
    time.sleep(0.12)
    qmp.hmp("mouse_button 0")
    wait_for_predicate(
        serial_log,
        lambda log: any(
            line.startswith("INPUT: mouse dx=")
            and "buttons=0x0000000000000001" in line
            for line in log.splitlines()
        ),
        "PS/2 mouse movement and left-button events in the common input dispatcher",
    )
    exercise_context_menu(qmp, serial_log, mode)
    print(f"PS/2 mouse selected: {selected.get('name')} (index {index})")
    print("PS/2 keyboard A make/break reached Nexus input dispatcher")
    print("PS/2 mouse motion/click reached Nexus input dispatcher")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--mode", choices=("installer", "desktop"), required=True)
    parser.add_argument(
        "--full-install", action="store_true",
        help=("complete the installer UI's target-ID and ERASE confirmations, "
              "then reboot the installed NVMe target under UEFI"),
    )
    parser.add_argument(
        "--uefi-nvram-boot", action="store_true",
        help=("boot an installed NVMe target using only the BootOrder entry "
              "stored in the supplied UEFI variables file (no QEMU bootindex)"),
    )
    parser.add_argument(
        "--virgl", action="store_true",
        help="use a GTK OpenGL Virgl adapter under Xvfb and verify GPU triangle readback",
    )
    parser.add_argument(
        "--skip-installer-firmware-click", action="store_true",
        help=("skip the redundant firmware-option click in kernel stress; "
              "the standalone ISO release workflow still verifies it"),
    )
    parser.add_argument("--topology", choices=(
        "direct", "hub", "multi-hub", "case-panel", "ps2"
    ), default="direct")
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--disk", type=Path)
    parser.add_argument("--disk-interface", choices=("usb-storage", "nvme"),
                        default="usb-storage")
    parser.add_argument("--firmware-code", type=Path, required=True)
    parser.add_argument("--firmware-vars", type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=90)
    args = parser.parse_args()

    if args.mode == "installer" and (args.iso is None or not args.iso.is_file()):
        parser.error("--iso is required for installer mode")
    if args.mode == "desktop" and (args.disk is None or not args.disk.is_file()):
        parser.error("--disk is required for desktop mode")
    if args.virgl and args.mode != "desktop":
        parser.error("--virgl requires --mode desktop")
    if args.full_install and (
        args.mode != "installer" or args.topology != "direct" or
        args.disk is None or args.virgl
    ):
        parser.error("--full-install requires installer mode, direct topology, and --disk")
    if args.uefi_nvram_boot and (
        args.mode != "desktop" or args.disk_interface != "nvme" or args.virgl
    ):
        parser.error("--uefi-nvram-boot requires installed desktop mode on NVMe without Virgl")
    if args.disk is not None and not args.disk.is_file():
        parser.error("--disk must refer to an existing raw image")
    if not args.firmware_code.is_file() or not args.firmware_vars.is_file():
        parser.error("OVMF firmware code/variables files must exist")

    with tempfile.TemporaryDirectory(prefix="nexus-usb-input-") as temporary:
        temp = Path(temporary)
        qmp_socket = temp / "qmp.sock"
        serial_log = temp / "serial.log"
        qemu_stderr = temp / "qemu.stderr"
        vars_copy = temp / "OVMF_VARS.fd"
        shutil.copyfile(args.firmware_vars, vars_copy)
        command = build_command(args, qmp_socket, serial_log, vars_copy)
        with qemu_stderr.open("wb") as stderr_stream:
            environment = os.environ.copy()
            if args.virgl:
                environment["LIBGL_ALWAYS_SOFTWARE"] = "1"
                environment["GALLIUM_DRIVER"] = "llvmpipe"
            process = subprocess.Popen(
                command, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=stderr_stream, env=environment,
            )
        qmp = None
        try:
            if args.topology in ("hub", "multi-hub"):
                required = (
                    "NEXUS K0 BOOT COMPLETE",
                    "NEXUS USB HUB READY",
                )
            elif args.topology == "ps2":
                required = (
                    "NEXUS K0 BOOT COMPLETE",
                    "INPUT: PS/2 keyboard enabled",
                    "INPUT: PS/2 mouse enabled",
                    "NEXUS KEYBOARD INPUT READY",
                    "NEXUS MOUSE INPUT READY",
                )
            else:
                required = (
                    "NEXUS K0 BOOT COMPLETE",
                    "NEXUS USB HID KEYBOARD READY",
                    "NEXUS USB HID MOUSE READY",
                    "INPUT: USB HID boot keyboard available",
                    "INPUT: USB HID boot mouse available",
                )
            if args.mode == "installer":
                required += (
                    "NEXUS BOOT MODE: DEDICATED INSTALLER",
                    "NEXUS INSTALLER SESSION READY",
                )
            else:
                required += ("NEXUS BOOT MODE: DESKTOP",)

            # Wait for both boot and the QMP socket; fail immediately if QEMU dies.
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                if process.poll() is not None:
                    diagnostic = qemu_stderr.read_text(
                        encoding="utf-8", errors="replace"
                    ) if qemu_stderr.is_file() else ""
                    raise RuntimeError(
                        f"QEMU exited early with status {process.returncode}"
                        + (f"\\n--- QEMU stderr ---\\n{diagnostic[-8000:]}"
                           if diagnostic else "\\nQEMU produced no stderr output.")
                    )
                if qmp_socket.exists():
                    try:
                        qmp = QMP(qmp_socket)
                        break
                    except (OSError, RuntimeError, socket.timeout):
                        if qmp is not None:
                            qmp.close()
                            qmp = None
                time.sleep(0.1)
            if qmp is None:
                raise RuntimeError("QEMU QMP socket did not become available")
            wait_for_log(serial_log, required, args.timeout)
            if args.topology == "case-panel":
                def input_root_ports(log: str, device_kind: str) -> set[int]:
                    ports: set[int] = set()
                    ready_marker = f"NEXUS USB HID {device_kind} READY"
                    port_marker = "root-port=0x"
                    for line in log.splitlines():
                        if ready_marker not in line or port_marker not in line:
                            continue
                        raw_port = line.split(port_marker, 1)[1].split()[0]
                        try:
                            ports.add(int(raw_port, 16))
                        except ValueError:
                            continue
                    return ports

                wait_for_predicate(
                    serial_log,
                    lambda log: (
                        bool(input_root_ports(log, "KEYBOARD"))
                        and bool(input_root_ports(log, "MOUSE"))
                        and input_root_ports(log, "KEYBOARD").isdisjoint(
                            input_root_ports(log, "MOUSE")
                        )
                    ),
                    "keyboard and mouse enumerated on distinct xHCI root ports for motherboard/case-panel connectors",
                    timeout=args.timeout,
                )
                final_topology_log = serial_log.read_text(
                    encoding="utf-8", errors="replace"
                )
                print(
                    "Case-panel connector aliases enumerated on xHCI root ports: "
                    f"keyboard={sorted(input_root_ports(final_topology_log, 'KEYBOARD'))}, "
                    f"mouse={sorted(input_root_ports(final_topology_log, 'MOUSE'))}"
                )
            if args.topology in ("hub", "multi-hub"):
                wait_for_predicate(
                    serial_log,
                    lambda log: (
                        "NEXUS USB HID KEYBOARD READY" in log
                        and "NEXUS USB HID MOUSE READY" in log
                    ),
                    "keyboard and mouse enumeration downstream of USB hub",
                    timeout=args.timeout,
                )
            if args.topology == "multi-hub":
                def maximum_input_depth(log: str, device_kind: str) -> int:
                    ready_marker = f"NEXUS USB HID {device_kind} READY"
                    depths = []
                    for line in log.splitlines():
                        if ready_marker not in line or "depth=" not in line:
                            continue
                        raw_depth = line.split("depth=", 1)[1].split()[0]
                        try:
                            depths.append(int(raw_depth, 0))
                        except ValueError:
                            continue
                    return max(depths, default=-1)

                wait_for_predicate(
                    serial_log,
                    lambda log: (
                        log.count("NEXUS USB HUB READY") >= 2
                        and maximum_input_depth(log, "KEYBOARD") >= 2
                        and maximum_input_depth(log, "MOUSE") >= 2
                    ),
                    "keyboard and mouse behind two independently enumerated USB hubs",
                    timeout=args.timeout,
                )
                print("Two-tier QEMU low/full-speed hub route verified for keyboard and mouse")
            if args.topology == "ps2":
                exercise_ps2_inputs(qmp, serial_log, args.mode)
            else:
                exercise_usb_inputs(
                    qmp, serial_log, args.topology, args.mode,
                    verify_firmware_option=not args.skip_installer_firmware_click,
                    verify_virgl=args.virgl,
                )
            if args.full_install:
                exercise_full_install(qmp, serial_log)
            final_log = serial_log.read_text(encoding="utf-8", errors="replace")
            print(f"NEXUS {args.mode.upper()} INPUT INTEGRATION TEST PASSED (topology={args.topology})")
            print(final_log[-2500:])
        finally:
            if qmp is not None:
                qmp.close()
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)

        if args.full_install:
            # Boot the installed disk without the installer ISO. QEMU's
            # device boot selection still has to resolve the deployed EFI
            # fallback path; installer completion no longer calls un-mapped
            # UEFI Runtime Services to manufacture a Boot#### entry.
            reboot_command = [
                sys.executable, str(Path(__file__).resolve()),
                "--mode", "desktop",
                "--disk", str(args.disk),
                "--disk-interface", "nvme",
                "--firmware-code", str(args.firmware_code),
                "--firmware-vars", str(vars_copy),
                "--timeout", str(args.timeout),
            ]
            subprocess.run(reboot_command, check=True)
            print("NEXUS INSTALLED UEFI DESKTOP REBOOT TEST PASSED")


if __name__ == "__main__":
    main()
