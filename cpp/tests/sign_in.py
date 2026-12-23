"""The administrator's password for the test scripts, from FS_PASSWORD (default: admin).

On a new installation, which only lets the administrator choose a password,
FS_PASSWORD becomes that password.
"""
import json
import os
import ssl
import sys
import urllib.error
import urllib.request

PASSWORD = os.environ.get("FS_PASSWORD", "admin")


def prepare(base):
    unchecked = ssl.create_default_context()  # The server usually has its own certificate
    unchecked.check_hostname = False
    unchecked.verify_mode = ssl.CERT_NONE

    def send(method, path, body, headers={}):
        request = urllib.request.Request(base + path, json.dumps(body).encode(),
                                         {"Content-Type": "application/json", **headers}, method=method)
        with urllib.request.urlopen(request, context=unchecked, timeout=20) as response:
            return json.load(response)

    session = send("POST", "/api/auth/login", {"username": "admin", "password": "admin"})
    if not session.get("password_change_required"):
        return
    if "FS_PASSWORD" not in os.environ:
        sys.exit("This server is new. Set FS_PASSWORD to the password that the administrator shall get.")
    send("PUT", "/api/profile/password", {"new_password": PASSWORD},
         {"X-FS-CSRF": session["csrf_token"], "Cookie": "fs_session=" + session["session_id"]})
