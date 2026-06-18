import socket, sys
port = int(sys.argv[1])
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('10.0.2.2', port))
s.listen(1)
s.settimeout(4)
try:
    c, a = s.accept()
    c.recv(1024)
    c.sendall(b'TCP-OK')
    c.close()
except:
    pass
s.close()
