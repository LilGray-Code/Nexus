#!/usr/bin/env python3
"""Run the graphical Nexus installer end-to-end on disposable QEMU disks.

The test boots the installer ISO with UEFI or legacy BIOS firmware, selects
the only eligible target, enters the exact device identity and ERASE
confirmation, waits for the complete install transaction, then boots the
resulting disk without the installer ISO and requires the installed desktop.
"""
from __future__ import annotations

import argparse
import json
import shutil
import socket
import subprocess
import tempfile
import time
from pathlib import Path


class QMP:
    def __init__(self, path: Path) -> None:
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(8)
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

    def close(self) -> None:
        try:
            self.stream.close()
        finally:
            self.sock.close()


def read_log(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace") if path.is_file() else ""


def wait_for_log(path: Path, predicate, description: str,
                 timeout: int, process: subprocess.Popen) -> str:
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        if process.poll() is not None:
            last = read_log(path)
            raise RuntimeError(
                f"QEMU exited early while waiting for {description}; "
                f"status={process.returncode}\n--- serial log ---\n{last[-16000:]}"
            )
        last = read_log(path)
        if predicate(last):
            return last
        time.sleep(0.15)
    raise RuntimeError(
        f"timed out waiting for {description}\n--- serial log ---\n{last[-20000:]}"
    )


def tap_qcode(qmp: QMP, key_name: str) -> None:
    for down in (True, False):
        qmp.command("input-send-event", {
            "events": [{
                "type": "key",
                "data": {
                    "down": down,
                    "key": {"type": "qcode", "data": key_name},
                },
            }],
        })
        if down:
            time.sleep(0.045)


def type_ascii(qmp: QMP, value: str, serial_log: Path,
               process: subprocess.Popen) -> None:
    # Set-1 make codes used by the shared PS/2/xHCI keyboard dispatcher.
    # Wait for the guest to acknowledge each make and break before sending
    # another key; this prevents a fast QMP stream from outrunning HID polling.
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
    for index, original in enumerate(value):
        char = original.lower()
        code = scan_codes.get(char)
        if code is None:
            raise RuntimeError(
                f"unsupported character in installer confirmation: {original!r}"
            )
        key = "minus" if char == "-" else char
        make_marker = f"INPUT: keyboard scancode=0x{code:016X}"
        break_marker = f"INPUT: keyboard scancode=0x{(code | 0x80):016X}"

        before = read_log(serial_log).count(make_marker)
        qmp.command("input-send-event", {
            "events": [{
                "type": "key",
                "data": {
                    "down": True,
                    "key": {"type": "qcode", "data": key},
                },
            }],
        })
        wait_for_log(
            serial_log,
            lambda text: text.count(make_marker) > before,
            f"installer key {index + 1}/{len(value)} ({original!r}) make",
            5,
            process,
        )

        before = read_log(serial_log).count(break_marker)
        qmp.command("input-send-event", {
            "events": [{
                "type": "key",
                "data": {
                    "down": False,
                    "key": {"type": "qcode", "data": key},
                },
            }],
        })
        wait_for_log(
            serial_log,
            lambda text: text.count(break_marker) > before,
            f"installer key {index + 1}/{len(value)} ({original!r}) break",
            5,
            process,
        )
        print(
            f"Installer confirmation input acknowledged: "
            f"{index + 1}/{len(value)} characters",
            flush=True,
        )


def make_command(args: argparse.Namespace, qmp_socket: Path,
                 serial_log: Path, vars_copy: Path,
                 installed_boot: bool) -> list[str]:
    command = [
        args.qemu,
        "-machine", "q35",
        "-cpu", "qemu64",
        "-m", "768M",
    ]
    if args.input_mode == "usb":
        command += [
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-kbd,id=nexus-keyboard,bus=xhci.0",
            "-device", "usb-mouse,id=nexus-mouse,bus=xhci.0",
        ]

    if args.firmware_mode == "uefi":
        command += [
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware_code}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
            "-drive", f"file={args.disk},if=none,id=nexus-target,format=raw",
            "-device",
            ("nvme,drive=nexus-target,serial=NEXUSINSTALL0001,bootindex=1"
             if installed_boot else
             "nvme,drive=nexus-target,serial=NEXUSINSTALL0001"),
        ]
        if not installed_boot:
            command += ["-cdrom", str(args.iso), "-boot", "order=d"]
        else:
            command += ["-boot", "order=c"]
    else:
        # SeaBIOS sees an actual AHCI controller and SATA target, not a
        # synthetic preinstalled image. The ISO occupies a second AHCI port.
        command += [
            "-device", "ich9-ahci,id=ahci",
            "-drive", f"file={args.disk},if=none,id=nexus-target,format=raw",
            "-device",
            ("ide-hd,drive=nexus-target,bus=ahci.0,serial=NEXUSINSTALL0001,bootindex=1"
             if installed_boot else
             "ide-hd,drive=nexus-target,bus=ahci.0,serial=NEXUSINSTALL0001"),
        ]
        if not installed_boot:
            command += [
                "-drive", f"file={args.iso},if=none,id=nexus-installer-iso,media=cdrom,format=raw",
                "-device", "ide-cd,drive=nexus-installer-iso,bus=ahci.1",
                "-boot", "order=d",
            ]
        else:
            command += ["-boot", "order=c"]

    command += [
        "-display", "none",
        "-serial", f"file:{serial_log}",
        "-qmp", f"unix:{qmp_socket},server=on,wait=off",
        "-monitor", "none",
        "-no-reboot",
        "-no-shutdown",
    ]
    return command


