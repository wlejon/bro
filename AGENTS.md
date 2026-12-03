# Preferred Operating Methods & Orchestration Guidelines

## 1. Task Execution & Polling
- **Wait for reactive wakeups**: The system automatically delivers notifications and wakes up the agent upon task completion or messages. Launch the task and wait for the system notification.
- **GitHub CLI (`gh`) watch & rate-limit discipline**: Never call `gh` in a polling loop. Watch active runs with a single background `gh run watch <id> -R <owner>/<repo> --interval 60 --compact --exit-status` command, and batch multi-repo status queries into a single `gh api graphql` call.

## 2. Code Decomposition & File Size Limits
- Keep all source files strictly under 1,000 lines.
- If a file grows beyond 1,000 lines, properly decompose it into smaller, focused modules.
- While rare exceptions may exist, files over 2,000 lines must be decomposed.

## 3. Multi-Repo & Dependency Workflow
- Every repo in the ecosystem is listed in `docs/ecosystem.md` (machine-readable: `scripts/repos.txt`); each is a standalone checkout at `../<name>`. `CLAUDE.md` is the engine guide and applies to every agent, not only Claude.
- Standalone sibling repositories (`broaudio`, `broflora`, `brogameagent`, `brotensor`, `brolm`, `brosoundml`, `brodiffusion`, `brovisionml`, `bromesh`, `broimage`, etc.) own their native code and Bronze JavaScript APIs (`<sibling>_api`). `brosearch` and `brothemes` have bindings (`bro.search`, `bro.themes`); `bropty` and `bromux` have none (bro wraps them in `src/terminal/`), and `brolink`, `brovideo`, `brodmabuf`, and `brodbus` also have no JS bindings (`brolink` backs `src/platform/control_socket.cpp`, `src/ctl/`, `bromux`, and `broremote`).
- Edit a sibling in its standalone repo (`../<name>`), never under a build tree's `_deps/<name>-src` (that is a downloaded copy of the sibling's main).
- **Dependencies track main**: there are no git submodules and no commit pins for ecosystem repos; without a `../<name>` working tree a build fetches the sibling's GitHub main as of that configure. There is nothing to bump: push siblings before the repos that use them (libraries, then bro, then apps; `scripts/repo-status.sh --push`). Only a release tag carries `cmake/bro_lock.cmake` (`scripts/lock-deps.sh`); never commit a lock to main. Third-party code (SDL, libjpeg-turbo, glslang, Skia) stays pinned to exact commits.

## 4. System Memory & Execution Defaults
- **Test execution defaults**: `tests/run_tests.sh` runs serially (1 test job at a time) by default. Full parallel execution is an opt-in override (`BRO_TEST_JOBS=auto` or `BRO_TEST_PARALLEL=1`), not the default.
- **Build concurrency defaults**: Ninja compilation is bounded by `BRO_COMPILE_JOBS` (default: 4) and `BRO_LINK_JOBS` (default: 2) in CMake to keep peak compiler memory safely within the physical RAM envelope.
