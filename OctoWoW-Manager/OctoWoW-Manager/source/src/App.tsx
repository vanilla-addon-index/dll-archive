import { useEffect, useRef, useState } from 'react';
import { useQuery, useQueryClient } from '@tanstack/react-query';
import { getCurrentWebview } from '@tauri-apps/api/webview';
import { ShieldAlert, Upload, X } from 'lucide-react';
import { Sidebar, TABS, type TabId } from './components/Sidebar';
import { TitleBar } from './components/TitleBar';
import { JobBar } from './components/JobBar';
import { useCoreEvents } from './lib/jobs';
import { toast, Toasts } from './lib/toast';
import { ConfirmHost } from './lib/dialog';
import { useSettings } from './lib/settings';
import { api } from './lib/ipc';
import { GameSettingsPage } from './pages/GameSettings';
import { addCustomDll, ClientTweaksPage } from './pages/ClientTweaks';
import { GameModsPage, queueMpqs } from './pages/GameMods';
import { GameUpdatesPage } from './pages/GameUpdates';

const DISMISSED_EVENTS = 'dismissedDefenderEvents';
const eventKey = ({ id, file }: { id: string; file: string }) => `${id}/${file}`;

const PAGES: Record<TabId, () => JSX.Element> = {
	settings: GameSettingsPage,
	tweaks: ClientTweaksPage,
	gameMods: GameModsPage,
	updater: GameUpdatesPage
};

export const App = () => {
	const [tab, setTab] = useState<TabId>('settings');
	const [dragging, setDragging] = useState(false);
	const { settings, stage } = useSettings();
	const queryClient = useQueryClient();
	useCoreEvents(queryClient);
	const { data: removals } = useQuery({
		queryKey: ['defenderRemovals', settings.wowDir],
		queryFn: () => api.defenderRemovals(settings.wowDir),
		enabled: !!settings.wowDir,
		refetchInterval: 30_000,
		refetchOnWindowFocus: 'always'
	});
	const [dismissed, setDismissed] = useState(() => (localStorage.getItem(DISMISSED_EVENTS) ?? '').split('|'));
	const notices = removals?.filter(r => !dismissed.includes(eventKey(r))) ?? [];
	const eventIds = removals?.map(eventKey).join('|') ?? '';
	useEffect(() => {
		if (!eventIds) return;
		void queryClient.invalidateQueries({ queryKey: ['pluginInventory'] });
		void queryClient.invalidateQueries({ queryKey: ['client'] });
	}, [eventIds, queryClient]);

	// Addons are managed externally; only patches and plugins are accepted here.
	const handleDrop = useRef<(paths: string[]) => void>(() => undefined);
	handleDrop.current = (paths: string[]) => {
		const by = (ext: string) => paths.filter(p => p.toLowerCase().endsWith(ext));
		const [mpqs, dlls] = [by('.mpq'), by('.dll')];
		if (!mpqs.length && !dlls.length) return toast.error('Only .mpq patches and .dll plugins can be dropped. Manage addons in Git Addon Manager.');
		if (!settings.wowDir) return toast.error('Set your WoW folder in Game Settings first.');
		if (dlls.length) {
			setTab('tweaks');
			dlls.reduce((p, d) => p.then(() => addCustomDll(d, stage)), Promise.resolve());
		}
		if (mpqs.length) {
			setTab('gameMods');
			queueMpqs(mpqs);
		}
	};

	useEffect(() => {
		const unlisten = getCurrentWebview().onDragDropEvent(e => {
			const p = e.payload;
			if (p.type === 'enter' || p.type === 'over') return setDragging(true);
			setDragging(false);
			if (p.type === 'drop') handleDrop.current(p.paths);
		});
		return () => {
			unlisten.then(f => f());
		};
	}, []);

	return (
		<div className="flex h-full">
			<Sidebar tab={tab} onTab={setTab} />
			<main className="glow relative flex min-w-0 flex-1 flex-col">
				<TitleBar title={TABS.find(t => t.id === tab)?.label ?? ''} />
				{notices.length > 0 && (
					<div role="alert" className="mx-6 my-2 flex items-start gap-3 rounded-lg border border-amber-400/30 bg-amber-400/10 px-4 py-3 text-[13px] text-amber-300">
						<ShieldAlert size={18} className="shrink-0" />
						<div className="min-w-0 flex-1 wrap-anywhere">
							Microsoft Defender removed or quarantined <strong>{notices.map(r => r.file).join(', ')}</strong> from your game folder.
							<div className="mt-1 text-xs text-muted">See Windows Security → Protection history for details.</div>
						</div>
						<button type="button" aria-label="Dismiss notification" onClick={() => {
							const seen = [...dismissed, ...notices.map(eventKey)].slice(-256);
							setDismissed(seen);
							localStorage.setItem(DISMISSED_EVENTS, seen.join('|'));
						}}><X size={16} /></button>
					</div>
				)}
				{/* All pages stay mounted so switching tabs is instant and keeps scroll position. */}
				{TABS.map(({ id }) => {
					const Page = PAGES[id];
					return (
						<div key={id} className={tab === id ? 'animate-page flex-1 overflow-y-auto' : 'hidden'}>
							<div className="mx-auto max-w-[880px] px-8 pt-4 pb-32">
								<Page />
							</div>
						</div>
					);
				})}
				<JobBar />
			</main>
			{dragging && (
				<div className="pointer-events-none fixed inset-0 z-40 flex items-center justify-center bg-bg/70 p-4 backdrop-blur-sm">
					<div className="animate-enter flex h-full w-full flex-col items-center justify-center gap-3 rounded-2xl border-2 border-dashed border-accent/60 bg-accent/[0.04]">
						<div className="brand-gradient flex h-14 w-14 items-center justify-center rounded-2xl text-white shadow-[0_8px_30px_-6px_rgb(139_92_246/0.8)]">
							<Upload size={24} />
						</div>
						<div className="text-base font-semibold">Drop to install</div>
						<div className="text-xs text-muted">.mpq patches or .dll plugins</div>
					</div>
				</div>
			)}
			<Toasts />
			<ConfirmHost />
		</div>
	);
};
