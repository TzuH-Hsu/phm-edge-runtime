---
name: release-management
description: Use when cutting a release or changing release cadence — release-please flow and alternatives.
category: release
---

# Release Management

## Purpose

A release must never ship from an unverified state, and version/changelog bookkeeping should never depend on someone remembering to do it by hand. This skill covers the default automated flow and the documented manual fallback, per `docs/adr/ADR-0002-release-flow.md`.

## Rules

1. **Default flow: release-please, human-gated.**
   1. `release-please` watches `main` and maintains a running release PR (version bump + `CHANGELOG.md`, generated from Conventional Commits).
   2. **A human decides when the release PR merges.** The branch ruleset requires the `ci` status check to be green before merge is even possible; this is the mitigation for the fact that both CI and release-please trigger on `push:main`, so an unverified commit could otherwise reach the release PR. The maintainer merges it by hand or, after approving the current head's runs and the PR, enables auto-merge with their own account, pinned to that head (`gh pr merge --auto --squash --match-head-commit <sha>`); never from a workflow or with a token (ADR-0002, 2026-12 Addendum).
   3. Merging the release PR cuts the git tag and GitHub Release automatically.
   4. The maintainer then edits the published release notes to add a short, hand-written TLDR **above** the generated changelog. Release notes have non-technical readers — the generated bullet list alone is not the message.
2. **Version bump is derived, not chosen.** It comes from Conventional Commit types accumulated since the last release: `fix` → patch, `feat` → minor, any commit with `!` or a `BREAKING CHANGE:` footer → major. This is exactly why commit type discipline matters (see `CONTRIBUTING.md`). One exception: a change that adopters must pick up but that genuinely is a hidden type (a new CI gate under `ci`) produces no release on its own; then a `Release-As: X.Y.Z` footer cuts one — it must be the last line of the squash commit, so on a PR with more than one commit merge with `gh pr merge <n> --squash --body-file <file>`: the file is the PR body, then the branch's `Co-authored-by:` trailers (an explicit body replaces the ones GitHub would add), then `Release-As: X.Y.Z` as the last line. Left to itself, GitHub appends a `---------` line and those trailers after the body, and release-please no longer reads the footer — that is why v0.5.6 first failed to cut — and X.Y.Z is always the current version plus one patch — if you want more than a patch, the type was wrong. Before the first release there is no current version: that release is numbered by `initial-version` in `release-please-config.json` (see `docs/setup/bootstrap.md`), so a footer there names that version. Use the footer only when nothing is already waiting: the footer overrides release-please's computed version for the whole range since the last tag, so with a release PR already open (an unreleased `feat` or `fix`) a patch footer would under-version that release — merge it first, or leave the footer out and let the hidden-type change ride along. The footer goes on the PR that is the change, not on a follow-up: hidden-type commits are omitted from the generated changelog except the one that carries `Release-As`, which release-please always renders under its type's section, so a footer on a follow-up makes the changelog name the follow-up and omit the change.
3. **Pre-1.0 semantics**: a minor bump may contain breaking changes. Don't assume `0.x` minor bumps are safe to blindly consume — read the changelog.
4. **Documented alternative — manual tag-first.** Use this instead of release-please when release cadence is near-zero or the team wants zero release automation:
   1. Decide the version by hand.
   2. Update `CHANGELOG.md` in a normal PR, reviewed like any other change.
   3. `git tag vX.Y.Z` on the merged commit.
   4. `gh release create --generate-notes`, then add the hand-written TLDR.
   Trade-off: fewer moving parts and no bot to maintain, but CHANGELOG/version consistency now depends entirely on human discipline — this is the exact failure mode release-please exists to remove.
5. **Release readiness is not a milestone query.** Releases are cut by release-please from `main` and are independent of the `M1`–`M4` milestones, which are delivery checkpoints. Before merging the release PR, read every open `priority:p0` / `priority:p1` issue: any that describes a defect still present in what `origin/main` would release blocks the release, whether the defect came in since the last release tag or was already in an earlier release. To judge what the release changes, read every commit since the last release tag (every commit, before the first release), not only the changelog, which leaves out hidden types (rule 2).
6. **Never cut a release with red or skipped CI.** If a validation level was skipped with a `RISK:` line during development, resolve or explicitly accept that risk before the release — don't let it ride silently into a tagged version.

## How

Check for open blockers before merging the release PR:

