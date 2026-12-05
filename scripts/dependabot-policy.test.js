// SPDX-License-Identifier: MIT
'use strict';
// dependabot-policy.test.js — exercises scripts/dependabot-policy.js under
// plain node. Run by scripts/check-node-tests.sh from `make check`. The
// update metadata has the shape of dependabot/fetch-metadata's
// `updated-dependencies-json`; GitHub is a recording stub.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const P = require('./dependabot-policy.js');

const NONE = { hold: [], holdLabels: [], issueLabels: [] };

const dep = (over = {}) => ({
  dependencyName: 'requests',
  dependencyType: 'direct:production',
  updateType: P.MINOR,
  directory: '/',
  packageEcosystem: 'pip',
  targetBranch: '',
  prevVersion: '2.31.0',
  newVersion: '2.32.0',
  compatScore: 0,
  maintainerChanges: false,
  dependencyGroup: '',
  alertState: '',
  ghsaId: '',
  cvss: 0,
  ...over,
});
const decide = (updates, extra = NONE, hints) => P.decide(updates, extra, hints);

// --- what is automatic ---------------------------------------------------

test('a patch is automatic', () => {
  assert.equal(decide([dep({ updateType: P.PATCH, newVersion: '2.31.1' })]).action, 'auto');
});

test('a minor at 1.0 or later is automatic', () => {
  const d = decide([dep()]);
  assert.equal(d.action, 'auto');
  assert.equal(d.reason, 'minor update within policy');
});

test('a security patch follows the normal rules (it is automatic)', () => {
  assert.equal(decide([dep({ updateType: P.PATCH, ghsaId: 'GHSA-xxxx-yyyy-zzzz' })], NONE, { securityMarker: true }).action, 'auto');
});

test('a minor of a 0.x development dependency is automatic: CI is its whole check', () => {
  assert.equal(decide([dep({ dependencyType: 'direct:development', prevVersion: '0.4.1', newVersion: '0.5.0' })]).action, 'auto');
});

test('a first-party action minor is automatic', () => {
  assert.equal(decide([dep({ dependencyName: 'actions/checkout', packageEcosystem: 'github_actions', prevVersion: '7.0.1', newVersion: '7.1.0' })]).action, 'auto');
});

test('a grouped PR is automatic only when every member is', () => {
  const d = decide([dep(), dep({ dependencyName: 'idna', updateType: P.PATCH })]);
  assert.equal(d.action, 'auto');
  assert.equal(d.reason, 'minor and patch updates within policy');
  assert.equal(decide([dep(), dep({ dependencyName: 'idna', prevVersion: '0.9.0', newVersion: '0.10.0' })]).action, 'hold');
});

// --- fail-closed: missing or unknown input --------------------------------

test('no metadata, or an empty list, is a hold', () => {
  for (const u of [undefined, null, [], {}, 'x']) assert.equal(decide(u).action, 'hold');
});

test('a malformed entry is a hold', () => {
  assert.equal(decide([dep(), null]).action, 'hold');
  assert.equal(decide([42]).action, 'hold');
});

for (const field of ['dependencyName', 'packageEcosystem', 'directory', 'updateType', 'dependencyType', 'prevVersion', 'newVersion']) {
  test(`a missing ${field} is a hold`, () => {
    for (const v of [undefined, null, '']) {
      const d = decide([dep({ [field]: v, updateType: field === 'updateType' ? v : P.PATCH })]);
      assert.equal(d.action, 'hold', `${field}=${v}`);
      assert.match(d.reason, new RegExp(`${field} is missing`));
    }
  });
}

test('an unknown update type is a hold', () => {
  assert.match(decide([dep({ updateType: 'version-update:semver-prerelease' })]).reason, /unknown update type/);
});

test('an unknown dependency type is a hold', () => {
  assert.match(decide([dep({ dependencyType: 'direct:optional' })]).reason, /unknown dependency type/);
});

