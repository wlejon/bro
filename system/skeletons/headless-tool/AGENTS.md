# Agent Workflow

- **Run headless script**: `bro-headless . run.js`
- **Run verification**: `bro-headless . tests/verify.js`
  - Uses `bro.eye.audit()` to verify layout, contrast, clipping, and hit targets without needing a VLM.
  - For audio apps, also measure mixes with `bro.ear.measure()`.
- **Static check**: `bronze check run.js` (add `--deterministic` for pure simulation/logic modules)
- **Ship**: `bro --install .` or `bro --build-exe .`
