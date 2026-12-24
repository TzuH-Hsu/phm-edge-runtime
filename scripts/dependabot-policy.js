// SPDX-License-Identifier: MIT
'use strict';
// dependabot-policy.js — the logic behind .github/workflows/dependabot.yml.
//
// The workflow is a thin caller (ADR-0008): it mints a GitHub App token,
// reads the update metadata with dependabot/fetch-metadata, checks out the
// DEFAULT branch and runs `require('<workspace>/scripts/dependabot-policy.js')
// .run({github, context, core, updates})` inside actions/github-script.
// Everything that decides anything is here, exercised by
// scripts/dependabot-policy.test.js under plain node.
//
// The decision is fail-closed. An update is merged automatically only when
// the policy can positively classify every dependency in it; a missing or
// unknown field, or any case not explicitly allowed below, is a hold.
//
//   patch                                        -> auto
//   minor, previous version 1.0 or later         -> auto
//   minor below 1.0 of a non-dev dependency      -> hold
//   major of a production dependency             -> issue (tracking issue, PR held)
//   major of anything else                       -> hold
//   security fix that needs a major              -> hold
//   third-party GitHub Action (any update type)  -> hold
//   maintainer changed                           -> hold
//   matches an adopter hold rule                 -> hold
//
// The workflow does not run for GitHub Actions updates at all (it would run
// the updated actions with the App's key); the action rules above stay as a
// second line for a branch name the workflow's guard does not recognise.
//
// `auto` approves the pull request as the App and enables squash auto-merge
// pinned to the head commit; the ruleset still decides when it merges.
// Every run first withdraws what an earlier run granted (reset()), so a run
// that fails part-way leaves the pull request held, not merging.
// `hold` and `issue` never close the pull request: they comment with the
// reason and add the adopter's hold labels. Pull-request content (title,
// body, branch) is only ever read as data here.

const fs = require('fs');
const path = require('path');

const PATCH = 'version-update:semver-patch';
const MINOR = 'version-update:semver-minor';
const MAJOR = 'version-update:semver-major';
const UPDATE_TYPES = { [PATCH]: 'patch', [MINOR]: 'minor', [MAJOR]: 'major' };

