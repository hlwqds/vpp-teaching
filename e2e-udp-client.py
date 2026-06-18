import socket, sys
port = int(sys.argv[1])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(5)
s.sendto(b'hi', ('10.0.2.2', port))
try:
    d, a = s.recvfrom(1024)
    print(d.decode())
except:
    print('TIMEOUT')
s.close()
