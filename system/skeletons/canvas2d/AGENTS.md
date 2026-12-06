# Agent Workflow

- **Run interactively**: `bro .` (hot-reloads on save)
- **Run headless verification**: `bro-headless . tests/verify.js`
  - Uses `bro.eye.audit()` to verify layout, contrast, clipping, and hit targets without needing a VLM.
  - For audio apps, also measure mixes with `bro.ear.measure()`.
- **Static check**: `bronze check app.js` (add `--deterministic` for pure simulation/logic modules)
- **Ship**: `bro --install .` or `bro --build-exe .`