test('an unreadable previous version is a hold', () => {
  for (const v of ['sha256:abc', 'main', 'latest', 'x1.0']) {
    assert.match(decide([dep({ prevVersion: v })]).reason, /cannot read the previous version/, v);
  }
});

test('a missing maintainer-change flag is a hold; a changed maintainer is a hold', () => {
  assert.match(decide([dep({ maintainerChanges: undefined })]).reason, /maintainer-change flag is missing/);
  assert.match(decide([dep({ maintainerChanges: true })]).reason, /maintainers changed/);
});

// --- explicit holds --------------------------------------------------------

test('a minor below 1.0 of a production or indirect dependency is a hold', () => {
  for (const dependencyType of ['direct:production', 'indirect']) {
    assert.match(decide([dep({ dependencyType, prevVersion: '0.55.0', newVersion: '0.56.0' })]).reason, /minor update below 1\.0/);
  }
  assert.equal(decide([dep({ prevVersion: 'v0.3.1', newVersion: 'v0.4.0' })]).action, 'hold');
});

test('a patch below 1.0 is still automatic', () => {
  assert.equal(decide([dep({ updateType: P.PATCH, prevVersion: '0.55.0', newVersion: '0.55.1' })]).action, 'auto');
});

test('a third-party action is a hold whatever the update type', () => {
  for (const updateType of [P.PATCH, P.MINOR, P.MAJOR]) {
    const d = decide([dep({ dependencyName: 'tj-actions/changed-files', packageEcosystem: 'github_actions', updateType, prevVersion: '44.0.0', newVersion: '44.0.1' })]);
    assert.match(d.reason, /third-party action/);
  }
});

test('first-party owners are matched case-insensitively, by owner only', () => {
  assert.equal(decide([dep({ dependencyName: 'GitHub/codeql-action/init', packageEcosystem: 'github_actions', updateType: P.PATCH, prevVersion: '4.1.0', newVersion: '4.1.1' })]).action, 'auto');
  assert.equal(decide([dep({ dependencyName: 'actions-x/checkout', packageEcosystem: 'github_actions', updateType: P.PATCH })]).action, 'hold');
});

test('a major of a development dependency or an action is a hold, not an issue', () => {
  assert.match(decide([dep({ dependencyType: 'direct:development', updateType: P.MAJOR, prevVersion: '30.0.0', newVersion: '31.0.0' })]).reason, /development dependency/);
  assert.match(decide([dep({ dependencyName: 'actions/checkout', packageEcosystem: 'github_actions', updateType: P.MAJOR, prevVersion: '7.0.1', newVersion: '8.0.0' })]).reason, /GitHub Action/);
});

test('a security fix that needs a major is a hold, never an issue', () => {
  const d = decide([dep({ updateType: P.MAJOR, prevVersion: '1.9.0', newVersion: '2.0.0', ghsaId: 'GHSA-aaaa-bbbb-cccc' })]);
  assert.equal(d.action, 'hold');
  assert.match(d.reason, /GHSA-aaaa-bbbb-cccc/);
});

test("Dependabot's security marker without an advisory is a hold (the lookup failed)", () => {
  assert.match(decide([dep({ updateType: P.PATCH })], NONE, { securityMarker: true }).reason, /alert lookup returned no advisory/);
});

test('an adopter hold rule matches on every key it sets', () => {
  const extra = { ...NONE, hold: [{ ecosystem: 'npm_and_yarn', directory: '/web', updateTypes: ['minor'], reason: 'frontend minor waits for visual tests' }] };
  const web = (over) => dep({ packageEcosystem: 'npm_and_yarn', directory: '/web', dependencyName: 'react', prevVersion: '19.3.0', newVersion: '19.4.0', ...over });
  assert.equal(decide([web()], extra).reason, 'react: frontend minor waits for visual tests');
  assert.equal(decide([web({ updateType: P.PATCH })], extra).action, 'auto');
  assert.equal(decide([web({ directory: '/' })], extra).action, 'auto');
});

