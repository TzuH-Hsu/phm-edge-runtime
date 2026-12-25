# Template drift

This file lists every place this repository deliberately differs from the
github-project-os template, measured against template v0.6.0 on 2026-09-28 (re-baselined when v0.6.0 was taken).
On a sync, keep these differences; when a new deliberate difference is
introduced, update this file in the same PR.

The rule that keeps this file current lives in AGENTS.md (Build and validation):
a PR that adds or removes a deliberate difference updates this file.

The comparison ref is not a normal tag. Fetch it once into its own namespace, so
template tags never collide with this repository's version tags:

```bash
git remote add template https://github.com/TzuH-Hsu/github-project-os.git  # once
git config remote.template.tagOpt --no-tags
git fetch template '+refs/tags/v0.6.0:refs/template-tags/v0.6.0'
```

To re-check:

```bash
git diff refs/template-tags/v0.6.0 HEAD -- <file>
git ls-tree -r --name-only refs/template-tags/v0.6.0 > /tmp/template-files.txt
git ls-tree -r --name-only HEAD > /tmp/repo-files.txt
diff /tmp/template-files.txt /tmp/repo-files.txt
```

## Adopter-owned files

Files every adopter owns. They always differ and are never copied from the template.

| File | What is ours |
| --- | --- |
| README.md | Project description, badges and usage for this library |
| CHANGELOG.md | release-please-generated history for this repository |
| LICENSE | Apache-2.0 full text (template ships MIT) — this repo's licence choice |
| NOTICE | Apache-2.0 attribution plus MIT attribution for the template-derived scaffolding |
| .release-please-manifest.json | This repository's own release version |
| CONTRIBUTING.md | Tool install table order and one wording tweak; process content matches the template except the branch and PR rules (see "Kit files with local changes", #89) |
| AGENTS.md project sections | The "Repository policy" section (public-library commit rules) and the runner-variable list |
| .github/CODEOWNERS | No active owner lines (comment-only example block, plus one added example) |
| .github/labels.yml area:\* set | `area:update`, `area:health`, `area:queue`, `area:docs`, `area:ci` — this library's own domains |
| .github/ISSUE_TEMPLATE Area options | Mirrors the area:\* set above in all three forms |
| .github/PROJECT_FIELDS.md project specifics | Personal-account Type-label section, Owner/assignee row, rule 5 |
| docs/adr/README.md index | Lists only the ADRs this repo has (no ADR-0004/0005/0006 rows) |
| docs/setup/ content | See "Kit files with local changes" below — largely rewritten for this repo's own bootstrap history |
| scripts/dependabot-policy.extra.json | This repository's Dependabot hold rules |

## Template files not taken

Files in the template that this repo does not have.

| File | Why |
| --- | --- |
| docs/adr/ADR-0004-adopter-licence-choice.md | Not copied; referenced by URL from docs/setup/licensing.md instead |
| docs/adr/ADR-0005-runner-selection-variable.md | Not copied; referenced by URL from docs/setup/runners.md instead |
| docs/adr/ADR-0006-coarse-type-fallback.md | Not copied; this repo's PROJECT_FIELDS.md documents the personal-account Type handling directly |
| docs/template/README.starter.md | Template-authoring doc, removed at de-template |
| docs/template/architecture.md | Template-authoring doc, removed at de-template |
| docs/template/design-principles.md | Template-authoring doc, removed at de-template |
| docs/template/upgrading.md | Template-authoring doc, removed at de-template |
| scripts/check-license-marker.sh | Not taken; this repo's licence hygiene runs through `scripts/check-licenses.py` instead (`make lint-licenses`) |

## Kit files with local changes

| File | Difference from the template | Why | Since |
| --- | --- | --- | --- |
| .github/CODEOWNERS | Extra commented example line for `/scripts/pr-lint.js` | Keeps the example list in step with the PR-lint script added alongside it | #15 |
| .github/ISSUE_TEMPLATE/feature_request.yml | Adds two optional textareas, `Interface` (id `interface`) and `Examples and test data` (id `examples`), between `Proposed solution` and `Acceptance criteria` | Feature issues here carry the interface and the test data a developer needs to start; the form asks for them | #83 |
| scripts/pr-lint.js, scripts/pr-lint.test.js | A PR states its issue relation with `Closes #N`, `Refs #N` or `No issue: <reason>` instead of having to close exactly one issue; the branch may be `<type>/<slug>` without an issue number; `Refs` and `No issue:` are read from line starts outside code, `<pre>` and HTML comments, in source order; a `Refs` of this repository must name an existing issue, and at most 20 are listed | Small fixes and work that advances an issue without finishing it no longer need a throwaway issue just to satisfy the lint | #89 |
| scripts/pr-lint.js, scripts/pr-lint.test.js | The lint reads English only: a `No issue:` reason fails when it is an English placeholder (`N/A`, `none`, `TBD`, `todo`, `<reason>` and similar) or contains no ASCII letter; `No issue` takes an ASCII colon; `Refs` items are separated by commas or spaces; the tests use English examples only | Everything in this repository is written in English (AGENTS.md, "Repository policy"); a sync or port of the PR lint keeps this behaviour | #92 |
| .github/PULL_REQUEST_TEMPLATE.md | Related issue section offers the three forms behind a `<!-- related-issue -->` placeholder, and the checklist line matches | Same rule as pr-lint | #89 |
| AGENTS.md (operating rules 1 and 2, Workflow 2 and 4, AI agent conventions), CONTRIBUTING.md, skills/pr-authoring rule 5, skills/branch-and-commit rule 1, .github/workflows/ci.yml (PR-lint comments) | Describe the two branch forms and the three issue relations; the AI agent conventions line says a `Refs` PR does not link its issue, so the board does not move it to `In Progress` | Same rule as pr-lint | #89 |
| .github/ISSUE_TEMPLATE/bug_report.yml, feature_request.yml, task.yml | Area options list `area:update`/`area:health`/`area:queue`/`area:docs`/`area:ci` instead of the template's `area:docs`/`area:skills`/`area:ci`/`area:governance` | This repo's own domain split, kept in sync with `.github/labels.yml` | #10 |
| .github/PROJECT_FIELDS.md | Coarse Type row points at `type:bug`/`type:feature` labels, not native issue type; adds Owner/assignee row and rule 5 | This repo is a personal-account repo, so native issue types are unavailable | #18 (personal-account rewrite), bootstrap (Owner/assignee row and rule 5) |
| docs/adr/ADR-0003-metadata-single-home.md (status line, 2026-09-02) | Marked partially superseded: the coarse type is carried by the `type:bug` / `type:feature` labels | Native issue types are not available on a personal account | bootstrap |
| docs/adr/ADR-0003-metadata-single-home.md (status line, 2026-10-08) | Marked partially superseded: the Project field set is defined in `.github/PROJECT_FIELDS.md` | The board's fields changed after the ADR was accepted | #67 |
| .github/PROJECT_FIELDS.md (authority map, rule 1, "Where things are defined"), docs/setup/project-views.md | Effort row replaced by Estimate (number); Schedule (`Start`/`Target`) and Checkpoint rows added; Priority row notes that views filter by label; rule 1 keeps the planning fields on the Project board only. project-views.md lists `Status`, `Estimate`, `Start`, `Target`, `Checkpoint` and the Now / Roadmap / Checkpoint / Milestone / By area / Blocked views. Both say `Status` is set automatically (a status-sync workflow outside this repository, and PR and issue events) and that issues reach the board through its built-in Auto-add workflow (`is:issue is:open`), so this repository holds no board workflow or secret. PROJECT_FIELDS.md also says a parent issue's `Estimate` is cleared once it is split into sub-issues, and that the status sync runs before 00:00 and 12:00 Taipei time every day; project-views.md says pull requests are not on the board and that the board's Pull request linked to issue workflow moves an issue to `In Progress` | The Project board's planning fields changed; Effort is retired; the board's Status and enrollment are automated on the board | #65 |
| CONTRIBUTING.md, .github/PROJECT_FIELDS.md ("Where things are defined", Delivery checkpoint row), docs/adr/README.md (lifecycle, index) | The coarse type is described as the `type:bug` / `type:feature` labels; milestones are `M1`–`M4`; the ADR lifecycle allows `Accepted (Partially superseded <date>: …)`, and the index shows each ADR's status line | Native issue types cannot be applied on a personal account; the milestones group work by delivery checkpoint; part of an accepted decision can change without a new ADR | #69 |
| docs/setup/bootstrap.md (phase 3) | A note at the top of phase 3: the unchanged script still offers a `v0.1.0` milestone, so decline it | `scripts/bootstrap.sh` is not changed, while the milestones are `M1`–`M4` | #69 |
| AGENTS.md (Workflow, AI agent conventions), skills/agent-workflow/SKILL.md, skills/issue-writing/SKILL.md, skills/milestone-planning/SKILL.md, skills/release-management/SKILL.md (rule 5), skills/adr-writing/SKILL.md (rule 5), docs/adr/template.md (status line), docs/adr/ADR-0007-retire-agent-labels.md (status line) | The coarse type is carried by labels, added by hand for Bug and Feature; milestones are `M1`–`M4`, and release readiness is checked against open `priority:p0` / `priority:p1` issues instead of a milestone; `Ready` is computed by the status sync and does not mean an issue can be picked up; `In Progress` is set when a pull request is linked, not by hand; ADR-0007 is marked partially superseded; the ADR skill and template allow `Accepted (Partially superseded <date>: …)` | The board's `Status` is automated | #69 |
| docs/setup/bootstrap.md (phase 4) | A note at the top of phase 4: the unchanged script still creates a per-repository board with `Effort`, so skip the phase and check the shared board instead; and the script does not create Project views (instead of saying the API cannot) | `scripts/bootstrap.sh` is not changed for the shared board, and its phase 4 still creates a per-repository board, while the board is a shared user-level board | #67 |
| .github/labels.yml | `type:bug`/`type:feature` active (not commented out); `area:*` set is `update`/`health`/`queue`/`docs`/`ci` instead of `docs`/`skills`/`ci`/`governance` | Personal-account Type fallback is in use; areas renamed to this library's own domains | #18 |
| .github/workflows/ci.yml | `runs-on` reads `vars.CI_RUNNER_LABELS`; header comments trimmed to the shorter public-repo runner-cost rationale; PR-lint step comment moved next to the step | Split the single `RUNNER_LABELS` into one variable per workflow so jobs can run on different runners | #20 |
| .github/workflows/issue-labeler.yml | `runs-on` reads `vars.AUTOMATION_RUNNER_LABELS` | Same per-workflow runner-variable split | #15 |
| .github/workflows/maintenance.yml | `runs-on` reads `vars.MAINTENANCE_RUNNER_LABELS` | Same per-workflow runner-variable split | bootstrap |
| .github/workflows/release-please.yml | `runs-on` reads `vars.RELEASE_RUNNER_LABELS` | Same per-workflow runner-variable split | bootstrap |
| .gitignore | Adds `dist/`; adds `build/` and `CMakeUserPresets.json` | `make sbom` writes SBOM/licence output to `dist/`; `build/` holds the CMake build trees | #39 (licence tooling), #81 |
| .yamllint.yml | Ignores `build/` | The CMake build trees hold downloaded third-party YAML that is not ours to lint | #81 |
| SECURITY.md | Rewords the bootstrap-phase-6 paragraph to say this repo's copy of `scripts/bootstrap.sh` predates that phase, and points at `gh api ... security_and_analysis` instead | This repo's bootstrap script is older than the phase the template text describes | #18 |
| Makefile | `check` target runs `scripts/test_check_licenses.py` via `unittest` instead of `check-license-marker.sh`; adds `lint-licenses` and `sbom` targets (syft-based licence check and SBOM/licence-list output) | Licence hygiene and SBOM tooling; `lint-licenses` joined `lint` in #48 (see the row below) | #15, #23, #29, #32, #37, #39 |
| AGENTS.md | Runner-variable line lists four per-workflow variables instead of one; adds a "Repository policy" section (public-library commit rules: no org/site/equipment names, no captured data, SPDX headers, licence allowlist, no CLA) | Per-workflow runner split, and rules specific to a public standalone library | #15 (runners), #37 (policy section, licence allowlist line) |
| docs/adr/ADR-0008-event-workflow-logic-in-scripts.md | Issue number and date point at this repo's own issue (#14) instead of upstream's (#49); wording says the PR-lint script was "ported" from upstream #56 rather than written fresh; the upgrading-doc reference is qualified as upstream's; the status line marks it partially superseded (2026-10-16) by the PR-lint relation rule and its token use | Ported from upstream in one change rather than authored incrementally here; the PR lint's checks changed after the ADR was accepted | #15, #89, #91 |
| docs/setup/bootstrap.md | Reduced to the phases this repo's `scripts/bootstrap.sh` actually has | Only the phase-5 merge-settings block was ever synced from upstream after bootstrap; the rest are this repo's original, older phases (no phase 6/9, phase 2 misreports on personal accounts) | #13, bootstrap |
| docs/setup/licensing.md | Adds an "Adopter note" pointing out this repo predates upstream's phase 9 and has carried MIT attribution in `NOTICE` since bootstrap; "See also" links ADR-0004 by upstream URL | Explains why the phase-9 prompt described on the page never ran here | #18 |
| docs/setup/runners.md | Documents four variables (`CI_RUNNER_LABELS`, `AUTOMATION_RUNNER_LABELS`, `MAINTENANCE_RUNNER_LABELS`, `RELEASE_RUNNER_LABELS`) with a table, instead of the template's single `RUNNER_LABELS`; "measured" failure example is attributed to upstream, not this repo; ADR-0005 referenced by upstream URL | Per-workflow runner-variable split | #18 |
| scripts/bootstrap.sh | Older than the template; only the phase-5 merge-settings block matches upstream | Same as docs/setup/bootstrap.md — this repo's copy predates most later upstream phases | #18, #13, #3, bootstrap |
| scripts/install-ci-tools.sh | `RUNNER_LABELS` comment updated to `*_RUNNER_LABELS`; markdownlint-cli2 pin kept current with upstream | Per-workflow runner-variable split | #20 |
| skills/anti-patterns/SKILL.md | Inherited-licence-leak row says this repo chose Apache-2.0 and has carried template attribution in `NOTICE` since bootstrap, instead of describing the generic bootstrap-phase-9 mechanism | Documents this repo's actual licence outcome | #18 |
| skills/github-actions-hygiene/SKILL.md | Rule 1 lists the four per-workflow runner variables instead of one `RUNNER_LABELS` | Per-workflow runner-variable split | #18 |
| skills/issue-writing/SKILL.md | Area example is a generic placeholder (`<area:name — description, exactly as the Area option reads in .github/ISSUE_TEMPLATE/task.yml>`) instead of the template's literal `area:docs`/`area:ci` example | Same placeholder in all six sibling repos: four of them have no `area:docs`/`area:ci`, so the template v0.5.2 sync replaced the example everywhere to keep one patch applicable to all six | #18 |
| skills/labels-and-taxonomy/SKILL.md | Notes that this repo's older bootstrap phase 2 does not flag the coarse-Type-fallback-on-an-org-repo mistake, unlike upstream's | This repo's `scripts/bootstrap.sh` predates that phase-2 check | #18 |
| .github/workflows/ci.yml "Install CI tools" step | Runs a bare `make ci-tools` | The tool list lives in the Makefile (`CI_TOOLS`), so a tool this repository adds needs no YAML change | #48 |
| .github/workflows/ci.yml jobs, docs/setup/runners.md, skills/validation-ladder/SKILL.md | `make lint` and `make test` run as two parallel jobs, and the required `ci` job passes only when both succeeded, instead of one job that runs `make ci-pr` | Static analysis of the C++ code and two test builds no longer fit in one job's time limit | #135 follow-up |
| Makefile `lint` and `ci-tools` | `lint-licenses` added to `lint`; `ci-tools` installs `CI_TOOLS` by default and sends `EXTRA_CI_TOOLS` (syft) to `scripts/install-extra-tools.sh` | The licence check runs in CI with a pinned syft while `scripts/install-ci-tools.sh` stays identical to the template | #48 |
| CONTRIBUTING.md tool-install table | Adds a `syft` row | `make lint` now runs `lint-licenses`, which needs syft | #48 |
| Makefile (C++ build) | `lint` gains `lint-cpp`; `test` runs ctest on the `dev` and `asan-ubsan` builds instead of the template's placeholder; `lint-docs` skips `build/` in markdownlint; `CI_TOOLS`/`EXTRA_CI_TOOLS` add `cmake`, `ninja` and `libcurl`; `check-tool-versions` also runs `scripts/check-local-pins.sh`; `lint-licenses` and `sbom` skip `./build` | The C++ build is wired into `make` and CI (the Makefile is the only executable contract); build trees hold test-only downloads that are not delivered | #81, #53 |
| Makefile `check` | Also runs `scripts/check-sql.py src` and its tests `scripts/test_check_sql.py` | Every SQL statement of the disk queue names its columns, so the add-only schema stays readable by older versions (`make verify` enforces it) | #73 |
| scripts/install-extra-tools.sh | Also installs `cmake` and `ninja`, checksum verified, at the versions in `scripts/tool-pins.yocto`, and the libcurl development package from the runner's Ubuntu release | CI builds the C++ library with pinned build tools; the runner image has no libcurl headers | #81, #53 |
| AGENTS.md (AI agent conventions, Provenance), skills/agent-workflow/SKILL.md (rule 5), skills/anti-patterns/SKILL.md (Agent over-trust row and paragraph), docs/adr/ADR-0007-retire-agent-labels.md (status line) | Provenance is the PR author account only; commits carry no `Co-Authored-By` or other attribution trailers; ADR-0007 is marked partially superseded | Commits and PR bodies carry no attribution | #94, #95 |
| AGENTS.md (Code Review Rules) | Adds a "Code Review Rules" section before "Pointers": what a pull request review checks here (the linked issue and the documentation, update safety and data loss, public API and on-disk compatibility) and that formatting, naming, include order and anything `make lint` catches are out of scope | The template has no repository-specific review criteria; automated pull request review reads them from AGENTS.md | #96 |
| .github/workflows/release-please.yml (header comment), docs/adr/ADR-0002-release-flow.md (2026-12 Addendum), skills/release-management/SKILL.md (rule 1.2, auto-merge pitfall), CONTRIBUTING.md (Releases), scripts/bootstrap.sh (phase 5 comment) | The release PR may also merge through auto-merge that the maintainer enables with their own account, after approving the current head's runs and the PR, pinned to that head; never from a workflow or with a token | Runs on the bot-opened release PR wait for approval on every new head, so the human gate holds without a ruleset bypass | #126 |

## Local additions in template directories

Repo-only files under .github/, scripts/, skills/, docs/setup/, docs/adr/ and Makefile targets the template does not have.

| File or target | Purpose | Since |
| --- | --- | --- |
| scripts/check-licenses.py | Enforces the dependency licence allowlist (MIT/Apache-2.0/BSD/ISC plus notice-only licences) against `syft` JSON output | bootstrap |
| scripts/licence-exceptions.json | Named exceptions to the licence allowlist, each with a recorded reason | #37 |
| scripts/licence-table.tmpl | `syft` output template that adds a licence column to the third-party licence list `make sbom` writes | #39 |
| scripts/test_check_licenses.py | Unit tests for `scripts/check-licenses.py`, run by `make check` | #37 |
| Makefile `lint-licenses` | Runs `scripts/check-licenses.py` against the repo tree and every image in `SBOM_IMAGES` | #23 |
| Makefile `sbom` | Writes an SPDX SBOM and the third-party licence list to `dist/` | bootstrap |
| docs/template-drift.md | This inventory of deliberate differences from the template | #41 |
| scripts/tool-pins.extra | Pins for CI tools this repository adds (syft), read by `make check-tool-versions` | #48 |
| scripts/install-extra-tools.sh | Installs the tools pinned in `scripts/tool-pins.extra` and `scripts/tool-pins.yocto`, checksum verified; called by `make ci-tools` | #48, #81 |
| scripts/tool-pins.yocto | CMake/Ninja pins and the Yocto release they follow (plus Ninja's zip sha256), and the GoogleTest version and archive sha256 that `cmake/Dependencies.cmake` reads; a comparison the template's pin format cannot express | #81, #121 |
| scripts/check-local-pins.sh | Compares `scripts/tool-pins.yocto` with the recipes of the pinned Yocto release (openembedded-core, or another layer repository such as meta-openembedded); run by `make check-tool-versions` | #81, #121 |
| Makefile: `setup`, `configure`, `build`, `test-unit`, `test-sanitize`, `test-one`, `clean`, `lint-cpp` targets | Tool check, C++ build, test, single-test, clean and format/static-analysis entry points (CMake + Ninja + GoogleTest + clang-format/clang-tidy) | #81 |
| CMakeLists.txt, CMakePresets.json, cmake/, include/, src/, tests/ | CMake skeleton for the library (`dev`, `asan-ubsan` presets) | #81 |
| .clang-format, .clang-tidy | C++ formatting and static-analysis config for `lint-cpp` | #81 |
| tests/.clang-tidy | The same checks with a smaller static analyzer budget for the tests | #135 follow-up |
| docs/development.md | Build requirements, common commands and source layout | #81 |
| scripts/check-sql.py | Fails on `SELECT *` or an `INSERT` without a column list in any file under `src/`; run by `make check` | #73 |
| scripts/test_check_sql.py | Unit tests for `scripts/check-sql.py` against `tests/fixtures/sql_check/`, run by `make check` | #73 |
| packaging/systemd/ | Example unit that starts the installed application package | #80 |
| Makefile `ci-result`, scripts/check-ci-result.sh | The verdict of the required `ci` check over the `lint` and `test` jobs, and its test, run by `make check` | #135 follow-up |
| docs/disk-queue.md | Behaviour, errors, threads and schema rules of the disk-backed queue | #73 |

## Local rules that conflict with kit files

Local rules that the byte-identical kit files do not follow, kept that way on purpose so syncs stay byte-identical.

| Rule | Where it is stated | Kit files affected | Why not patched locally |
| --- | --- | --- | --- |
| Every source file starts with an SPDX identifier | AGENTS.md, "Repository policy" | Kit scripts under `scripts/` | No longer a conflict: since template v0.5.7 the kit scripts carry `SPDX-License-Identifier: MIT`, and the rule says template scripts keep that identifier while this library's own code uses Apache-2.0. Row kept so a sync does not re-stamp them |

## Updating this file

- Add a row in the same PR that introduces a deliberate difference from the template.
- Remove the row when the difference is dropped (the file matches the template again).
- Re-run the two commands above and re-baseline the tag reference when a new template release is taken.
