import { fireEvent, render, screen, waitFor } from '@testing-library/svelte';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { setLocale } from '../../lib/i18n/index.svelte';
import type { SnackbarService } from '../../lib/components/snackbar.svelte.js';
import type { HubHttpClient } from '../../lib/services/http';
import type { DeviceStateEntry, NowPlayingResponse } from '../../lib/services/types';
import { snapshotFixture } from '../../test/fixtures/snapshot';
import NowPlayingCard from './NowPlayingCard.svelte';

function mediaEntry(overrides: Partial<DeviceStateEntry> = {}): DeviceStateEntry {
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
    shuffle: false,
    repeat: 'off',
    coverHash: '0123456789abcdef',
    controls: [
      'PlayPause',
      'Previous',
      'Next',
      'Shuffle',
      'Repeat',
      'SeekTo',
      'Mute',
      'VolumeDown',
      'VolumeUp',
    ],
    since: 1000,
    age: 1,
    ...overrides,
  };
}

function npResponse(overrides: Partial<NowPlayingResponse> = {}): NowPlayingResponse {
  return {
    ok: true,
    activity: '1001',
    device: 'sonos_living',
    position: 95,
    state: mediaEntry({ duration: 331 }),
    ...overrides,
  };
}

function makeHub(capabilities: string[] = ['now_playing'], deviceStates = {}) {
  return {
    connection: 'connected' as const,
    snapshot: { ...snapshotFixture, hub: { ...snapshotFixture.hub, capabilities } },
    activityState: {
      type: 'activity_state' as const,
      seq: 1,
      activity: '1001',
      state: 2 as const,
      busy: false,
      sending: false,
      queued: null,
    },
    deviceStates,
    sendAction: vi.fn(async (action: string) => ({ type: 'ack' as const, action, ok: true })),
  };
}

function makeHttp(response: NowPlayingResponse = npResponse()) {
  const get = vi.fn(async () => response);
  const post = vi.fn(async () => ({ ok: true, device: 'sonos_living' }));
  const getBlob = vi.fn(async () => new Blob());
  return {
    baseUrl: '',
    get,
    post,
    getBlob,
  } as unknown as Pick<HubHttpClient, 'get' | 'post' | 'baseUrl' | 'getBlob'> & {
    get: typeof get;
    post: typeof post;
    getBlob: typeof getBlob;
  };
}

function makeSnackbar(): SnackbarService & { show: ReturnType<typeof vi.fn> } {
  return {
    current: null,
    show: vi.fn(),
    dismiss: vi.fn(),
  } as unknown as SnackbarService & { show: ReturnType<typeof vi.fn> };
}

