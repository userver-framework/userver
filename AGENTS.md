# userver — Agent Guide

## Quality requirements

Read and apply every rule in
[scripts/docs/en/userver/development/rules/](scripts/docs/en/userver/development/rules/)
when implementing changes and reviewing PRs. Check each rule against the task;
Browse the skills in
[scripts/docs/en/userver/development/skills/](scripts/docs/en/userver/development/skills/)
and read the relevant `SKILL.md` files before starting the task.

Before reporting implementation work as complete, review the entire diff
by skill [code-review](scripts/docs/en/userver/development/skills/code-review/SKILL.md), fix introduced violations, and rerun relevant checks.

## Scope and version control

- Do **not** edit release changelog files unless explicitly asked.
- Do **not** add agent attribution: no `Generated with ...` lines in PR descriptions and no `Co-Authored-By: <agent>` trailers in commit messages.

When preparing or updating a PR, automatically prepare any needed changelog entry
and migration guide following the [shared writing rules](scripts/changelog_tool/changelog-entry.md).

## Project layout

Usage and testing examples: `samples/`. Documentation pages: `scripts/docs/en/`.

## Build systems

The project is built with both **CMake** and the internal **ya.make** build system. Always update `CMakeLists.txt`. Update `ya.make` **only if it already exists** for the affected target; otherwise change only CMake.

**Always** ask for explicit user permission before forcibly deleting build caches (e.g. wiping build directories, `ya`/`cmake` caches, or similar). Do not clear them on your own.

## CMake

Read [the CMake guide](ai/rules/cmake-guide.md) before any CMake changes.
