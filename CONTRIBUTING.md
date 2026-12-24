# Contributing

This file is for humans. It covers the same contract as `AGENTS.md`, which is
canonical for AI agents working in this repository — if the two ever seem to
disagree, `AGENTS.md` wins and this file should be corrected to match.

This guide is for anyone adopting **GitHub Project OS** as a template, or
contributing back to the template itself: solo developers and small teams
(1–3 people) running their engineering process on GitHub.

## Getting started

```bash
git clone <your-repo-url>
cd <your-repo>
```

Install the lint tools used by `make lint-docs`:

| Tool | Install |
| --- | --- |
| markdownlint-cli2 | `npm install -g markdownlint-cli2` |
| yamllint | `brew install yamllint` (or `pip install yamllint`) |
| lychee | `brew install lychee` |
| node (any LTS) | `brew install node` — runs `scripts/*.test.js` in `make check` |
| actionlint | `brew install actionlint` |
| gitleaks | `brew install gitleaks` |
| syft | `brew install syft` — `make lint-licenses` (part of `make lint`) and `make sbom` |

Then:

```bash
make help    # list all targets
make verify  # L0 (lint) + L1 (test) — run this before every PR
```

See `AGENTS.md` for the full validation ladder (L0–L4+) and how to declare a
skipped level.

## Issues

- Always use the issue forms — never open a blank issue. The coarse type is
  carried by the `type:bug` / `type:feature` labels; neither means Task. After
  opening a Bug or Feature issue, add the matching label by hand.
- Priority and area labels are applied automatically by the labeler workflow;
  you don't set them by hand.
- Every piece of issue/PR metadata (type, priority, area, status, milestone)
  lives in exactly one place. See `.github/PROJECT_FIELDS.md` for the
  single-home contract — never dual-write the same attribute in two places.

## Branches & commits

- Branch name: `<type>/<issue#>-<slug>`, e.g. `feat/42-label-sync`, or `<type>/<slug>` when no single issue fits, e.g. `docs/readme-quick-start`. A branch that names an issue needs `Closes` or `Refs` of that issue in the PR body.
- Commits follow [Conventional Commits](https://www.conventionalcommits.org/):
  using the types listed in `AGENTS.md` (Workflow, step 2).
- Titles are English, imperative mood: `feat: add label sync phase to bootstrap`.
- Breaking changes: append `!` after the type (`feat!: ...`) or add a
  `BREAKING CHANGE:` footer.

## Pull requests

- PR title is a Conventional Commit — it becomes the squash commit message on
  `main`, so make it count.
- Fill in the PR template: summary, the related issue as `Closes #N` and/or
  `Refs #N` (several allowed, any repository), or else `No issue: <reason>` on
  its own, validation ladder checkboxes, and rollback notes.
- If a validation level applies but you can't run it, say so explicitly:
  `RISK: <level> not run — <reason>`. Never skip a level silently.
- Solo maintainers may self-merge once CI is green.
- Keep each PR scoped to one piece of work — it closes at most one issue; don't
  bundle unrelated changes.

## Releases

[release-please](https://github.com/googleapis/release-please) maintains an
always-up-to-date release PR on `main`. A human reviews that PR and merges it,
or enables auto-merge pinned to its head after approving its runs; no workflow
or token ever enables auto-merge. Merging it cuts the GitHub release and updates
the CHANGELOG. After merge, the maintainer adds a short hand-written TLDR to the
top of the release notes so readers get the "why" before the changelog list.

Details: `skills/release-management/` (coming) and
`docs/adr/ADR-0002-release-flow.md`.

## Milestones

- `M1`–`M4` — milestones group work by delivery checkpoint
  (`.github/PROJECT_FIELDS.md`).
- No milestone — backlog.

## What not to commit

- Secrets of any kind (API keys, tokens, credentials).
- `.env*` files — except `.env.example`.
- `*.local.md` files (session handoff notes and other local-only scratch
  files; see `AGENTS.md` for the handoff convention).

`make lint-secrets` (gitleaks) runs in CI and should also be run locally
before pushing anything you're unsure about.

## Pointers

- Agent-canonical instructions: `AGENTS.md`
- Metadata contract: `.github/PROJECT_FIELDS.md`
- Decisions and rationale: `docs/adr/`
- Security policy: `SECURITY.md`
