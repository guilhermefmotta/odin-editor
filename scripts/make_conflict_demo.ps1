# A demo repository with merge conflicts, to try the editor's resolver (Windows).
#   scripts\make_conflict_demo.ps1 [-Dir conflict-demo] [-Mode merge|rebase|cherry-pick|revert|stash]
# Default: .\conflict-demo, a merge of `develop` into `feature/x` with conflicts in a Go file
# (3 hunks), a Java file (3 hunks), an add/add file and a modify/delete file.
param([string]$Dir = "conflict-demo", [string]$Mode = "merge")
$ErrorActionPreference = "Stop"
if (Test-Path $Dir) { Remove-Item -Recurse -Force $Dir }
New-Item -ItemType Directory -Force -Path $Dir | Out-Null
Set-Location $Dir
function W($path, $text) { $full = Join-Path (Get-Location) $path; New-Item -ItemType Directory -Force -Path (Split-Path $full) | Out-Null; [IO.File]::WriteAllText($full, $text.Replace("`r`n", "`n")) }
function R($path, $from, $to) { $full = Join-Path (Get-Location) $path; $t = [IO.File]::ReadAllText($full); [IO.File]::WriteAllText($full, $t.Replace($from, $to)) }
git init -q -b main
git config user.name demo; git config user.email demo@example.com
W "api/handler.go" @"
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

"@
W "src/main/java/demo/Service.java" @"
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

"@
W "NOTES.md" "old notes`n"
git add -A; git commit -qm "base"
git checkout -qb develop
R "api/handler.go" "hello %s" "hi %s!"; R "api/handler.go" "return 10" "return 50"; R "api/handler.go" '"fast"' '"safe"'
R "src/main/java/demo/Service.java" "return 30" "return 60"; R "src/main/java/demo/Service.java" "us-east-1" "sa-east-1"; R "src/main/java/demo/Service.java" "return false" "return true"
W "config.yml" "develop config`n"; W "NOTES.md" "notes changed on develop`n"
git add -A; git commit -qm "develop: tune limits"
git checkout -q main; git checkout -qb feature/x
W "docs/limits.md" "# limits`n"; git add -A; git commit -qm "feature: docs"
R "api/handler.go" "hello %s" "welcome %s"; R "api/handler.go" "return 10" "return 25"; R "api/handler.go" '"fast"' '"balanced"'
R "src/main/java/demo/Service.java" "return 30" "return 45"; R "src/main/java/demo/Service.java" "us-east-1" "eu-west-1"; R "src/main/java/demo/Service.java" "return false" "return name() != null"
W "config.yml" "feature config`n"
git rm -q NOTES.md
git add -A; git commit -qm "feature: own limits"
W "api/handler_test.go" "package api`n"; git add -A; git commit -qm "feature: tests"
$ErrorActionPreference = "Continue"
switch ($Mode) {
	"merge" { git merge develop }
	"rebase" { git rebase develop }
	"cherry-pick" { git cherry-pick develop }
	"revert" { git revert --no-edit HEAD~1 }
	"stash" { git checkout -q develop; Add-Content config.yml "stash"; R "api/handler.go" "return 50" "return 99"; git stash -q; git checkout -q feature/x; git stash pop }
}
git status --short
