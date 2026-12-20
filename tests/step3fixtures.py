#!/usr/bin/env python3
"""Fixture builder for the Brains step-3 suite: the REAL
Yvonta API on a REAL MariaDB.

Two modes:

  prepare <workdir>
      Loads the API schema into MariaDB (idempotent), makes
      the API's application user and the suite's memory user
      (rights on clone% databases only - the same grant the
      brains-stap3-setup.sh deliverable creates), and writes
      the API config into <workdir>/yvontaapi.conf. Uses the
      mariadb client as the local root over the unix socket.

  fixtures <workdir> <apiport>
      Against the running API: two maintainers via the API's
      own console bootstrap (--create-maintainer /
      --create-apitoken), each with a clone and a human, all
      userid tokens issued through the real API calls, one
      world with a published map (the step-1 fixture
      geometry, inserted as a published mapversions row -
      map authoring is the API's own surface, not Brains'),
      world membership and home worlds set, maintainer 1
      given 1000 credits, maintainer 2 left at 0. Writes
      <workdir>/fixtures.json for the suite.

The suite drops the clone databases and the API database
rows it made when it finishes; the users stay for the next
run (emails are unique per run).

    python3 tests/step3fixtures.py prepare <workdir>
    python3 tests/step3fixtures.py fixtures <workdir> <apiport>

Standard library only (plus the mariadb client binary).
"""
import hashlib
import http.client
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")
SCHEMA = os.path.expanduser("~/workspace/yvonta-api/schema/yvontaapi.sql")

API_DBUSER = "yvontaapi"
API_DBPASS = "apitest-pass-0123456789"
MEMORY_USER = "brainstest"
MEMORY_PASS = "memorytest-pass-0123456789"
MEMORY_KEY = "0123456789abcdef" * 4          # 64 hex chars
WRONG_KEY = "fedcba9876543210" * 4

sys.path.insert(0, HERE)
from fakeapi import GEOMETRY  # the step-1 fixture world


def sql(statement, user="root", password=None, host=None, db=None):
    argv = ["mariadb", "--batch", "--raw"]
    if host:
        argv += ["-h", host]
    argv += ["-u", user]
    if password:
        argv += [f"-p{password}"]
    if db:
        argv += [db]
    argv += ["-e", statement]
    out = subprocess.run(argv, capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"mariadb failed: {out.stderr.strip()}")
    return out.stdout


def prepare(workdir):
    os.makedirs(workdir, exist_ok=True)
    # the schema has no IF NOT EXISTS on its tables; the
    # suite owns this test database, so start it empty
    sql("DROP DATABASE IF EXISTS yvontaapi;")
    with open(SCHEMA) as f:
        schema = f.read()
    proc = subprocess.run(["mariadb", "-u", "root"], input=schema,
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"schema load failed: {proc.stderr.strip()}")
    sql(f"CREATE USER IF NOT EXISTS '{API_DBUSER}'@'127.0.0.1' "
        f"IDENTIFIED BY '{API_DBPASS}';"
        f"ALTER USER '{API_DBUSER}'@'127.0.0.1' IDENTIFIED BY '{API_DBPASS}';"
        f"GRANT SELECT, INSERT, UPDATE, DELETE ON yvontaapi.* "
        f"TO '{API_DBUSER}'@'127.0.0.1';"
        f"CREATE USER IF NOT EXISTS '{MEMORY_USER}'@'127.0.0.1' "
        f"IDENTIFIED BY '{MEMORY_PASS}';"
        f"ALTER USER '{MEMORY_USER}'@'127.0.0.1' IDENTIFIED BY '{MEMORY_PASS}';"
        f"GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, ALTER, INDEX "
        f"ON `clone%`.* TO '{MEMORY_USER}'@'127.0.0.1';"
        f"FLUSH PRIVILEGES;")
    conf = os.path.join(workdir, "yvontaapi.conf")
    with open(conf, "w") as f:
        f.write("port=0\n")  # replaced by the suite via env-free copy below
        f.write(f"dbhost=127.0.0.1\ndbport=3306\n")
        f.write(f"dbuser={API_DBUSER}\ndbpass={API_DBPASS}\ndbname=yvontaapi\ndbpool=4\n")
        f.write("mollietestmode=1\npublicbaseurl=http://127.0.0.1\n")
    print(f"prepared: schema loaded, users made, conf at {conf}", flush=True)


class Api:
    def __init__(self, port, apikey):
        self.port = port
        self.apikey = apikey
        self.cookie = None

    def call(self, method, params, cookie=False):
        # like a browser: once a session cookie exists it is
        # sent with every call (the cookie argument is kept
        # for readability at the login call sites)
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                           "params": params}).encode()
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        headers = {"Api-Token": self.apikey, "Content-Type": "application/json"}
        if self.cookie:
            headers["Cookie"] = self.cookie
        conn.request("POST", "/appapi/v2", body, headers)
        resp = conn.getresponse()
        raw = resp.read().decode()
        setcookie = resp.getheader("Set-Cookie")
        conn.close()
        if setcookie:
            self.cookie = setcookie.split(";")[0]
        data = json.loads(raw)
        result = data.get("result") or {}
        if result.get("code") != 0:
            raise RuntimeError(f"{method} -> code {result.get('code')}: "
                               f"{result.get('message')} (params {params})")
        return result.get("data") or {}


