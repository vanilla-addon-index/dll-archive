// Fake backend for previewing the UI in a plain browser (`npm run dev`).
// Only loaded in dev when not running inside Tauri; never bundled into the app.
import { mockIPC, mockWindows } from '@tauri-apps/api/mocks';
import { emit } from '@tauri-apps/api/event';
import type { ClientPlan, FileReport, MpqEntry, Settings } from './ipc';

let settings: Settings = {
	wowDir: 'G:\\Games\\WoW Private Server\\OctoWoW',
	gpuType: 'Standard',
	installAutologin: true,
	safetyOverride: false,
	tweaks: {
		aspectRatio: '',
		fov: 2.1235,
		farclip: 1500,
		frill: 300,
		nameplate: 41,
		maxCamera: 100,
		soundChannels: 64,
		quickloot: true,
		backgroundSound: true,
		largeAddressAware: true,
		cameraSkipFix: true,
		corruptInterfaceBypass: true,
		crossFactionRes: false,
		clearWdb: false,
		unlimitedScriptMemory: false,
		bluemoon: false,
		disableDep: false
	},
	plugins: {},
	customPlugins: { 'MyCustomHook.dll': true },
	gameModsMeta: {},
	launchCommand: '',
	pendingApply: false,
	resetDxvk: false,
	updatePlugins: []
};

const MODS: MpqEntry[] = [
	{ baseName: 'patch-Y.mpq', fileName: 'patch-Y.mpq', enabled: true, size: 734_003_200, title: 'HD Character Models', description: 'Modern high-resolution player and NPC models.' },
	{ baseName: 'patch-Z.mpq', fileName: 'patch-Z.mpq', enabled: true, size: 128_450_560, title: 'HD Water & Sky', description: 'Higher resolution water and skybox textures.' },
	{ baseName: 'patch-L.mpq', fileName: 'patch-L.mpq.disabled', enabled: false, size: 12_582_912, title: 'patch-L.mpq', description: '' }
];

const file = (path: string, size: number, extra: Partial<FileReport> = {}): FileReport => ({
	path, size, localSize: size, state: 'ok', detail: '', download: false, isNew: false, ...extra
});

let plan: ClientPlan | null = null;
const PLAN: ClientPlan = {
	status: 'updateAvailable',
	checkedAt: Date.now() / 1000,
	release: { infoHash: '9f2c41d07be35a6c', files: 50, totalSize: 9_452_840_960, created: null, published: 'Tue, 13 Oct 2026 02:39:35 GMT', webSeed: 'https://dl.octowow.st/client/' },
	baseline: { wowDir: settings.wowDir, infoHash: '51ab02ee9c', syncedAt: Date.now() / 1000 - 86400 * 9, verified: false },
	releaseChanged: true,
	deepVerified: false,
	sizeOnly: false,
	files: [
		file('Data/patch-3.mpq', 2_060_279_959, { state: 'outdated', download: true, localSize: 1_998_100_224, detail: 'Updated in this release (1.9 GB → 1.9 GB)' }),
		file('Data/patch-5.mpq', 54_360_624, { state: 'missing', download: true, localSize: null, isNew: true, detail: 'Not on disk' }),
		file('Data/patch-4.mpq', 1_368_080_007, { state: 'outdated', download: true, detail: 'Changed in this release (same size)' }),
		file('WoW.exe', 7_024_640, { state: 'corrupt', download: true, detail: "Contents don't match the release (corrupted or modified)" }),
		file('d3d9.dll', 4_501_518, { state: 'managed', localSize: 4_812_288, detail: 'Managed by Client Mods; never overwritten' }),
		file('nampower.dll', 829_952, { state: 'managed', detail: 'Managed by Client Mods; never overwritten' }),
		file('realmlist.wtf', 32, { state: 'userEdited', localSize: 41, detail: 'Your edits are kept' })
	],
	downloadFiles: 4,
	downloadBytes: 3_489_745_230,
	obsolete: [{ path: 'Data/patch-6.mpq', size: 451_195_806 }],
	dropped: ['Data/patch-B.mpq']
};

const LOG: [string, string][] = [
	['info', 'Release 9f2c41d0 · 50 files · 8.8 GB'],
	['info', 'A new release is out since your last sync'],
	['info', 'Hash-checking 1 file(s) (1.0 MB)…'],
	['warn', 'Data/patch-3.mpq: Updated in this release (1.9 GB → 1.9 GB)'],
	['warn', 'Data/patch-4.mpq: Changed in this release (same size)'],
	['warn', '4 file(s) to download · 3.3 GB']
];

const sleep = (ms: number) => new Promise(r => setTimeout(r, ms));
let nextJob = 1;