describe('NowPlayingCard', () => {
  beforeEach(async () => {
    await setLocale('en');
  });

  afterEach(() => {
    vi.useRealTimers();
    vi.restoreAllMocks();
  });

  it('stays hidden and sends no requests when the Hub lacks now_playing capability', () => {
    const hub = makeHub([]);
    const http = makeHttp();
    const { container } = render(NowPlayingCard, {
      props: { hub, http, snackbar: makeSnackbar() },
    });
    expect(container.textContent?.trim()).toBe('');
    expect(http.get).not.toHaveBeenCalled();
    expect(hub.sendAction).not.toHaveBeenCalled();
  });

  it('stays hidden when nothing is playing', async () => {
    const hub = makeHub();
    const http = makeHttp(npResponse({ device: null, position: null, state: null }));
    render(NowPlayingCard, { props: { hub, http, snackbar: makeSnackbar() } });
    await waitFor(() => expect(http.get).toHaveBeenCalledTimes(1));
    expect(screen.queryByRole('heading')).toBeNull();
  });

  it('fetches initial state, manages media_watch lifecycle, and renews every 60 s', async () => {
    vi.useFakeTimers();
    const hub = makeHub();
    const http = makeHttp();
    const { unmount } = render(NowPlayingCard, { props: { hub, http, snackbar: makeSnackbar() } });

    expect(hub.sendAction).toHaveBeenCalledWith('media_watch', { active: true });
    await vi.advanceTimersByTimeAsync(60_000);
    expect(hub.sendAction).toHaveBeenLastCalledWith('media_watch', {
      active: true,
      device: 'sonos_living',
    });

    unmount();
    expect(hub.sendAction).toHaveBeenLastCalledWith('media_watch', { active: false });
  });

  it('renders metadata, cover art fallback on error, and only advertised controls', async () => {
    const hub = makeHub();
    const http = makeHttp(
      npResponse({
        state: mediaEntry({
          duration: 331,
          controls: ['PlayPause', 'Next'],
        }),
      }),
    );
    render(NowPlayingCard, {
      props: {
        hub,
        http,
        snackbar: makeSnackbar(),
        deviceName: () => 'Living Room Sonos',
      },
    });

    await waitFor(() => expect(screen.getByText('Teardrop')).toBeTruthy());
    expect(screen.getByText('Massive Attack · Mezzanine')).toBeTruthy();
    expect(screen.getByText('Spotify · Living Room Sonos')).toBeTruthy();
    expect(screen.getByText('1:35')).toBeTruthy();
    expect(screen.getByText('5:31')).toBeTruthy();

    expect(screen.getByRole('button', { name: 'Play or pause' })).toBeTruthy();
    expect(screen.getByRole('button', { name: 'Next' })).toBeTruthy();
    expect(screen.queryByRole('button', { name: 'Previous' })).toBeNull();
    expect(screen.queryByRole('button', { name: 'Stop' })).toBeNull();
    expect(screen.queryByRole('button', { name: 'Shuffle' })).toBeNull();
    expect(screen.queryByRole('slider', { name: 'Playback position' })).toBeNull();

    const cover = screen.getByRole('img', { name: 'Album cover for Teardrop' });
    expect(cover.getAttribute('src')).toBe('/api/media/cover/0123456789abcdef');
    await fireEvent.error(cover);
    expect(screen.queryByRole('img', { name: 'Album cover for Teardrop' })).toBeNull();
  });

  it('sends media controls and reports failures via snackbar', async () => {
    const hub = makeHub();
    const http = makeHttp();
    const snackbar = makeSnackbar();
    render(NowPlayingCard, { props: { hub, http, snackbar } });

    await waitFor(() => expect(screen.getByText('Teardrop')).toBeTruthy());
    await fireEvent.click(screen.getByRole('button', { name: 'Next' }));
    expect(http.post).toHaveBeenCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'Next',
      live: true,
    });

    await fireEvent.click(screen.getByRole('button', { name: 'Shuffle' }));
    expect(http.post).toHaveBeenCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'Shuffle',
      value: 1,
      live: true,
    });

    await fireEvent.click(screen.getByRole('button', { name: 'Repeat: off' }));
    expect(http.post).toHaveBeenCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'Repeat',
      value: 1,
      live: true,
    });

    const slider = screen.getByRole('slider', { name: 'Playback position' });
    await fireEvent.change(slider, { target: { value: '180' } });
    expect(http.post).toHaveBeenCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'SeekTo',
      value: 180,
      live: true,
    });

    http.post.mockRejectedValueOnce(new Error('offline'));
    await fireEvent.click(screen.getByRole('button', { name: 'Previous' }));
    await waitFor(() =>
      expect(snackbar.show).toHaveBeenCalledWith('Could not send Previous: offline'),
    );
  });

  it('advances elapsed time once a second while playing', async () => {
    vi.useFakeTimers();
    const hub = makeHub();
    const http = makeHttp();
    render(NowPlayingCard, { props: { hub, http, snackbar: makeSnackbar() } });

    await vi.advanceTimersByTimeAsync(10);
    expect(screen.getByText('1:35')).toBeTruthy();
    await vi.advanceTimersByTimeAsync(3000);
    expect(screen.getByText('1:38')).toBeTruthy();
  });

  it('re-fetches and appears when playback starts after an empty initial answer', async () => {
    vi.useFakeTimers();
    const empty = npResponse({ device: null, position: null, state: null });
    const playing = npResponse();
    const get = vi.fn().mockResolvedValueOnce(empty).mockResolvedValueOnce(playing);
    const http = makeHttp(empty);
    http.get = get;

    const hub = makeHub(['now_playing'], {});
    const { rerender } = render(NowPlayingCard, {
      props: { hub, http, snackbar: makeSnackbar() },
    });

    await vi.advanceTimersByTimeAsync(10);
    expect(screen.queryByText('Teardrop')).toBeNull();
    expect(get).toHaveBeenCalledTimes(1);

    await rerender({
      hub: makeHub(['now_playing'], { sonos_living: mediaEntry({ duration: 331 }) }),
      http,
      snackbar: makeSnackbar(),
    });
    await vi.advanceTimersByTimeAsync(200);
    expect(get).toHaveBeenCalledTimes(2);
    expect(screen.getByText('Teardrop')).toBeTruthy();
  });

  it('re-fetches and switches to a newly winning device on device_state change', async () => {
    vi.useFakeTimers();
    const devA = npResponse({ device: 'tv', state: mediaEntry({ device: 'tv', title: 'Movie' }) });
    const devB = npResponse({
      device: 'speaker',
      state: mediaEntry({ device: 'speaker', title: 'Song' }),
    });
    const get = vi.fn().mockResolvedValueOnce(devA).mockResolvedValueOnce(devB);
    const http = makeHttp(devA);
    http.get = get;

    const { rerender } = render(NowPlayingCard, {
      props: {
        hub: makeHub(['now_playing'], { tv: mediaEntry({ device: 'tv', title: 'Movie' }) }),
        http,
        snackbar: makeSnackbar(),
      },
    });

    await vi.advanceTimersByTimeAsync(10);
    expect(screen.getByText('Movie')).toBeTruthy();

    await rerender({
      hub: makeHub(['now_playing'], {
        tv: mediaEntry({ device: 'tv', title: 'Movie', playing: 'paused' }),
        speaker: mediaEntry({ device: 'speaker', title: 'Song', playing: 'playing' }),
      }),
      http,
      snackbar: makeSnackbar(),
    });
    await vi.advanceTimersByTimeAsync(200);
    expect(get).toHaveBeenCalledTimes(2);
    expect(screen.getByText('Song')).toBeTruthy();
  });

  it('sends rapid volume taps immediately and queues the latest SeekTo while busy', async () => {
    const hub = makeHub();
    const http = makeHttp();
    const resolvers: Array<() => void> = [];
    http.post = vi.fn(
      () =>
        new Promise<{ ok: boolean; device: string }>((resolve) => {
          resolvers.push(() => resolve({ ok: true, device: 'sonos_living' }));
        }),
    ) as unknown as typeof http.post;
    render(NowPlayingCard, { props: { hub, http, snackbar: makeSnackbar() } });

    await waitFor(() => expect(screen.getByText('Teardrop')).toBeTruthy());

    // Rapid VolumeUp taps must NOT be dropped while earlier requests are in flight.
    const volUp = screen.getByRole('button', { name: 'Volume up' });
    await fireEvent.click(volUp);
    await fireEvent.click(volUp);
    await fireEvent.click(volUp);
    expect(http.post).toHaveBeenCalledTimes(3);
    resolvers.splice(0).forEach((r) => r());

    // Rapid seeks keep and flush the latest pending value once the first completes.
    const slider = screen.getByRole('slider', { name: 'Playback position' }) as HTMLInputElement;
    await fireEvent.change(slider, { target: { value: '120' } });
    await fireEvent.change(slider, { target: { value: '180' } });
    await fireEvent.change(slider, { target: { value: '240' } });
    expect(http.post).toHaveBeenCalledTimes(4);
    expect(http.post).toHaveBeenLastCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'SeekTo',
      value: 120,
      live: true,
    });
    // Optimistic seek hold keeps slider at 240 immediately while awaiting Hub.
    expect(slider.value).toBe('240');

    resolvers.shift()?.();
    await waitFor(() => expect(http.post).toHaveBeenCalledTimes(5));
    expect(http.post).toHaveBeenLastCalledWith('/api/media/control', {
      device: 'sonos_living',
      control: 'SeekTo',
      value: 240,
      live: true,
    });
    resolvers.shift()?.();
  });

  it('keeps Mute label constant with aria-pressed when muted', async () => {
    const hub = makeHub();
    const http = makeHttp(npResponse({ state: mediaEntry({ duration: 331, muted: true }) }));
    render(NowPlayingCard, { props: { hub, http, snackbar: makeSnackbar() } });

    await waitFor(() => expect(screen.getByText('Teardrop')).toBeTruthy());
    const muteBtn = screen.getByRole('button', { name: 'Mute' });
    expect(muteBtn.getAttribute('aria-pressed')).toBe('true');
    expect(screen.queryByRole('button', { name: 'Unmute' })).toBeNull();
  });

  it('clears the old session when GET fails after an activity change', async () => {
    const get = vi
      .fn()
      .mockResolvedValueOnce(npResponse())
      .mockRejectedValueOnce(new Error('network error'));
    const http = makeHttp();
    http.get = get;

    const { rerender } = render(NowPlayingCard, {
      props: { hub: makeHub(), http, snackbar: makeSnackbar() },
    });
    await waitFor(() => expect(screen.getByText('Teardrop')).toBeTruthy());

    const nextHub = makeHub();
    nextHub.activityState = { ...nextHub.activityState, activity: '1002' };
    await rerender({ hub: nextHub, http, snackbar: makeSnackbar() });
    await waitFor(() => expect(get).toHaveBeenCalledTimes(2));
    await waitFor(() => expect(screen.queryByText('Teardrop')).toBeNull());
  });
});
