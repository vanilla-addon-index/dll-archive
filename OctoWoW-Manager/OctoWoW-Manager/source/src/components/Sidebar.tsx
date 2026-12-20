import { useQuery } from '@tanstack/react-query';
import { useEffect, useRef, useState } from 'react';
import { openUrl } from '@tauri-apps/plugin-opener';
import { ArrowUpCircle, CloudDownload, Cpu, Layers, type LucideIcon, Play, Save, SlidersHorizontal } from 'lucide-react';
import { pushClientLog } from '../lib/client';
import { useJobs } from '../lib/jobs';
import logo from '../assets/logo.ico';
import { Modal, confirm } from '../lib/dialog';
import { api, errorText, type Settings, type PluginInfo } from '../lib/ipc';
import { pluginEnabled, useSettings } from '../lib/settings';
import { toast } from '../lib/toast';
import { Button, cn, Dot } from './ui';

export type TabId = 'settings' | 'tweaks' | 'gameMods' | 'updater';

export const TABS: { id: TabId; icon: LucideIcon; label: string }[] = [
	{ id: 'settings', icon: SlidersHorizontal, label: 'Game Settings' },
	{ id: 'tweaks', icon: Cpu, label: 'Client Mods' },
	{ id: 'gameMods', icon: Layers, label: 'Custom Patches' },
	{ id: 'updater', icon: CloudDownload, label: 'Game Updates' }
];

const ClientStatus = () => {
	const { settings } = useSettings();
	const info = useQuery({
		queryKey: ['client', settings.wowDir],
		queryFn: () => api.validateGameDir(settings.wowDir),
		enabled: !!settings.wowDir
	});
	const folder = settings.wowDir.split(/[\\/]/).filter(Boolean).pop();
	const tone = !settings.wowDir ? 'muted' : info.data?.valid ? 'success' : 'warning';
	const status = !settings.wowDir ? 'No game folder set' : info.data?.valid ? 'Client ready' : (info.data?.message ?? 'Checking…');

	return (
		<div className="rounded-lg border border-line bg-panel px-3 py-2.5">
			<div className="flex items-center gap-2 text-xs font-medium">
				<Dot tone={tone} />
				{status}
			</div>
			{folder && <div className="mt-0.5 truncate pl-3.5 font-mono text-[11px] text-subtle" title={settings.wowDir}>{folder}</div>}
		</div>
	);
};

function pendingChanges(s: Settings, old: Settings | null, catalog: PluginInfo[], installed: Record<string, string | null>) {
	const changes: string[] = [];
	const describe = (label: string, before: unknown, after: unknown) => {
		if (before === after) return;
		const value = (v: unknown) => typeof v === 'boolean' ? (v ? 'On' : 'Off') : String(v === '' ? 'Auto' : v);
		changes.push(label + ' · ' + (before === undefined ? '' : value(before) + ' → ') + value(after));
	};
	describe('Graphics mode', old?.gpuType, s.gpuType);
	describe('Auto Login', old?.installAutologin, s.installAutologin);
	describe('Disable safety limits', old?.safetyOverride, s.safetyOverride);
	if (s.resetDxvk) changes.push('Replace dxvk.conf with default settings');
	for (const k of Object.keys(s.tweaks) as (keyof Settings['tweaks'])[]) {
		const label = (k[0].toUpperCase() + k.slice(1)).replace(/([a-z])([A-Z])/g, '$1 $2');
		describe(label, old?.tweaks[k], s.tweaks[k]);
	}
	for (const p of catalog) {
		const present = p.file in installed;
		const on = pluginEnabled(s, p, present);
		describe(p.file, old ? pluginEnabled(old, p, present) : undefined, on);
		if (on && !present && !s.updatePlugins.includes(p.file)) changes.push('Install or restore ' + p.file);
	}
	for (const name of new Set([...Object.keys(old?.customPlugins ?? {}), ...Object.keys(s.customPlugins)])) {
		describe(name, old?.customPlugins[name], s.customPlugins[name] ?? false);
	}
	for (const file of s.updatePlugins) changes.push('Update ' + file);
	return changes;
}

