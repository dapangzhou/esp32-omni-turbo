import json
import socket
import subprocess
import struct
import threading
import unittest

import cv2
import numpy as np

from tools.mhxy.l5 import L5Client, L5Error, ensure_phone_ready


def _recv_line(conn: socket.socket) -> str:
    buf = bytearray()
    while True:
        ch = conn.recv(1)
        if not ch or ch == b"\n":
            break
        buf.extend(ch)
    return buf.decode("utf-8")


class FakeL5Server:
    def __init__(self) -> None:
        img = np.zeros((4, 6, 3), dtype=np.uint8)
        img[:, :, 2] = 200
        ok, buf = cv2.imencode(".jpg", img)
        assert ok
        self.jpg = buf.tobytes()
        self.lines: list[str] = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _send_frame(self, conn: socket.socket, magic: str, payload: bytes) -> None:
        conn.sendall(magic.encode("ascii") + struct.pack(">I", len(payload)) + payload)

    def _serve(self) -> None:
        while not self._stop:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            with conn:
                line = _recv_line(conn)
                self.lines.append(line)
                cmd = line.split("\t")[0]
                if cmd == "SHOT":
                    self._send_frame(conn, "JPEG", self.jpg)
                elif cmd == "FAIL":
                    self._send_frame(conn, "JSON", json.dumps({"ok": False, "error": "boom"}).encode())
                else:
                    self._send_frame(conn, "JSON", json.dumps({"ok": True}).encode())

    def close(self) -> None:
        self._stop = True
        self.sock.close()


class PersistentL5Server:
    def __init__(self) -> None:
        self.lines: list[str] = []
        self.conn_count = 0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    @staticmethod
    def _send_frame(conn: socket.socket, magic: str, payload: bytes) -> None:
        conn.sendall(magic.encode("ascii") + struct.pack(">I", len(payload)) + payload)

    def _serve(self) -> None:
        while not self._stop:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            self.conn_count += 1
            with conn:
                while True:
                    line = _recv_line(conn)
                    if not line:
                        break
                    self.lines.append(line)
                    if line.split("\t")[0] == "SHOT":
                        img = np.zeros((2, 2, 3), dtype=np.uint8)
                        ok, buf = cv2.imencode(".jpg", img)
                        assert ok
                        self._send_frame(conn, "JPEG", buf.tobytes())
                    else:
                        self._send_frame(conn, "JSON", b'{"ok":true}')

    def close(self) -> None:
        self._stop = True
        self.sock.close()


class TestL5ConnectionReuse(unittest.TestCase):
    def test_single_tcp_connection_reused(self) -> None:
        srv = PersistentL5Server()
        self.addCleanup(srv.close)
        cli = L5Client(port=srv.port, timeout=2.0)
        self.addCleanup(cli.close)
        cli.info()
        cli.tap(5, 6)
        cli.shot_bgr()
        self.assertEqual(srv.conn_count, 1)
        self.assertEqual(srv.lines, ["INFO", "TAP\t5\t6\t40", "SHOT\t0\t85"])

    def test_reconnects_after_peer_close(self) -> None:
        srv = FakeL5Server()
        self.addCleanup(srv.close)
        cli = L5Client(port=srv.port, timeout=2.0)
        self.addCleanup(cli.close)
        cli.tap(1, 2)
        cli.tap(3, 4)
        self.assertEqual(srv.lines, ["TAP\t1\t2\t40", "TAP\t3\t4\t40"])


class TestL5Client(unittest.TestCase):
    def setUp(self) -> None:
        self.srv = FakeL5Server()
        self.addCleanup(self.srv.close)
        self.cli = L5Client(port=self.srv.port, timeout=2.0)
        self.addCleanup(self.cli.close)

    def test_shot_decodes_jpeg(self) -> None:
        img = self.cli.shot_bgr()
        self.assertEqual(img.shape, (4, 6, 3))
        self.assertEqual(self.srv.lines[-1], "SHOT\t0\t85")

    def test_tap_swipe_key_text(self) -> None:
        self.cli.tap(10, 20, 35)
        self.cli.swipe(1, 2, 3, 4, 250)
        self.cli.key("home")
        self.cli.text("a\tb\nc")
        self.assertEqual(self.srv.lines[0], "TAP\t10\t20\t35")
        self.assertEqual(self.srv.lines[1], "SWIPE\t1\t2\t3\t4\t250\t1")
        self.assertEqual(self.srv.lines[2], "KEY\thome")
        self.assertEqual(self.srv.lines[3], "TEXT\ta b c")

    def test_json_error_raises(self) -> None:
        with self.assertRaises(L5Error):
            self.cli.call_json("FAIL")



class TestEnsurePhoneReady(unittest.TestCase):
    def test_ok_and_failure(self) -> None:
        seen = []
        def ok_runner(args):
            seen.append(args)
            return subprocess.CompletedProcess(args, 0, "", "")
        ensure_phone_ready(ok_runner)
        self.assertEqual(seen[0][1:], ["status"])
        def bad_runner(args):
            return subprocess.CompletedProcess(args, 1, "", "offline")
        with self.assertRaises(L5Error):
            ensure_phone_ready(bad_runner)