def bootstrap(binary, conf, *args):
    out = subprocess.run([binary, *args, "--config", conf],
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"bootstrap {args[0]} failed: {out.stderr.strip()}")
    return out.stdout


def fixtures(workdir, apiport):
    conf = os.path.join(workdir, "yvontaapi.conf")
    out = {"memoryuser": MEMORY_USER, "memorypass": MEMORY_PASS,
           "memorykey": MEMORY_KEY, "wrongkey": WRONG_KEY}

    for tag, balance in (("rijk", 1000), ("arm", 0)):
        email = f"step3-{tag}-{int(time.time())}-{os.getpid()}@example.com"
        password = "test-password-0123"
        bout = bootstrap(API, conf, "--create-maintainer", email, password,
                         f"Beheerder {tag}")
        maintainerid = int(bout.split("users.id=")[1].split()[0])
        bout = bootstrap(API, conf, "--create-apitoken", email, "brainsstep3")
        apikey = bout.split("apitoken=")[1].split()[0]

        api = Api(apiport, apikey)
        api.call("login", {"email": email, "password": password}, cookie=True)
        cloneid = int(api.call("clonecreate", {"name": "Kloon Karel"})["clone"]["id"])
        # NB: register auto-logs the new user in (its response
        # replaces the session cookie), so the clone's userid
        # is issued BEFORE registering the human.
        clonetoken = api.call("useridissue", {"targetid": cloneid}, cookie=True)["userid"]
        henkemail = f"step3-{tag}-henk-{int(time.time())}-{os.getpid()}@example.com"
        humanid = int(api.call("register", {"email": henkemail, "password": password,
                                            "name": "Henk Human"})["userid"])

        humanapi = Api(apiport, apikey)
        humanapi.call("login", {"email": henkemail, "password": password}, cookie=True)
        humantoken = humanapi.call("useridissue", {"targetid": humanid},
                                   cookie=True)["userid"]

        extra = {}
        if tag == "rijk":
            # a second human: the observer the suite steers by
            bepemail = f"step3-rijk-bep-{int(time.time())}-{os.getpid()}@example.com"
            bepid = int(api.call("register", {"email": bepemail, "password": password,
                                              "name": "Bep"})["userid"])
            bepapi = Api(apiport, apikey)
            bepapi.call("login", {"email": bepemail, "password": password}, cookie=True)
            extra = {"bepid": bepid,
                     "beptoken": bepapi.call("useridissue", {"targetid": bepid},
                                             cookie=True)["userid"]}

        out[tag] = {
            "maintainerid": maintainerid, "email": email, "password": password,
            "apikey": apikey, "cloneid": cloneid, "clonetoken": clonetoken,
            "humanid": humanid, "humantoken": humantoken, "balance": balance,
            **extra,
        }

    # one world, a published map, home worlds and memberships
    geometry = json.dumps(GEOMETRY, separators=(",", ":"), sort_keys=True)
    geo_hash = hashlib.sha256(geometry.encode()).hexdigest()
    rijk, arm = out["rijk"], out["arm"]
    statements = [
        "INSERT INTO worlds (ownerid, name, public) VALUES "
        f"({rijk['maintainerid']}, 'Stap3 Wereld', 1)",
    ]
    sql(";".join(statements) + ";", user=API_DBUSER, password=API_DBPASS,
        host="127.0.0.1", db="yvontaapi")
    worldid = int(sql("SELECT id FROM worlds ORDER BY id DESC LIMIT 1",
                      user=API_DBUSER, password=API_DBPASS,
                      host="127.0.0.1", db="yvontaapi").splitlines()[1])
    esc = geometry.replace("'", "''")
    sql(f"INSERT INTO mapversions (worldid, version, status, geometry, "
        f"geometryhash, createdby, publishedat) VALUES ({worldid}, 1, "
        f"'published', '{esc}', UNHEX('{geo_hash}'), {rijk['maintainerid']}, NOW());"
        f"UPDATE users SET balancecredits = 1000 WHERE id = {rijk['maintainerid']};",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    for entry in (rijk, arm):
        ids = [entry['cloneid'], entry['humanid']]
        if 'bepid' in entry:
            ids.append(entry['bepid'])
        members = ", ".join(f"({worldid}, {i}, 'member')" for i in ids)
        sql(f"UPDATE users SET worldid = {worldid} WHERE id IN "
            f"({', '.join(str(i) for i in ids)});"
            f"INSERT INTO worldmembers (worldid, userid, role) VALUES {members};",
            user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    out["worldid"] = worldid

    path = os.path.join(workdir, "fixtures.json")
    with open(path, "w") as f:
        json.dump(out, f, indent=1)
    print(f"fixtures written to {path} (world {worldid})", flush=True)


if __name__ == "__main__":
    mode = sys.argv[1]
    if mode == "prepare":
        prepare(sys.argv[2])
    elif mode == "fixtures":
        fixtures(sys.argv[2], int(sys.argv[3]))
    else:
        print(__doc__)
        sys.exit(2)
