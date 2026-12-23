"""A small SFTP and SCP server for fetcher_engine_test.cpp. Needs paramiko.

    python3 ssh_server.py FOLDER KEY_FILE PORT

Serves FOLDER to user / "pass word". The key is created if it does not exist.
Prints the port, and logs sign-ins and the first position read from each opened
file to KEY_FILE.log. Files named slow* are sent slowly.
"""
import os
import shlex
import socket
import sys
import threading
import time

import paramiko

folder, key_file, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
if not os.path.exists(key_file):
    paramiko.ECDSAKey.generate().write_private_key_file(key_file)
key = paramiko.ECDSAKey(filename=key_file)


def log(text):
    with open(key_file + ".log", "a") as file:
        file.write(text + "\n")


def local(path):
    return os.path.join(folder, os.path.normpath("/" + path).lstrip("/"))


class Handle(paramiko.SFTPHandle):
    started = False

    def read(self, offset, length):
        if not self.started:
            self.started = True
            log(f"read {offset}")
        if self.slow:
            time.sleep(0.02)
        return super().read(offset, length)

    def stat(self):
        return paramiko.SFTPAttributes.from_stat(os.fstat(self.readfile.fileno()))


class Files(paramiko.SFTPServerInterface):
    def stat(self, path):
        try:
            return paramiko.SFTPAttributes.from_stat(os.stat(local(path)))
        except OSError as error:
            return paramiko.SFTPServer.convert_errno(error.errno)

    lstat = stat

    def open(self, path, flags, attributes):
        try:
            handle = Handle(flags)
            handle.readfile = open(local(path), "rb")
            handle.slow = os.path.basename(path).startswith("slow")
            return handle
        except OSError as error:
            return paramiko.SFTPServer.convert_errno(error.errno)


class Server(paramiko.ServerInterface):
    def get_allowed_auths(self, username):
        return "password"

    def check_auth_password(self, username, password):
        log("sign-in")
        good = (username, password) == ("user", "pass word")
        return paramiko.AUTH_SUCCESSFUL if good else paramiko.AUTH_FAILED

    def check_channel_request(self, kind, channel_id):
        return paramiko.OPEN_SUCCEEDED

    def check_channel_exec_request(self, channel, command):  # scp -f FILE
        threading.Thread(target=self.copy, args=(channel, shlex.split(command.decode())[-1]), daemon=True).start()
        return True

    def copy(self, channel, path):
        time.sleep(0.1)  # Until the request itself is answered
        channel.recv(1)
        try:
            with open(local(path), "rb") as file:
                data = file.read()
        except OSError:
            channel.sendall(b"\x01scp: no such file\n")
            channel.send_exit_status(1)
            channel.close()
            return
        log("read 0")
        channel.sendall(b"T1 0 1 0\n")
        channel.recv(1)
        channel.sendall(b"C0644 %d file\n" % len(data))
        channel.recv(1)
        channel.sendall(data + b"\0")
        channel.recv(1)
        channel.send_exit_status(0)
        channel.close()


def serve(connection):
    try:
        transport = paramiko.Transport(connection)
        transport.add_server_key(key)
        transport.set_subsystem_handler("sftp", paramiko.SFTPServer, Files)
        transport.start_server(server=Server())
        transport.join()
    except Exception:  # The other side may leave at any time
        connection.close()


listener = socket.create_server(("127.0.0.1", port))
print(listener.getsockname()[1], flush=True)
while True:
    threading.Thread(target=serve, args=(listener.accept()[0],), daemon=True).start()