test('an adopter hold rule on a dependency name, exact or by prefix', () => {
  const extra = { ...NONE, hold: [{ dependency: 'timescale/timescaledb' }, { dependency: '@types/*' }] };
  assert.match(decide([dep({ dependencyName: 'timescale/timescaledb', updateType: P.PATCH })], extra).reason, /hold rule/);
  assert.equal(decide([dep({ dependencyName: 'timescale/timescaledb-ha', updateType: P.PATCH })], extra).action, 'auto');
  assert.equal(decide([dep({ dependencyName: '@types/node', updateType: P.PATCH })], extra).action, 'hold');
});

test('an adopter hold rule wins over the tracking issue for a production major', () => {
  const extra = { ...NONE, hold: [{ dependency: 'pgqueuer' }] };
  assert.equal(decide([dep({ dependencyName: 'pgqueuer', updateType: P.MAJOR, prevVersion: '1.4.0', newVersion: '2.0.0' })], extra).action, 'hold');
});

// --- tracking issue --------------------------------------------------------

test('a major of a production dependency becomes a tracking issue', () => {
  const d = decide([dep({ dependencyName: 'pgqueuer', updateType: P.MAJOR, prevVersion: '1.4.0', newVersion: '2.0.0' })]);
  assert.equal(d.action, 'issue');
  assert.deepEqual(d.majors.map((u) => u.dependencyName), ['pgqueuer']);
  assert.equal(P.trackingTitle(d.majors[0]), 'Upgrade pgqueuer to 2.x');
});

test('a group with a production major and a held member is a hold', () => {
  assert.equal(decide([dep({ updateType: P.MAJOR, prevVersion: '1.0.0', newVersion: '2.0.0' }), dep({ maintainerChanges: true })]).action, 'hold');
});

// --- helpers ---------------------------------------------------------------

test('majorOf reads the leading major of common version shapes', () => {
  assert.equal(P.majorOf('1.2.3'), 1);
  assert.equal(P.majorOf('v0.9'), 0);
  assert.equal(P.majorOf('1.30.6-alpine'), 1);
  assert.equal(P.majorOf('26'), 26);
  assert.equal(P.majorOf('2024.10.1'), 2024);
  assert.equal(P.majorOf('sha256:0a1b'), null);
  assert.equal(P.majorOf(''), null);
  assert.equal(P.majorOf(undefined), null);
});

test('securityMarker reads only Dependabot\'s own markers', () => {
  assert.equal(P.securityMarker({ head: { ref: 'dependabot/pip/security/requests-2.32.0' }, body: '' }), true);
  assert.equal(P.securityMarker({ head: { ref: 'dependabot/pip/requests-2.32.0' }, body: 'This update includes a security fix.' }), true);
  assert.equal(P.securityMarker({ head: { ref: 'dependabot/pip/requests-2.32.0' }, body: 'Release notes: fixes a security issue in redirects' }), false);
  assert.equal(P.securityMarker({}), false);
});

// --- the adopter file ------------------------------------------------------

// The repository's own values, whatever they are: a typo here must fail
// `make check`, not the first Dependabot run. (The template ships it empty;
// an adopter fills it in without touching this test.)
test('the repository\'s extra file is valid', () => {
  const extra = P.readExtra(path.join(__dirname, '..'));
  for (const key of ['hold', 'holdLabels', 'issueLabels']) assert.ok(Array.isArray(extra[key]), key);
});

test('parseExtra defaults absent keys', () => {
  assert.deepEqual(P.parseExtra('{}'), NONE);
});

