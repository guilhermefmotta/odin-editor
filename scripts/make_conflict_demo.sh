#!/bin/sh
# A demo repository with merge conflicts, to try the editor's resolver.
#   scripts/make_conflict_demo.sh [folder] [merge|rebase|cherry-pick|stash]
# Default: ./conflict-demo, a merge of `develop` into `feature/x` with conflicts in a Go file
# (3 hunks), a Java file (3 hunks), an add/add file and a modify/delete file.
set -e
dir=${1:-conflict-demo}
mode=${2:-merge}
rm -rf "$dir"; mkdir -p "$dir"; cd "$dir"
git init -q -b main
git config user.name demo; git config user.email demo@example.com
mkdir -p api src/main/java/demo
cat > api/handler.go <<'G'
package api

import "fmt"

func Greet(name string) string {
	return fmt.Sprintf("hello %s", name)
}

// Limit is how many requests one client may make.
// It is read once at start.
// Callers must not cache it.
// See docs/limits.md.
func Limit() int {
	return 10
}

// Mode picks the strategy.
// fast: no checks.
// safe: every check.
// It is logged at start.
func Mode() string {
	return "fast"
}
G
cat > src/main/java/demo/Service.java <<'J'
package demo;

public class Service {
    public int timeout() {
        return 30;
    }

    // region where the service runs
    // it decides the database replica
    // and the queue endpoint
    // keep it in sync with deploy
    public String region() {
        return "us-east-1";
    }

    // retries of failed calls
    // off by default
    // the client may override it
    // see RetryPolicy
    public boolean retries() {
        return false;
    }
}
J
echo "old notes" > NOTES.md
git add -A; git commit -qm "base"
git checkout -qb develop
sed -i.bak 's/hello %s/hi %s!/; s/return 10/return 50/; s/"fast"/"safe"/' api/handler.go
sed -i.bak 's/return 30/return 60/; s/us-east-1/sa-east-1/; s/return false/return true/' src/main/java/demo/Service.java
rm -f api/*.bak src/main/java/demo/*.bak
echo "develop config" > config.yml
echo "notes changed on develop" > NOTES.md
git add -A; git commit -qm "develop: tune limits"
git checkout -q main; git checkout -qb feature/x
mkdir -p docs; echo "# limits" > docs/limits.md; git add -A; git commit -qm "feature: docs"
sed -i.bak 's/hello %s/welcome %s/; s/return 10/return 25/; s/"fast"/"balanced"/' api/handler.go
sed -i.bak 's/return 30/return 45/; s/us-east-1/eu-west-1/; s/return false/return name() != null/' src/main/java/demo/Service.java
rm -f api/*.bak src/main/java/demo/*.bak
echo "feature config" > config.yml
git rm -q NOTES.md
git add -A; git commit -qm "feature: own limits"
echo "package api" > api/handler_test.go; git add -A; git commit -qm "feature: tests"
case "$mode" in
merge) git merge develop || true ;;
rebase) git rebase develop || true ;;
cherry-pick) git cherry-pick develop || true ;;
revert) git revert --no-edit HEAD~1 || true ;;
stash) git checkout -q develop; echo "stash" >> config.yml; sed -i.bak 's/return 50/return 99/' api/handler.go; rm -f api/*.bak; git stash -q; git checkout -q feature/x; git stash pop || true ;;
esac
git status --short
