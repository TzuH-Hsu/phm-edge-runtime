# AGENTS.md

Canonical instructions for AI coding agents — and the humans working alongside them — in this repository.

Agent-specific entry files (`CLAUDE.md`, `GEMINI.md`, `.github/copilot-instructions.md`) are thin pointers to this file. **This file is the single source of truth.** If guidance conflicts anywhere else, AGENTS.md wins.

## Operating rules (read first)

1. Work from an issue. If no issue exists for what you are about to do, create one first (see `skills/issue-writing/` — non-interactively, write the body in the form's shape so the labeler applies the labels). The exception is a small change that needs no tracking (a typo, a wording fix, a follow-up the reviewer asked for): open the PR with `No issue: <reason>` instead of creating an issue just to close it (step 4).
2. Never commit directly to `main`. Branch as `<type>/<issue#>-<slug>` (e.g. `feat/42-label-sync`) or `<type>/<slug>` (e.g. `docs/readme-quick-start`), open a PR.
3. Follow the metadata single-home contract in `.github/PROJECT_FIELDS.md` — every attribute (type, priority, area, status, milestone) lives in exactly one place. Never dual-write.
4. Run `make verify` before opening or updating a PR.
5. Declare skipped validation levels in the PR body: `RISK: <level> not run — <reason>`. Never skip silently.
6. Never commit `*.local.md` files, secrets, or `.env*` files (only `.env.example` is allowed).
7. Load skills on demand (see index below). Do not bulk-load every skill into context.

## Build and validation

The Makefile is the only executable contract in this repository. CI calls make targets; customize the Makefile, never the workflows. One exception, which puts no adopter values in the YAML: event handlers that need the token or payload, whose logic lives in `scripts/*.js` behind a thin `github-script` caller and is tested by `make check` (the issue labeler, the PR lint, the Dependabot policy; ADR-0008). The other thing the Makefile cannot own is runner selection, which GitHub resolves before any make target exists — set the per-workflow repository variables (`CI_RUNNER_LABELS` (ci.yml), `AUTOMATION_RUNNER_LABELS` (issue-labeler.yml), `MAINTENANCE_RUNNER_LABELS` (maintenance.yml), `RELEASE_RUNNER_LABELS` (release-please.yml)) instead of editing `runs-on`; see `docs/setup/runners.md`.

If this repository deliberately differs from the template it was created from, record each difference in `docs/template-drift.md` — the file, what differs, why — and update it in the PR that adds or removes one. A template sync preserves what that list names. (The template itself has no such file.)

| Level | Name | Command | When required |
| --- | --- | --- | --- |
| L0 | static | `make lint` | every PR |
| L1 | unit | `make test` | every PR |
| L2 | integration | adopter-defined | when the change touches component boundaries |
| L3 | e2e / preview | adopter-defined | user-visible changes |
| L4+ | extensions | adopter-defined | domain-specific (see `skills/validation-ladder/`) |

- `make verify` = L0 + L1 — the canonical local gate before any PR.
- `make help` lists all targets.
- Pick validation depth by blast radius; a level that applies but cannot run becomes a `RISK:` line in the PR.

## Repository layout

| Path | Purpose |
| --- | --- |
| `AGENTS.md` | This file — canonical agent + contributor instructions |
| `.github/` | Governance: workflows, issue forms, PR template, `PROJECT_FIELDS.md`, `labels.yml`, rulesets |
| `skills/` | Reusable knowledge modules (one directory per skill, `SKILL.md` inside) |
| `docs/adr/` | Architecture Decision Records |
| `docs/setup/` | Bootstrap and GitHub configuration guides |
| `scripts/` | Bootstrap, self-consistency checks, and the event-handler logic (`issue-labeler.js`, `pr-lint.js`; ADR-0008) |
| `Makefile` | Canonical target contract (validation ladder entry points) |

## Workflow

1. **Issue** — created via issue forms; the coarse type is carried by the `type:bug` / `type:feature` labels (neither means Task); labels for priority/area follow `.github/PROJECT_FIELDS.md`.
2. **Branch** — `<type>/<issue#>-<slug>`, or `<type>/<slug>` when no single issue fits (the slug then starts with a letter); the type is one of the Conventional Commit types this repository uses: `feat`, `fix`, `docs`, `chore`, `refactor`, `ci`, `test`, `perf` (this line is the one home for that list — `scripts/pr-lint.js` enforces it on the branch and its test asserts equality).
3. **Commits** — Conventional Commits, English, imperative (`feat: add label sync phase to bootstrap`).
4. **PR** — English title in Conventional Commit format; body follows the PR template: summary, the related issue as an issue link — `Closes #N` (merging finishes issue N in this repository; one issue, still open), `Refs #N` (advances issue N here, or `owner/repo#N` elsewhere, without closing it; several allowed); `Closes` and `Refs` may be combined — or else `No issue: <reason>` (a real reason, not `N/A`) on its own, validation ladder checkboxes, `RISK:` lines, rollback notes. CI fails the PR when the branch name is malformed; when the body says none of the three, or both `No issue:` and an issue link; when it closes more than one issue, an issue in another repository, or a closed one; when a `Refs` of this repository names a pull request or no issue at all; or when the branch names an issue the body neither closes nor refs (`scripts/pr-lint.js`: which issues the body closes is GitHub's answer, so a `Closes` line inside code does not count, and neither does an issue linked only in the sidebar — changing that link re-runs no check; `Refs` and `No issue:` count only at the start of a line, outside code and HTML comments).
5. **Merge** — squash merge; the PR title becomes the commit message on `main`.

## AI agent conventions

- **Starting work**: an agent starts on an issue only when a human assigns it or names it in the conversation. There is no self-service queue. Project status `Ready` is computed by the status sync from `Start` and blocked-by; it does not mean an issue can be picked up. `In Progress` is set automatically when a pull request is linked to the issue — by `Closes #N` in its body or in the sidebar; `Refs #N` does not link it, so an issue advanced only by `Refs` pull requests keeps its status until it is moved by hand or a closing pull request is linked.
- **Provenance**: the PR author account is the audit trail. No `Co-Authored-By` or other attribution trailers in commits, no attribution line in the PR body, no provenance labels.
- **Capability boundaries**: agents may manage issues, labels, milestones, and Project items via `gh`; agents must NOT perform destructive operations (deleting Project fields, force-pushing, rewriting history, changing repo settings) without explicit human approval in the conversation.
- **Session handoff**: long-running work may keep exactly one gitignored `HANDOVER.local.md` (hard cap ~150 lines, rewrite — don't append — at session end). Durable knowledge gets promoted to issues, ADRs, or skills, then deleted from the handoff file. See `skills/context-handoff/`.

## Skills index

Load a skill only when its "load when" condition matches your current task.

| Skill | Load when |
| --- | --- |
| [agent-workflow](skills/agent-workflow/SKILL.md) | An AI agent picks up, executes, or hands off repository work — assignment, boundaries, honest reporting. |
| [anti-patterns](skills/anti-patterns/SKILL.md) | Reviewing repository health or designing process — named failure modes and their fixes. |
| [context-handoff](skills/context-handoff/SKILL.md) | Pausing, resuming, or handing off work across sessions — handoff file discipline. |
| [branch-and-commit](skills/branch-and-commit/SKILL.md) | Starting work — branch naming, Conventional Commits, issue linkage. |
| [code-review](skills/code-review/SKILL.md) | Reviewing a PR or deciding whether to self-merge — tiny-team review practice. |
| [pr-authoring](skills/pr-authoring/SKILL.md) | Opening or updating a pull request — structure, validation ladder, RISK lines. |
| [adr-writing](skills/adr-writing/SKILL.md) | A decision needs a durable record — triggers, format, lifecycle. |
| [docs-hygiene](skills/docs-hygiene/SKILL.md) | Adding or restructuring documentation — placement, linking, drift prevention. |
| [labels-and-taxonomy](skills/labels-and-taxonomy/SKILL.md) | Adding, renaming, or retiring labels — taxonomy governance. |
| [issue-writing](skills/issue-writing/SKILL.md) | Creating or triaging an issue — forms, metadata contract, acceptance criteria. |
| [milestone-planning](skills/milestone-planning/SKILL.md) | Planning releases or process phases — milestone discipline and scope control. |
| [github-actions-hygiene](skills/github-actions-hygiene/SKILL.md) | Writing or reviewing GitHub Actions workflows — security and maintainability rules. |
| [incident-response](skills/incident-response/SKILL.md) | Something broke — triage, fix-forward, postmortem-lite. |
| [validation-ladder](skills/validation-ladder/SKILL.md) | Choosing how much validation a change needs — ladder levels, stages, extensions. |
| [release-management](skills/release-management/SKILL.md) | Cutting a release or changing release cadence — release-please flow and alternatives. |

## Repository policy

This is a standalone, reusable library published under Apache-2.0. Everything in it is public and permanent, and it is read by people with no context. Write accordingly.

**Never commit — not in code, tests, fixtures, sample configuration, documentation, commit messages, issues or pull requests:**

| Never | Why |
| --- | --- |
| Names of organisations, sites, plants or projects | This library is not about any one of them |
| Equipment models, enclosure layouts, point tables, register maps, real slave addresses | Deployment detail belongs to the deployment |
| Data samples, screenshots or logs captured from a real installation | Same reason, and captured data is rarely ours to publish |
| Credentials, endpoints, internal addresses | Public and permanent |
| Non-English user-facing text | The audience is not one team |

Documentation here describes the code. Use neutral, invented examples throughout.

**Two structural rules:**

- **No dependency on a downstream project.** The direction is one-way: applications depend on this library, never the reverse.
- **Treat every push as irreversible.** Rewriting history does not remove the objects — they stay reachable by SHA, and a public repository publishes that SHA in its events feed the moment you push. Pull request titles and bodies count: the squash setting writes the body into the commit message on `main`.

Other conventions:

- Every source file starts with an SPDX identifier: `SPDX-License-Identifier: Apache-2.0` for this library's own code; scripts taken from the github-project-os template keep upstream's `SPDX-License-Identifier: MIT` (see `NOTICE`) and stay byte-identical.
- Dependency licences are allowed when compliant — downstream users ship commercial products, so no obligation may reach their code. Permissive licences are used directly: MIT, Apache-2.0, BSD, ISC, plus notice-only licences (curl, blessing, Zlib, PSF-2.0, PostgreSQL, BSL-1.0, CC-BY-4.0). Weak copyleft is allowed under conditions — LGPL through dynamic linking only (under LGPL-3.0 where the licence allows it), MPL-2.0 for unmodified files with source available — and each such component needs an entry in `scripts/licence-exceptions.json` stating its condition, with the distributor conditions written in this repository's own documentation. Strong copyleft (GPL, AGPL, SSPL) is not linked. Development-only dependencies are not checked.
- Contributions are provided under Apache-2.0 by default (Apache-2.0 §5). No CLA.

## Code Review Rules

When reviewing a pull request, check the following and report only actual problems:

- **Issue and documentation**: compare the change with the linked issue's Contract and Interface, and with what `README.md`, `docs/development.md` and the public headers state. Flag behaviour that differs from them.
- **Update safety and data loss**: an artifact is never switched to before its signature is verified, and no path skips that check; the switch is atomic and rolls back when the health check fails or power is lost mid-update; persisted state is not lost or corrupted on restart; artifact unpacking cannot write outside its target directory; key material is not logged or written world-readable.
- **Public API and on-disk compatibility**: changes under `include/phm/runtime/` (signatures, types, enum values, error results) and to on-disk state, manifest and artifact formats, configuration files and command-line interfaces. Flag breaking changes the pull request does not call out, and changes that stop a device running the previous version from upgrading or rolling back.
- Do not comment on formatting, naming, include order or anything `make lint` catches.

## Pointers

- Process and conventions for humans: `CONTRIBUTING.md`
- Metadata contract: `.github/PROJECT_FIELDS.md`
- Decisions and rationale: `docs/adr/`
- Security policy: `SECURITY.md`
