import { describe, expect, it, vi } from 'vitest';
import {
  extrapolateMediaPosition,
  formatMediaTime,
  getNowPlaying,
  hasMediaControl,
  mediaCoverPath,
  mediaSelectionSignature,
  nextRepeatValue,
  resolveNowPlayingView,
  sendMediaControl,
} from './media';
import type { DeviceStateEntry, NowPlayingResponse } from './types';

function entry(overrides: Partial<DeviceStateEntry> = {}): DeviceStateEntry {
  return {
    device: 'sonos_living',
    source: 'plugin',
    available: true,
    power: 'on',
    input: null,
    playing: 'playing',
    title: 'Teardrop',
    artist: 'Massive Attack',
    album: 'Mezzanine',
    app: 'Spotify',
    volume: 0.65,
    muted: false,
    shuffle: true,
    repeat: 'all',
    coverHash: '0123456789abcdef',
    controls: ['PlayPause', 'Next', 'Previous', 'SeekTo', 'Shuffle', 'Repeat', 'Mute'],
    since: 1000,
    age: 1,
    ...overrides,
  };
}

describe('media service', () => {
  it('calls GET /api/media/now-playing and POST /api/media/control', async () => {
    const get = vi.fn(async () => ({
      ok: true,
      activity: '10',
      device: null,
      position: null,
      state: null,
    }));
    const post = vi.fn(async () => ({ ok: true, device: 'sonos_living' }));
    await getNowPlaying({ get } as unknown as Parameters<typeof getNowPlaying>[0]);
    expect(get).toHaveBeenCalledWith('/api/media/now-playing', undefined);
    await sendMediaControl({ post } as unknown as Parameters<typeof sendMediaControl>[0], {
      device: 'sonos_living',
      control: 'PlayPause',
      live: true,
    });
    expect(post).toHaveBeenCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'PlayPause',
      live: true,
    });
  });

  it('validates cover hashes strictly', () => {
    expect(mediaCoverPath('0123456789abcdef')).toBe('/api/media/cover/0123456789abcdef');
    expect(mediaCoverPath('0123456789ABCDEF')).toBeNull();
    expect(mediaCoverPath('0123')).toBeNull();
    expect(mediaCoverPath(null)).toBeNull();
  });

  it('gates controls strictly on the reported list', () => {
    expect(hasMediaControl(['PlayPause', 'Next'], 'Next')).toBe(true);
    expect(hasMediaControl(['PlayPause', 'Next'], 'Stop')).toBe(false);
    expect(hasMediaControl(null, 'PlayPause')).toBe(false);
    expect(hasMediaControl([], 'PlayPause')).toBe(false);
  });

  it('formats media time and extrapolates playing positions', () => {
    expect(formatMediaTime(0)).toBe('0:00');
    expect(formatMediaTime(-5)).toBe('0:00');
    expect(formatMediaTime(95)).toBe('1:35');
    expect(formatMediaTime(3723)).toBe('1:02:03');

    expect(extrapolateMediaPosition(10, 100, 'playing', 1000, 6500)).toBe(15);
    expect(extrapolateMediaPosition(98, 100, 'playing', 1000, 10000)).toBe(100);
    expect(extrapolateMediaPosition(10, 100, 'paused', 1000, 10000)).toBe(10);
    expect(extrapolateMediaPosition(null, 100, 'playing', 1000, 10000)).toBeNull();
  });

  it('cycles repeat values null -> -1, off -> one -> all -> off', () => {
    expect(nextRepeatValue(null)).toBe(-1);
    expect(nextRepeatValue('off')).toBe(1);
    expect(nextRepeatValue('one')).toBe(2);
    expect(nextRepeatValue('all')).toBe(0);
  });

  it('builds a selection signature that ignores smooth elapsed changes', () => {
    const base = { sonos_living: entry({ elapsed: 10 }) };
    const moved = { sonos_living: entry({ elapsed: 42, volume: 0.2 }) };
    const changed = { sonos_living: entry({ title: 'Angel' }) };
    expect(mediaSelectionSignature(base)).toBe(mediaSelectionSignature(moved));
    expect(mediaSelectionSignature(base)).not.toBe(mediaSelectionSignature(changed));
  });

  it('ignores Hub vs. browser wall-clock skew when extrapolating position', () => {
    const browserNow = 1_700_000_000_000;
    const hubClock5MinAhead = browserNow + 5 * 60 * 1000;
    const snap: NowPlayingResponse = {
      ok: true,
      activity: '10',
      device: 'sonos_living',
      position: 100,
      state: entry({ elapsed: 100, elapsedAt: hubClock5MinAhead, duration: 400 }),
    };
    const fromSnap = resolveNowPlayingView(
      snap,
      browserNow,
      { sonos_living: entry({ elapsed: 100, elapsedAt: hubClock5MinAhead, duration: 400 }) },
      browserNow + 4000,
    );
    expect(fromSnap?.position).toBe(104);

    const fromLiveArrival = resolveNowPlayingView(
      snap,
      browserNow,
      {
        sonos_living: entry({ elapsed: 120, elapsedAt: hubClock5MinAhead + 20_000, duration: 400 }),
      },
      browserNow + 25_000,
      { device: 'sonos_living', position: 120, anchorMs: browserNow + 20_000 },
    );
    expect(fromLiveArrival?.position).toBe(125);
  });

  it('merges live device_state updates and hides idle sessions', () => {
    const snap: NowPlayingResponse = {
      ok: true,
      activity: '10',
      device: 'sonos_living',
      position: 42,
      state: entry(),
    };
    const initial = resolveNowPlayingView(snap, 10_000, {}, 13_000);
    expect(initial?.title).toBe('Teardrop');
    expect(initial?.position).toBe(45);
    expect(initial?.coverHash).toBe('0123456789abcdef');

    const updated = resolveNowPlayingView(
      snap,
      10_000,
      { sonos_living: entry({ title: 'Angel', coverHash: null, playing: 'paused' }) },
      20_000,
    );
    expect(updated?.title).toBe('Angel');
    expect(updated?.playing).toBe('paused');
    expect(updated?.coverHash).toBeNull();

    const cleared = resolveNowPlayingView(
      snap,
      10_000,
      { sonos_living: entry({ playing: 'idle' }) },
      20_000,
    );
    expect(cleared).toBeNull();
  });

  it('keeps held snapshot values when live entry fields are null', () => {
    const snap: NowPlayingResponse = {
      ok: true,
      activity: '10',
      device: 'sonos_living',
      position: 20,
      held: true,
      state: entry(),
    };
    const view = resolveNowPlayingView(
      snap,
      10_000,
      { sonos_living: entry({ playing: null, title: null, artist: null, coverHash: null }) },
      12_000,
    );
    expect(view?.held).toBe(true);
    expect(view?.playing).toBe('playing');
    expect(view?.title).toBe('Teardrop');
    expect(view?.artist).toBe('Massive Attack');
    expect(view?.position).toBe(22);
  });
});
