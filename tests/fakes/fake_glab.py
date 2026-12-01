#!/usr/bin/env python3
"""A fake `glab` for the remote-development tests and screenshots (docs/remote.md, phase 2): it
answers `glab api <endpoint>` with canned GitLab answers for the project acme/acme on
gitlab.example.com (pipelines, jobs, merge requests, the user) and records every call in
$HOME/.fake-glab.log. Nothing here talks to a network."""
import json, os, re, sys, time

args = sys.argv[1:]
with open(os.path.join(os.environ.get("HOME", "/tmp"), ".fake-glab.log"), "a") as f:
    f.write(" ".join(args) + "\n")

now = time.time()


def iso(seconds_ago):
    return time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime(now - seconds_ago))


user = {"id": 7, "username": "alice", "name": "Alice Example", "avatar_url": "", "web_url": "https://gitlab.example.com/alice"}
base = "https://gitlab.example.com/acme/acme"


def pipeline(pid, status, ref, ago, sha):
    return {"id": pid, "iid": pid - 1000, "project_id": 42, "status": status, "ref": ref, "sha": sha, "source": "push",
            "web_url": "%s/-/pipelines/%d" % (base, pid), "created_at": iso(ago), "updated_at": iso(ago - 60),
            "started_at": iso(ago - 5), "finished_at": None if status == "running" else iso(ago - 300), "duration": 295,
            "user": user}


pipelines = [pipeline(1104, "running", "main", 120, "a1b2c3d4"), pipeline(1103, "success", "main", 3600, "b2c3d4e5"),
             pipeline(1102, "failed", "feature/login", 7200, "c3d4e5f6"), pipeline(1101, "success", "main", 86400, "d4e5f6a7")]


def jobs(pid):
    status = next((p["status"] for p in pipelines if p["id"] == pid), "success")
    out = []
    for i, (stage, name) in enumerate([("build", "build"), ("test", "unit-tests"), ("test", "lint"), ("deploy", "deploy-staging")]):
        st = status if status != "running" else ("success" if i < 2 else "running" if i == 2 else "created")
        if status == "failed":
            st = "failed" if name == "unit-tests" else ("success" if i == 0 else "skipped" if i == 3 else "success")
        out.append({"id": pid * 10 + i, "name": name, "stage": stage, "status": st, "ref": "main", "allow_failure": False,
                    "web_url": "%s/-/jobs/%d" % (base, pid * 10 + i), "created_at": iso(100), "started_at": iso(90),
                    "finished_at": None if st in ("running", "created") else iso(30), "duration": 60.0, "pipeline": {"id": pid}})
    return out


mrs = [{"id": 501, "iid": 12, "project_id": 42, "title": "feat(login): remember the last user", "state": "opened", "draft": False,
        "source_branch": "feature/login", "target_branch": "main", "author": user, "web_url": base + "/-/merge_requests/12",
        "created_at": iso(7200), "updated_at": iso(600), "references": {"full": "acme/acme!12"}, "user_notes_count": 2,
        "head_pipeline": pipelines[2], "reviewers": [], "assignees": [user], "labels": ["backend"]}]

if args and args[0] == "api":
    rest = [a for a in args[1:] if not a.startswith("--hostname")]
    if "--hostname" in args[1:]:
        i = args.index("--hostname")
        rest = [a for j, a in enumerate(args[1:], 1) if j not in (i, i + 1)]
    endpoint = rest[0] if rest else ""
    path = endpoint.split("?")[0]
    if path == "graphql":
        titles = {1104: "feat(login): remember the last user", 1103: "fix(api): retry on 503", 1102: "feat(login): first form",
                  1101: "chore: update the runners"}
        nodes = []
        for p in pipelines:
            js = jobs(p["id"])
            stages = []
            for name in ("build", "test", "deploy"):
                st = [j["status"] for j in js if j["stage"] == name]
                group = "failed" if "failed" in st else "running" if "running" in st else "created" if all(x in ("created", "skipped") for x in st) else "success"
                stages.append({"name": name, "detailedStatus": {"group": group}})
            nodes.append({"id": "gid://gitlab/Ci::Pipeline/%d" % p["id"], "iid": str(p["iid"]), "status": p["status"].upper(), "ref": p["ref"],
                          "sha": p["sha"], "source": "push", "createdAt": p["created_at"], "startedAt": p["started_at"],
                          "finishedAt": p["finished_at"], "duration": None if p["status"] == "running" else p["duration"],
                          "path": "/acme/acme/-/pipelines/%d" % p["id"], "detailedStatus": {"group": p["status"]},
                          "user": {"username": "alice", "name": "Alice Example"}, "commit": {"title": titles[p["id"]]},
                          "stages": {"nodes": stages}, "downstream": {"nodes": []}})
        print(json.dumps({"data": {"project": {"pipelines": {"pageInfo": {"endCursor": None, "hasNextPage": False}, "nodes": nodes},
                                               "mergeRequest": {"pipelines": {"nodes": nodes[2:3]}}}}}))
    elif path == "user":
        print(json.dumps(user))
    elif re.search(r"pipelines/(\d+)/jobs$", path):
        print(json.dumps(jobs(int(re.search(r"pipelines/(\d+)/jobs$", path).group(1)))))
    elif re.search(r"pipelines/(\d+)/bridges$", path):
        print("[]")
    elif re.search(r"pipelines/(\d+)$", path):
        pid = int(re.search(r"pipelines/(\d+)$", path).group(1))
        print(json.dumps(next((p for p in pipelines if p["id"] == pid), pipelines[0])))
    elif path.endswith("/pipelines"):
        print(json.dumps(pipelines))
    elif "merge_requests" in path:
        print(json.dumps(mrs))
    elif re.search(r"jobs/(\d+)/trace$", path):
        print("$ make test\nok   acme/math 0.01s\n--- FAIL: TestLogin (0.00s)\n    login_test.go:12: expected alice\nFAIL")
    else:
        print("[]")
    sys.exit(0)
if args[:2] == ["auth", "status"]:
    print("gitlab.example.com: Logged in as alice", file=sys.stderr)
    sys.exit(0)
print("fake glab: %s" % " ".join(args))
