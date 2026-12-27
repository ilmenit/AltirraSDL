"""Loopback transport tests for Bridge clients, independent of the emulator."""
from contextlib import redirect_stdout
import ctypes as ct
import io
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

SDK = Path(__file__).resolve().parents[1] / "src/AltirraSDL/AltirraBridge/sdk"
sys.path.insert(0, str(SDK / "python"))
from altirra_bridge import AltirraBridge, BridgeError, BridgeTimeoutError
from altirra_bridge.cli_macro import main as macro_main


class DeadlineTests(unittest.TestCase):
    def setUp(self):
        self.listener = socket.socket()
        self.addCleanup(self.listener.close)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen()
        self.listener.settimeout(3)
        self.address = "tcp:127.0.0.1:%d" % self.listener.getsockname()[1]

    def reconnect(self, connect):
        connect()
        server, _ = self.listener.accept()
        self.addCleanup(server.close)
        server.settimeout(2)
        return server

    def trickle(self, server):
        # Each read individually takes far less than the timeout (200ms).
        # Only a shared deadline prevents this response from succeeding.
        def feed():
            try:
                for byte in b'{"ok":true,"stale":true}\n':
                    server.sendall(bytes([byte]))
                    time.sleep(0.03)
            except OSError:
                pass  # The expected timeout closes the socket.
        thread = threading.Thread(target=feed, daemon=True)
        thread.start()
        self.addCleanup(thread.join, 2)

    def test_partial_reply_does_not_extend_deadline_or_get_replayed(self):
        bridge = AltirraBridge(timeout=0.2)
        self.addCleanup(bridge.close)
        connect = lambda: bridge.connect(self.address)
        server = self.reconnect(connect)
        self.trickle(server)
        with self.assertRaises(BridgeTimeoutError):
            bridge.frame(7)
        with self.assertRaisesRegex(BridgeError, "not connected"):
            bridge.ping()
        self.assertEqual(server.recv(100), b"FRAME 7\n")
        bridge.timeout = None
        server = self.reconnect(connect)
        server.sendall(b'{"ok":true,"new":true}\n')
        self.assertTrue(bridge.ping()["new"])
        self.assertEqual(server.recv(100), b"PING\n")

    def test_truncated_or_malformed_reply_drops_connection(self):
        for data in (b'{"ok":', b'bad\n', b'[]\n', b'{"ok":true,"key":"\xff"}\n'):
            with self.subTest(data=data), AltirraBridge(timeout=1) as bridge:
                server = self.reconnect(lambda: bridge.connect(self.address))
                server.sendall(data)
                server.shutdown(socket.SHUT_WR)
                with self.assertRaises(BridgeError):
                    bridge.ping()
                with self.assertRaisesRegex(BridgeError, "not connected"):
                    bridge.ping()

    def test_macro_cli_compact_output_and_timeout_override(self):
        with tempfile.TemporaryDirectory() as td:
            macro = Path(td) / "run.json"
            macro.write_text('[{"run_until":{"frames":2,"memory":[[128,2]]}}]')
            args = ["altirra-macro", "--compact", "--timeout", "60", "token", str(macro)]
            output = io.StringIO()
            bridge = AltirraBridge()
            with patch.object(sys, "argv", args), redirect_stdout(output), \
                    patch.object(AltirraBridge, "from_token_file", return_value=bridge) as connect, \
                    patch.object(bridge, "_cmd_ok", return_value={"ok": True}) as send:
                self.assertEqual(macro_main(), 0)
            connect.assert_called_once_with("token", timeout=60)
            send.assert_called_once_with(
                "RUN_UNTIL frames=2 memory=$80:2 changed_only=1 history=0 cpu=1")
            self.assertEqual(output.getvalue(),
                             '{"ok":true,"steps_completed":1,"results":[{"step":"run_until","ok":true}]}\n')

    def test_pagination_requires_progress(self):
        bridge = AltirraBridge()
        with patch.object(bridge, "_cmd_ok", side_effect=[
            {"hits": ["$0001"], "has_more": True, "next_start": "$0002"},
            {"hits": ["$0002"], "has_more": False, "next_start": None},
        ]) as send:
            self.assertEqual(list(bridge.iter_memsearch("abab", limit=1)),
                             ["$0001", "$0002"])
            send.assert_called_with("MEMSEARCH abab start=$2 end=$10000 limit=1")
        with patch.object(bridge, "_cmd_ok", return_value={
                "hits": [], "has_more": True, "next_start": "$0000"}):
            with self.assertRaises(BridgeError):
                list(bridge.iter_memsearch(b"\x00"))

    @unittest.skipUnless(sys.platform != "win32" and shutil.which("cc"),
                         "requires a POSIX C compiler")
    def test_c_client_timeout_and_reconnect(self):
        with tempfile.TemporaryDirectory() as td:
            library = Path(td) / "bridge.so"
            subprocess.run(["cc", "-std=c99", "-shared", "-fPIC",
                            str(SDK / "c/altirra_bridge.c"), "-o", str(library)],
                           check=True)
            api = ct.CDLL(str(library))
            api.atb_create.restype = ct.c_void_p
            c = ct.c_void_p(api.atb_create())
            self.addCleanup(api.atb_close, c)
            self.assertEqual(api.atb_set_timeout_ms(c, 200), 0)

            def connect():
                self.assertEqual(api.atb_connect(c, self.address.encode()), 0)

            server = self.reconnect(connect)
            self.trickle(server)
            self.assertEqual(api.atb_frame(c, 7), -7)  # ATB_ERR_TIMEOUT
            self.assertEqual(api.atb_ping(c), -2)  # ATB_ERR_NETWORK
            self.assertEqual(server.recv(100), b"FRAME 7\n")
            server = self.reconnect(connect)
            server.sendall(b'{"ok":true,"has_more":true,"next_start":"$0081"}\n')
            cursor = ct.c_uint()
            self.assertEqual(api.atb_memsearch_page(
                c, b"\x00", ct.c_size_t(1), 0, 256, 1, ct.byref(cursor)), 0)
            self.assertEqual(cursor.value, 129)
            self.assertEqual(server.recv(100), b"MEMSEARCH 00 start=$0 end=$100 limit=1\n")


if __name__ == "__main__":
    unittest.main()
