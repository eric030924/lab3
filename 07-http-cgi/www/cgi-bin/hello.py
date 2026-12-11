#!/usr/bin/env python3
"""CGI example: environment -> GET query or POST body -> UTF-8 response."""
import os
import sys
from urllib.parse import parse_qs

method = os.environ.get("REQUEST_METHOD", "GET")
if method == "POST":
    data = sys.stdin.buffer.read(int(os.environ.get("CONTENT_LENGTH", "0"))).decode("utf-8", errors="replace")
else:
    data = os.environ.get("QUERY_STRING", "")
name = parse_qs(data).get("name", ["guest"])[0]
print("Content-Type: text/plain; charset=utf-8\r\n\r\n", end="")
print(f"Hello, {name}!\nCGI method={method}\nreceived={data}")