test('parseExtra rejects anything it does not understand', () => {
  const bad = [
    '[]', 'null', '"x"', '{"neverAuto": []}',
    '{"holdLabels": "needs-decision"}', '{"holdLabels": [""]}', '{"issueLabels": [1]}',
    '{"hold": {}}', '{"hold": [null]}', '{"hold": [[]]}',
    '{"hold": [{}]}', '{"hold": [{"reason": "everything"}]}',
    '{"hold": [{"dependecy": "x"}]}', '{"hold": [{"dependency": ""}]}', '{"hold": [{"directory": 1}]}',
    '{"hold": [{"updateTypes": "minor"}]}', '{"hold": [{"updateTypes": ["semver-minor"]}]}',
    '{"hold": false}', '{"hold": 0}', '{"hold": ""}', '{"hold": null}', '{"holdLabels": false}', '{"issueLabels": null}',
  ];
  for (const text of bad) assert.throws(() => P.parseExtra(text), undefined, text);
  assert.throws(() => P.parseExtra('{not json'), SyntaxError);
});

// --- run() against a recording GitHub stub ---------------------------------

function stubGitHub({ comments = [], issues = [], reviews = [], live = {}, graphqlError = null, disableError = null } = {}) {
  const calls = [];
  const rec = (name, ret = {}) => async (args) => { calls.push([name, args]); return typeof ret === 'function' ? ret(args) : ret; };
  const listComments = rec('listComments');
  const listForRepo = rec('listForRepo');
  const listReviews = rec('listReviews');
  const github = {
    calls,
    paginate: async (fn, args) => { await fn(args); if (fn === listComments) return comments; if (fn === listForRepo) return issues; if (fn === listReviews) return reviews; return []; },
    graphql: async (query, vars) => {
      const name = /enable/.test(query) ? 'enableAutoMerge' : 'disableAutoMerge';
      calls.push([name, vars]);
      if (name === 'enableAutoMerge' && graphqlError) throw new Error(graphqlError);
      if (name === 'disableAutoMerge' && disableError) throw disableError;
      return {};
    },
    rest: {
      pulls: {
        get: rec('getPull', (args) => ({ data: { ...LIVE_PR, number: args.pull_number, ...live } })),
        listReviews,
        dismissReview: rec('dismissReview'),
        createReview: rec('createReview'),
        merge: rec('merge'),
      },
      issues: {
        listComments, listForRepo,
        createComment: rec('createComment'),
        updateComment: rec('updateComment'),
        create: rec('createIssue', { data: { number: 77 } }),
        addLabels: rec('addLabels'),
        removeLabel: rec('removeLabel'),
      },
    },
  };
  return github;
}

const LIVE_PR = { node_id: 'PR_node', user: { login: 'dependabot[bot]' }, head: { sha: 'headsha', ref: 'dependabot/pip/requests-2.32.0' }, body: '', labels: [], auto_merge: null };

function setup(extra = NONE, prOver = {}) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'depbot-'));
  fs.mkdirSync(path.join(root, 'scripts'));
  fs.writeFileSync(path.join(root, 'scripts', 'dependabot-policy.extra.json'), JSON.stringify(extra));
  const pr = {
    number: 12, node_id: 'PR_node', user: { login: 'dependabot[bot]' }, head: { sha: 'headsha', ref: 'dependabot/pip/requests-2.32.0' },
    body: '', labels: [], auto_merge: null, ...prOver,
  };
  const context = { payload: { pull_request: pr }, repo: { owner: 'o', repo: 'r' }, serverUrl: 'https://github.com', runId: 9, sha: '0123456789abcdef' };
  const core = { notes: [], notice(m) { this.notes.push(m); }, info() {} };
  return { root, context, core };
}

const RESET = ['getPull', 'listReviews'];
const names = (github) => github.calls.map((c) => c[0]);
const after = (github) => names(github).slice(RESET.length);

test('run: auto approves at the head commit, enables squash auto-merge pinned to it, and comments once', async () => {
  const github = stubGitHub();
  const { root, context, core } = setup();
  const d = await P.run({ github, context, core, updates: [dep()], repoRoot: root });
  assert.equal(d.action, 'auto');
  assert.deepEqual(names(github), [...RESET, 'createReview', 'enableAutoMerge', 'listComments', 'createComment']);
  const review = github.calls[2][1];
  assert.equal(review.event, 'APPROVE');
  assert.equal(review.commit_id, 'headsha');
  assert.match(review.body, /minor update within policy/);
  assert.match(review.body, /https:\/\/github\.com\/o\/r\/actions\/runs\/9/);
  assert.match(review.body, new RegExp(`^${P.APPROVAL_PREFIX}`));
  assert.deepEqual(github.calls[3][1], { id: 'PR_node', oid: 'headsha' });
  assert.ok(github.calls[5][1].body.startsWith(P.MARKER));
});

