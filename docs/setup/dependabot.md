# Dependabot policy: App-approved auto-merge

`.github/workflows/dependabot.yml` runs on every Dependabot pull request and applies the policy in `scripts/dependabot-policy.js`. It is opt-in: until the two Dependabot secrets below exist, it approves nothing; it only withdraws approvals an earlier run gave (see below).

## What it does

| The update | What happens |
| --- | --- |
| patch | approved by the App, squash auto-merge enabled |
| minor, previous version 1.0 or later | approved by the App, squash auto-merge enabled |
| minor below 1.0 of a non-development dependency | held |
| major of a production dependency | held, and a tracking issue `Upgrade <dependency> to <major>.x` is opened or updated |
| major of a development dependency | held |
| a security fix that needs a major | held |
| a GitHub Action, any update | not evaluated: the workflow does not run, and a maintainer reviews and merges it (below) |
| maintainers changed, a field missing or unknown, anything else | held |
| matches a hold rule in `scripts/dependabot-policy.extra.json` | held |

A grouped pull request is automatic only when every dependency in it is. "Held" means: auto-merge is turned off if an earlier run enabled it, the policy comment on the pull request says why, and your hold labels are added. **The workflow never closes a pull request.** Auto-merge still waits for your ruleset — required checks, approvals, resolved threads — and is pinned to the head commit it approved. If every requirement is already met when the policy approves (the checks finished first, or the job was rerun), GitHub does not accept auto-merge, so the policy squash-merges at once, pinned to the same head.

Every run starts by withdrawing what an earlier run granted: the policy's own approval is dismissed with `GITHUB_TOKEN`, before the App token or the metadata is even requested, and the auto-merge it enabled is turned off with the App token right after it is minted, for every push, also one the policy does not evaluate. (GitHub refuses the auto-merge mutation to a `GITHUB_TOKEN` without `contents: write`, which the job does not take.) A run that then fails — a malformed `.extra.json`, a failed token or metadata step, a cancelled job, deleted secrets — leaves the new head waiting for a human. This matters when your ruleset keeps approvals across pushes ("dismiss stale approvals" off): without it, an approval given to an old head would carry over to a new one. Auto-merge a human enabled is left alone. A push by anyone other than Dependabot — a maintainer's fix-up commit — also withdraws the policy's approval and is never approved by it; merge such a pull request yourself.

GitHub Actions updates are never evaluated. The workflow runs from the pull request's own copy of `.github/workflows/dependabot.yml`, and an Actions update rewrites the `uses:` lines in it, so the updated `create-github-app-token`, `github-script` or `fetch-metadata` would run with the App's key before the update is judged. The job is skipped for branches under `dependabot/github_actions/` by an expression GitHub evaluates; no action takes part. Dependabot's `cooldown` (7 days for actions in the template) still applies; review those pull requests yourself.

One gap remains: a maintainer's push withdraws the approval and auto-merge within seconds, but if that push's required checks finish first, auto-merge can merge it. To close it, add the `policy` check to the required status checks of your ruleset; for a pull request the job skips, GitHub counts the skipped job as passed.

Security fixes are recognised through `dependabot/fetch-metadata`'s alert lookup, which needs the App token. A security patch or minor follows the normal rules, so it merges as fast as your checks allow.

## Why a GitHub App

- A merge made with `GITHUB_TOKEN` starts no new workflow run: the merged commit gets no `push` CI run, and push-triggered automation such as release-please does not update. A merge enabled by an App does.
- The alert lookup needs an App token (or a personal access token, which this template does not use).
- The approval comes from the App, so the repository setting that lets workflows approve pull requests can stay off.

## 1. Create the App

Your account → Settings → Developer settings → GitHub Apps → **New GitHub App**.

| Field | Value |
| --- | --- |
| Name | anything; it is shown on every pull request it approves |
| Homepage URL | your profile or the repository |
| Webhook → Active | **off** — the workflow mints tokens itself, no events are needed |
| Where can this GitHub App be installed? | **Only on this account** |

Repository permissions (leave everything else at *No access*):

| Permission | Access | Used for |
| --- | --- | --- |
| Contents | Read and write | merging |
| Pull requests | Read and write | approve, auto-merge, the policy comment, hold labels |
| Issues | Read and write | tracking issues for production majors |
| Workflows | Read and write | merging an update that changes `.github/workflows/` (GitHub refuses it otherwise) |
| Dependabot alerts | Read-only | the alert lookup |
| Metadata | Read-only | mandatory |

Then, on the App's page: note the **Client ID**, and under *Private keys* generate a key (a `.pem` file is downloaded).

## 2. Install it

App page → **Install App** → your account → **Only select repositories**, and pick the repositories that run this workflow. The installation is the hard limit on what a leaked key can reach; the workflow additionally scopes each token to the repository it runs in.

## 3. Store the credentials as Dependabot secrets

Workflows that Dependabot triggers can read **Dependabot** secrets only, and nothing else can read those — not Actions workflows on other branches, not forks. In each repository:

```bash
gh secret set DEPBOT_APP_CLIENT_ID --app dependabot -R <owner>/<repo> --body '<client id>'
gh secret set DEPBOT_APP_PRIVATE_KEY --app dependabot -R <owner>/<repo> < path/to/key.pem
```

Keep the key in a password manager and delete the downloaded file. Rotate it yearly: generate a new key, update the secret, delete the old key on the App page.

## 4. Allow auto-merge

Settings → General → Pull Requests → **Allow auto-merge** (`scripts/bootstrap.sh` phase 5 sets it). Without it every eligible update is approved and then fails at enabling auto-merge. The workflow does not change repository settings.

## 5. Repository values

`scripts/dependabot-policy.extra.json` holds what differs per repository. The template ships it empty. Every key is optional, and an unknown key or malformed rule stops the job — a typo must not silently match nothing.

```json
{
  "hold": [
    { "ecosystem": "npm_and_yarn", "directory": "/web", "updateTypes": ["minor"], "reason": "frontend minors wait for visual regression tests" },
    { "dependency": "postgres", "reason": "data-layer image, upgraded by hand with a backup" },
    { "dependency": "@types/*" }
  ],
  "holdLabels": ["needs-decision"],
  "issueLabels": ["type:chore"]
}
```

- `hold`: a rule matches when every key it sets matches. `ecosystem` and `directory` are Dependabot's values (`npm_and_yarn`, `pip`, `docker`, `github_actions`, …; `/web`); `dependency` is an exact name, or a prefix when it ends in `*`; `updateTypes` lists `patch`, `minor`, `major`. A rule must set at least one of those four.
- `holdLabels`: added to a held pull request and removed when a later run approves it.
- `issueLabels`: put on new tracking issues.

Declare these labels in `.github/labels.yml`: the API creates a missing label on first use, and `scripts/bootstrap.sh` prunes undeclared ones.

## 6. Recommended `dependabot.yml` settings

The policy decides how an update merges, not when it is offered. Give upstream time to pull a bad release before the pull request exists:

```yaml
    cooldown:
      default-days: 7 # docker, docker-compose and github-actions read only this key
```

Security updates ignore `cooldown`. A cooldown covers the dependency being updated, not the transitive ones a lock file resolves at the same time; for those, set the package manager's own minimum release age (pnpm `minimumReleaseAge`, uv `exclude-newer`).

## Turning it off

Delete either secret — from the next push on, the workflow approves nothing and withdraws the approval it gave before. It can no longer turn off the auto-merge it enabled; turn that off yourself on any open pull request (`gh pr merge <number> --disable-auto`). To remove it entirely, delete the workflow, the three `scripts/dependabot-policy.*` files, and the App's installation on that repository.
