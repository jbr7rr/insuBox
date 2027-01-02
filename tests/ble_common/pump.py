"""The pump under test: the native_sim firmware, or an InsuBox on a serial port."""

import asyncio
import os
import re
import socket

import serial
from bumble.controller import Controller
from bumble.core import PhysicalTransport
from bumble.hci import HCI_Command_Complete_Event, HCI_ErrorCode, HCI_StatusReturnParameters
from bumble.link import LocalLink
from bumble.transport import open_transport

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
TIMESTAMP = re.compile(r"\[(\d+):(\d+):(\d+)\.(\d+),\d+\]")
PUMP_ADDRESS = "C0:00:00:00:00:01"
LE_REMOVE_DEVICE_FROM_RESOLVING_LIST = 0x2028


def uptime_ms(line):
    """Pump uptime of a log line. Log lines can be printed up to a second late, so do not time them here."""
    hours, minutes, seconds, ms = map(int, TIMESTAMP.search(line).groups())
    return ((hours * 60 + minutes) * 60 + seconds) * 1000 + ms


class PrivateLink(LocalLink):
    """Keeps a connection on the address it started with. Bumble 0.0.236 would switch it to the next random one."""

    def send_acl_data(self, sender_controller, destination_address, transport, data):
        connection = sender_controller.le_connections.get(destination_address)
        receiver = self.find_le_controller(destination_address)
        if transport != PhysicalTransport.LE or connection is None or receiver is None:
            super().send_acl_data(sender_controller, destination_address, transport, data)
            return
        asyncio.get_running_loop().call_soon(receiver.on_link_acl_data, connection.self_address, transport, data)


class PumpController(Controller):
    """Adds the one command Zephyr needs that Bumble 0.0.236 never answers.

    Zephyr sends it whenever a bond is removed, and halts if the controller stays silent for 10 s.
    """

    def on_hci_command_packet(self, command):
        if command.op_code != LE_REMOVE_DEVICE_FROM_RESOLVING_LIST:
            super().on_hci_command_packet(command)
            return
        self.send_hci_packet(
            HCI_Command_Complete_Event(
                num_hci_command_packets=1,
                command_opcode=command.op_code,
                return_parameters=HCI_StatusReturnParameters(HCI_ErrorCode.SUCCESS),
            )
        )


class Pump:
    """Shell access shared by all targets."""

    def __init__(self):
        self.log = []
        self._new_line = asyncio.Event()

    def _on_line(self, raw):
        self.log.append(ANSI.sub("", raw.decode(errors="replace")).strip())
        self._new_line.set()

    def mark(self):
        """Position in the log, to wait only for lines that come after it."""
        return len(self.log)

    async def wait_log(self, pattern, since=0, timeout=10):
        """Wait for a log line matching `pattern` and return the match."""
        deadline = asyncio.get_running_loop().time() + timeout
        position = since
        while True:
            while position < len(self.log):
                if match := re.search(pattern, self.log[position]):
                    return match
                position += 1
            self._new_line.clear()
            remaining = deadline - asyncio.get_running_loop().time()
            try:
                await asyncio.wait_for(self._new_line.wait(), max(remaining, 0.001))
            except TimeoutError:
                tail = "\n".join(self.log[-25:])
                raise AssertionError(f"pump never logged {pattern!r}. Last lines:\n{tail}") from None

    async def command(self, text, expect, timeout=5):
        """Run a shell command and wait for the expected answer."""
        since = self.mark()
        await self._write(f"{text}\r\n".encode())
        return await self.wait_log(expect, since, timeout)

    async def open_pairing_window(self):
        since = self.mark()
        await self.command("ib bt pair", r"BT pairing open")
        await self.wait_log(r"Advertising: pairing", since)

    async def answer_passkey(self, accept, since):
        """Wait for the passkey prompt, answer it, and return the passkey shown on the pump."""
        shown = await self.wait_log(r"BT pairing request: passkey=(\d{6})", since, 15)
        await self.command(f"ib bt {'accept' if accept else 'reject'}", r"Dispatched BtPassKeyConfirmResponse")
        return shown.group(1)

    async def _write(self, data):
        raise NotImplementedError


class VirtualPump(Pump):
    """native_sim firmware whose HCI runs over TCP into a simulated Bluetooth controller."""

    def __init__(self, firmware, link, flash_file):
        super().__init__()
        self._firmware = firmware
        self._link = link
        self._flash = flash_file
        self._process = None
        self._reader = None
        self._transport = None
        self._controller = None

    async def start(self):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        self._transport = await open_transport(f"tcp-server:127.0.0.1:{port}")
        self._controller = PumpController(
            "pump",
            host_source=self._transport.source,
            host_sink=self._transport.sink,
            link=self._link,
            public_address=PUMP_ADDRESS,
        )

        since = self.mark()
        self._process = await asyncio.create_subprocess_exec(
            self._firmware,
            f"-bt-dev=127.0.0.1:{port}",
            f"-flash={self._flash}",
            "-uart_stdinout",
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
            env=dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy"),
        )
        self._reader = asyncio.create_task(self._read())
        await self.wait_log(r"Initializing ShellService", since, 15)

    async def _read(self):
        while line := await self._process.stdout.readline():
            self._on_line(line)

    async def _write(self, data):
        self._process.stdin.write(data)
        await self._process.stdin.drain()

    async def stop(self):
        if self._process and self._process.returncode is None:
            # SIGTERM can leave a simulator thread waiting forever. Killing it also acts like a sudden power loss.
            self._process.kill()
            await self._process.wait()
        if self._reader:
            await self._reader
        if self._controller:
            # Its advertising timer would otherwise keep running, and phones would connect to a ghost.
            self._controller.le_legacy_advertiser.stop()
            self._link.remove_controller(self._controller)
        if self._transport:
            await self._transport.close()

    async def reboot(self):
        await self.stop()
        await self.start()


class SerialPump(Pump):
    """InsuBox with an e2e test build, driven through its serial shell."""

    def __init__(self, port, virtual_pump=False):
        super().__init__()
        self._serial = serial.Serial(port, 115200, timeout=0.2)
        self._virtual_pump = virtual_pump
        self._reader = None
        self._running = True

    async def start(self):
        self._reader = asyncio.create_task(asyncio.to_thread(self._read, asyncio.get_running_loop()))
        if self._virtual_pump:
            try:
                match = await self.command("ib status", r"Pump backend: (\w+)")
            except AssertionError as exc:
                raise RuntimeError(
                    "--virtual-pump requires firmware reporting 'Pump backend: virtual' in 'ib status'"
                ) from exc
            backend = match.group(1)
            if backend != "virtual":
                raise RuntimeError(
                    f"--virtual-pump requires virtual pump firmware, but connected board reported backend {backend!r}"
                )
        await self.command("ib bt cancel", r"Dispatched BtPairingModeRequest")
        await self.command("ib bt forget", r"Advertising off")

    def _read(self, loop):
        pending = b""
        while self._running:
            pending += self._serial.read(self._serial.in_waiting or 1)
            *lines, pending = pending.split(b"\n")
            for line in lines:
                loop.call_soon_threadsafe(self._on_line, line)

    async def _write(self, data):
        await asyncio.to_thread(self._serial.write, data)

    async def stop(self):
        self._running = False
        if self._reader:
            await self._reader
        self._serial.close()

    async def reboot(self):
        since = self.mark()
        # The ESP32-S3 USB serial port resets the chip on RTS.
        self._serial.dtr = False
        self._serial.rts = True
        await asyncio.sleep(0.2)
        self._serial.rts = False
        await self.wait_log(r"Initializing ShellService", since, 30)