test('run: auto removes hold labels a previous run added', async () => {
  const github = stubGitHub();
  github.rest.pulls.get = async (args) => ({ data: { ...LIVE_PR, number: args.pull_number, labels: [{ name: 'needs-decision' }] } });
  const { root, context, core } = setup({ holdLabels: ['needs-decision'] });
  await P.run({ github, context, core, updates: [dep()], repoRoot: root });
  assert.deepEqual(github.calls.find((c) => c[0] === 'removeLabel')[1].name, 'needs-decision');
});

test('run: hold never approves, never merges, never closes; it labels and edits its one comment', async () => {
  const github = stubGitHub({ comments: [{ id: 5, user: { type: 'Bot' }, body: `${P.MARKER}\nold` }] });
  const { root, context, core } = setup({ holdLabels: ['needs-decision'] });
  const d = await P.run({ github, context, core, updates: [dep({ prevVersion: '0.1.0', newVersion: '0.2.0' })], repoRoot: root });
  assert.equal(d.action, 'hold');
  assert.deepEqual(after(github), ['addLabels', 'listComments', 'updateComment']);
  assert.deepEqual(github.calls[2][1].labels, ['needs-decision']);
  assert.equal(github.calls[4][1].comment_id, 5);
  assert.match(github.calls[4][1].body, /Held for a human: requests: minor update below 1\.0/);
});

const BOT = { login: 'policy-app[bot]', type: 'Bot' };
const mineApproval = { id: 3, state: 'APPROVED', user: BOT, body: `${P.APPROVAL_PREFIX} patch update within policy.` };

test('reset: withdraws only the policy\'s own approvals, and auto-merge only when the same account enabled it', async () => {
  const reviews = [mineApproval, { id: 4, state: 'APPROVED', user: { login: 'alice', type: 'User' }, body: 'lgtm' }, { id: 6, state: 'APPROVED', user: { login: 'other[bot]', type: 'Bot' }, body: 'ok' }];
  const github = stubGitHub({ reviews, live: { auto_merge: { enabled_by: BOT } } });
  const { context, core } = setup();
  const pr = await P.reset({ github, context, core });
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'dismissReview', 'disableAutoMerge']);
  assert.equal(github.calls[2][1].review_id, 3);
  assert.equal(pr.auto_merge, null);
});

test('reset: leaves auto-merge a human enabled', async () => {
  const github = stubGitHub({ reviews: [mineApproval], live: { auto_merge: { enabled_by: { login: 'alice' } } } });
  const { context, core } = setup();
  await P.reset({ github, context, core });
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'dismissReview']);
});

test('reset: a policy review someone already dismissed still identifies the auto-merge to turn off', async () => {
  const github = stubGitHub({ reviews: [{ ...mineApproval, state: 'DISMISSED' }], live: { auto_merge: { enabled_by: BOT } } });
  const { context, core } = setup();
  await P.reset({ github, context, core });
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'disableAutoMerge']);
});

test('reset: the App login, when known, identifies its auto-merge without any review', async () => {
  const github = stubGitHub({ live: { auto_merge: { enabled_by: BOT } } });
  const { context, core } = setup();
  await P.reset({ github, context, core, appLogin: BOT.login });
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'disableAutoMerge']);
});

test('run: a head that moved on since the event is left to the newer run', async () => {
  const github = stubGitHub({ live: { head: { sha: 'newer', ref: 'dependabot/pip/requests-2.33.0' } } });
  const { root, context, core } = setup();
  assert.deepEqual(await P.run({ github, context, core, updates: [dep()], repoRoot: root }), { action: 'stale' });
  assert.deepEqual(names(github), RESET);
});