def start_qemu(command: list[str], stderr_path: Path) -> subprocess.Popen:
    with stderr_path.open("wb") as stream:
        return subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=stream,
        )


def stop_qemu(process: subprocess.Popen, qmp: QMP | None) -> None:
    if qmp is not None:
        qmp.close()
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=8)


def run_installer(args: argparse.Namespace, work: Path) -> None:
    work.mkdir(parents=True, exist_ok=True)
    qmp_socket = work / "installer-qmp.sock"
    serial_log = work / "installer-serial.log"
    stderr_log = work / "installer-qemu.stderr"
    vars_copy = work / "OVMF_VARS.fd"
    if args.firmware_mode == "uefi":
        shutil.copyfile(args.firmware_vars, vars_copy)

    process = start_qemu(
        make_command(args, qmp_socket, serial_log, vars_copy, False),
        stderr_log,
    )
    qmp = None
    try:
        deadline = time.monotonic() + args.timeout
        while time.monotonic() < deadline and process.poll() is None:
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
            raise RuntimeError(
                "installer QMP socket did not become available\n"
                + read_log(stderr_log)[-8000:]
            )

        log = wait_for_log(
            serial_log,
            lambda text: (
                "NEXUS INSTALLER SESSION READY" in text
                and "NEXUS INSTALLER TARGET SELECTED: " in text
            ),
            "the interactive installer and selected hardware target",
            args.timeout,
            process,
        )
        marker = "NEXUS INSTALLER TARGET SELECTED: "
        target_id = next(
            (line.split(marker, 1)[1].strip()
             for line in reversed(log.splitlines()) if marker in line),
            "",
        )
        if not target_id or target_id == "NONE":
            raise RuntimeError(
                "installer did not identify the disposable target disk\n"
                + log[-12000:]
            )
        if len(target_id) >= 64:
            raise RuntimeError(f"installer target ID is too long: {target_id!r}")
        if not all(ch.isalnum() or ch == "-" for ch in target_id):
            raise RuntimeError(
                f"target ID cannot be entered by the tested keyboard path: {target_id!r}"
            )

        # The installer initially opens the full drive list. Close it, then
        # advance using the same Enter actions available to a keyboard user.
        tap_qcode(qmp, "ret")
        wait_for_log(
            serial_log,
            lambda text: "NEXUS INSTALLER DROPDOWN CLOSED" in text,
            "the initial drive list to close",
            8,
            process,
        )
        tap_qcode(qmp, "ret")
        wait_for_log(
            serial_log,
            lambda text: "NEXUS INSTALLER TARGET ID CONFIRMATION READY" in text,
            "the first destructive-write confirmation screen",
            8,
            process,
        )

        type_ascii(qmp, target_id, serial_log, process)
        tap_qcode(qmp, "ret")
        log = wait_for_log(
            serial_log,
            lambda text: (
                "NEXUS INSTALLER TARGET ID VERIFIED" in text
                or "NEXUS INSTALLER TARGET ID MISMATCH" in text
            ),
            "the exact target hardware identity check",
            8,
            process,
        )
        if "NEXUS INSTALLER TARGET ID VERIFIED" not in log:
            raise RuntimeError(
                "the installer rejected the typed target identity\n"
                + log[-12000:]
            )

        # Both targets are fresh sparse images. Keep the final destructive
        # phrase explicit so the same UI safety gate a person sees is used.
        type_ascii(qmp, "erase", serial_log, process)
        tap_qcode(qmp, "ret")
        log = wait_for_log(
            serial_log,
            lambda text: (
                "NEXUS INSTALLER RESULT: SUCCESS" in text
                or "NEXUS INSTALLER RESULT: FAILURE:" in text
                or "NEXUS INSTALLER RESULT: LOCKED" in text
            ),
            "the full GPT/filesystem/payload/bootloader install transaction",
            args.install_timeout,
            process,
        )
        if "NEXUS INSTALLER RESULT: SUCCESS" not in log:
            raise RuntimeError(
                "the on-screen installation did not complete successfully\n"
                + log[-20000:]
            )

        required_phases = (
            "Formatting the EFI system partition",
            "Formatting the Nexus system and data volumes",
            "Deploying the Nexus kernel and system manifest",
            "Nexus installation payload and bootloader deployment completed",
        )
        missing = [phase for phase in required_phases if phase not in log]
        if missing:
            raise RuntimeError(
                "installer returned success but omitted transaction "
                f"checkpoints: {missing}\n{log[-16000:]}"
            )
        print(
            f"{args.firmware_mode.upper()} GUI installer completed "
            f"on {target_id}"
        )
    finally:
        stop_qemu(process, qmp)

    # Reboot the same disk with no installer ISO attached. Firmware must find
    # the standard UEFI fallback loader or the legacy BIOS MBR stage.
    desktop_socket = work / "desktop-qmp.sock"
    desktop_log = work / "installed-desktop-serial.log"
    desktop_stderr = work / "installed-desktop-qemu.stderr"
    desktop_process = start_qemu(
        make_command(args, desktop_socket, desktop_log, vars_copy, True),
        desktop_stderr,
    )
    try:
        log = wait_for_log(
            desktop_log,
            lambda text: (
                "NEXUS BOOT MODE: DESKTOP" in text
                and "NEXUS K0 BOOT COMPLETE" in text
                and "NEXUS DESKTOP FRAMEBUFFER READY" in text
            ),
            "the installed desktop boot from the target disk without the ISO",
            args.boot_timeout,
            desktop_process,
        )
        if "NEXUS BOOT MODE: DEDICATED INSTALLER" in log:
            raise RuntimeError("installed target unexpectedly booted the installer")
        print(
            f"{args.firmware_mode.upper()} installed-drive reboot passed: "
            "Nexus desktop started without the ISO"
        )
    finally:
        stop_qemu(desktop_process, None)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--firmware-mode", choices=("uefi", "bios"), required=True)
    parser.add_argument("--input-mode", choices=("usb", "ps2"), default="usb")
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--disk", type=Path, required=True)
    parser.add_argument("--firmware-code", type=Path)
    parser.add_argument("--firmware-vars", type=Path)
    parser.add_argument("--work-dir", type=Path)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--install-timeout", type=int, default=900)
    parser.add_argument("--boot-timeout", type=int, default=120)
    args = parser.parse_args()

    for path in (args.iso, args.disk):
        if not path.is_file():
            parser.error(f"required file does not exist: {path}")
    if args.disk.stat().st_size < 12 * 1024 * 1024 * 1024:
        parser.error("disposable target disk must be at least 12 GiB")
    if args.firmware_mode == "uefi":
        if args.firmware_code is None or args.firmware_vars is None:
            parser.error("UEFI mode requires --firmware-code and --firmware-vars")
        if not args.firmware_code.is_file() or not args.firmware_vars.is_file():
            parser.error("OVMF firmware files do not exist")

    if args.work_dir is not None:
        run_installer(args, args.work_dir)
    else:
        with tempfile.TemporaryDirectory(prefix="nexus-gui-install-") as name:
            run_installer(args, Path(name))


if __name__ == "__main__":
    main()
