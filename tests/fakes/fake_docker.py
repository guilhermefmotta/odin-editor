#!/usr/bin/env python3
# A fake `docker` for the remote tests and screenshots (docs/remote.md, phase 3): a few containers
# of a compose project "acme" and one alone, as `docker ps -a --format {{json .}}` lists them;
# `stats --no-stream`, `logs`, `inspect`, `start` / `stop` / `restart` / `rm` (logged), `events`
# (waits, prints nothing) and `compose ... ps / config / up / logs / events`. Every call is
# appended to ~/.fake-docker.log. No daemon, no network.
import json
import os
import sys
import time

LOG = os.path.expanduser("~/.fake-docker.log")
with open(LOG, "a") as f:
    f.write(" ".join(sys.argv[1:]) + "\n")

PROJECT_DIR = os.environ.get("FAKE_DOCKER_PROJECT", os.path.expanduser("~/acme"))
LABELS = "com.docker.compose.project=acme,com.docker.compose.service={svc},com.docker.compose.project.working_dir=" + PROJECT_DIR

CONTAINERS = [
    {"ID": "a1b2c3d4e5f6", "Names": "acme-api-1", "Image": "acme/api:dev", "State": "running",
     "Status": "Up 12 minutes (healthy)", "RunningFor": "12 minutes ago", "Ports": "0.0.0.0:8080->8080/tcp",
     "Labels": LABELS.format(svc="api")},
    {"ID": "b2c3d4e5f6a1", "Names": "acme-db-1", "Image": "postgres:16", "State": "running",
     "Status": "Up 12 minutes", "RunningFor": "12 minutes ago", "Ports": "5432/tcp",
     "Labels": LABELS.format(svc="db")},
    {"ID": "c3d4e5f6a1b2", "Names": "acme-worker-1", "Image": "acme/worker:dev", "State": "exited",
     "Status": "Exited (1) 3 minutes ago", "RunningFor": "20 minutes ago", "Ports": "",
     "Labels": LABELS.format(svc="worker")},
    {"ID": "d4e5f6a1b2c3", "Names": "cache", "Image": "redis:7", "State": "running",
     "Status": "Up 2 hours", "RunningFor": "2 hours ago", "Ports": "6379/tcp", "Labels": ""},
]

args = sys.argv[1:]
if not args:
    sys.exit(0)
cmd = args[0]
if cmd == "ps":
    for c in CONTAINERS:
        print(json.dumps(c))
elif cmd == "stats":
    for c, cpu, mem in zip(CONTAINERS, ["2.31%", "0.45%", "0.00%", "0.12%"], ["84.2MiB / 7.6GiB", "31.0MiB / 7.6GiB", "0B / 0B", "6.1MiB / 7.6GiB"]):
        if c["State"] == "running":
            print(json.dumps({"ID": c["ID"], "Name": c["Names"], "CPUPerc": cpu, "MemUsage": mem, "MemPerc": "1.08%"}))
elif cmd == "logs":
    name = args[-1]
    name = next((c["Names"] for c in CONTAINERS if c["ID"] == name), name)  # by id too
    lines = {
        "acme-api-1": ["2026-11-30T10:00:01.000Z api listening on :8080", "2026-11-30T10:00:02.000Z GET /health 200 1ms",
                       "2026-11-30T10:01:10.000Z GET /api/items 200 12ms"],
        "acme-worker-1": ["2026-11-30T10:02:00.000Z worker started", "2026-11-30T10:02:01.000Z panic: connection refused",
                          "2026-11-30T10:02:01.000Z goroutine 1 [running]:", "2026-11-30T10:02:01.000Z main.main()",
                          "2026-11-30T10:02:01.000Z \t/app/cmd/worker/main.go:42 +0x1d"],
    }.get(name, ["2026-11-30T10:00:00.000Z ready"])
    for l in lines:
        print(l if "--timestamps" in args else l.split(" ", 1)[1])
    sys.stdout.flush()
    if "-f" in args:
        while True:
            time.sleep(3600)
elif cmd == "inspect":
    print(json.dumps([{"Id": args[-1], "Mounts": [{"Type": "bind", "Source": PROJECT_DIR, "Destination": "/app"}]}]))
elif cmd == "events":
    sys.stdout.flush()
    while True:
        time.sleep(3600)
elif cmd in ("start", "stop", "restart", "rm"):
    print(args[-1])
elif cmd == "compose":
    rest = [a for a in args[1:]]
    verb = next((a for a in rest if a in ("ps", "config", "up", "logs", "events", "stop", "restart")), "")
    if verb == "ps":
        for c in CONTAINERS[:3]:
            svc = c["Labels"].split("service=")[1].split(",")[0]
            print(json.dumps({"Service": svc, "State": c["State"], "Health": "healthy" if "healthy" in c["Status"] else "",
                              "ExitCode": 1 if c["State"] == "exited" else 0, "Publishers": []}))
    elif verb == "events":
        while True:
            time.sleep(3600)
    elif verb == "logs":
        print("api-1  | api listening on :8080")
        if "-f" in rest:
            sys.stdout.flush()
            while True:
                time.sleep(3600)
    elif verb == "config":
        sys.exit(1)  # read the YAML instead
else:
    print("docker: unknown command " + cmd, file=sys.stderr)
    sys.exit(1)