const refused = () => Object.assign(new Error('Request failed due to following response errors:\n - Resource not accessible by integration'),
  { errors: [{ message: 'Resource not accessible by integration' }] });

test('reset: with GITHUB_TOKEN a refused auto-merge mutation leaves it to the App token, the dismissal stands (#135)', async () => {
  const github = stubGitHub({ reviews: [mineApproval], live: { auto_merge: { enabled_by: BOT } }, disableError: refused() });
  const { context, core } = setup();
  const notices = []; core.notice = (m) => notices.push(m);
  const pr = await P.reset({ github, context, core, autoMergeBestEffort: true });
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'dismissReview', 'disableAutoMerge']);
  assert.deepEqual(pr.auto_merge, { enabled_by: BOT }, 'still on: the App-token call turns it off');
  assert.match(notices.join('\n'), /App token step/);
});

test('reset: an HTTP 403 counts as refused too', async () => {
  const github = stubGitHub({ live: { auto_merge: { enabled_by: BOT } }, disableError: Object.assign(new Error('Forbidden'), { status: 403 }) });
  const { context, core } = setup();
  core.notice = () => {};
  await P.reset({ github, context, core, appLogin: BOT.login, autoMergeBestEffort: true });
});

test('reset: without autoMergeBestEffort (the App token) a refusal fails the run', async () => {
  const github = stubGitHub({ live: { auto_merge: { enabled_by: BOT } }, disableError: refused() });
  const { context, core } = setup();
  await assert.rejects(P.reset({ github, context, core, appLogin: BOT.login }), /Resource not accessible/);
});

test('reset: any other auto-merge error fails the run even when best-effort', async () => {
  const github = stubGitHub({ live: { auto_merge: { enabled_by: BOT } }, disableError: new Error('Something went wrong') });
  const { context, core } = setup();
  await assert.rejects(P.reset({ github, context, core, appLogin: BOT.login, autoMergeBestEffort: true }), /Something went wrong/);
});

test('reset: nothing of ours, nothing touched', async () => {
  const github = stubGitHub({ live: { auto_merge: { enabled_by: BOT } } });
  const { context, core } = setup();
  await P.reset({ github, context, core });
  assert.deepEqual(names(github), RESET);
});

test('run: a hold after an earlier approval withdraws it and the auto-merge, and does not approve again', async () => {
  const github = stubGitHub({ reviews: [mineApproval], live: { auto_merge: { enabled_by: BOT } } });
  const { root, context, core } = setup();
  await P.run({ github, context, core, updates: [dep({ maintainerChanges: true })], repoRoot: root });
  assert.deepEqual(names(github).slice(0, 4), ['getPull', 'listReviews', 'dismissReview', 'disableAutoMerge']);
  assert.ok(!names(github).includes('createReview'));
  assert.ok(!names(github).includes('enableAutoMerge'));
});

test('run: a hold with no hold labels only comments', async () => {
  const github = stubGitHub();
  const { root, context, core } = setup();
  await P.run({ github, context, core, updates: [], repoRoot: root });
  assert.deepEqual(after(github), ['listComments', 'createComment']);
});

