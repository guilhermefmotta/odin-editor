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

# Dev Containers (phase 4): with FAKE_DOCKER_ROOT set, `run` / `build` / `start` / `stop` / `rm` /
# `ps --filter label=…` / `compose … up / down / stop` / `exec` keep their containers in
# $FAKE_DOCKER_ROOT/containers.json. A "container" is a folder, $FAKE_DOCKER_ROOT/<name>/home its
# HOME: `exec -i <c> sh -c <script>` runs the script there (the editor's bootstrap installs and
# starts its server as in a real one); the workspace bind mount is the same path (the tests name
# the folder itself as workspaceFolder). No daemon, no image, no isolation.
ROOT = os.environ.get("FAKE_DOCKER_ROOT")
STATE = os.path.join(ROOT, "containers.json") if ROOT else None


def load():
    try:
        with open(STATE) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save(state):
    with open(STATE, "w") as f:
        json.dump(state, f)


def option_values(argv, names):
    out, i = [], 0
    while i < len(argv):
        if argv[i] in names and i + 1 < len(argv):
            out.append(argv[i + 1])
            i += 2
        else:
            i += 1
    return out


def labels_match(c, filters):
    for f in filters:
        if f.startswith("label="):
            k, _, v = f[6:].partition("=")
            if c["labels"].get(k) != v:
                return False
    return True


def exec_in(state, argv):
    # exec [-i] [-t] [-u user] [-w dir] [-e K=V]... <container> argv...
    i, env, workdir, user = 1, {}, None, None
    while i < len(argv) and argv[i].startswith("-"):
        if argv[i] in ("-u", "--user"):
            user = argv[i + 1]; i += 2
        elif argv[i] in ("-w", "--workdir"):
            workdir = argv[i + 1]; i += 2
        elif argv[i] in ("-e", "--env"):
            k, _, v = argv[i + 1].partition("="); env[k] = v; i += 2
        else:
            i += 1
    name, command = argv[i], argv[i + 1:]
    c = state.get(name) or next((c for c in state.values() if c["id"] == name), None)
    if not c:
        print("Error response from daemon: No such container: " + name, file=sys.stderr)
        sys.exit(1)
    if c["state"] != "running":
        print("Error response from daemon: container %s is not running" % name, file=sys.stderr)
        sys.exit(1)
    home = os.path.join(ROOT, c["name"], "home")
    os.makedirs(home, exist_ok=True)
    full = dict(os.environ)
    full.update(c.get("env", {}))
    full.update(env)
    full["HOME"] = home
    full["FAKE_CONTAINER"] = c["name"]
    if user:
        full["USER"] = user
    for k in ("ODIN_IPC", "ODIN_SESSION", "CUSTOM_EDITOR_IPC", "CUSTOM_EDITOR_SESSION"):
        full.pop(k, None)
    os.chdir(workdir if workdir and os.path.isdir(workdir) else home)
    if not command:
        sys.exit(0)
    os.execvpe(command[0], command, full)


args = sys.argv[1:]
if not args:
    sys.exit(0)
cmd = args[0]
if ROOT and cmd in ("run", "build", "start", "stop", "rm", "exec") or (ROOT and cmd == "ps" and "--filter" in args) or (ROOT and cmd == "compose"):
    state = load()
    if cmd == "build":
        print("Successfully tagged " + option_values(args, ("-t",))[0])
    elif cmd == "run":
        name = option_values(args, ("--name",))[0]
        labels = dict(l.partition("=")[::2] for l in option_values(args, ("--label",)))
        env = dict(e.partition("=")[::2] for e in option_values(args, ("-e",)))
        cid = ("%012x" % (abs(hash(name)) % (16 ** 12)))
        state[name] = {"id": cid, "name": name, "state": "running", "labels": labels, "env": env,
                       "mounts": option_values(args, ("--mount",))}
        save(state)
        print(cid + "0" * 52)
    elif cmd in ("start", "stop", "rm"):
        name = args[-1]
        if name in state:
            if cmd == "rm":
                del state[name]
            else:
                state[name]["state"] = "running" if cmd == "start" else "exited"
            save(state)
        print(name)
    elif cmd == "ps":
        filters = option_values(args, ("--filter",))
        for c in state.values():
            if labels_match(c, filters):
                print("%s\t%s\t%s" % (c["id"], c["name"], c["state"]))
    elif cmd == "compose":
        project = option_values(args, ("-p",))[0]
        verb = next((a for a in args[1:] if a in ("up", "down", "stop")), "")
        services = []
        for f in option_values(args, ("-f",)):
            in_services = False
            for line in open(f):
                if line.startswith("services:"):
                    in_services = True
                elif in_services and line[:2] == "  " and line[2:3] not in (" ", "#") and line.strip().endswith(":"):
                    services.append(line.strip()[:-1])
                elif line.strip() and not line.startswith(" "):
                    in_services = False
        for svc in services:
            name = "%s-%s-1" % (project, svc)
            if verb == "up":
                state[name] = {"id": "%012x" % (abs(hash(name)) % (16 ** 12)), "name": name, "state": "running",
                               "labels": {"com.docker.compose.project": project, "com.docker.compose.service": svc}, "env": {}}
            elif verb == "down":
                state.pop(name, None)
            elif verb == "stop" and name in state:
                state[name]["state"] = "exited"
        save(state)
    elif cmd == "exec":
        exec_in(state, args)
    sys.exit(0)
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
