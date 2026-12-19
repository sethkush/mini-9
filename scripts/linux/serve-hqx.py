#!/usr/bin/env python3
"""Serve this directory with BinHex files labelled as BinHex, so that Internet
Explorer on Mac OS 9 hands them to StuffIt Expander. Started by
scripts/hw.sh serve.   serve-hqx.py BIND-ADDRESS PORT"""
import http.server, sys

class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                      ".hqx": "application/mac-binhex40"}

http.server.ThreadingHTTPServer((sys.argv[1], int(sys.argv[2])), Handler).serve_forever()
