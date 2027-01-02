import type { HubHttpClient } from './http';
import type {
  DeviceStateEntry,
  MediaControlName,
  MediaControlRequest,
  MediaControlResponse,
  NowPlayingResponse,
} from './types';
import type { DeviceStates } from './wsProtocol';

/** Renew `media_watch` every 60 s while visible (docs/NOW_PLAYING_DESIGN.md 5). */
export const MEDIA_WATCH_RENEW_MS = 60_000;

/** Debounce interval when re-fetching after a device_state selection-input change. */
export const MEDIA_REFRESH_DEBOUNCE_MS = 150;

/** How long to hold an optimistically committed seek position while waiting for the Hub state. */
export const MEDIA_SEEK_HOLD_MS = 3000;

/** Locally anchored live playback position (avoids comparing Hub wall clock to browser clock). */
export interface LiveMediaPosition {
  device: string;
  position: number;
  anchorMs: number;
}

const COVER_HASH_RE = /^[0-9a-f]{16}$/;

export interface NowPlayingView {
  device: string;
  playing: 'playing' | 'paused';
  title: string | null;
  artist: string | null;
  album: string | null;
  app: string | null;
  coverHash: string | null;
  volume: number | null;
  muted: boolean | null;
  shuffle: boolean | null;
  repeat: 'off' | 'one' | 'all' | null;
  controls: readonly string[];
  position: number | null;
  duration: number | null;
  held: boolean;
}

export function getNowPlaying(
  http: Pick<HubHttpClient, 'get'>,
  options?: { signal?: AbortSignal; timeoutMs?: number },
): Promise<NowPlayingResponse> {
  return http.get<NowPlayingResponse>('/api/media/now-playing', options);
}

export function sendMediaControl(
  http: Pick<HubHttpClient, 'post'>,
  body: MediaControlRequest,
): Promise<MediaControlResponse> {
  return http.post<MediaControlResponse>('/api/media/control', body);
}

/** Path of a cached cover PNG, or null when the hash is absent or invalid. */
export function mediaCoverPath(coverHash: string | null | undefined): string | null {
  if (!coverHash || !COVER_HASH_RE.test(coverHash)) return null;
  return `/api/media/cover/${coverHash}`;
}

/** True only when the device explicitly advertises `control` in `controls`. */
export function hasMediaControl(
  controls: readonly string[] | null | undefined,
  control: MediaControlName,
): boolean {
  return Array.isArray(controls) && controls.includes(control);
}

/** Formats seconds as `M:SS` or `H:MM:SS`. */
export function formatMediaTime(seconds: number): string {
  const whole = Number.isFinite(seconds) && seconds > 0 ? Math.floor(seconds) : 0;
  const h = Math.floor(whole / 3600);
  const m = Math.floor((whole % 3600) / 60);
  const s = whole % 60;
  const ss = String(s).padStart(2, '0');
  if (h > 0) return `${h}:${String(m).padStart(2, '0')}:${ss}`;
  return `${m}:${ss}`;
}

/** Extrapolates playback position while `playing`, clamped to `duration` when known. */
export function extrapolateMediaPosition(
  position: number | null,
  duration: number | null,
  playing: 'playing' | 'paused',
  anchorMs: number,
  nowMs: number,
): number | null {
  if (position === null || !Number.isFinite(position)) return null;
  let value = Math.max(0, position);
  if (playing === 'playing' && nowMs > anchorMs) {
    value += (nowMs - anchorMs) / 1000;
  }
  if (duration !== null && Number.isFinite(duration) && duration >= 0) {
    value = Math.min(value, duration);
  }
  return Math.floor(value);
}

/** Next repeat mode integer for `POST /api/media/control` (-1 cycle when unknown, 0 off, 1 one, 2 all). */
export function nextRepeatValue(current: 'off' | 'one' | 'all' | null): -1 | 0 | 1 | 2 {
  if (current === null) return -1;
  if (current === 'off') return 1;
  if (current === 'one') return 2;
  return 0;
}

