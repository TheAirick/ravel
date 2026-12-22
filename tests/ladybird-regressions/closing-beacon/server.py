#!/usr/bin/env python3
"""Server for the closing-beacon regression test (RAV-106).

    server.py PORT_FILE LOG [--fast]

Serves /opener, which opens /child in a window of its own, on another origin (127.0.0.2): tabs of one
origin share a page process, and the bug needs the last one to go. The child closes itself, and its
pagehide handler calls navigator.sendBeacon(). The beacon goes to a second port on which new connections take
about a second to be accepted: its accept queue is kept full until the child has said it is closing, so
the kernel drops the first SYN and the client sends it again one second later. That stands in for any
site that isn't already connected and isn't on this machine.

LOG gets one line per event: "child-loaded", "pagehide", "beacon". The server exits on SIGTERM.
"""
import os
import socket
import sys
import threading
import time

PAGE_HEAD = "<!doctype html><meta charset=utf-8>"


def main() -> None:
    port_file, log_path = sys.argv[1], sys.argv[2]
    slow = "--fast" not in sys.argv[3:]
    log = open(log_path, "a", buffering=1, encoding="utf-8")

    def note(event: str) -> None:
        log.write(f"{time.monotonic():.3f} {event}\n")

    pages = socket.create_server(("127.0.0.1", 0), backlog=64)
    child_pages = socket.create_server(("127.0.0.2", 0), backlog=64)
    beacons = socket.socket()
    beacons.bind(("127.0.0.1", 0))
    beacons.listen(0)
    beacons_port = beacons.getsockname()[1]
    fillers = []
    if slow:
        # A backlog of 0 holds one connection; the second one makes the kernel drop later SYNs.
        for _ in range(2):
            filler = socket.socket()
            filler.setblocking(False)
            filler.connect_ex(("127.0.0.1", beacons_port))
            fillers.append(filler)
    child = f"""{PAGE_HEAD}<title>child</title><script>
addEventListener('pagehide', () => {{
  navigator.sendBeacon('http://127.0.0.1:{beacons_port}/beacon', 'bye');
  const x = new XMLHttpRequest(); x.open('GET', '/pagehide', false); try {{ x.send(); }} catch (e) {{}}
}});
addEventListener('load', () => fetch('/child-loaded').then(() => setTimeout(() => close(), 300)));
</script>"""
    opener = f"""{PAGE_HEAD}<title>opener</title><script>
open('http://127.0.0.2:{child_pages.getsockname()[1]}/child', '_blank', 'noopener');
</script>"""

    def answer(conn: socket.socket) -> None:
        with conn:
            conn.settimeout(5)
            path = ""
            try:
                request = conn.recv(8192).decode("latin-1")
                path = request.split(" ")[1] if " " in request else ""
                if path == "/child-loaded":
                    note("child-loaded")
                if path == "/pagehide":
                    note("pagehide")
                body = {"/opener": opener, "/child": child}.get(path, "").encode()
                conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n"
                             + f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
            except OSError:
                pass
        if path == "/pagehide" and slow:
            # Let the beacon's resent SYN in: take the fillers off the queue.
            threading.Thread(target=take_beacons, daemon=True).start()

    def take_beacons() -> None:
        while True:
            conn, _ = beacons.accept()
            with conn:
                conn.settimeout(2 if conn.getpeername()[1] not in filler_ports else 0.01)
                try:
                    if conn.recv(8192).startswith(b"POST /beacon"):
                        note("beacon")
                        conn.sendall(b"HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n")
                except OSError:
                    pass

    filler_ports = {f.getsockname()[1] for f in fillers}
    if not slow:
        threading.Thread(target=take_beacons, daemon=True).start()
    with open(port_file + ".tmp", "w", encoding="ascii") as out:
        out.write(str(pages.getsockname()[1]))
    os.replace(port_file + ".tmp", port_file)

    def serve(listener: socket.socket) -> None:
        while True:
            conn, _ = listener.accept()
            threading.Thread(target=answer, args=(conn,), daemon=True).start()

    threading.Thread(target=serve, args=(child_pages,), daemon=True).start()
    serve(pages)


if __name__ == "__main__":
    main()
