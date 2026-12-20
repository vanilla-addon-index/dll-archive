// Copies a published release (notes and files) to the mirror on octowow.st (Node 18, no dependencies).
// Run by copy-release.yml. docs/release.md
//
// Environment: TAG, SRC_API (.../api/v1), SRC_REPO (owner/name), SRC_TOKEN, DST_REPO_API (the mirror's
// .../api/v1/repos/owner/name), OCTO_TOKEN; WAIT_S and POLL_S only for the tests.
const { TAG, SRC_API, SRC_REPO, SRC_TOKEN, DST_REPO_API: DST, OCTO_TOKEN } = process.env;
const WAIT_S = Number(process.env.WAIT_S || 600);
const POLL_S = Number(process.env.POLL_S || 10);
const SRC = `${SRC_API}/repos/${SRC_REPO}`;
const oh = { Authorization: `token ${OCTO_TOKEN}` };
const sh = { Authorization: `token ${SRC_TOKEN}` };
const json = { 'Content-Type': 'application/json' };

const sleep = (s) => new Promise((r) => setTimeout(r, s * 1000));
const log = (text) => console.log(`${new Date().toISOString().slice(11, 19)} ${text}`);
const excerpt = async (res) => (await res.text()).replace(/\s+/g, ' ').trim().slice(0, 300);
const ok = async (res) => {
  if (!res.ok) throw new Error(`HTTP ${res.status} ${res.url}: ${await excerpt(res)}`);
  return res.status === 204 ? null : res.json();
};
// null when there is none (404); any other failure is an error, not "absent".
const find = async (url, headers) => {
  const res = await fetch(url, { headers });
  return res.status === 404 ? null : ok(res);
};

// Asks octowow to sync its mirror: { refused } when asking again is useless.
async function askSync() {
  try {
    const res = await fetch(`${DST}/mirror-sync`, { method: 'POST', headers: oh });
    const answer = `HTTP ${res.status} ${await excerpt(res)}`.trim();
    log(`mirror-sync: ${answer}`);
    return { answer, refused: res.status >= 400 && res.status < 500 && res.status !== 429 };
  } catch (e) {
    const answer = `no answer (${e.cause?.code ?? e.message})`;
    log(`mirror-sync: ${answer}`);
    return { answer, refused: false };
  }
}

async function waitForTag(tag) {
  const url = `${DST}/tags/${tag}`;
  const state = async () => {
    try {
      const r = await ok(await fetch(DST, { headers: oh }));
      return { mirror: r.mirror, updated: r.mirror_updated, interval: r.mirror_interval };
    } catch (e) { return { error: e.message }; }
  };
  const show = (s) => s.error ?? `mirror=${s.mirror}, mirror_updated=${s.updated}, mirror_interval=${s.interval}`;

  let dstTag = await find(url, oh);
  if (dstTag) { log(`Tag ${TAG} is on octowow`); return dstTag; }
  const first = await state();
  log(`Tag ${TAG} is not on octowow yet; ${show(first)}`);

  let last = first, sync, lastError = '', tries = 0;
  const end = Date.now() + WAIT_S * 1000;
  for (let i = 0; Date.now() < end; i++) {
    if (i % 6 === 0) {
      sync = await askSync();
      tries++;
      if (sync.refused) {
        throw new Error(`octowow refuses to sync the mirror (${sync.answer}). Check OCTOWOW_TOKEN (write:repository, `
          + `not expired) and that the repository there is still a pull mirror. ${show(last)}`);
      }
    }
    await sleep(POLL_S);
    try { dstTag = await find(url, oh); lastError = ''; } catch (e) { lastError = e.message; log(e.message); }
    if (dstTag) { log(`Tag ${TAG} has reached octowow`); return dstTag; }
    const now = await state();
    if (show(now) !== show(last)) log(show(now));
    last = now;
  }
  const moved = !last.error && !first.error && last.updated !== first.updated;
  throw new Error(`Tag ${TAG} did not reach octowow in ${WAIT_S} s; nothing was copied.\n`
    + `  ${tries} sync requests, last answer: ${sync?.answer}\n  ${show(last)}\n`
    + (lastError ? `  last error when reading the tag: ${lastError}\n` : '')
    + (moved
      ? '  The mirror was updated meanwhile, without the tag: check the tag on git.duciel.dev and the mirror\'s settings.\n'
      : '  mirror_updated did not move: octowow did not finish a sync. The reason is only in its own settings page or logs.\n')
    + '  Once the tag is on octowow (at the latest after its periodic sync), run "Copy release to octowow" by hand\n'
    + `  for ${TAG} (docs/release.md).`);
}

async function main() {
  for (const k of ['TAG', 'SRC_API', 'SRC_REPO', 'SRC_TOKEN', 'DST_REPO_API', 'OCTO_TOKEN']) {
    if (!process.env[k]) throw new Error(`${k} is empty`);
  }
  const tag = encodeURIComponent(TAG);
  const rel = await find(`${SRC}/releases/tags/${tag}`, sh);
  if (!rel) throw new Error(`No release ${TAG} on ${SRC_REPO}`);
  if (rel.draft) throw new Error(`Release ${TAG} is a draft: not copied`);
  const srcTag = await ok(await fetch(`${SRC}/tags/${tag}`, { headers: sh }));

  const dstTag = await waitForTag(tag);
  if (dstTag.commit.sha !== srcTag.commit.sha) {
    throw new Error(`Tag ${TAG} is on ${dstTag.commit.sha} on octowow and ${srcTag.commit.sha} here; nothing was copied`);
  }

  const meta = JSON.stringify({ tag_name: TAG, name: rel.name, body: rel.body, prerelease: rel.prerelease, draft: false });
  const existing = await find(`${DST}/releases/tags/${tag}`, oh);
  const dst = await ok(await fetch(`${DST}/releases${existing ? `/${existing.id}` : ''}`,
    { method: existing ? 'PATCH' : 'POST', headers: { ...oh, ...json }, body: meta }));
  log(`${existing ? 'Updated' : 'Created'} release ${TAG} on octowow`);

  const have = new Map((dst.assets || []).map((a) => [a.name, a]));
  for (const a of rel.assets || []) {
    const cur = have.get(a.name);
    // Replaced here by a file of the same size: newer than the copy.
    if (cur && cur.size === a.size && Date.parse(cur.created_at) >= Date.parse(a.created_at)) {
      log(`${a.name} already there`);
      continue;
    }
    const dl = await fetch(a.browser_download_url, { headers: sh });
    if (!dl.ok) throw new Error(`Download of ${a.name}: HTTP ${dl.status}`);
    const form = new FormData();
    form.append('attachment', await dl.blob(), a.name);
    if (cur) await ok(await fetch(`${DST}/releases/${dst.id}/assets/${cur.id}`, { method: 'DELETE', headers: oh }));
    await ok(await fetch(`${DST}/releases/${dst.id}/assets?name=${encodeURIComponent(a.name)}`,
      { method: 'POST', headers: oh, body: form }));
    log(`Uploaded ${a.name}`);
  }
}

main().catch((e) => { console.error(`ERROR: ${e.message}`); process.exitCode = 1; });
