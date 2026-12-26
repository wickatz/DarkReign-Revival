"""Serve this folder on this computer only, with the headers that threads need.

Usage: python3 serve.py [folder] [port]
"""
import functools
import http.server
import pathlib
import sys
import webbrowser


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                      ".js": "text/javascript", ".wasm": "application/wasm"}

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, *args):
        pass


folder = sys.argv[1] if len(sys.argv) > 1 else str(pathlib.Path(__file__).resolve().parent)
port = int(sys.argv[2]) if len(sys.argv) > 2 else 8123
server = http.server.ThreadingHTTPServer(("127.0.0.1", port), functools.partial(Handler, directory=folder))
address = f"http://127.0.0.1:{port}/"
print(f"Dark Reign is at {address}\nLeave this window open while you play. Press Ctrl+C to stop.")
if len(sys.argv) < 2:
    webbrowser.open(address)
try:
    server.serve_forever()
except KeyboardInterrupt:
    pass
