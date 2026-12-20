import { useRef } from 'react';
import { useJobs } from '../lib/jobs';
import { pushClientLog } from '../lib/client';
import { useQuery, useQueryClient } from '@tanstack/react-query';
import { open } from '@tauri-apps/plugin-dialog';
import { CreditsPanel, type Credit } from '../components/CreditsPanel';
import { RefreshCw, Plug, Plus, Star, Trash2, Wrench } from 'lucide-react';
import { api, errorText, type PluginInfo } from '../lib/ipc';
import { confirm } from '../lib/dialog';
import { pluginEnabled, useSettings } from '../lib/settings';
import { toast } from '../lib/toast';
import { Button, cn, Empty, PageHeader, Panel, Switch } from '../components/ui';

const latestSourceLabel = ({ file, source }: PluginInfo) => {
	const owner = file === 'UnitXP_SP3.dll' ? 'brues-Code'
		: file === 'Lexara112.dll' ? 'Lexara112'
		: source?.replace(/^(ducielgit|codeberg):/, '').split('/')[0];
	return owner ? `Latest (${owner})` : 'Latest';
};

/** [name, mod URL, companion addon URL]. */
const CREDITS: Credit[] = [
	['DucielPerf', 'https://git.duciel.dev/duciel/DucielPerf/releases', null],
	['VanillaFixes', 'https://github.com/hannesmann/vanillafixes', null],
	['VanillaHelpers', 'https://github.com/isfir/VanillaHelpers', null],
	['PerfBoost', 'https://raw.githubusercontent.com/RetroCro/TurtleWoW-Mods/refs/heads/main/Archive/DLL%20BACKUP/perf_boost.dll', 'https://octowow.st/git/Dusk/PerfBoostSettings'],
	['UnitXP_SP3', 'https://codeberg.org/konaka/UnitXP_SP3', 'https://codeberg.org/konaka/UnitXP_SP3_Addon'],
	['UnitXP_SP3 (brues-code fork)', 'https://github.com/brues-code/UnitXP_SP3'],
	['Nampower', 'https://github.com/brues-code/nampower/releases', null],
	['SuperWoW', 'https://github.com/balakethelock/SuperWoW', 'https://github.com/balakethelock/SuperAPI'],
	['ClassicAPI', 'https://github.com/brues-code/ClassicAPI', null],
	['Vanilla-Autologin', 'https://github.com/MarcelineVQ/turtle-autologin', null],
	['WeirdUtils (MarcelineVQ)', 'https://codeberg.org/MarcelineVQ/WeirdUtils/releases'],
	['AuctionQueryThrottle', 'https://github.com/brues-code/AuctionQueryThrottle/releases', null],
	['Lexara112', 'https://github.com/xnobus/lexara112/releases', null],
	['OctoLogin', 'https://github.com/fmustafayaman/OctoLogin/releases', null],
	['Vanilla Tweaks', 'https://github.com/brndd/vanilla-tweaks', null],
	['DXVK', 'https://github.com/doitsujin/dxvk', null],
	['RetroCro’s TurtleWoW Mods archive', 'https://github.com/RetroCro/TurtleWoW-Mods'],
	['no1600x1200', 'https://raw.githubusercontent.com/RetroCro/TurtleWoW-Mods/refs/heads/main/Archive/DLL%20BACKUP/no1600x1200.dll']
];

type PluginToggleProps = {
	p: PluginInfo;
	latest?: string;
	loading: boolean;
	update?: string;
	installed?: string | null;
	unknown?: boolean;
};

