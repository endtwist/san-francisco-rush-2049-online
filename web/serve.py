#!/usr/bin/env python3
"""web/serve.py -- serve the web build (web/build) on localhost.

  web/serve.py [--port 8049] [--dir web/build] [--isolate]

A static server: .wasm as application/wasm, nothing cached (a rebuilt module is picked up on reload; the resources bundle is
cached by the page itself, in IndexedDB). The fiber build uses no SharedArrayBuffer, so it needs no cross-origin isolation;
--isolate sends the COOP / COEP headers anyway (what a pthread build or a SharedArrayBuffer ring would need).
"""
import argparse
import functools
import http.server
import os

HERE = os.path.dirname(os.path.abspath(__file__))


class Handler(http.server.SimpleHTTPRequestHandler):
    isolate = False
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, '.wasm': 'application/wasm', '.js': 'text/javascript',
                      '.data': 'application/octet-stream'}

    def end_headers(self):
        self.send_header('Cache-Control', 'no-store')
        if self.isolate:
            self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
            self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        super().end_headers()

    def log_message(self, fmt, *args):
        pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=8049)
    ap.add_argument('--dir', default=os.path.join(HERE, 'build'))
    ap.add_argument('--isolate', action='store_true')
    a = ap.parse_args()
    Handler.isolate = a.isolate
    server = http.server.ThreadingHTTPServer(('127.0.0.1', a.port), functools.partial(Handler, directory=a.dir))
    print(f'serving {a.dir} at http://localhost:{a.port}/', flush=True)
    server.serve_forever()


if __name__ == '__main__':
    main()
