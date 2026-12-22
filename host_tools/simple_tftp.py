#!/usr/bin/python3
import socket, struct, os

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind(("0.0.0.0", 69))
print("TFTP bereit auf /srv/tftp ...")

while True:
    data, addr = sock.recvfrom(1024)
    if data[:2] == b"\x00\x01":
        fname = data[2:].split(b"\x00")[0].decode()
        path = os.path.join("/srv/tftp", os.path.basename(fname))
        print(f"Sende {path} an {addr}...")
        if not os.path.exists(path):
            sock.sendto(b"\x00\x05\x00\x01File not found\x00", addr)
            continue
        with open(path, "rb") as f:
            block = 1
            while True:
                chunk = f.read(512)
                pkt = struct.pack("!HH", 3, block) + chunk
                sock.sendto(pkt, addr)
                ack, _ = sock.recvfrom(1024)
                if len(chunk) < 512:
                    break
                block = (block + 1) & 0xffff
        print("Fertig!")
