// Tests of release.mjs and copy-release.mjs against fake servers (Node 18+):
//   node --test .forgejo/scripts/
import test from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { dllProblem, releaseNotes, sourceProblems, validVersion } from './release.mjs';

const here = dirname(fileURLToPath(import.meta.url));

const source = (v, title = `${v} (2026-12-20)`) => ({
  'src/core/core.h': `#pragma once\r\n#define DP_VERSION "${v}"\r\n`,
  'assets/addons/DucielPerf/DucielPerf.toc': `## Title: x\n## Version: ${v}\n`,
  'assets/addons/DucielReplay/DucielReplay.toc': `## Version: ${v}\r\n`,
  'CHANGELOG.md': `# Changelog\r\n\r\n## ${title}\r\n\r\n- New, see [x](docs/x.md) and [y](https://e.org/y)\r\n\r\n## 1.1 (2026-12-14)\r\n\r\n- Old\r\n`,
});
const reader = (files) => (p) => files[p] ?? null;
const fakeDll = () => {
  const d = Buffer.alloc(512);
  d.write('MZ', 0, 'latin1'); d.writeUInt32LE(64, 60); d.write('PE\0\0', 64, 'latin1');
  d.writeUInt16LE(0x14c, 68); d.writeUInt16LE(0x2102, 86);
  return d;
};

// A server answering handler(method, path, body) = [status, json]; calls keeps "METHOD path".
async function serve(handler) {
  const calls = [];
  const server = createServer((req, res) => {
    const parts = [];
    req.on('data', (c) => parts.push(c));
    req.on('end', () => {
      calls.push(`${req.method} ${req.url}`);
      const [status, data] = handler(req.method, req.url, Buffer.concat(parts)) ?? [404, { message: 'not found' }];
      res.writeHead(status, { 'Content-Type': 'application/json' });
      res.end(status === 204 ? undefined : JSON.stringify(data));
    });
  });
  await new Promise((r) => server.listen(0, '127.0.0.1', r));
  return { url: `http://127.0.0.1:${server.address().port}`, calls,
    writes: () => calls.filter((c) => !c.startsWith('GET ')), close: () => server.close() };
}
const run = (script, args, env) => new Promise((resolve) => {
  const p = spawn(process.execPath, [join(here, script), ...args], { env: { PATH: process.env.PATH, ...env } });
  let out = '';
  p.stdout.on('data', (d) => { out += d; });
  p.stderr.on('data', (d) => { out += d; });
  p.on('close', (code) => resolve({ code, out }));
});

test('version format', () => {
  for (const v of ['1.2', '1.0.1', '0.9.68', '10.20']) assert.ok(validVersion(v), v);
  for (const v of ['', 'v1.2', '1', '1.2.3.4', '1.02', '1.2-rc1', ' 1.2', '1.2\n', '1.2;id']) assert.ok(!validVersion(v), v);
});

