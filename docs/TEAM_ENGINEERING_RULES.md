# IT4062 Topic 12 — Team Engineering & AI Collaboration Rules

**Status:** Proposed team policy; effective after both members approve and this file is merged into the shared repository. This policy complements, never replaces, `docs/PROTOCOL_SPEC_v0.4.md`, `docs/SHARED_API_CONTRACT.md`, `docs/SERVER_SPEC.md`, `docs/CONTROLLER_SPEC.md`, `docs/DEVELOPMENT_INTEGRATION_CONTRACT.md`, and the actual shared C++ headers.

## 1. Ownership and coordination

See the [responsibility register](DEVELOPMENT_ROADMAP.md#responsibility-register) for the current authority and proposed implementation, academic defense, and review/integration allocation. No ownership transfer is effective without Dev2's explicit agreement and owner coordination. Shared boundaries and deliberate contract changes require both owners' review.

Tests may simulate the other member's components with mocks, but mocks are not product implementations and must be labeled accordingly. No agent may infer ownership from the author of a file.

## 2. Contract freeze and safety

- Preserve existing wire header, version, message IDs, DTO sizes and byte order. Any wire/API change requires a separately reviewed proposal, impact analysis, coordinated tests, and both members' explicit approval *before* code edits.
- Do not silently alter STOP/UNSTOP semantics, receipt barrier rules, SAFE_LOCKED / SAFE_ARMED / CONTROLLED, timeouts, generation counters, authentication, bounded TX behavior or failure isolation.
- Separate **implemented**, **tested in mocks**, **tested end-to-end**, **tested on hardware**, and **not tested** in all reports and demos. Test names/printed PASS lines are not necessarily independent suites.
- If a test is scheduling-sensitive (TCP batching/partial sends), mark it observational and do not introduce it as a required CI check until determinism and repeatability are established.

## 3. Rules for any AI assistant

1. Read this policy and project specs before acting. Always inspect current branch, HEAD and dirty/untracked files.
2. Operate only on explicitly authorized paths. Ask the owner before changing shared contracts or another person's module.
3. Do not fabricate test outputs, benchmarks, commit hashes, delivery dates, hardware evidence or causal claims.
4. Do not commit, push, merge, run destructive Git commands or install dependencies without owner approval.
5. Prefer small diffs, tests that fail on broken invariants, and explicit error handling. Never weaken a test or safety property simply to obtain PASS.
6. Preserve uncommitted human work, never overwrite without review. No secrets or production PSKs in code/PR/AI handoffs.
7. Write technical AI prompts and handoffs in English. Keep existing code/documentation language unless change is requested.

**A prompt is advisory, not enforcement.** All AI-generated diffs still require build/test gates and independent human review.

## 4. Git and review workflow

- Keep `main` as the integrated baseline. Work on short-lived feature branches, preferably scoped to one person or task.
- Use a Pull Request to merge to `main`. Do not use force-push or silent direct commits to `main`.
- Each PR states: goal, owner/module, changed paths, current base/head, contract impact, exact Linux test commands with exit codes, risk and `NOT TESTED` gaps.
- Request the *other member* to review changes touching shared files, safety-critical behavior, contracts and cross-module integrations.
- Enable required PR review and required CI checks on `main` where repository plan/permissions allow. Do not grant agent credentials permission to bypass those gates.
- `CODEOWNERS` can request reviewers by path but depends on knowing both GitHub usernames and enabling required code owner approval. See `.github/CODEOWNERS.example` (not automatically active).

## 5. Minimum evidence matrix

| Type of change | Required evidence |
|---|---|
| C++ implementation | `-Wall -Wextra -Wpedantic -Werror`, build, relevant unit and negative tests |
| Shared protocol/header | Golden wire vectors, encode/decode, both-side API compile, both members' approval |
| Server or Controller behavior | Focused TCP/CLI integration test, isolation and malformed-input tests, full stable regression |
| VehicleSafety or physical backend | Failure/timeout/STOP tests; hardware status clearly disclosed |
| Docs or scripts only | Syntax/format checks and relevant non-mutating script smoke test |

For performance/backpressure: distinguish deterministic assertions from environment-dependent observations; keep stress tests separately invocable until stable.

## 6. Recommended automated gates

`.github/workflows/ci.yml` provides a **stable** baseline CI check against existing project targets; it deliberately excludes the currently observational `test-routing-backpressure` target. This means CI PASS does **not** imply M4 backpressure completed.

In GitHub repository settings, protect `main` with required PR review, disallow force push/deletion, and require the successful CI check. Ruleset/branch-protection availability depends on repository visibility and GitHub plan.

## 7. Incident procedure

If an AI changes shared APIs unexpectedly, a required test breaks, or an unsafe behavior is suspected: STOP the task, preserve the uncommitted diff and test evidence, notify both team members, and create a narrowly scoped repair task. Do not hide the regression by bypassing tests or merging another feature.

## 8. Simplicity and understanding

- Choose the simplest implementation that meets the requirement. Prefer direct functions, concrete structs and clear classes; reuse existing protocol, networking and backend interfaces.
- Avoid generic factories, plugin registries, event buses, unnecessary wrappers and speculative extensibility. Add a thread or process only for a concrete need. Keep GUI, physics and bounded random movement straightforward.
- Do not rewrite the Server without a concrete defect or approved requirement. Retain essential framing, auth, deadlines, watchdog, resource management and safety logic even when simplifying.
- Make execution paths readable and explain non-obvious invariants in comments. Run the affected acceptance coverage and stable regressions; avoid unrelated historical reruns.
- Use AI tools to support understanding. Review, explain and be able to modify any submitted code; do not optimize for hiding AI involvement.

## 9. Publication hygiene

Keep repository docs self-contained, neutral and technical. Publish decisions, defects, limitations and reproducible evidence; omit credentials, personal environment details, private discussions, reports, prompts and tool configurations. The [generic starter prompt](DEV2_TASKS.md#ai-coding-assistant--starter-prompt) is public. Preserve applicable academic disclosures and actual technical dependencies.