const fakeJob = (label: string, steps: string[], fail?: string) => {
	const id = nextJob++;
	(async () => {
		for (let i = 0; i < steps.length; i++) {
			await emit('job', { id, label, status: 'running', done: i, total: steps.length, message: steps[i] });
			await sleep(400);
		}
		await emit('job', fail
			? { id, label, status: 'failed', done: 0, total: 0, message: fail }
			: { id, label, status: 'finished', done: 1, total: 1, message: 'Done' });
	})();
	return id;
};

mockWindows('main');
mockIPC(
	async (cmd, args) => {
		switch (cmd) {
			case 'get_mod_catalog':
                return (await import('./devMods')).MOD_CATALOG;
            case 'check_mod_updates':
                return (await import('./devMods')).MOD_CATALOG.map((m, i) => ({id:m.id, installed:i === 0, enabled:i === 0, managed:i === 0, updateAvailable:i === 0, detail:i === 0 ? 'Update available' : 'Available to install'}));
            case 'catalog_mod_install':
                return fakeJob('Installing game mod', ['Downloading', 'Installing']);
            case 'catalog_mod_toggle':
                return;
            case 'check_plugin_updates':
                await sleep(300);
				return { unknown: [], latest: { 'ClassicAPI.dll': 'v1.9.11', 'nampower.dll': 'v5.1.0', 'SuperWoWhook.dll': '2.2' }, installed: { 'SuperWoWhook.dll': '2.2' }, updates: { 'nampower.dll': 'v5.1.0' } };
			case 'apply_state':
				return [null, false];
			case 'restore_apply':
				return settings;
            case 'defender_removals':
                return [];
            case 'get_plugin_inventory':
                return { installed: { 'nampower.dll': 'v5.0.0' } };
            case 'get_settings':
				return settings;
			case 'save_settings':
				settings = (args as { settings: Settings }).settings;
				return;
			case 'validate_game_dir':
				return { valid: true, hasWowExe: true, hasSuperwow: true, hasTweakedExe: true, hasDataDir: true, hasAddonsDir: true, message: 'Valid 1.12 client.' };
			case 'get_plugin_catalog':
				return (await import('./plugins.json')).default;
			case 'scan_game_mods':
				await sleep(80);
				return MODS;
			case 'client_status':
				return plan;
			case 'client_check': {
				const id = fakeJob('Checking for game updates', ['Fetching release info', 'Hash-checking files']);
				(async () => {
					for (const [level, text] of LOG) {
						await sleep(120);
						await emit('client-log', { level, text });
					}
					plan = PLAN;
					await emit('state-changed', 'clientUpdate');
				})();
				return id;
			}
			case 'client_verify':
				return fakeJob('Verifying game files', ['Hash-checking files · 1.2 GB of 8.8 GB', 'Hash-checking files · 6.0 GB of 8.8 GB']);
			case 'client_update': {
				const id = nextJob++;
				(async () => {
					const sel = PLAN.files.filter(f => f.download);
					const total = sel.reduce((a, f) => a + f.size, 0);
					for (let t = 0; t <= 20; t++) {
						const files = sel.map((f, i) => ({ path: f.path, size: f.size, done: Math.min(f.size, Math.round(f.size * Math.max(0, t / 12 - i * 0.2))) }));
						const done = files.reduce((a, f) => a + f.done, 0);
						await emit('client-progress', { phase: t ? 'downloading' : 'connecting', bytesDone: done, bytesTotal: total, speed: t ? 48_000_000 : 0, connections: 6, files });
						await emit('job', { id, label: 'Updating game files', status: 'running', done, total, message: 'Downloading' });
						await sleep(350);
					}
					await emit('job', { id, label: 'Updating game files', status: 'finished', done: 1, total: 1, message: 'Done' });
				})();
				return id;
			}
			case 'client_cancel':
				return;
			case 'apply_changes':
				return fakeJob('Applying changes', ['Copying plugins', 'Writing dlls.txt', 'Patching WoW.exe']);
			case 'get_platform':
				return 'windows';
			case 'mpq_set_enabled':
			case 'mpq_delete':
			case 'custom_dll_remove':
				await sleep(60);
				return;
			case 'mpq_install':
			case 'custom_dll_add':
				return String((args as { path: string }).path).split(/[\\/]/).pop();
			case 'gpu_info':
				return { checked: true, device: { name: 'NVIDIA GeForce GTX 750 Ti', vendorId: 0x10de, major: 1, minor: 2 } };
			case 'check_app_update':
				return { current: '3.0.6', latest: 'v3.1.0', url: 'https://octowow.st/git/OEVG/OctoWoW-Manager/releases', newer: true };
			case 'launch_game':
				throw 'Launching is not implemented yet';
			default:
				return undefined;
		}
	},
	{ shouldMockEvents: true }
);