```bash
gh issue list --label "priority:p0" --state open --limit 1000
gh issue list --label "priority:p1" --state open --limit 1000
git fetch origin main --tags
# before the first release there is no tag: then every commit up to origin/main is in range
last_tag="$(git describe --tags --abbrev=0 origin/main 2>/dev/null || true)"
git log --oneline "${last_tag:+$last_tag..}origin/main"
# a defect still present in origin/main blocks the release, whether or not it came in with these commits
```

Merge the release-please PR yourself, with squash — the only strategy this repo enables (bootstrap phase 5 sets `allow_merge_commit=false` and `allow_rebase_merge=false`). release-please does not merge its own PR; its next run on `push: main` detects the merged release PR and cuts the tag and GitHub Release:

```bash
gh pr view --search "head:release-please--branches--main" --json number,statusCheckRollup
gh pr merge <release-pr#> --squash
```

Add the human TLDR after the release is cut:

```bash
gh release edit vX.Y.Z --notes "$(printf '%s\n\n%s' \
  "TLDR: <one paragraph, plain language, for non-technical readers>" \
  "$(gh release view vX.Y.Z --json body -q .body)")"
```

Manual tag-first alternative, end to end:

```bash
# after CHANGELOG.md PR is merged to main
git tag v0.2.0
git push origin v0.2.0
gh release create v0.2.0 --generate-notes
gh release edit v0.2.0 --notes "TLDR: ...\n\n$(gh release view v0.2.0 --json body -q .body)"
```

## Pitfalls

- Shipping a release-worthy change under a hidden type (`ci`, `chore`, `docs`, `refactor`, `test`) and waiting for a release PR that never comes — release-please logs `No user facing commits found … skipping`. Usually the type was wrong (`feat`/`fix`); when it was right, the `Release-As` exception in rule 2 applies.

- Publishing or delivering a repository whose `LICENSE` still names the upstream template author — `head -3 LICENSE` before anything leaves the building. For client work an inherited MIT grants the client, and everyone else, far more than the commission contract does, and it cannot be withdrawn (`docs/setup/licensing.md`).
- Enabling auto-merge on the release-please PR from a workflow, with a token, or before approving the current head's runs and the PR — this defeats the human gate described in ADR-0002; a `GITHUB_TOKEN` merge also starts no `push` workflow, so no tag is cut.
- Shipping release notes with only the generated Conventional Commit list and no TLDR — accurate for engineers, meaningless for the actual audience of a release announcement.
- Running both release-please and the manual tag-first flow at once — pick one per repo; running both produces duplicate or conflicting tags.
- Treating a `0.x` minor bump as automatically non-breaking because "it's not a major" — pre-1.0, minor can break; read the changelog before upgrading dependents.
- Treating an empty milestone query as release readiness — milestones are delivery checkpoints, not releases, so a query on a version-named milestone finds nothing and proves nothing.
- The release PR shows no checks and cannot merge. The `ci` run exists but is parked with conclusion `action_required` — GitHub holds workflow runs on PRs opened with the default `GITHUB_TOKEN` (its recursion guard) until someone approves them. Approve the parked run; closing and reopening the PR does not release it:

  ```bash
  sha=$(gh pr view <release-pr#> --json headRefOid --jq .headRefOid)
  id=$(gh run list --workflow ci.yml --commit "$sha" --status action_required --json databaseId --jq '.[0].databaseId')
  gh api -X POST "repos/<owner>/<repo>/actions/runs/$id/approve"
  ```

  Select by commit, workflow and status rather than by branch name — on a public repository a fork PR can share the predictable `release-please--branches--main` branch name, and approving *its* run would leave the release PR still parked.

  This is observed, not assumed. Reviewers, human and automated, keep asserting that a `GITHUB_TOKEN`-opened PR gets no run at all, or that approval applies only to fork PRs. In practice the run is created with zero jobs and conclusion `action_required`, and the approve call releases it. That held for every release PR of this template (each shows a first attempt `action_required`, then a successful attempt after approval) and for 18 approvals across six adopter repositories.

  The alternative is to run release-please with a Personal Access Token that can trigger workflows, at the cost of managing that token. Do not push an empty commit to the release branch to wake CI — it lands in the release commit's history for nothing.

## Related

- `` `docs/adr/ADR-0002-release-flow.md` `` — the decision record and alternatives considered
- `CONTRIBUTING.md` — Conventional Commit types and release summary for humans
- `AGENTS.md` — commit/branch/PR conventions that feed the changelog
- `` `skills/github-actions-hygiene/SKILL.md` `` — hygiene rules for the `release-please.yml` workflow itself
- `` `skills/validation-ladder/SKILL.md` `` — why CI must be green before a release PR can merge
