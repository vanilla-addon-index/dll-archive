import { createContext, useCallback, useContext, useEffect, useRef, useState, type ReactNode } from 'react';
import { api, errorText, type PluginInfo, type Settings } from './ipc';
import { toast } from './toast';

const SAVE_DELAY_MS = 300;

// A DLL promoted from the custom list retains its old switch until explicitly changed.
export function pluginEnabled(settings: Settings, plugin: PluginInfo, installed: boolean) {
	const { file, defaultEnabled } = plugin;
	if (settings.plugins[file] !== undefined) return settings.plugins[file];
	const custom = Object.entries(settings.customPlugins).find(([name]) => name.toLowerCase() === file.toLowerCase());
	return custom?.[1] ?? (file === 'SuperWoWhook.dll' ? installed : defaultEnabled);
}

type Ctx = {
	settings: Settings;
	/** Change settings that take effect immediately (e.g. game folder). */
	update: (fn: (s: Settings) => Settings) => void;
	/** Change settings that only take effect after Apply Changes. */
	stage: (fn: (s: Settings) => Settings) => void;
};

const SettingsContext = createContext<Ctx | null>(null);

export const SettingsProvider = ({ children }: { children: ReactNode }) => {
	const [settings, setSettings] = useState<Settings | null>(null);
	const timer = useRef<number>();
	const current = useRef<Settings | null>(null);
	const [switching, setSwitching] = useState(false);

	useEffect(() => {
		api.getSettings().then(s => { current.current = s; setSettings(s); }, e => toast.error(`Couldn't load settings: ${errorText(e)}`));
	}, []);

	// UI state updates instantly; disk writes are debounced.
	const update = useCallback((fn: (s: Settings) => Settings) => {
		const prev = current.current;
		if (!prev) return;
		const next = fn(prev);
		window.clearTimeout(timer.current);
		if (next.wowDir !== prev.wowDir) {
			setSwitching(true);
			api.saveSettings(next).then(() => {
				current.current = next;
				setSettings(next);
			}, e => {
				toast.error(errorText(e));
				api.saveSettings(prev).catch(e => toast.error(errorText(e)));
			}).finally(() => setSwitching(false));
			return;
		}
		current.current = next;
		setSettings(next);
		timer.current = window.setTimeout(
			() => api.saveSettings(next).catch(e => toast.error(`Couldn't save settings: ${errorText(e)}`)),
			SAVE_DELAY_MS
		);
	}, []);

	const stage = useCallback(
		(fn: (s: Settings) => Settings) => update(s => ({ ...fn(s), pendingApply: true })),
		[update]
	);

	if (!settings) return null;
	return <SettingsContext.Provider value={{ settings, update, stage }}>{children}{switching && <div className="fixed inset-0 z-50 cursor-wait bg-black/30" />}</SettingsContext.Provider>;
};

export const useSettings = () => {
	const ctx = useContext(SettingsContext);
	if (!ctx) throw new Error('useSettings outside SettingsProvider');
	return ctx;
};
