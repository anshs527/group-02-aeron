"""Verify that the private data path delivers a UDP burst out of order."""

import socket
import sys
import time


def main():
    role, local_ip, peer_ip = sys.argv[1:]
    port = 18005
    sent = list(range(8))

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((local_ip, port))
        if role == "exchange":
            sock.settimeout(10)
            request, sender = sock.recvfrom(32)
            if request != b"reorder" or sender != (peer_ip, port):
                raise SystemExit("Unexpected reorder probe request")
            for sequence in sent:
                sock.sendto(bytes([sequence]), sender)
            return

        deadline = time.monotonic() + 10
        sock.connect((peer_ip, port))
        sock.settimeout(0.25)
        while time.monotonic() < deadline:
            sock.send(b"reorder")
            try:
                received = [sock.recv(1)[0]]
                break
            except (TimeoutError, ConnectionRefusedError):
                continue
        else:
            raise SystemExit("Reorder probe timed out")

        sock.settimeout(1)
        received.extend(sock.recv(1)[0] for _ in sent[1:])
        if sorted(received) != sent or received == sent:
            raise SystemExit(f"Expected reordered delivery, received {received}")
        print(f"Reorder probe passed: sent={sent} received={received}")


if __name__ == "__main__":
    main()