const PluginToggle = ({ p, latest, loading, update, installed, unknown }: PluginToggleProps) => {
	const { settings, stage } = useSettings();
	const enabled = pluginEnabled(settings, p, installed !== undefined);
	const queued = settings.updatePlugins.includes(p.file);
	const error = update?.startsWith('!') ? update.slice(1) : null;
	const archived = p.source?.startsWith('https://');
	const canUpdate = (!!update || unknown) && !error && (enabled || p.file !== 'SuperWoWhook.dll');
	return (
		<div className="flex min-h-11 flex-wrap items-center gap-x-3 gap-y-2 px-4 py-2" title={p.file + ': ' + p.description}>
			<Switch checked={enabled} label={p.file} onChange={v => stage(s => ({
				...s,
				plugins: { ...s.plugins, [p.file]: v },
				updatePlugins: !v && p.file === 'SuperWoWhook.dll' ? s.updatePlugins.filter(f => f !== p.file) : s.updatePlugins
			}))} />
			<div className="min-w-0 flex-[1_0_10rem] wrap-anywhere">
				<div className={cn('text-[13px] font-medium', enabled ? 'text-fg' : 'text-muted')}>{p.file}</div>
				<p className="mt-1 text-xs text-muted">{p.description}</p>
				<p className="mt-1 text-[11px] text-subtle">Installed: {installed ?? (installed === null ? 'Version unknown' : '—')}</p>
			</div>
			{error && <span title={error} className="text-xs text-amber-400">Check unavailable</span>}
			<span className="rounded-md bg-white/[0.05] px-2 py-0.5 font-mono text-[11px] text-muted">{archived ? 'Version from RetroCro' : latest ?? (loading ? '…' : '—')}</span>
			{!archived && <span className="text-xs text-muted">{latestSourceLabel(p)}</span>}
			{(canUpdate || queued) && <Button size="sm" variant={queued ? 'secondary' : 'primary'} onClick={() => stage(s => ({
				...s, updatePlugins: queued ? s.updatePlugins.filter(f => f !== p.file) : [...s.updatePlugins, p.file]
			}))}>{queued ? 'Undo update' : unknown ? 'Reinstall' : '↑ Update'}</Button>}
		</div>
	);
};