export const Sidebar = ({ tab, onTab }: { tab: TabId; onTab: (t: TabId) => void }) => {
	const { settings, update } = useSettings();
	const client = useQuery({ queryKey: ['clientUpdate'], queryFn: api.clientStatus });
	const downloadFiles = client.data?.downloadFiles ?? 0;
	const jobs = useJobs();
	const [applyJob, setApplyJob] = useState<number | null>(null);
	const [review, setReview] = useState(false);
	const [starting, setStarting] = useState(false);
	const submitted = useRef<Settings | null>(null);
	const busy = starting || applyJob !== null || jobs.some(j => j.status === 'running');
	const baseline = useQuery({ queryKey: ['applyState', settings.wowDir], queryFn: () => api.applyState(settings.wowDir), enabled: !!settings.wowDir });
	const catalog = useQuery({ queryKey: ['plugins'], queryFn: api.getPluginCatalog, staleTime: Infinity });
	const inventory = useQuery({ queryKey: ['pluginInventory', settings.wowDir, Object.keys(settings.customPlugins).sort()], queryFn: api.getPluginInventory });
	const restore = async () => {
		if (!await confirm({ title: 'Restore previous files?', message: 'Undo the last Apply in this game folder. This consumes the backup and replaces staged edits. On the first restore without a previous settings record, review your settings before applying again.', confirmLabel: 'Restore' })) return;
		setStarting(true);
		try {
			await api.saveSettings(settings);
			const restored = await api.restoreApply();
			update(() => restored);
			toast.success('Previous files restored');
		} catch (e) { toast.error(errorText(e)); }
		finally { setStarting(false); }
	};
	const appUpdate = useQuery({ queryKey: ['appUpdate'], queryFn: api.checkAppUpdate, retry: false });

	useEffect(() => {
		if (appUpdate.error) pushClientLog({ level: 'warn', text: 'Manager release check · ' + errorText(appUpdate.error) });
	}, [appUpdate.error]);

	// Clear the "unapplied changes" dot once an Apply finishes successfully.
	useEffect(() => {
		const j = jobs.find(x => x.id === applyJob);
		if (!j || j.status === 'running') return;
		if (j.status === 'finished') {
			const sent = submitted.current;
			update(s => ({
				...s,
				pendingApply: s !== sent,
				updatePlugins: s.updatePlugins.filter(file => !sent?.updatePlugins.includes(file)),
				resetDxvk: s.resetDxvk && !sent?.resetDxvk
			}));
			toast.success(j.message);
		} else toast.error(j.message);
		setApplyJob(null);
	}, [jobs, applyJob, update]);

	// Flush the latest settings first: saves are debounced.
	const apply = async () => {
		setReview(false);
		setStarting(true);
		submitted.current = settings;
		try {
			await api.saveSettings(settings);
			setApplyJob(await api.applyChanges());
		} catch (e) { toast.error(errorText(e)); }
		finally { setStarting(false); }
	};
	const play = () => api.launchGame().catch(e => toast.error(errorText(e)));

	return (
		<aside className="flex w-[232px] shrink-0 flex-col border-r border-line bg-sidebar">
			<div data-tauri-drag-region className="flex h-16 items-center gap-2.5 px-4 pt-2">
				<img src={logo} alt="" className="pointer-events-none h-8 w-8 rounded-lg" />
				<div className="pointer-events-none leading-tight">
					<div className="text-sm font-semibold tracking-tight">
						Octo<span className="bg-gradient-to-r from-accent to-accent-2 bg-clip-text text-transparent">WoW</span>
					</div>
					<div className="text-[11px] text-subtle">Manager</div>
				</div>
			</div>

			<nav className="mt-3 flex flex-col gap-0.5 px-2.5">
				<div className="px-2.5 pb-1.5 text-[11px] font-medium tracking-wide text-subtle uppercase">Manage</div>
				{TABS.map(t => {
					const active = tab === t.id;
					return (
						<button
							key={t.id}
							onClick={() => onTab(t.id)}
							className={cn(
								'group relative flex h-9 items-center gap-2.5 rounded-lg px-2.5 text-[13px] font-medium transition-colors duration-75',
								active ? 'bg-white/[0.07] text-fg' : 'text-muted hover:bg-white/[0.035] hover:text-fg'
							)}
						>
							{active && <span className="brand-gradient absolute top-2 bottom-2 -left-2.5 w-[3px] rounded-r-full" />}
							<t.icon size={16} strokeWidth={1.75} className={active ? 'text-accent' : 'text-subtle group-hover:text-muted'} />
							{t.label}
							{t.id === 'updater' && downloadFiles > 0 && (
								<span className="ml-auto rounded-full bg-warning/15 px-1.5 font-mono text-[11px] text-amber-400 tabular-nums" title="Files to update">{downloadFiles}</span>
							)}
						</button>
					);
				})}
			</nav>

			<div className="mt-auto flex flex-col gap-2 p-3">
				{appUpdate.data?.newer && (
					<button
						onClick={() => openUrl(appUpdate.data!.url)}
						className="flex items-center gap-2 rounded-lg border border-warning/30 bg-warning/10 px-3 py-2 text-left text-xs font-medium text-amber-300 hover:bg-warning/15"
					>
						<ArrowUpCircle size={14} />
						Manager {appUpdate.data.latest} is available
					</button>
				)}
				<ClientStatus />
				{baseline.data?.[1] && <Button size="sm" variant="ghost" disabled={busy} onClick={restore}>Restore Previous Apply</Button>}
				{review && <Modal title="Pending Changes" subtitle={settings.wowDir} width="max-w-lg" onClose={() => setReview(false)} footer={<>
					<Button onClick={() => setReview(false)}>Cancel</Button>
					<Button variant="primary" disabled={busy || !inventory.data || !catalog.data || !baseline.data} onClick={apply}>Apply Changes</Button>
				</>}>
					<div className="max-h-[48vh] overflow-y-auto text-[13px]">
						{[baseline.error, inventory.error, catalog.error].filter(Boolean).map(e => <p key={String(e)} className="text-rose-400">{errorText(e)}</p>)}
						{!baseline.data?.[0] && <p className="mb-2 text-xs text-muted">First recorded Apply for this folder. Review the full configuration.</p>}
						{pendingChanges(settings, baseline.data?.[0] ?? null, catalog.data ?? [], inventory.data?.installed ?? {}).map((text, i) => <div key={i} className="border-b border-line py-1.5">{text}</div>)}
						<p className="mt-3 text-xs text-muted">Apply rebuilds the tweaked executable, refreshes base files, the shortcut and DLL load order, and keeps one backup of changed files.</p>
					</div>
				</Modal>}
				{starting && <div className="fixed inset-0 z-50 cursor-wait bg-black/30" />}
				<button
					onClick={() => setReview(true)}
					disabled={busy || !settings.wowDir}
					className="flex h-9 disabled:opacity-60 items-center justify-center gap-2 rounded-lg border border-line-strong bg-white/[0.04] text-[13px] font-medium transition-colors hover:bg-white/[0.08] active:scale-[0.98]"
				>
					<Save size={15} strokeWidth={1.75} className="text-muted" />
					Apply Changes
					{settings.pendingApply && <span title="You have unapplied changes" className="h-1.5 w-1.5 rounded-full bg-warning shadow-[0_0_8px] shadow-warning" />}
				</button>
				<button
					onClick={play}
					disabled={busy || !settings.wowDir}
					className="brand-gradient disabled:opacity-50 group relative flex h-12 items-center justify-center gap-2 overflow-hidden rounded-xl text-sm font-semibold tracking-wide text-white shadow-[inset_0_1px_0_rgb(255_255_255/0.25),0_8px_24px_-6px_rgb(139_92_246/0.7)] transition-[filter,transform] hover:brightness-110 active:scale-[0.98]"
				>
					<span className="absolute inset-0 -translate-x-full bg-gradient-to-r from-transparent via-white/20 to-transparent transition-transform duration-700 group-hover:translate-x-full" />
					<Play size={16} fill="currentColor" />
					PLAY
				</button>
			</div>
		</aside>
	);
};
