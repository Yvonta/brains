#!/usr/bin/env python3
"""Fixture builder for the Brains step-5 suite (resident
life): the REAL Yvonta API on a REAL MariaDB, like step
3's and step 4's fixtures - but the clone is RESIDENT
(clonecreate with resident=1, the flag design v1 section
9.1 scopes the day rhythm to), and the world's map is
step 4's version-2 geometry from the start: the clone
spawn stands in the KITCHEN (his rest place - home is
where the world puts him), the default spawn beside it,
the door between kitchen and living room open, so the
wind-down walk home and the morning drift to the living
room are both real walks on the real stack.

Modes (prepare is step 3's, reused as-is):

  fixtures <workdir> <apiport>
      The maintainer (1000 credits), resident clone
      "Kloon Karel", a second clone row "Kloon Sjaan"
      (never run as a brain here - her userid lets the
      suite join a CLONE participant by hand, the one
      arrival that does not wake a sleeping resident),
      humans "Henk Human" and "Bep", one world with the
      kitchen-spawn map published, memberships and home
      worlds set. Writes <workdir>/fixtures.json.

    python3 tests/step5fixtures.py prepare <workdir>
    python3 tests/step5fixtures.py fixtures <workdir> <apiport>

Standard library only (plus the mariadb client binary).
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import step3fixtures as base
import step4fixtures as rich

API = base.API
API_DBUSER = base.API_DBUSER
API_DBPASS = base.API_DBPASS
sql = base.sql
Api = base.Api
bootstrap = base.bootstrap
publish = rich.publish
GEOMETRY = rich.GEOMETRY4B   # kitchen spawns, door open


def fixtures(workdir, apiport):
    conf = os.path.join(workdir, "yvontaapi.conf")
    out = {"memoryuser": base.MEMORY_USER, "memorypass": base.MEMORY_PASS,
           "memorykey": base.MEMORY_KEY, "wrongkey": base.WRONG_KEY}

    stamp = f"{int(time.time())}-{os.getpid()}"
    email = f"step5-{stamp}@example.com"
    password = "test-password-0123"
    bout = bootstrap(API, conf, "--create-maintainer", email, password,
                     "Beheerder Stap5")
    maintainerid = int(bout.split("users.id=")[1].split()[0])
    bout = bootstrap(API, conf, "--create-apitoken", email, "brainsstep5")
    apikey = bout.split("apitoken=")[1].split()[0]

    api = Api(apiport, apikey)
    api.call("login", {"email": email, "password": password}, cookie=True)

    karelid = int(api.call("clonecreate",
                           {"name": "Kloon Karel", "resident": 1}
                           )["clone"]["id"])
    kareltoken = api.call("useridissue", {"targetid": karelid},
                          cookie=True)["userid"]
    sjaanid = int(api.call("clonecreate",
                           {"name": "Kloon Sjaan", "resident": 1}
                           )["clone"]["id"])
    sjaantoken = api.call("useridissue", {"targetid": sjaanid},
                          cookie=True)["userid"]

    humans = {}
    for tag, name in (("henk", "Henk Human"), ("bep", "Bep")):
        humanemail = f"step5-{tag}-{stamp}@example.com"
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
        "karel": {"cloneid": karelid, "clonetoken": kareltoken},
        "sjaan": {"cloneid": sjaanid, "clonetoken": sjaantoken},
        "henk": humans["henk"], "bep": humans["bep"],
    })

    sql("INSERT INTO worlds (ownerid, name, public) VALUES "
        f"({maintainerid}, 'Stap5 Wereld', 1)",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    worldid = int(sql("SELECT id FROM worlds ORDER BY id DESC LIMIT 1",
                      user=API_DBUSER, password=API_DBPASS,
                      host="127.0.0.1", db="yvontaapi").splitlines()[1])
    publish(worldid, maintainerid, 1, GEOMETRY)
    sql(f"UPDATE users SET balancecredits = 1000 WHERE id = {maintainerid};",
        user=API_DBUSER, password=API_DBPASS, host="127.0.0.1", db="yvontaapi")
    ids = [karelid, sjaanid, humans["henk"]["humanid"],
           humans["bep"]["humanid"]]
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
        base.prepare(sys.argv[2])
    elif mode == "fixtures":
        fixtures(sys.argv[2], int(sys.argv[3]))
    else:
        print(__doc__)
        sys.exit(2)