/**
 * Compact signature of the selection inputs across all devices (docs/NOW_PLAYING_DESIGN.md 4).
 * Ignores smooth `elapsed` changes so the card only re-fetches when selection inputs change.
 */
export function mediaSelectionSignature(deviceStates: DeviceStates): string {
  return Object.keys(deviceStates)
    .sort()
    .map((id) => {
      const e = deviceStates[id];
      return `${id}|${e.available ? 1 : 0}|${e.playing ?? ''}|${e.title ?? ''}|${e.artist ?? ''}|${e.app ?? ''}`;
    })
    .join('\n');
}

/**
 * Merges the initial `GET /api/media/now-playing` snapshot with live `device_state` updates
 * from the Hub WebSocket. Extrapolation uses local arrival timestamps (`snapshotAnchorMs` and
 * `livePos.anchorMs`) rather than comparing Hub wall-clock `elapsedAt` against browser `Date.now()`.
 * Returns null when nothing is playing or paused.
 */
export function resolveNowPlayingView(
  snapshot: NowPlayingResponse | null,
  snapshotAnchorMs: number,
  deviceStates: DeviceStates,
  nowMs: number,
  livePos: LiveMediaPosition | null = null,
): NowPlayingView | null {
  if (!snapshot?.device || !snapshot.state) return null;
  const live: DeviceStateEntry | undefined = deviceStates[snapshot.device];
  const held = snapshot.held === true;

  // Prefer live WS fields when present, falling back to held/snapshot values where null.
  const pick = <K extends keyof DeviceStateEntry>(
    key: K,
  ): DeviceStateEntry[K] | null | undefined => {
    if (live && live[key] !== undefined && (live[key] !== null || !held)) return live[key];
    return snapshot.state![key];
  };

  const playing = pick('playing');
  if (playing !== 'playing' && playing !== 'paused') return null;

  const durationRaw = pick('duration');
  const duration =
    typeof durationRaw === 'number' && Number.isFinite(durationRaw) && durationRaw >= 0
      ? durationRaw
      : null;

  // Never compare Hub `elapsedAt` against browser `Date.now()`; use local arrival anchors only.
  let basePos = snapshot.position;
  let anchorMs = snapshotAnchorMs;
  if (livePos && livePos.device === snapshot.device && livePos.anchorMs >= snapshotAnchorMs) {
    basePos = livePos.position;
    anchorMs = livePos.anchorMs;
  }
  const position = extrapolateMediaPosition(basePos, duration, playing, anchorMs, nowMs);

  const controlsRaw = pick('controls');
  const controls = Array.isArray(controlsRaw) ? controlsRaw : [];
  const volumeRaw = pick('volume');
  const volume =
    typeof volumeRaw === 'number' && Number.isFinite(volumeRaw)
      ? Math.max(0, Math.min(1, volumeRaw))
      : null;
  const mutedRaw = pick('muted');
  const shuffleRaw = pick('shuffle');
  const repeatRaw = pick('repeat');
  const coverRaw = pick('coverHash');
  const coverHash = typeof coverRaw === 'string' && COVER_HASH_RE.test(coverRaw) ? coverRaw : null;

  return {
    device: snapshot.device,
    playing,
    title: typeof pick('title') === 'string' && pick('title') ? (pick('title') as string) : null,
    artist:
      typeof pick('artist') === 'string' && pick('artist') ? (pick('artist') as string) : null,
    album: typeof pick('album') === 'string' && pick('album') ? (pick('album') as string) : null,
    app: typeof pick('app') === 'string' && pick('app') ? (pick('app') as string) : null,
    coverHash,
    volume,
    muted: typeof mutedRaw === 'boolean' ? mutedRaw : null,
    shuffle: typeof shuffleRaw === 'boolean' ? shuffleRaw : null,
    repeat: repeatRaw === 'off' || repeatRaw === 'one' || repeatRaw === 'all' ? repeatRaw : null,
    controls,
    position,
    duration,
    held,
  };
}
