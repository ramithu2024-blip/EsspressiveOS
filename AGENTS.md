# Fast, safe EspOS development

## Default interaction mode

- Use low reasoning effort for routine implementation. Keep plans, progress
  updates, and final summaries concise; avoid repeating audits or re-reading
  files that were already inspected.
- Use one agent by default. Spawn no subagents unless the user explicitly
  requests them. Run independent shell, build, and test work concurrently
  without spawning AI agents.
- For small changes, target 2–5 minutes; for ordinary features, target 5–10
  minutes where practical. Prefer focused edits and complete the requested
  functionality instead of stopping after planning.
- Read only files relevant to the requested change. Batch related edits and
  commands, reuse existing code, and avoid unnecessary redesign.
- Preserve correctness and security even when optimizing for speed.

## Default build/check workflow

- Use `tools/fast-check.sh` for local verification. It runs the host tests and
  the normal plus development firmware builds concurrently, with a total
  PlatformIO parallelism budget of eight jobs. It never flashes or publishes.
- Flash only through `tools/flash-verify.sh <environment> <device> --confirm`.
  Run it with `--dry-run` first when checking arguments. It refuses an owned
  serial port, flashes the explicitly named environment/port, then verifies
  read-only device boot metadata. This does not claim visual display proof.
- For a linked checkout, invoke the canonical script with
  Fish-compatible `env` assignments and explicitly choose environments, e.g.:
  `env ESP_PROJECT_DIR="$PWD" PIO_ENVS="esp32-c3-os esp32-c3-os-ota-dev" ../EspOs/tools/fast-check.sh`.
- Keep PlatformIO builds incremental. Do not clean `.pio` for routine checks.
  The SCons compile commands use `tools/enable_ccache.py`; the ESP-IDF CMake
  path also has `CCACHE_ENABLE=1`. The cache lives in the user's normal ccache
  directory. Check `ccache -s` when measuring it.
- Run independent host tests and firmware environments concurrently. Keep
  aggregate CPU parallelism at eight on the T490s; do not run two independent
  eight-job builds at once.
- Start with focused tests. Run the complete check script before declaring a
  firmware change verified. Keep build logs under `/tmp/opencode`.

## Delegation and context

- Use at most two GPT-6 Luna Medium subagents, only for distinct tasks that
  can genuinely run in parallel. Give each a narrow file/area boundary and
  request a short result with evidence. Never assign duplicate repository
  exploration; do integration and final verification in the parent session.
- Do not delegate a task that is serial, hardware-exclusive, waiting on the
  same device, or dependent on another agent's result.
- Split long work into clear milestones and hand over only the objective,
  changed paths, test evidence, blockers, and next action. Avoid carrying
  unrelated history or repeatedly rereading files already inspected.
- Run independent tool calls in parallel; avoid serial tool calls when the
  results are independent. Batch related read-only queries into one command.
- Redirect full build output to `/tmp/opencode` logs and print only concise
  summaries. Filter large diagnostics before returning them to the model.
- Treat session elapsed time separately from active work. Record tool/build
  duration and user-approval wait independently; never describe approval wait
  as model or execution latency.

## Hardware and security

- Build and test without hardware access first. Flash only the requested
  environment and explicitly identified port; close competing serial clients
  only with the user's approval.
- Preserve production OTA signing and verification. Never change signing
  keys, HTTP policy, firewall, or privileged state as a speed workaround.
- Obtain explicit approval for every privileged command, with the exact
  expanded command and effects. User-response waits are blockers, not a reason
  to bypass approval.
- Avoid redundant serial probes. Use the established paired/authenticated
  device harness and one bounded verification sequence; capture the actual
  failure once before retrying.
- Keep local URLs, tokens, passwords, and signing material out of logs,
  prompts, and reports.

## Performance reporting

- Benchmark a representative baseline and optimized path with wall-clock
  measurements. Report command/tool counts, active execution, user wait,
  build/test/flash timing, and ccache hit statistics separately.
- Do not infer provider latency from gaps between conversation messages.
- Distinguish measured improvements from projections and state when a cache
  is cold or a measurement is incremental.
