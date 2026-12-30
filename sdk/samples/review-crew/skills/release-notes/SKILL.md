---
name: release-notes
description: Write release notes from the commits since the last tag, grouped as Added / Changed / Fixed.
---
# Release notes

1. `git describe --tags --abbrev=0` gives the last tag; `git log <tag>..HEAD --oneline` the commits.
2. Group them: Added, Changed, Fixed (drop chores and merges).
3. One line each, in the imperative, linking the pull request when the commit names one.