export const ClientTweaksPage = () => {
	const { settings, stage } = useSettings();
	const queryClient = useQueryClient();
	const inventory = useQuery({ queryKey: ['pluginInventory', settings.wowDir, Object.keys(settings.customPlugins).sort()], queryFn: api.getPluginInventory });
	const catalog = useQuery({ queryKey: ['plugins'], queryFn: api.getPluginCatalog, staleTime: Infinity });
	const force = useRef(false);
	const busy = useJobs().some(j => j.status === 'running');
	const updates = useQuery({
		queryKey: ['pluginUpdates', settings.wowDir],
		queryFn: async () => {
			const refresh = force.current;
			force.current = false;
			const result = await api.checkPluginUpdates(settings.wowDir, refresh);
			for (const [file, status] of Object.entries(result.updates)) {
				if (status.startsWith('!')) pushClientLog({ level: 'warn', text: file + ' · ' + status.slice(1) });
			}
			return result;
		},
		enabled: !!settings.wowDir, staleTime: Infinity, retry: false
	});
	const checkingSources = updates.isFetching;
	const available = (catalog.data ?? []).filter(p => {
		const tag = updates.data?.updates[p.file];
		if (!tag || tag.startsWith('!') || settings.updatePlugins.includes(p.file)) return false;
		return p.file !== 'SuperWoWhook.dll' || pluginEnabled(settings, p, inventory.data?.installed[p.file] !== undefined);
	}).map(p => p.file);
	const errors = [...new Set(Object.values(updates.data?.updates ?? {}).filter(t => t.startsWith('!')).map(t => t.slice(1)))];
	const core = catalog.data?.filter(p => p.group === 'core') ?? [];
	const optional = catalog.data?.filter(p => p.group === 'optional') ?? [];
	const hidden = new Set([...(catalog.data ?? []).map(p => p.file.toLowerCase()), 'weirdperformance.dll', 'transmogfix.dll', 'worldmarkers.dll', 'interact.dll']);
	const custom = Object.entries(settings.customPlugins).filter(([file]) => !hidden.has(file.toLowerCase()));

	const renderPlugin = (p: PluginInfo) => {
		const version = inventory.data?.installed[p.file];
		// null means a DLL with no readable version, undefined means the DLL is absent.
		return (
			<PluginToggle
				key={p.file}
				p={p}
				latest={updates.data?.latest[p.file]}
				loading={updates.isLoading}
				installed={version === null ? updates.data?.installed[p.file] ?? null : version}
				unknown={updates.data?.unknown.includes(p.file)}
				update={updates.data?.updates[p.file]}
			/>
		);
	};

	const addCustom = async () => {
		const picked = await open({ multiple: true, title: 'Select Custom DLL', filters: [{ name: 'DLL files', extensions: ['dll', 'DLL'] }] });
		for (const path of picked ? (Array.isArray(picked) ? picked : [picked]) : []) {
			await addCustomDll(path, stage);
		}
	};

	const removeCustom = async (file: string) => {
		const ok = await confirm({
			title: `Remove ${file}?`,
			message: 'This deletes the file from your game folder and removes it from the manager.',
			confirmLabel: 'Remove',
			danger: true
		});
		if (!ok) return;
		try {
			await api.customDllRemove(file);
			void queryClient.invalidateQueries({ queryKey: ['pluginInventory'] });
			stage(s => {
				const next = { ...s.customPlugins };
				delete next[file];
				return { ...s, customPlugins: next };
			});
		} catch (e) {
			toast.error(errorText(e));
		}
	};

	return (
		<>
			<PageHeader title="Client Mods" description="Toggle core engine modifications and utilities." />
			<div className="mb-3 flex flex-wrap items-center gap-3">
				<Button icon={RefreshCw} disabled={!settings.wowDir || checkingSources || busy} onClick={() => { force.current = true; updates.refetch(); inventory.refetch(); }}>Check DLL Updates</Button>
				<Button disabled={!available.length || checkingSources || busy} onClick={() => stage(s => ({ ...s, updatePlugins: [...s.updatePlugins, ...available] }))}>Update All{available.length ? ' (' + available.length + ')' : ''}</Button>
				{checkingSources && <span className="text-xs text-muted" role="status">Checking sources…</span>}
			</div>
			<p className="mb-4 text-xs text-muted">Select updates, then click Apply Changes. Reinstall is available when the installed version cannot be verified. Existing DLLs stay in place unless you select an update. Custom DLLs are managed manually.</p>
			{(errors.length > 0 || updates.error) && <p className="mb-3 text-xs text-amber-400">{updates.error ? errorText(updates.error) : errors.join(' ')}</p>}

			<Panel icon={Star} title="Recommended Client Mods" description="Highly Recommended for stability, performance, and gameplay enhancement.">
				{core.map(renderPlugin)}
			</Panel>
			<Panel icon={Wrench} title="Optional Client Mods" description="Additional quality-of-life plugins.">
				{optional.map(renderPlugin)}
			</Panel>

			<Panel
				icon={Plug}
				title="Custom User Client Mods"
				description="Manage your own third-party DLLs. They will automatically be added/removed from your dlls.txt file."
				actions={
					<Button size="sm" icon={Plus} onClick={addCustom} disabled={!settings.wowDir || busy}>
						Add Custom DLL
					</Button>
				}
			>
				{custom.length === 0 ? (
					<div className="p-4">
						<Empty icon={Plug} title="No custom DLLs managed">
							Click "Add Custom DLL" to import one, or drop a .dll onto the window.
						</Empty>
					</div>
				) : (
					custom.map(([file, on]) => (
						<div key={file} className="group flex min-h-11 items-center gap-3 px-4 py-2" title={file}>
							<Switch checked={on} onChange={v => stage(s => ({ ...s, customPlugins: { ...s.customPlugins, [file]: v } }))} label={file} />
							<span className="min-w-0 flex-1 wrap-anywhere text-[13px]">{file}<small className="block text-subtle">Installed: {inventory.data?.installed[file] ?? (inventory.data?.installed[file] === null ? 'Version unknown' : '—')}</small></span>
							<Button
								variant="danger"
								size="sm"
								icon={Trash2}
								title="Remove" disabled={busy}
								className="opacity-0 group-hover:opacity-100"
								onClick={() => removeCustom(file)}
							/>
						</div>
					))
				)}
			</Panel>

			<CreditsPanel credits={CREDITS} description="This tool packages the work of several open-source developers." />
		</>
	);
};

/** Copies a DLL into the game folder and enables it (used by drag & drop too). */
export const addCustomDll = async (path: string, stage: ReturnType<typeof useSettings>['stage']) => {
	try {
		const name = await api.customDllAdd(path);
		stage(s => ({ ...s, customPlugins: { ...s.customPlugins, [name]: true } }));
		toast.success(`Added ${name}. Click Apply Changes to load it.`);
	} catch (e) {
		toast.error(errorText(e));
	}
};