test('source: versions and changelog must match', () => {
  assert.deepEqual(sourceProblems('1.2', reader(source('1.2'))), []);
  assert.equal(sourceProblems('1.2', reader(source('1.1'))).length, 4);
  assert.match(sourceProblems('1.2', reader(source('1.2', 'Unreleased (1.2)')))[0], /first section is "Unreleased/);
  assert.equal(sourceProblems('1.2', reader({ ...source('1.2'), 'src/core/core.h': '#define DP_VERSION "1.2.1"' })).length, 1);
  assert.equal(sourceProblems('1.2', reader({})).length, 4);
});

test('notes: changelog section or own file', () => {
  const files = source('1.2');
  const args = { version: '1.2', web: 'https://h/o/r', sha256: 'abc' };
  const notes = releaseNotes({ ...args, read: reader(files) });
  assert.match(notes, /^DucielPerf 1\.2 for/);
  assert.ok(notes.includes('[x](https://h/o/r/src/tag/v1.2/docs/x.md) and [y](https://e.org/y)'));
  assert.ok(!notes.includes('Old') && !notes.includes('\r'));
  assert.ok(notes.endsWith('SHA-256 of ducielperf.dll: `abc`\n'));
  files['docs/releases/v1.2.md'] = 'For players.\r\n';
  assert.equal(releaseNotes({ ...args, read: reader(files) }), 'For players.\n\nSHA-256 of ducielperf.dll: `abc`\n');
});

test('DLL check', () => {
  assert.equal(dllProblem(fakeDll()), null);
  assert.ok(dllProblem(Buffer.alloc(0)));
  const x64 = fakeDll(); x64.writeUInt16LE(0x8664, 68);
  assert.equal(dllProblem(x64), 'not 32-bit x86');
});

// --- release.mjs on a small repository and a fake Forgejo ---------------------------------------
test('release command', async (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'dp-release-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const git = (...a) => execFileSync('git', ['-C', dir, '-c', 'user.name=t', '-c', 'user.email=t@example.invalid', ...a],
    { encoding: 'utf8' }).trim();
  const commit = (files) => {
    for (const [p, s] of Object.entries(files)) {
      mkdirSync(dirname(join(dir, p)), { recursive: true });
      writeFileSync(join(dir, p), s);
    }
    git('add', '-A'); git('commit', '-qm', 'x');
    return git('rev-parse', 'HEAD');
  };
  git('init', '-q');
  const old = commit(source('1.1'));
  const sha = commit(source('1.2'));
  git('update-ref', 'refs/remotes/origin/main', sha);
  const side = commit({ 'other.txt': 'not on main' });
  writeFileSync(join(dir, 'x.dll'), fakeDll());

  let tags, releases, assetStatus;
  const forge = (method, path, body) => {
    const p = path.replace('/repos/o/r', '');
    if (method === 'GET' && p.startsWith('/tags/')) return tags[p.slice(6)] ? [200, { commit: { sha: tags[p.slice(6)] } }] : null;
    if (method === 'GET' && p.startsWith('/releases?')) return [200, p.endsWith('page=1') ? releases : []];
    if (method === 'POST' && p === '/releases') {
      const r = { ...JSON.parse(body), id: 7 };
      releases.push(r);
      return [201, r];
    }
    if (method === 'POST' && p.startsWith('/releases/7/assets')) return [assetStatus, { size: 512 }];
    if (method === 'DELETE') { releases = []; return [204]; }
    if (method === 'PATCH') { releases[0].draft = false; tags['v1.2'] = releases[0].target_commitish; return [200, releases[0]]; }
    return null;
  };
  const server = await serve(forge);
  t.after(server.close);
  const go = async (command, env = {}, state = {}) => {
    ({ tags, releases, assetStatus } = { tags: {}, releases: [], assetStatus: 201, ...state });
    server.calls.length = 0;
    return run('release.mjs', [command], { VERSION: '1.2', MODE: 'publish', COMMIT: '', REF: 'refs/heads/main', REF_SHA: sha,
      API: server.url, REPO: 'o/r', SERVER_URL: 'https://h', TOKEN: 'secret-token', GIT_DIR_PATH: dir, DLL: join(dir, 'x.dll'), ...env });
  };

  for (const [name, env, state, message] of [
    ['bad version', { VERSION: 'v1.2' }, {}, /not X\.Y or X\.Y\.Z/],
    ['bad mode', { MODE: 'true' }, {}, /mode "true"/],
    ['bad commit', { COMMIT: '--all' }, {}, /not a commit hash/],
    ['unknown commit', { COMMIT: 'deadbeef' }, {}, /not found/],
    ['source says another version', { VERSION: '1.3' }, {}, /core\.h has version 1\.2, not 1\.3/],
    ['commit of another version', { COMMIT: old }, {}, /core\.h has version 1\.1, not 1\.2/],
    ['tag exists', {}, { tags: { 'v1.2': sha } }, /the tag v1\.2 already exists/],
    ['release exists', {}, { releases: [{ id: 3, tag_name: 'v1.2', draft: false }] }, /a release for v1\.2 already exists/],
    ['draft exists', {}, { releases: [{ id: 3, tag_name: 'v1.2', draft: true }] }, /release draft for v1\.2/],
    ['commit not on main', { COMMIT: side }, {}, /not on main/],
    ['started on another branch', { REF: 'refs/heads/x' }, {}, /started on refs\/heads\/x/],
  ]) {
    await t.test(`refused: ${name}`, async () => {
      for (const command of ['check', 'publish']) {
        const r = await go(command, env, state);
        assert.equal(r.code, 1);
        assert.match(r.out, /Refused, nothing was created/);
        assert.match(r.out, message);
        assert.deepEqual(server.writes(), []);
        assert.ok(!r.out.includes('secret-token'));
      }
    });
  }
  await t.test('refused: not a DLL', async () => {
    const r = await go('publish', { DLL: join(dir, 'other.txt') });
    assert.equal(r.code, 1);
    assert.deepEqual(server.writes(), []);
  });
  await t.test('dry run creates nothing, from a side branch too', async () => {
    const r = await go('publish', { MODE: 'dry-run', COMMIT: side, REF: 'refs/heads/x' });
    assert.equal(r.code, 0, r.out);
    assert.match(r.out, /Dry run/);
    assert.deepEqual(server.writes(), []);
  });
  await t.test('draft is not published', async () => {
    const r = await go('publish', { MODE: 'draft' });
    assert.equal(r.code, 0, r.out);
    assert.deepEqual(server.writes().map((c) => c.split(' ')[0]), ['POST', 'POST']);
    assert.equal(releases[0].draft, true);
  });
  await t.test('publish: draft, file, then public', async () => {
    const r = await go('publish');
    assert.equal(r.code, 0, r.out);
    assert.deepEqual(server.writes().map((c) => c.split(' ')[0]), ['POST', 'POST', 'PATCH']);
    assert.equal(tags['v1.2'], sha);
  });
  await t.test('failed upload: draft removed, nothing public', async () => {
    const r = await go('publish', {}, { assetStatus: 500 });
    assert.equal(r.code, 1);
    assert.deepEqual(server.writes().map((c) => c.split(' ')[0]), ['POST', 'POST', 'DELETE']);
    assert.deepEqual(tags, {});
  });
});

