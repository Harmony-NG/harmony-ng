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

/** Next repeat mode integer for `POST /api/media/control` (0 off, 1 one, 2 all). */
export function nextRepeatValue(current: 'off' | 'one' | 'all' | null): 0 | 1 | 2 {
  if (current === 'off') return 1;
  if (current === 'one') return 2;
  return 0;
}

/**
 * Merges the initial `GET /api/media/now-playing` snapshot with live `device_state` updates
 * from the Hub WebSocket. Returns null when nothing is playing or paused.
 */
export function resolveNowPlayingView(
  snapshot: NowPlayingResponse | null,
  snapshotAnchorMs: number,
  deviceStates: DeviceStates,
  nowMs: number,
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

  // Use live `elapsed` + `elapsedAt` only when the Hub reports a fresh live position with a set clock.
  let basePos = snapshot.position;
  let anchorMs = snapshotAnchorMs;
  if (
    live &&
    typeof live.elapsed === 'number' &&
    typeof live.elapsedAt === 'number' &&
    live.elapsedAt > 0
  ) {
    basePos = live.elapsed;
    anchorMs = live.elapsedAt;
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
