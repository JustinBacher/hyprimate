"""Shared Wayland virtual-pointer and peer-credential helpers for nested compositor harnesses."""

import math
import os
import socket
import struct
import time

CLOCK = time.monotonic_ns


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def peer(sock, path, pid):
    sock.settimeout(4)
    sock.connect(str(path))
    actual = struct.unpack('=3i', sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
    require(actual[:2] == (pid, os.getuid()), f'Not the private child: {path}: {actual}')
    return dict(path=str(path), pid=actual[0], uid=actual[1], gid=actual[2])


class HeldPointer:
    """The small v1 request subset needed for continuous paths across pauses/reversals.

    hover-vpointer's `hold` is a straight segment that releases at its end, so
    it cannot concatenate these segments into one held drag. Use the same
    verified Wayland protocol and keep one virtual device and button down.
    """

    def __init__(self, sock, extent, trace):
        self.sock, self.extent, self.trace = sock, extent, trace
        self.stream = sock.makefile('rb')
        self.position = None
        self.pressed = False

    def request(self, obj, opcode, payload=b''):
        return struct.pack('=II', obj, ((8 + len(payload)) << 16) | opcode) + payload

    def connect(self):
        # wl_display.get_registry, then sync; fixed IDs are private to this connection.
        self.sock.sendall(
            self.request(1, 1, struct.pack('=I', 2)) + self.request(1, 0, struct.pack('=I', 3))
        )
        iface = b'zwlr_virtual_pointer_manager_v1\0'
        manager = None
        while True:
            header = self.stream.read(8)
            require(len(header) == 8, 'Private virtual-pointer registry disconnected')
            obj, tag = struct.unpack('=II', header)
            opcode, size = tag & 0xFFFF, tag >> 16
            require(size >= 8, 'Invalid Wayland header')
            body = self.stream.read(size - 8)
            require(
                len(body) == size - 8 and (obj, opcode) != (1, 0),
                f'Wayland registry error: {body!r}',
            )
            if (obj, opcode) == (2, 0):  # wl_registry.global
                name, length = struct.unpack_from('=II', body)
                (version,) = struct.unpack_from('=I', body, 8 + ((length + 3) & ~3))
                if body[8 : 8 + length] == iface and version >= 1:
                    manager = name
            if (obj, opcode) == (3, 0):  # wl_callback.done
                break
        require(manager is not None, 'Private child does not expose zwlr_virtual_pointer_manager_v1')
        bind = (
            struct.pack('=II', manager, len(iface))
            + iface.ljust((len(iface) + 3) & ~3, b'\0')
            + struct.pack('=II', 1, 4)
        )
        self.sock.sendall(self.request(2, 0, bind) + self.request(4, 0, struct.pack('=II', 0, 5)))

    def event(self, opcode, arguments, kind, **data):
        stamp = CLOCK()
        payload = struct.pack(
            f'={len(arguments) + 1}I', stamp // 1_000_000 & 0xFFFFFFFF, *arguments
        )
        self.sock.sendall(self.request(5, opcode, payload) + self.request(5, 4))
        self.trace.append(dict(kind=kind, mono_ns=stamp, **data))

    def move(self, position):
        self.position = position
        self.event(1, (*position, *self.extent), 'motion_absolute', xy=position)

    def button(self, down):
        self.event(2, (0x110, int(down)), 'button', pressed=down, xy=self.position)
        self.pressed = down

    def segment(self, target, seconds):
        start, started = self.position, time.monotonic()
        steps = math.ceil(seconds * 60)
        for index in range(1, steps + 1):
            fraction = index / steps
            time.sleep(max(0, started + fraction * seconds - time.monotonic()))
            self.move(tuple(round(a + fraction * (b - a)) for a, b in zip(start, target)))
        # Stock throttles 60 Hz resize updates. Redeliver the endpoint if the
        # last motion arrived in its throttle window; keep the same button down.
        time.sleep(0.030)
        self.move(target)

    def close(self):
        if self.pressed:
            self.button(False)
        self.stream.close()
