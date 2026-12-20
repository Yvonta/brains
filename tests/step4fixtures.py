#!/usr/bin/env python3
"""Fixture builder for the Brains step-4 suite: the REAL
Yvonta API on a REAL MariaDB, like step 3's fixtures -
but ONE rich maintainer with TWO clones and TWO humans,
and a map whose default spawn stands inside the living
room (the step-3 map spawns everyone outdoors, where
clone-to-clone chatter may not happen by design).

Two modes beyond step 3's prepare (reused as-is):

  fixtures <workdir> <apiport>
      The maintainer (1000 credits), clones "Kloon Karel"
      and "Kloon Sjaan", humans "Henk Human" and "Bep",
      one world with the living-room-spawn map published,
      memberships and home worlds set. Writes
      <workdir>/fixtures.json.

  map2 <workdir>
      Publishes version 2 of the world's map: the same
      rooms, but the default spawn now stands in the
      kitchen and the door between the rooms stands open.
      A clone that (re)joins after this lands in the
      kitchen, in the same reality, hearing the living
      room through the open door - the different-rooms
      case of the chatter rule, reachable on the real
      stack only by moving the spawn, because a brain
      never translates its clone. Existing mapversions
      rows are left standing; the new version becomes the
      published one the API serves (and Axon re-fetches
      when a resolve reports the new hash).

    python3 tests/step4fixtures.py prepare <workdir>
    python3 tests/step4fixtures.py fixtures <workdir> <apiport>
    python3 tests/step4fixtures.py map2 <workdir>

Standard library only (plus the mariadb client binary).
"""
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import step3fixtures as base
from fakeapi import GEOMETRY

API = base.API
API_DBUSER = base.API_DBUSER
API_DBPASS = base.API_DBPASS
sql = base.sql
Api = base.Api
bootstrap = base.bootstrap

# The step-1 fixture world with the spawns moved into
# the living room: the API's userresolve hands everyone
# the map's default spawn, so the spawn decides where
# the whole company starts - and chatter needs the
# living room.
GEOMETRY4 = json.loads(json.dumps(GEOMETRY))
GEOMETRY4["spawns"] = [
    {"key": "entry", "kind": "default", "x": -5, "y": 0, "z": 0,
     "heading": 1.5708, "floor": "ground"},
    {"key": "clonehome", "kind": "clone", "x": -5, "y": 0, "z": 0,
     "heading": 1.5708, "floor": "ground"},
]

# Version 2: the default spawn in the kitchen, the door
# open - same rooms, same walls.
GEOMETRY4B = json.loads(json.dumps(GEOMETRY4))
GEOMETRY4B["spawns"] = [
    {"key": "entry", "kind": "default", "x": 5, "y": 0, "z": 0,
     "heading": 1.5708, "floor": "ground"},
    {"key": "clonehome", "kind": "clone", "x": 5, "y": 0, "z": 0,
     "heading": 1.5708, "floor": "ground"},
]
GEOMETRY4B["doors"] = [
    {"key": "d1", "x": 0, "z": 0, "width": 2, "rooma": "living",
     "roomb": "kitchen", "floor": "ground", "defaultopen": True,
     "audioleak": 1, "passable": True},
]


def publish(worldid, maintainerid, version, geometry):
    text = json.dumps(geometry, separators=(",", ":"), sort_keys=True)
    geo_hash = hashlib.sha256(text.encode()).hexdigest()
    esc = text.replace("'", "''")
    sql(f"UPDATE mapversions SET status = 'archived' WHERE worldid = {worldid} "
        f"AND status = 'published';"
        f"INSERT INTO mapversions (worldid, version, status, geometry, "
        f"geometryhash, createdby, publishedat) VALUES ({worldid}, {version}, "
        f"'published', '{esc}', UNHEX('{geo_hash}'), {maintainerid}, NOW());",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")


def fixtures(workdir, apiport):
    conf = os.path.join(workdir, "yvontaapi.conf")
    out = {"memoryuser": base.MEMORY_USER, "memorypass": base.MEMORY_PASS,
           "memorykey": base.MEMORY_KEY, "wrongkey": base.WRONG_KEY}

    stamp = f"{int(time.time())}-{os.getpid()}"
    email = f"step4-{stamp}@example.com"
    password = "test-password-0123"
    bout = bootstrap(API, conf, "--create-maintainer", email, password,
                     "Beheerder Stap4")
    maintainerid = int(bout.split("users.id=")[1].split()[0])
    bout = bootstrap(API, conf, "--create-apitoken", email, "brainsstep4")
    apikey = bout.split("apitoken=")[1].split()[0]

    api = Api(apiport, apikey)
    api.call("login", {"email": email, "password": password}, cookie=True)

    clones = {}
    for tag, name in (("karel", "Kloon Karel"), ("sjaan", "Kloon Sjaan")):
        cloneid = int(api.call("clonecreate", {"name": name})["clone"]["id"])
        token = api.call("useridissue", {"targetid": cloneid},
                         cookie=True)["userid"]
        clones[tag] = {"cloneid": cloneid, "clonetoken": token}

    humans = {}
    for tag, name in (("henk", "Henk Human"), ("bep", "Bep")):
        humanemail = f"step4-{tag}-{stamp}@example.com"
        humanid = int(api.call("register", {"email": humanemail,
                                            "password": password,
                                            "name": name})["userid"])
        humanapi = Api(apiport, apikey)
        humanapi.call("login", {"email": humanemail, "password": password},
                      cookie=True)
        token = humanapi.call("useridissue", {"targetid": humanid},
                              cookie=True)["userid"]
        humans[tag] = {"humanid": humanid, "humantoken": token}

    out.update({
        "maintainerid": maintainerid, "email": email, "password": password,
        "apikey": apikey,
        "karel": clones["karel"], "sjaan": clones["sjaan"],
        "henk": humans["henk"], "bep": humans["bep"],
    })

    sql("INSERT INTO worlds (ownerid, name, public) VALUES "
        f"({maintainerid}, 'Stap4 Wereld', 1)",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    worldid = int(sql("SELECT id FROM worlds ORDER BY id DESC LIMIT 1",
                      user=API_DBUSER, password=API_DBPASS,
                      host="127.0.0.1", db="yvontaapi").splitlines()[1])
    publish(worldid, maintainerid, 1, GEOMETRY4)
    sql(f"UPDATE users SET balancecredits = 1000 WHERE id = {maintainerid};",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    ids = [clones["karel"]["cloneid"], clones["sjaan"]["cloneid"],
           humans["henk"]["humanid"], humans["bep"]["humanid"]]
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


def map2(workdir):
    with open(os.path.join(workdir, "fixtures.json")) as f:
        fixtures_data = json.load(f)
    publish(fixtures_data["worldid"], fixtures_data["maintainerid"], 2,
            GEOMETRY4B)
    print("map version 2 published (kitchen spawn, door open)", flush=True)


if __name__ == "__main__":
    mode = sys.argv[1]
    if mode == "prepare":
        base.prepare(sys.argv[2])
    elif mode == "fixtures":
        fixtures(sys.argv[2], int(sys.argv[3]))
    elif mode == "map2":
        map2(sys.argv[2])
    else:
        print(__doc__)
        sys.exit(2)
