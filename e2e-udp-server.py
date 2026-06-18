import socket, sys
port = int(sys.argv[1])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(('10.0.2.2', port))
s.settimeout(4)
try:
    d, a = s.recvfrom(1024)
    s.sendto(b'UDP-OK', a)
except:
    pass
s.close()