test('run: a production major opens a tracking issue with the adopter labels and links it', async () => {
  const github = stubGitHub();
  const { root, context, core } = setup({ issueLabels: ['type:chore'] });
  const d = await P.run({ github, context, core, updates: [dep({ dependencyName: 'pgqueuer', updateType: P.MAJOR, prevVersion: '1.4.0', newVersion: '2.0.0' })], repoRoot: root });
  assert.equal(d.action, 'issue');
  const created = github.calls.find((c) => c[0] === 'createIssue')[1];
  assert.equal(created.title, 'Upgrade pgqueuer to 2.x');
  assert.deepEqual(created.labels, ['type:chore']);
  assert.match(created.body, /#12/);
  assert.match(github.calls.at(-1)[1].body, /Tracking: #77\./);
  assert.ok(!names(github).includes('createReview'));
});

test('run: a production major comments on the open tracking issue instead of opening another', async () => {
  const github = stubGitHub({ issues: [{ number: 40, title: 'Upgrade pgqueuer to 2.x', pull_request: {} }, { number: 41, title: 'Upgrade pgqueuer to 2.x' }] });
  const { root, context, core } = setup();
  await P.run({ github, context, core, updates: [dep({ dependencyName: 'pgqueuer', updateType: P.MAJOR, prevVersion: '1.4.0', newVersion: '2.1.0' })], repoRoot: root });
  assert.ok(!names(github).includes('createIssue'));
  assert.equal(github.calls.find((c) => c[0] === 'createComment')[1].issue_number, 41);
});

test('run: not a Dependabot pull request does nothing', async () => {
  const github = stubGitHub();
  const { root, context, core } = setup(NONE, { user: { login: 'someone' } });
  assert.deepEqual(await P.run({ github, context, core, updates: [dep()], repoRoot: root }), { action: 'skip' });
  assert.deepEqual(github.calls, []);
});

test('run: an invalid extra file throws after withdrawing, so nothing stale can merge', async () => {
  const github = stubGitHub({ reviews: [mineApproval], live: { auto_merge: { enabled_by: BOT } } });
  const { root, context, core } = setup({ hold: [{ reason: 'everything' }] });
  await assert.rejects(P.run({ github, context, core, updates: [dep()], repoRoot: root }), /matches every update/);
  assert.deepEqual(names(github), ['getPull', 'listReviews', 'dismissReview', 'disableAutoMerge'], 'withdrawn before the failure');
});

// --- the workflow keeps its safety properties -----------------------------

test('the workflow keeps its safety properties', () => {
  // Code only: the header comment names what the workflow must not do.
  const wf = fs.readFileSync(path.join(__dirname, '..', '.github', 'workflows', 'dependabot.yml'), 'utf8')
    .split('\n').filter((l) => !/^\s*#/.test(l)).join('\n');
  assert.doesNotMatch(wf, /pull_request_target/, 'never pull_request_target');
  assert.match(wf, /^\s+runs-on: ubuntu-slim\s*$/m, 'hard-coded GitHub-hosted runner');
  assert.doesNotMatch(wf, /RUNNER_LABELS/, 'never the adopter runner variable');
  assert.match(wf, /repositories: \$\{\{ github\.event\.repository\.name \}\}/, 'token scoped to this repository');
  assert.match(wf, /ref: \$\{\{ github\.event\.repository\.default_branch \}\}/, 'checks out the default branch only');
  assert.match(wf, /alert-lookup: true/);
  assert.doesNotMatch(wf, /github\.event\.pull_request\.head/, 'no pull-request ref is checked out or used');
  assert.doesNotMatch(wf.split('steps:')[0], /github\.actor/, 'the job (and its reset) runs for every push to a Dependabot PR');
  assert.ok(wf.indexOf('gate({') > wf.indexOf('reset({') && wf.indexOf('gate({') < wf.indexOf('create-github-app-token'), 'gate() decides before the App token is minted');
  assert.doesNotMatch(wf, /\$ACTOR|github\.actor/, 'the actor decision lives in the tested script, not workflow shell');
  const jobIf = wf.split('steps:')[0];
  assert.match(jobIf, /&& !startsWith\(github\.head_ref, 'dependabot\/github_actions\/'\)/,
    'the job never runs for a GitHub Actions update, which rewrites this workflow\'s uses: lines');
  assert.ok(wf.indexOf('reset({') > 0 && wf.indexOf('reset({') < wf.indexOf('create-github-app-token'), 'the reset step runs before the App token is minted');
  assert.match(wf, /await reset\(\{ github, context, core, autoMergeBestEffort: true \}\)/, 'the GITHUB_TOKEN reset tolerates the auto-merge refusal (#135)');
  assert.doesNotMatch(wf.split('steps:')[0], /contents: write/, 'GITHUB_TOKEN stays at contents: read');
  const mint = wf.indexOf('create-github-app-token');
  assert.match(wf.slice(wf.lastIndexOf('- name:', mint), mint), /if: steps\.app\.outputs\.credentials == 'true'/,
    'the App token is minted whenever the credentials are set, also for a push that is not evaluated');
  const appReset = wf.indexOf('reset({', wf.indexOf('reset({') + 1);
  assert.ok(appReset > mint && appReset < wf.indexOf('uses: dependabot/fetch-metadata@'), 'the App token turns off auto-merge before anything is evaluated');
  assert.match(wf.slice(wf.lastIndexOf('- name:', appReset), appReset), /if: steps\.app\.outputs\.credentials == 'true'[\s\S]*github-token: \$\{\{ steps\.token\.outputs\.token \}\}/);
});

const gateRun = (actor, hasClientId = 'true', hasKey = 'true', author = 'dependabot[bot]') => {
  const out = {}; const notices = [];
  const core = { setOutput: (k, v) => { out[k] = v; }, notice: (m) => notices.push(m) };
  const context = { actor, payload: { pull_request: { user: { login: author } } } };
  const r = P.gate({ context, core, hasClientId, hasKey });
  return { r, out, notices };
};

test('gate: only Dependabot\'s own push with both credentials reaches the token', () => {
  const { r, out, notices } = gateRun('dependabot[bot]');
  assert.equal(r, true);
  assert.equal(out.present, 'true');
  assert.equal(out.credentials, 'true');
  assert.deepEqual(notices, []);
});

test('gate: a maintainer\'s push to a Dependabot PR is not evaluated, even with credentials', () => {
  const { r, out, notices } = gateRun('alice');
  assert.equal(r, false);
  assert.equal(out.present, 'false');
  assert.equal(out.credentials, 'true', 'the App token still turns off the policy\'s auto-merge (#135)');
  assert.match(notices[0], /push by alice is not evaluated/);
});

test('gate: a missing credential skips evaluation', () => {
  for (const [id, key] of [['false', 'true'], ['true', 'false'], ['', ''], ['false', 'false']]) {
    const { r, out, notices } = gateRun('dependabot[bot]', id, key);
    assert.equal(r, false);
    assert.equal(out.present, 'false');
    assert.equal(out.credentials, 'false');
    assert.match(notices[0], /secrets are not both set/);
  }
});

test('gate: a pull request not authored by Dependabot is never evaluated', () => {
  const { r, out } = gateRun('dependabot[bot]', 'true', 'true', 'mallory');
  assert.equal(r, false);
  assert.equal(out.present, 'false');
  assert.equal(out.credentials, 'false');
});

test('run: an already-mergeable pull request is merged now, pinned to the approved head', async () => {
  const github = stubGitHub({ graphqlError: 'Pull request Pull request is in clean status' });
  const { root, context, core } = setup();
  const d = await P.run({ github, context, core, updates: [dep()], repoRoot: root });
  assert.equal(d.action, 'auto');
  assert.deepEqual(after(github), ['createReview', 'enableAutoMerge', 'merge', 'listComments', 'createComment']);
  const merge = github.calls.find((c) => c[0] === 'merge')[1];
  assert.equal(merge.sha, 'headsha');
  assert.equal(merge.merge_method, 'squash');
  assert.match(github.calls.at(-1)[1].body, /Merged: .*already met/);
});

test('run: any other auto-merge failure is not turned into a merge', async () => {
  const github = stubGitHub({ graphqlError: 'Auto merge is not allowed for this repository' });
  const { root, context, core } = setup();
  await assert.rejects(P.run({ github, context, core, updates: [dep()], repoRoot: root }), /not allowed/);
  assert.ok(!names(github).includes('merge'));
});
