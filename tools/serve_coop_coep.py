#!/usr/bin/env python3
"""Dev server for the smaug_wasm demo.

PROXY_TO_PTHREAD needs SharedArrayBuffer, which browsers only expose to
cross-origin-isolated pages, so the demo must be served with:

    Cross-Origin-Opener-Policy: same-origin
    Cross-Origin-Embedder-Policy: require-corp

Usage: python3 tools/serve_coop_coep.py [build-wasm-dir] [port]
Then open http://localhost:8000/smaug_wasm.html
"""
import functools
import http.server
import sys


class COOPCOEPHandler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()


if __name__ == "__main__":
    directory = sys.argv[1] if len(sys.argv) > 1 else "."
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
    handler = functools.partial(COOPCOEPHandler, directory=directory)
    http.server.ThreadingHTTPServer(("0.0.0.0", port), handler).serve_forever()
