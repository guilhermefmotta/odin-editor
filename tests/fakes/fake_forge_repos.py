#!/usr/bin/env python3
"""A fake `gh` / `glab` for "Clone a repository…" (src/git/clone, tests/unit_clone.cpp and the clone
sheet's screenshots): it answers the repository lists with canned repositories of an imaginary user
(gh api user/repos, gh search repos --json, glab api projects?membership=true) and `repo clone` by
cloning $FAKE_CLONE_SOURCE/<name>.git (a local bare repository) with git. Which program it is comes
from its file name. Every call is appended to $FAKE_FORGE_LOG when set. Nothing reaches a network."""
import json, os, subprocess, sys, time
from urllib.parse import urlparse, parse_qs

prog = os.path.basename(sys.argv[0])
args = sys.argv[1:]
if os.environ.get("FAKE_FORGE_LOG"):
    with open(os.environ["FAKE_FORGE_LOG"], "a") as f:
        f.write(prog + " " + " ".join(args) + "\n")

now = time.time()


def iso(seconds_ago):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now - seconds_ago))


# (owner, name, description, private, seconds since the last push, default branch)
REPOS = [
    ("alice", "dotfiles", "My shell, editor and git configuration", False, 86400 * 9, "main"),
    ("acme", "billing-service", "Invoices, payments and the monthly statements", True, 600, "main"),
    ("acme", "web-app", "The customer-facing web application (React)", True, 3600 * 3, "develop"),
    ("acme", "infra", "Terraform and Helm charts for every environment", True, 86400 * 2, "main"),
    ("alice", "advent-of-code", "Puzzles, in Rust", False, 86400 * 40, "main"),
    ("acme-labs", "vector-search", "Experiments with embeddings and ANN indexes", False, 86400 * 5, "main"),
    ("acme", "mobile", "iOS and Android apps (Kotlin Multiplatform)", True, 3600 * 30, "main"),
    ("alice", "notes", "", True, 86400 * 100, "master"),
]


def gh_rest(host):
    return [{"full_name": "%s/%s" % (o, n), "name": n, "owner": {"login": o}, "description": d or None, "private": p, "fork": False,
             "archived": False, "pushed_at": iso(ago), "ssh_url": "git@%s:%s/%s.git" % (host, o, n),
             "clone_url": "https://%s/%s/%s.git" % (host, o, n), "html_url": "https://%s/%s/%s" % (host, o, n), "default_branch": b}
            for (o, n, d, p, ago, b) in REPOS]


def gl_rest(host, search):
    out = []
    for i, (o, n, d, p, ago, b) in enumerate(REPOS):
        if search and search.lower() not in (o + "/" + n + " " + d).lower():
            continue
        out.append({"id": 100 + i, "path": n, "name": n, "path_with_namespace": "%s/%s" % (o, n), "namespace": {"full_path": o},
                    "description": d, "visibility": "private" if p else "public", "last_activity_at": iso(ago),
                    "ssh_url_to_repo": "git@%s:%s/%s.git" % (host, o, n), "http_url_to_repo": "https://%s/%s/%s.git" % (host, o, n),
                    "default_branch": b, "archived": False})
    return out


def clone(full, dest, git_flags):
    source = os.environ.get("FAKE_CLONE_SOURCE", "")
    name = full.rstrip("/").split("/")[-1]
    if not source or not os.path.isdir(os.path.join(source, name + ".git")):
        sys.stderr.write("GraphQL: Could not resolve to a Repository with the name '%s'. (repository)\n" % full)
        sys.exit(1)
    url = "file://" + os.path.join(source, name + ".git")
    # FAKE_CLONE_SLOW=<seconds>: git's progress shown slowly first (the progress screenshots)
    slow = float(os.environ.get("FAKE_CLONE_SLOW", "0") or 0)
    if slow > 0:
        sys.stderr.write("Cloning into '%s'...\nremote: Enumerating objects: 48211, done.\n" % os.path.basename(dest))
        sys.stderr.write("remote: Counting objects: 100% (912/912), done.\nremote: Compressing objects: 100% (377/377), done.\n")
        steps = 60
        for i in range(steps + 1):
            n = 48211 * i // steps
            mib = 182.4 * i / steps
            sys.stderr.write("Receiving objects: %3d%% (%d/48211), %.2f MiB | 11.84 MiB/s\r" % (100 * i // steps, n, mib))
            sys.stderr.flush()
            time.sleep(slow / steps)
        sys.stderr.write("Receiving objects: 100%% (48211/48211), 182.40 MiB | 11.84 MiB/s, done.\n")
    sys.exit(subprocess.call(["git", "-c", "protocol.file.allow=always", "clone"] + git_flags + ["--", url, dest]))


def strip_hostname(a):
    if "--hostname" in a:
        i = a.index("--hostname")
        return a[i + 1], a[:i] + a[i + 2:]
    return None, a


if args[:2] == ["repo", "clone"]:
    rest = args[2:]
    flags = rest[rest.index("--") + 1:] if "--" in rest else []
    pos = rest[:rest.index("--")] if "--" in rest else rest
    clone(pos[0], pos[1] if len(pos) > 1 else pos[0].split("/")[-1], flags)

if prog.startswith("gh"):
    host, rest = strip_hostname(args)
    if rest[:1] == ["api"] and rest[1].startswith("repos/") and "/branches" in rest[1]:
        full = rest[1][6:rest[1].index("/branches")]
        b = next((r[5] for r in REPOS if "%s/%s" % (r[0], r[1]) == full), "main")
        print(json.dumps([{"name": n} for n in sorted({b, "feature/login", "release/2.4"})]))
        sys.exit(0)
    if rest[:1] == ["api"] and rest[1].startswith("user/repos"):
        print(json.dumps(gh_rest(host or "github.com")))
        sys.exit(0)
    if rest[:2] == ["search", "repos"]:
        query = rest[2].lower()
        owner = rest[rest.index("--owner") + 1] if "--owner" in rest else ""
        out = [{"fullName": "%s/%s" % (o, n), "name": n, "owner": {"login": o}, "description": d, "isPrivate": p, "isFork": False,
                "isArchived": False, "updatedAt": iso(ago), "url": "https://github.com/%s/%s" % (o, n), "defaultBranch": b}
               for (o, n, d, p, ago, b) in REPOS if (not owner or o == owner) and query in (n + " " + d).lower()]
        print(json.dumps(out))
        sys.exit(0)
    if rest[:2] == ["auth", "status"]:
        sys.exit(0)
else:
    host, rest = strip_hostname(args)
    if rest[:1] == ["api"] and rest[1].startswith("projects/") and "/repository/branches" in rest[1]:
        print(json.dumps([{"name": "main", "default": True}, {"name": "feature/login", "default": False}]))
        sys.exit(0)
    if rest[:1] == ["api"] and rest[1].startswith("projects"):
        q = parse_qs(urlparse("x://h/" + rest[1]).query)
        print(json.dumps(gl_rest(host or "gitlab.com", q.get("search", [""])[0])))
        sys.exit(0)

sys.stderr.write("%s: unknown command %s\n" % (prog, " ".join(args)))
sys.exit(2)
