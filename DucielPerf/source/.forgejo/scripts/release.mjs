// Release tool run by .forgejo/workflows/release.yml (Node 18, no dependencies). docs/release.md
//
//   node release.mjs check     refuses a release that cannot be made, writes sha= to $GITHUB_OUTPUT
//   node release.mjs publish   builds the notes; in draft and publish modes creates the release with DLL attached
//
// Environment: VERSION, MODE (dry-run, draft, publish), COMMIT (empty = REF_SHA), REF, REF_SHA, API
// (.../api/v1), REPO (owner/name), SERVER_URL, TOKEN, GIT_DIR_PATH (clone with origin/main), DLL.
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { appendFileSync, readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

export const MODES = ['dry-run', 'draft', 'publish'];
// 1.2 or 1.0.1; no v, no leading zero.
export const validVersion = (v) => /^(0|[1-9]\d*)\.(0|[1-9]\d*)(\.(0|[1-9]\d*))?$/.test(v);

const VERSION_FILES = [
  ['src/core/core.h', /^#define\s+DP_VERSION\s+"([^"]*)"/m],
  ['assets/addons/DucielPerf/DucielPerf.toc', /^## Version:\s*(.*?)\s*$/m],
  ['assets/addons/DucielReplay/DucielReplay.toc', /^## Version:\s*(.*?)\s*$/m],
];

// The newest "## " section of the changelog: { title, body }.
export function newestSection(changelog) {
  const text = changelog.replace(/\r\n/g, '\n');
  const m = /^## (.*)$/m.exec(text);
  if (!m) return null;
  const rest = text.slice(m.index + m[0].length);
  const next = rest.search(/^## /m);
  return { title: m[1].trim(), body: (next < 0 ? rest : rest.slice(0, next)).trim() };
}

// Problems in the source itself; read(path) gives a file's text at the commit, or null.
export function sourceProblems(version, read) {
  const problems = [];
  for (const [path, re] of VERSION_FILES) {
    const found = re.exec(read(path) ?? '')?.[1];
    if (found !== version) problems.push(`${path} has version ${found ?? '(none found)'}, not ${version}`);
  }
  const section = newestSection(read('CHANGELOG.md') ?? '');
  const title = new RegExp(`^${version.replaceAll('.', '\\.')} \\(\\d{4}-\\d{2}-\\d{2}\\)$`);
  if (!section || !title.test(section.title)) {
    problems.push(`CHANGELOG.md: the first section is "${section?.title ?? '(none)'}", not "${version} (YYYY-MM-DD)"`);
  } else if (!section.body) {
    problems.push(`CHANGELOG.md: the section ${section.title} is empty`);
  }
  return problems;
}

// docs/releases/v<version>.md when there is one, else the changelog section with an introduction.
export function releaseNotes({ version, read, web, sha256 }) {
  const tag = `v${version}`;
  const own = read(`docs/releases/${tag}.md`);
  let text = own?.replace(/\r\n/g, '\n').trim();
  if (!text) {
    text = `DucielPerf ${version} for the OctoWoW client (WoW 1.12.1). Replace \`ducielperf.dll\` in your game folder, `
      + `then start the game.\n\n${newestSection(read('CHANGELOG.md')).body}\n\n`
      + `Full notes: [CHANGELOG](${web}/src/tag/${tag}/CHANGELOG.md). Wiki: [What's new](${web}/wiki/Whats-new).`;
  }
  // Links relative to the repository's root do not work on a release page.
  text = text.replace(/\]\((?![a-z][a-z0-9+.-]*:|#|\/)([^)\s]+)\)/gi, `](${web}/src/tag/${tag}/$1)`);
  return `${text}\n\nSHA-256 of ducielperf.dll: \`${sha256}\`\n`;
}

// A 32-bit Windows DLL, not an empty or foreign file.
export function dllProblem(d) {
  if (d.length < 64 || d.toString('latin1', 0, 2) !== 'MZ') return 'not a Windows program';
  const pe = d.readUInt32LE(60);
  if (pe + 24 > d.length || d.toString('latin1', pe, pe + 4) !== 'PE\0\0') return 'no PE header';
  if (d.readUInt16LE(pe + 4) !== 0x14c) return 'not 32-bit x86';
  if (!(d.readUInt16LE(pe + 22) & 0x2000)) return 'not a DLL';
  return null;
}

class Api {
  constructor(env) {
    this.base = `${env.API}/repos/${env.REPO}`;
    this.auth = { Authorization: `token ${env.TOKEN}` };
  }
  async call(method, path, { body, headers, missing } = {}) {
    const res = await fetch(`${this.base}${path}`, { method, body, headers: { ...this.auth, ...headers } });
    if (missing && res.status === 404) return null;
    if (!res.ok) throw new Error(`${method} ${path}: HTTP ${res.status} ${(await res.text()).slice(0, 500)}`);
    return res.status === 204 ? null : res.json();
  }
  json(method, path, data) {
    return this.call(method, path, { body: JSON.stringify(data), headers: { 'Content-Type': 'application/json' } });
  }
}

// The tag or a release (drafts too: they have no tag yet) already there.
async function existingProblems(api, tag) {
  const problems = [];
  if (await api.call('GET', `/tags/${tag}`, { missing: true })) problems.push(`the tag ${tag} already exists`);
  for (let page = 1; ; page++) {
    const list = await api.call('GET', `/releases?limit=50&page=${page}`);
    for (const r of list) {
      if (r.tag_name.toLowerCase() === tag) {
        problems.push(`a release${r.draft ? ' draft' : ''} for ${tag} already exists (id ${r.id})`);
      }
    }
    if (!list.length) return problems;
  }
}

const refuse = (problems) => {
  throw new Error(`Refused, nothing was created:\n${problems.map((p) => `  - ${p}`).join('\n')}`);
};

function setup(env) {
  const { VERSION: version = '', MODE: mode = '', REF: ref, REF_SHA: refSha } = env;
  const problems = [];
  if (!validVersion(version)) problems.push(`version "${version}" is not X.Y or X.Y.Z (no leading "v")`);
  if (!MODES.includes(mode)) problems.push(`mode "${mode}" is not one of ${MODES.join(', ')}`);
  const commit = env.COMMIT || refSha;
  if (!/^[0-9a-f]{7,40}$/.test(commit)) problems.push(`commit "${commit}" is not a commit hash (7 to 40 hex digits)`);
  if (problems.length) refuse(problems);

  const git = (...args) => execFileSync('git', ['-C', env.GIT_DIR_PATH, ...args],
    { encoding: 'utf8', maxBuffer: 1 << 26, stdio: ['ignore', 'pipe', 'ignore'] });
  const works = (...args) => { try { git(...args); return true; } catch { return false; } };
  if (!works('rev-parse', '--verify', `${commit}^{commit}`)) refuse([`commit ${commit} not found`]);
  const sha = git('rev-parse', '--verify', `${commit}^{commit}`).trim();
  const read = (path) => { try { return git('show', `${sha}:${path}`); } catch { return null; } };

  if (!works('merge-base', '--is-ancestor', sha, 'origin/main')) problems.push(`commit ${sha} is not on main`);
  if (ref !== 'refs/heads/main') problems.push(`the action was started on ${ref}, not on main`);
  if (mode === 'dry-run') {
    for (const p of problems.splice(0)) console.log(`Warning (refused in draft and publish modes): ${p}`);
  }
  problems.push(...sourceProblems(version, read));
  if (!(read('README.md') ?? '').includes(`releases/tag/v${version})`)) {
    console.log(`Warning: README.md does not link to the v${version} release`);
  }
  return { version, mode, tag: `v${version}`, sha, read, problems, api: new Api(env) };
}

async function check(env) {
  const r = setup(env);
  r.problems.push(...await existingProblems(r.api, r.tag));
  if (r.problems.length) refuse(r.problems);
  console.log(`${r.tag} can be made from ${r.sha} (mode ${r.mode})`);
  if (env.GITHUB_OUTPUT) appendFileSync(env.GITHUB_OUTPUT, `sha=${r.sha}\n`);
}

async function publish(env) {
  const r = setup(env);
  const dll = readFileSync(env.DLL);
  const bad = dllProblem(dll);
  if (bad) r.problems.push(`${env.DLL}: ${bad}`);
  // Again: the build took minutes.
  r.problems.push(...await existingProblems(r.api, r.tag));
  if (r.problems.length) refuse(r.problems);

  const sha256 = createHash('sha256').update(dll).digest('hex');
  const body = releaseNotes({ ...r, web: `${env.SERVER_URL}/${env.REPO}`, sha256 });
  console.log(`ducielperf.dll: ${dll.length} bytes, SHA-256 ${sha256}\n--- notes ---\n${body}-------------`);
  if (r.mode === 'dry-run') return console.log('Dry run: no tag, no release.');

  // A draft has no tag and starts no workflow. Publishing it creates the tag on target_commitish,
  // so the release appears at once with its DLL, or not at all.
  const rel = await r.api.json('POST', '/releases',
    { tag_name: r.tag, target_commitish: r.sha, name: `DucielPerf ${r.version}`, body, draft: true, prerelease: false });
  try {
    const form = new FormData();
    form.append('attachment', new Blob([dll]), 'ducielperf.dll');
    const asset = await r.api.call('POST', `/releases/${rel.id}/assets?name=ducielperf.dll`, { body: form });
    if (asset.size !== dll.length) throw new Error(`the attached file has ${asset.size} bytes, not ${dll.length}`);
  } catch (e) {
    await r.api.call('DELETE', `/releases/${rel.id}`).then(
      () => console.log(`Draft ${rel.id} deleted.`),
      (d) => console.log(`Draft ${rel.id} is still there, delete it before another try: ${d.message}`));
    throw e;
  }
  if (r.mode === 'draft') {
    return console.log(`Draft created (id ${rel.id}), no tag yet: ${env.SERVER_URL}/${env.REPO}/releases\n`
      + 'Publishing it on that page creates the tag and starts the copy to octowow.');
  }
  try {
    await r.api.json('PATCH', `/releases/${rel.id}`, { draft: false });
  } catch (e) {
    throw new Error(`Publishing failed; look at release ${rel.id} and tag ${r.tag} before another try. ${e.message}`);
  }
  const tag = await r.api.call('GET', `/tags/${r.tag}`);
  if (tag.commit.sha !== r.sha) throw new Error(`Published, but ${r.tag} is on ${tag.commit.sha}, not ${r.sha}`);
  console.log(`Published: ${env.SERVER_URL}/${env.REPO}/releases/tag/${r.tag}\n`
    + 'The action "Copy release to octowow" starts now, look at its result too.');
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  const command = { check, publish }[process.argv[2]];
  if (!command) { console.error('usage: release.mjs check|publish'); process.exit(2); }
  command(process.env).catch((e) => { console.error(`ERROR: ${e.message}`); process.exitCode = 1; });
}
