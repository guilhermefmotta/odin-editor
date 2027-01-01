# Bundled skills

The skills every copy of Odin comes with. They are compiled into the executable
(`cmake/embed_files.cmake`, like `ui/`) and installed into the editor's skills folder
(`~/.config/odin/skills/<name>`, `%APPDATA%\odin\skills` on Windows) when the editor starts,
so every engine gets them the way it gets the user's own Odin skills.

- A skill is installed once. If the user deletes it, it stays deleted.
- A new Odin version updates a bundled skill only when the user has not edited it.
- A skill of the user's with the same name is never replaced.
- The state is kept in `~/.config/odin/bundled_skills.state`.

Each folder is one skill (`SKILL.md` first) and carries its project's license. Only this
README is not embedded.

| Skill | Source | Commit | License |
|-------|--------|--------|---------|
| `graphify` | https://github.com/Graphify-Labs/graphify (`skills/graphify`) | 6f8b2d1 | Apache-2.0 (NOTICE included) |
| `rtk` | https://github.com/rtk-ai/rtk (`hooks/rtk-awareness-full.md`, with an install check added) | 44b8e1d | Apache-2.0 |
| `ponytail` | https://github.com/dietrichgebert/ponytail (`skills/ponytail`) | c018488 | MIT |

To update one: copy the upstream files over its folder, update the commit above, rebuild.