// --- copy-release.mjs with both servers on one port (/src, /dst) --------------------------------
test('copy command', async (t) => {
  let s;
  const server = await serve((method, path) => {
    if (path === '/src/repos/o/r/releases/tags/v1.2') return s.rel && [200, s.rel];
    if (path === '/src/repos/o/r/tags/v1.2') return [200, { commit: { sha: 'aaa' } }];
    if (path === '/file') return [200, 'data'];
    if (path === '/dst') return [200, { mirror: true, mirror_updated: s.updated, mirror_interval: '8h0m0s' }];
    if (path === '/dst/mirror-sync') { s.onSync?.(); return [s.syncStatus, { message: 'sync answer' }]; }
    if (path === '/dst/tags/v1.2') return s.dstTag && [200, { commit: { sha: s.dstTag } }];
    if (method === 'GET' && path === '/dst/releases/tags/v1.2') return s.dstRel && [200, s.dstRel];
    if (path.startsWith('/dst/releases')) return method === 'DELETE' ? [204] : [200, { id: 5, assets: s.dstRel?.assets ?? [] }];
    return null;
  });
  t.after(server.close);
  const asset = { name: 'ducielperf.dll', size: 6, created_at: '2026-12-20T10:00:00Z', browser_download_url: `${server.url}/file` };
  const go = async (state, env = {}) => {
    s = { rel: { name: 'DucielPerf 1.2', body: 'x', draft: false, prerelease: false, assets: [asset] },
      updated: 'T0', syncStatus: 200, ...state };
    server.calls.length = 0;
    return run('copy-release.mjs', [], { TAG: 'v1.2', SRC_API: `${server.url}/src`, SRC_REPO: 'o/r', SRC_TOKEN: 'secret-src',
      DST_REPO_API: `${server.url}/dst`, OCTO_TOKEN: 'secret-octo', WAIT_S: '0.5', POLL_S: '0.05', ...env });
  };
  const fails = async (state, message, env) => {
    const r = await go(state, env);
    assert.equal(r.code, 1, r.out);
    assert.match(r.out, message);
    assert.ok(!/secret-/.test(r.out));
    assert.deepEqual(server.writes().filter((c) => !c.endsWith('/mirror-sync')), []);
    return r;
  };

  await t.test('tag arrives after the sync', async () => {
    const r = await go({ onSync: () => { s.dstTag = 'aaa'; s.updated = 'T1'; } });
    assert.equal(r.code, 0, r.out);
    assert.match(r.out, /mirror-sync: HTTP 200/);
    assert.match(r.out, /mirror_updated=T0/);
    assert.deepEqual(server.writes().map((c) => c.split('?')[0]),
      ['POST /dst/mirror-sync', 'POST /dst/releases', 'POST /dst/releases/5/assets']);
  });
  await t.test('tag already there: no sync; release updated, same file kept', async () => {
    const r = await go({ dstTag: 'aaa', dstRel: { id: 5, assets: [{ ...asset, id: 9, created_at: '2026-12-20T10:01:00Z' }] } });
    assert.equal(r.code, 0, r.out);
    assert.deepEqual(server.writes(), ['PATCH /dst/releases/5']);
  });
  await t.test('file replaced by one of the same size: copied again', async () => {
    const r = await go({ dstTag: 'aaa', dstRel: { id: 5, assets: [{ ...asset, id: 9, created_at: '2026-12-20T09:00:00Z' }] } });
    assert.equal(r.code, 0, r.out);
    assert.equal(server.writes().length, 3);
  });
  await t.test('sync refused: fails at once', async () => {
    const r = await fails({ syncStatus: 403 }, /refuses to sync the mirror \(HTTP 403 .*sync answer/);
    assert.equal(server.writes().length, 1);
    assert.match(r.out, /OCTOWOW_TOKEN/);
  });
  await t.test('sync accepted without effect', () => fails({}, /mirror_updated did not move/));
  await t.test('sync done without the tag', () => fails({ onSync: () => { s.updated = 'T1'; } }, /updated meanwhile, without the tag/));
  await t.test('sync errors are retried', async () => {
    const r = await fails({ syncStatus: 502 }, /last answer: HTTP 502/);
    assert.ok(server.writes().length > 1, r.out);
  });
  await t.test('tag on another commit', () => fails({ dstTag: 'bbb' }, /is on bbb on octowow and aaa here/));
  await t.test('draft', () => fails({ rel: { draft: true } }, /is a draft/));
  await t.test('no such release', () => fails({ rel: null }, /No release v1\.2/));
  await t.test('missing secret', () => fails({}, /OCTO_TOKEN is empty/, { OCTO_TOKEN: '' }));
});