// fetch-metadata's dependency types. Anything else is unknown, so a hold.
const DEPENDENCY_TYPES = ['direct:production', 'direct:development', 'indirect'];
// Actions published by GitHub itself. Every other owner is third-party: an
// action runs with the workflow's token, so a hijacked tag is a
// supply-chain path into every job that uses it.
const FIRST_PARTY_ACTION_OWNERS = ['actions', 'github', 'dependabot'];
// A fallback signal for a security update, used only when the alert lookup
// returned no advisory. These are Dependabot's own markers, not words that
// release notes quoted in the PR body would contain by chance.
const SECURITY_MARKERS = [/^dependabot\/[^/]+\/security\//, /This update includes a security fix/];

const MARKER = '<!-- dependabot-policy -->';
const EXTRA_FILE = path.join('scripts', 'dependabot-policy.extra.json');
const RULE_KEYS = ['ecosystem', 'directory', 'dependency', 'updateTypes', 'reason'];

const hold = (reason) => ({ action: 'hold', reason, majors: [] });

// Leading major number of a version, `v1.2.3`, `1.30.6-alpine`, `20` -> 1, 1, 20.
// Returns null when there is none (a digest, a branch name, empty).
function majorOf(version) {
  const m = String(version || '').match(/^v?(\d+)(?:[.\-+_]|$)/);
  return m ? Number(m[1]) : null;
}

// `owner/repo` or `owner/repo/path` -> `owner`.
const actionOwner = (name) => String(name).split('/')[0].toLowerCase();

const isAction = (u) => u.packageEcosystem === 'github_actions';
const isDev = (u) => u.dependencyType === 'direct:development' || isAction(u);

// `name` matches `pattern` exactly, or by prefix when the pattern ends in `*`.
function nameMatches(pattern, name) {
  return pattern.endsWith('*') ? name.startsWith(pattern.slice(0, -1)) : name === pattern;
}

// An adopter hold rule matches when every key it sets matches.
function ruleMatches(rule, u) {
  if (rule.ecosystem !== undefined && rule.ecosystem !== u.packageEcosystem) return false;
  if (rule.directory !== undefined && rule.directory !== u.directory) return false;
  if (rule.dependency !== undefined && !nameMatches(rule.dependency, u.dependencyName)) return false;
  if (rule.updateTypes !== undefined && !rule.updateTypes.includes(UPDATE_TYPES[u.updateType])) return false;
  return true;
}

// Why one dependency must be held, or null when it may proceed.
function holdReason(u, extra) {
  for (const field of ['dependencyName', 'packageEcosystem', 'directory', 'updateType', 'dependencyType', 'prevVersion', 'newVersion']) {
    if (typeof u[field] !== 'string' || u[field] === '') return `${u.dependencyName || 'a dependency'}: ${field} is missing`;
  }
  const name = u.dependencyName;
  if (!UPDATE_TYPES[u.updateType]) return `${name}: unknown update type ${u.updateType}`;
  if (!DEPENDENCY_TYPES.includes(u.dependencyType)) return `${name}: unknown dependency type ${u.dependencyType}`;
  if (majorOf(u.prevVersion) === null) return `${name}: cannot read the previous version ${u.prevVersion}`;
  if (u.maintainerChanges === true) return `${name}: the maintainers changed`;
  if (u.maintainerChanges !== false) return `${name}: maintainer-change flag is missing`;
  const rule = extra.hold.find((r) => ruleMatches(r, u));
  if (rule) return `${name}: ${rule.reason || 'matches a hold rule in scripts/dependabot-policy.extra.json'}`;
  if (isAction(u) && !FIRST_PARTY_ACTION_OWNERS.includes(actionOwner(name))) return `${name}: third-party action`;
  if (u.updateType === MAJOR) {
    if (u.ghsaId) return `${name}: the security fix (${u.ghsaId}) needs a major update`;
    if (isDev(u)) return `${name}: major update of a ${isAction(u) ? 'GitHub Action' : 'development dependency'}`;
    return null; // a production major: decide() turns it into a tracking issue
  }
  if (u.updateType === MINOR && !isDev(u) && majorOf(u.prevVersion) === 0) return `${name}: minor update below 1.0`;
  return null;
}

// updates: fetch-metadata `updated-dependencies-json` (one entry per
// dependency, also for grouped PRs). extra: validated adopter values.
// hints: { securityMarker } from the pull request itself.
function decide(updates, extra, hints = {}) {
  if (!Array.isArray(updates) || updates.length === 0) return hold('no update metadata');
  if (hints.securityMarker && !updates.some((u) => u && u.ghsaId)) {
    return hold('Dependabot marks this as a security update, but the alert lookup returned no advisory');
  }
  for (const u of updates) {
    if (!u || typeof u !== 'object') return hold('malformed update metadata');
    const reason = holdReason(u, extra);
    if (reason) return hold(reason);
  }
  const majors = updates.filter((u) => u.updateType === MAJOR);
  if (majors.length > 0) {
    return { action: 'issue', reason: `major update of a production dependency (${majors.map((u) => u.dependencyName).join(', ')})`, majors };
  }
  const kinds = [...new Set(updates.map((u) => UPDATE_TYPES[u.updateType]))].sort().join(' and ');
  return { action: 'auto', reason: `${kinds} update${updates.length > 1 ? 's' : ''} within policy`, majors: [] };
}

const isStringList = (v) => Array.isArray(v) && v.every((s) => typeof s === 'string' && s !== '');

// Validates the adopter file. Anything unexpected THROWS: a typo in a hold
// rule must stop the job, not silently match nothing and let updates merge.
function parseExtra(text) {
  const data = JSON.parse(text);
  if (!data || typeof data !== 'object' || Array.isArray(data)) throw new Error(`${EXTRA_FILE}: expected an object`);
  for (const key of Object.keys(data)) {
    if (!['hold', 'holdLabels', 'issueLabels'].includes(key)) throw new Error(`${EXTRA_FILE}: unknown key ${key}`);
  }
  // Default only ABSENT keys: `"hold": false` is a mistake to report, not an empty list.
  const pick = (k) => (Object.prototype.hasOwnProperty.call(data, k) ? data[k] : []);
  const extra = { hold: pick('hold'), holdLabels: pick('holdLabels'), issueLabels: pick('issueLabels') };
  if (!isStringList(extra.holdLabels)) throw new Error(`${EXTRA_FILE}: holdLabels must be a list of label names`);
  if (!isStringList(extra.issueLabels)) throw new Error(`${EXTRA_FILE}: issueLabels must be a list of label names`);
  if (!Array.isArray(extra.hold)) throw new Error(`${EXTRA_FILE}: hold must be a list of rules`);
  extra.hold.forEach((rule, i) => {
    const where = `${EXTRA_FILE}: hold[${i}]`;
    if (!rule || typeof rule !== 'object' || Array.isArray(rule)) throw new Error(`${where} must be an object`);
    const keys = Object.keys(rule);
    const unknown = keys.find((k) => !RULE_KEYS.includes(k));
    if (unknown) throw new Error(`${where}: unknown key ${unknown}`);
    if (!keys.some((k) => k !== 'reason')) throw new Error(`${where} matches every update; set at least one of ecosystem, directory, dependency, updateTypes`);
    for (const k of ['ecosystem', 'directory', 'dependency', 'reason']) {
      if (rule[k] !== undefined && (typeof rule[k] !== 'string' || rule[k] === '')) throw new Error(`${where}: ${k} must be a non-empty string`);
    }
    if (rule.updateTypes !== undefined && (!isStringList(rule.updateTypes) || rule.updateTypes.some((t) => !['patch', 'minor', 'major'].includes(t)))) {
      throw new Error(`${where}: updateTypes must list patch, minor or major`);
    }
  });
  return extra;
}

function readExtra(repoRoot) {
  return parseExtra(fs.readFileSync(path.join(repoRoot, EXTRA_FILE), 'utf8'));
}

function securityMarker(pr) {
  const ref = (pr.head && pr.head.ref) || '';
  return SECURITY_MARKERS.some((re) => re.test(ref) || re.test(pr.body || ''));
}

const trackingTitle = (u) => `Upgrade ${u.dependencyName} to ${majorOf(u.newVersion)}.x`;

// Creates the PR's single policy comment, or edits it, so a pull request that
// Dependabot rebases ten times still carries one comment.
async function upsertComment(github, repo, number, body) {
  const text = `${MARKER}\n${body}`;
  const comments = await github.paginate(github.rest.issues.listComments, { ...repo, issue_number: number, per_page: 100 });
  const mine = comments.find((c) => c.user && c.user.type === 'Bot' && String(c.body || '').startsWith(MARKER));
  if (mine) await github.rest.issues.updateComment({ ...repo, comment_id: mine.id, body: text });
  else await github.rest.issues.createComment({ ...repo, issue_number: number, body: text });
}

// Opens the tracking issue for one production major, or comments on the open
// one with the same title. Returns its number.
async function trackMajor(github, repo, pr, u, labels) {
  const title = trackingTitle(u);
  const open = await github.paginate(github.rest.issues.listForRepo, { ...repo, state: 'open', per_page: 100 });
  const found = open.find((i) => !i.pull_request && i.title === title);
  const line = `Dependabot opened #${pr.number}: \`${u.dependencyName}\` ${u.prevVersion} → ${u.newVersion} (${u.packageEcosystem}, \`${u.directory}\`).`;
  if (found) {
    await github.rest.issues.createComment({ ...repo, issue_number: found.number, body: line });
    return found.number;
  }
  const body = [
    line,
    '',
    'The Dependabot policy does not merge major updates of production dependencies automatically. Plan the upgrade here; the pull request stays open and its CI run shows whether the new major builds as is.',
  ].join('\n');
  const created = await github.rest.issues.create({ ...repo, title, body, labels });
  return created.data.number;
}

const APPROVAL_PREFIX = 'Approved by the Dependabot policy:';

async function enableAutoMerge(github, pr) {
  await github.graphql(
    `mutation($id: ID!, $oid: GitObjectID!) {
      enablePullRequestAutoMerge(input: { pullRequestId: $id, mergeMethod: SQUASH, expectedHeadOid: $oid }) { clientMutationId }
    }`,
    { id: pr.node_id, oid: pr.head.sha },
  );
}

// GitHub refuses auto-merge on a pull request whose requirements are already
// met ("clean status") — the checks finished before this run approved it, or
// the job was rerun. Merge it now instead, pinned to the approved head (a
// newer head makes the merge fail rather than land unevaluated code), as
// `gh pr merge --auto` does. Returns 'auto-merge' or 'merged'.
async function mergeWhenReady(github, repo, pr) {
  try {
    await enableAutoMerge(github, pr);
    return 'auto-merge';
  } catch (err) {
    if (!/clean status/i.test(String(err && err.message))) throw err;
    await github.rest.pulls.merge({ ...repo, pull_number: pr.number, sha: pr.head.sha, merge_method: 'squash' });
    return 'merged';
  }
}

// Decides whether this run may mint the App token and evaluate the update:
// only Dependabot's own push to its own pull request, and only when both
// credentials exist. A human's fix-up commit was never evaluated, so it gets
// the reset and nothing else. Sets the step output `present`.
function gate({ context, core, hasClientId, hasKey }) {
  const actor = context.actor;
  let present = false;
  if (!isDependabotPr(context.payload.pull_request)) {
    core.notice('Dependabot policy: not a Dependabot pull request; nothing to evaluate.');
  } else if (actor !== 'dependabot[bot]') {
    core.notice(`Dependabot policy: a push by ${actor} is not evaluated; the earlier policy approval, if any, was withdrawn.`);
  } else if (hasClientId !== 'true' || hasKey !== 'true') {
    core.notice('Dependabot policy skipped: the DEPBOT_APP_CLIENT_ID and DEPBOT_APP_PRIVATE_KEY Dependabot secrets are not both set (docs/setup/dependabot.md).');
  } else {
    present = true;
  }
  core.setOutput('present', String(present));
  // The App token is minted whenever the credentials are set, also for a push
  // that is not evaluated, so the policy's auto-merge can be turned off (#135).
  core.setOutput('credentials', String(isDependabotPr(context.payload.pull_request) && hasClientId === 'true' && hasKey === 'true'));
  return present;
}

// Withdraws what an earlier run granted, BEFORE anything new is decided: the
// policy's own approvals are dismissed and auto-merge that the same account
// enabled is turned off. A run that then fails — a bad extra file, a failed
// token or metadata step, a cancelled job, credentials removed — leaves the
// pull request waiting for a human, never merging a new head on an approval
// given to an old one (rulesets often keep approvals across pushes). The
// workflow calls this first with GITHUB_TOKEN, before anything that can fail,
// then again with the App token; run() calls it once more. GitHub refuses
// GITHUB_TOKEN the auto-merge mutation unless the job also holds
// `contents: write`, which the job does not take (issue #135): with
// `autoMergeBestEffort` that refusal is a notice and the auto-merge is left
// for the App-token call, while the dismissal stands. Auto-merge a human
// enabled is left alone. Returns the live pull request, read from the API
// rather than the event payload.
async function reset({ github, context, core, appLogin, autoMergeBestEffort = false }) {
  const repo = context.repo;
  const number = context.payload.pull_request.number;
  const pr = (await github.rest.pulls.get({ ...repo, pull_number: number })).data;
  const reviews = await github.paginate(github.rest.pulls.listReviews, { ...repo, pull_number: number, per_page: 100 });
  // The policy's accounts: the App's login when the caller knows it, plus the
  // author of any policy review in ANY state — a review someone already
  // dismissed still identifies who enabled the auto-merge.
  const isPolicyReview = (r) => r.user && r.user.type === 'Bot' && String(r.body || '').startsWith(APPROVAL_PREFIX);
  const logins = new Set(reviews.filter(isPolicyReview).map((r) => r.user.login));
  if (appLogin) logins.add(appLogin);
  const approved = reviews.filter((r) => r.state === 'APPROVED' && logins.has(r.user && r.user.login));
  for (const r of approved) {
    await github.rest.pulls.dismissReview({ ...repo, pull_number: number, review_id: r.id, message: 'Withdrawn: the Dependabot policy re-evaluates every push.', event: 'DISMISS' });
  }
  const by = pr.auto_merge && pr.auto_merge.enabled_by && pr.auto_merge.enabled_by.login;
  let disabled = Boolean(by && logins.has(by));
  if (disabled) {
    try {
      await github.graphql(
        `mutation($id: ID!) { disablePullRequestAutoMerge(input: { pullRequestId: $id }) { clientMutationId } }`,
        { id: pr.node_id },
      );
      pr.auto_merge = null;
    } catch (err) {
      if (!autoMergeBestEffort || !isRefused(err)) throw err;
      disabled = false;
      core.notice('Dependabot policy: this token may not turn off auto-merge; the App token step does.');
    }
  }
  if (approved.length > 0 || disabled) core.info(`Withdrew ${approved.length} earlier policy approval(s)${disabled ? ' and auto-merge' : ''}.`);
  return pr;
}

// GitHub's answer when the token lacks a permission the mutation needs: a
// GraphQL error "Resource not accessible by integration" or an HTTP 403.
function isRefused(err) {
  if (err && err.status === 403) return true;
  const messages = [err && err.message, ...((err && err.errors) || []).map((e) => e && e.message)];
  return messages.some((m) => /Resource not accessible by integration/.test(String(m || '')));
}

const isDependabotPr = (pr) => Boolean(pr && pr.user && pr.user.login === 'dependabot[bot]');

async function run({ github, context, core, updates, appLogin, repoRoot = process.env.GITHUB_WORKSPACE }) {
  if (!isDependabotPr(context.payload.pull_request)) {
    core.notice('Not a Dependabot pull request; nothing to do.');
    return { action: 'skip' };
  }
  const repo = context.repo;
  const pr = await reset({ github, context, core, appLogin });
  // The metadata describes the event's head. If Dependabot pushed again since,
  // a newer run evaluates that head; approving here would pin an approval to a
  // commit this run never looked at.
  const eventHead = context.payload.pull_request.head && context.payload.pull_request.head.sha;
  if (!eventHead || pr.head.sha !== eventHead) {
    core.notice(`The pull request moved on (${eventHead} -> ${pr.head.sha}); the run for the new head decides.`);
    return { action: 'stale' };
  }
  const extra = readExtra(repoRoot);
  const decision = decide(updates, extra, { securityMarker: securityMarker(pr) });
  const runUrl = `${context.serverUrl}/${repo.owner}/${repo.repo}/actions/runs/${context.runId}`;
  // The run page shows the exact policy and metadata used. Not context.sha:
  // on pull_request that is the PR's merge commit, not the default branch
  // the policy was loaded from.
  const policy = `Policy: \`scripts/dependabot-policy.js\` on the default branch · [run](${runUrl})`;
  core.info(`Decision: ${decision.action} — ${decision.reason}`);

  if (decision.action === 'auto') {
    await github.rest.pulls.createReview({ ...repo, pull_number: pr.number, commit_id: pr.head.sha, event: 'APPROVE', body: `${APPROVAL_PREFIX} ${decision.reason}.\n\n${policy}` });
    const how = await mergeWhenReady(github, repo, pr);
    for (const name of extra.holdLabels) {
      if ((pr.labels || []).some((l) => l.name === name)) await github.rest.issues.removeLabel({ ...repo, issue_number: pr.number, name });
    }
    const done = how === 'merged'
      ? `Merged: ${decision.reason}. Every merge requirement was already met.`
      : `Auto-merge enabled: ${decision.reason}. The merge still waits for the required checks and reviews.`;
    await upsertComment(github, repo, pr.number, `${done}\n\n${policy}`);
    return decision;
  }

  // hold or issue: reset() already withdrew any approval and auto-merge; never close
  let text = `Held for a human: ${decision.reason}.`;
  if (decision.action === 'issue') {
    const numbers = [];
    for (const u of decision.majors) numbers.push(await trackMajor(github, repo, pr, u, extra.issueLabels));
    text += ` Tracking: ${numbers.map((n) => `#${n}`).join(', ')}.`;
  }
  if (extra.holdLabels.length > 0) await github.rest.issues.addLabels({ ...repo, issue_number: pr.number, labels: extra.holdLabels });
  await upsertComment(github, repo, pr.number, `${text}\n\n${policy}`);
  return decision;
}

module.exports = { run, reset, gate, mergeWhenReady, isDependabotPr, decide, holdReason, parseExtra, readExtra, majorOf, ruleMatches, securityMarker, trackingTitle, MARKER, APPROVAL_PREFIX, PATCH, MINOR, MAJOR, FIRST_PARTY_ACTION_OWNERS };
