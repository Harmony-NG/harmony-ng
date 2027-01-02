<script lang="ts">
  import minusIcon from '@phosphor-icons/core/assets/regular/minus.svg?raw';
  import musicNoteIcon from '@phosphor-icons/core/assets/regular/music-note.svg?raw';
  import pauseIcon from '@phosphor-icons/core/assets/regular/pause.svg?raw';
  import playIcon from '@phosphor-icons/core/assets/regular/play.svg?raw';
  import plusIcon from '@phosphor-icons/core/assets/regular/plus.svg?raw';
  import repeatIcon from '@phosphor-icons/core/assets/regular/repeat.svg?raw';
  import shuffleIcon from '@phosphor-icons/core/assets/regular/shuffle.svg?raw';
  import skipBackIcon from '@phosphor-icons/core/assets/regular/skip-back.svg?raw';
  import skipForwardIcon from '@phosphor-icons/core/assets/regular/skip-forward.svg?raw';
  import speakerHighIcon from '@phosphor-icons/core/assets/regular/speaker-high.svg?raw';
  import speakerSlashIcon from '@phosphor-icons/core/assets/regular/speaker-slash.svg?raw';
  import stopIcon from '@phosphor-icons/core/assets/regular/stop.svg?raw';
  import { untrack } from 'svelte';
  import HubImage from '../../lib/components/HubImage.svelte';
  import Icon from '../../lib/components/Icon.svelte';
  import IconButton from '../../lib/components/IconButton.svelte';
  import { appSnackbar, type SnackbarService } from '../../lib/components/snackbar.svelte.js';
  import { t } from '../../lib/i18n/index.svelte';
  import { phosphorPaths } from '../../lib/icons/phosphor';
  import { appHubHttp } from '../../lib/services/app-hub';
  import type { HubHttpClient } from '../../lib/services/http';
  import type { HubStore } from '../../lib/services/hub.svelte';
  import {
    formatMediaTime,
    getNowPlaying,
    hasMediaControl,
    MEDIA_REFRESH_DEBOUNCE_MS,
    MEDIA_SEEK_HOLD_MS,
    MEDIA_WATCH_RENEW_MS,
    mediaCoverPath,
    mediaSelectionSignature,
    nextRepeatValue,
    resolveNowPlayingView,
    sendMediaControl,
    type LiveMediaPosition,
  } from '../../lib/services/media';
  import type {
    MediaControlName,
    MediaControlRequest,
    NowPlayingResponse,
  } from '../../lib/services/types';

  /**
   * Now Playing v2 card (docs/NOW_PLAYING_DESIGN.md 2, 3, 5, 6, 9):
   * - Fetches `GET /api/media/now-playing` when the Hub advertises `now_playing`,
   *   and merges live `device_state` updates from the WebSocket store.
   * - Sends WebSocket `media_watch` while mounted and visible (renewed every 60 s),
   *   and ends it on hide or unmount.
   * - Shows cover art (`/api/media/cover/<hash>`) with a fallback placeholder,
   *   track metadata, live progress / seek bar, and controls strictly gated by `controls`.
   */
  interface Props {
    hub: Partial<
      Pick<HubStore, 'connection' | 'snapshot' | 'activityState' | 'deviceStates' | 'sendAction'>
    >;
    http?: Pick<HubHttpClient, 'get' | 'post'> &
      Partial<Pick<HubHttpClient, 'baseUrl' | 'getBlob'>>;
    snackbar?: SnackbarService;
    /** Optional friendly device name resolver for subtitle display. */
    deviceName?: (deviceId: string) => string | undefined;
  }

  let { hub, http = appHubHttp, snackbar = appSnackbar(), deviceName }: Props = $props();

  const imageHttp = $derived(
    typeof http.baseUrl === 'string' && typeof http.getBlob === 'function'
      ? { baseUrl: http.baseUrl, getBlob: http.getBlob }
      : appHubHttp,
  );

  const paths = {
    musicNote: phosphorPaths(musicNoteIcon),
    play: phosphorPaths(playIcon),
    pause: phosphorPaths(pauseIcon),
    stop: phosphorPaths(stopIcon),
    previous: phosphorPaths(skipBackIcon),
    next: phosphorPaths(skipForwardIcon),
    shuffle: phosphorPaths(shuffleIcon),
    repeat: phosphorPaths(repeatIcon),
    volumeDown: phosphorPaths(minusIcon),
    volumeUp: phosphorPaths(plusIcon),
    speaker: phosphorPaths(speakerHighIcon),
    muted: phosphorPaths(speakerSlashIcon),
  };

  const uid = $props.id();
  const hasCap = $derived(hub.snapshot?.hub.capabilities.includes('now_playing') ?? false);
  const activityKey = $derived(
    `${hub.activityState?.activity ?? ''}:${hub.activityState?.state ?? ''}`,
  );

  let snapshot = $state.raw<NowPlayingResponse | null>(null);
  let snapshotAnchorMs = $state(0);
  let livePos = $state.raw<LiveMediaPosition | null>(null);
  let seekHold = $state.raw<{
    device: string;
    title: string | null;
    value: number;
    expiresAt: number;
  } | null>(null);
  let nowMs = $state(Date.now());
  let failedCoverHash = $state<string | null>(null);
  let dragSeconds = $state<number | null>(null);
  let busy = $state(false);
  let seekInFlight = false;
  let pendingSeek: { device: string; value: number } | null = null;
  let lastLiveMarker: { device: string; elapsed: number | null; elapsedAt: number | null } | null =
    null;
  let lastSelectionSig: string | null = null;
  let lastActivityKey: string | null = null;
  let activeFetch: AbortController | null = null;
  let pageVisible = $state(
    typeof document === 'undefined' ? true : document.visibilityState !== 'hidden',
  );

  const selectionSig = $derived(mediaSelectionSignature(hub.deviceStates ?? {}));
  const view = $derived(
    hasCap
      ? resolveNowPlayingView(snapshot, snapshotAnchorMs, hub.deviceStates ?? {}, nowMs, livePos)
      : null,
  );
  const coverPath = $derived(
    view && view.coverHash && view.coverHash !== failedCoverHash
      ? mediaCoverPath(view.coverHash)
      : null,
  );
  const canSeek = $derived(
    view !== null &&
      hasMediaControl(view.controls, 'SeekTo') &&
      view.duration !== null &&
      view.duration > 0,
  );
  const activeSeekHold = $derived.by(() => {
    if (!seekHold || !view) return null;
    if (seekHold.device !== view.device || seekHold.title !== view.title) return null;
    if (nowMs >= seekHold.expiresAt) return null;
    if (view.position !== null && Math.abs(view.position - seekHold.value) <= 2) return null;
    return seekHold.value;
  });
  const shownPos = $derived(dragSeconds ?? activeSeekHold ?? view?.position ?? null);
  const progressPct = $derived(
    shownPos !== null && view?.duration && view.duration > 0
      ? Math.max(0, Math.min(100, (shownPos / view.duration) * 100))
      : null,
  );
  const sourceLabel = $derived.by(() => {
    if (!view) return null;
    const friendly = deviceName?.(view.device);
    if (view.app && friendly && friendly !== view.app) return `${view.app} · ${friendly}`;
    return view.app ?? friendly ?? null;
  });
  const detailLine = $derived.by(() => {
    if (!view) return null;
    const parts = [view.artist, view.album].filter((v): v is string => Boolean(v));
    return parts.length > 0 ? parts.join(' · ') : null;
  });
  const repeatLabel = $derived.by(() => {
    if (!view) return t('now_playing.repeat');
    if (view.repeat === 'one') return t('now_playing.repeat_one');
    if (view.repeat === 'all') return t('now_playing.repeat_all');
    return t('now_playing.repeat_off');
  });
  const hasTransport = $derived(
    view !== null &&
      (hasMediaControl(view.controls, 'Shuffle') ||
        hasMediaControl(view.controls, 'Previous') ||
        hasMediaControl(view.controls, 'PlayPause') ||
        hasMediaControl(view.controls, 'Play') ||
        hasMediaControl(view.controls, 'Pause') ||
        hasMediaControl(view.controls, 'Stop') ||
        hasMediaControl(view.controls, 'Next') ||
        hasMediaControl(view.controls, 'Repeat')),
  );
  const hasVolume = $derived(
    view !== null &&
      (hasMediaControl(view.controls, 'Mute') ||
        hasMediaControl(view.controls, 'VolumeDown') ||
        hasMediaControl(view.controls, 'VolumeUp')),
  );

  function fetchNowPlaying(clearOnError: boolean): void {
    activeFetch?.abort();
    const controller = new AbortController();
    activeFetch = controller;
    getNowPlaying(http, { signal: controller.signal }).then(
      (data) => {
        if (controller.signal.aborted) return;
        const arrivedAt = Date.now();
        snapshot = data;
        snapshotAnchorMs = arrivedAt;
        livePos = null;
        nowMs = arrivedAt;
        const dev = data.device;
        const live = dev ? hub.deviceStates?.[dev] : undefined;
        lastLiveMarker = dev
          ? {
              device: dev,
              elapsed: typeof live?.elapsed === 'number' ? live.elapsed : null,
              elapsedAt: typeof live?.elapsedAt === 'number' ? live.elapsedAt : null,
            }
          : null;
      },
      () => {
        if (controller.signal.aborted) return;
        if (clearOnError) {
          snapshot = null;
          snapshotAnchorMs = 0;
          livePos = null;
          seekHold = null;
          lastLiveMarker = null;
        }
      },
    );
  }

  // Track document visibility so both `media_watch` and the 1 s clock pause while hidden.
  $effect(() => {
    if (typeof document === 'undefined') return;
    const onVis = () => {
      pageVisible = document.visibilityState !== 'hidden';
    };
    document.addEventListener('visibilitychange', onVis);
    return () => document.removeEventListener('visibilitychange', onVis);
  });

  // Fetch `GET /api/media/now-playing` on capability activation, reconnect, or activity change.
  $effect(() => {
    if (!hasCap || !pageVisible) return;
    const currentActivity = activityKey;
    void hub.connection;
    const activityChanged = lastActivityKey !== null && lastActivityKey !== currentActivity;
    lastActivityKey = currentActivity;
    lastSelectionSig = untrack(() => selectionSig);
    fetchNowPlaying(activityChanged);
    return () => {
      activeFetch?.abort();
    };
  });

  // Re-fetch when any device's selection inputs (playing/title/artist/app/available) change.
  $effect(() => {
    if (!hasCap || !pageVisible) return;
    const sig = selectionSig;
    if (lastSelectionSig === null || sig === lastSelectionSig) return;
    lastSelectionSig = sig;
    const timer = setTimeout(() => fetchNowPlaying(false), MEDIA_REFRESH_DEBOUNCE_MS);
    return () => clearTimeout(timer);
  });

  // Anchor live `elapsed` updates to local arrival time (immune to phone vs. Hub clock skew).
  $effect(() => {
    if (!hasCap) return;
    const dev = snapshot?.device;
    if (!dev) return;
    const live = hub.deviceStates?.[dev];
    if (!live || typeof live.elapsed !== 'number' || !Number.isFinite(live.elapsed)) return;
    const elapsedAt = typeof live.elapsedAt === 'number' ? live.elapsedAt : null;
    if (
      lastLiveMarker &&
      lastLiveMarker.device === dev &&
      lastLiveMarker.elapsed === live.elapsed &&
      lastLiveMarker.elapsedAt === elapsedAt
    ) {
      return;
    }
    const arrivedAt = Date.now();
    lastLiveMarker = { device: dev, elapsed: live.elapsed, elapsedAt };
    livePos = { device: dev, position: live.elapsed, anchorMs: arrivedAt };
    nowMs = arrivedAt;
  });

  // WebSocket `media_watch`: active while visible, renewed every 60 s, ended on hide/unmount.
  $effect(() => {
    const send = hub.sendAction;
    if (!hasCap || !pageVisible || !send || hub.connection === 'unreachable') return;
    const device = snapshot?.device ?? undefined;
    const sendWatch = (active: boolean) => {
      const payload: Record<string, unknown> = { active };
      if (active && device) payload.device = device;
      void Promise.resolve(untrack(() => send.call(hub, 'media_watch', payload))).catch(
        () => undefined,
      );
    };
    sendWatch(true);
    const timer = setInterval(() => sendWatch(true), MEDIA_WATCH_RENEW_MS);
    return () => {
      clearInterval(timer);
      sendWatch(false);
    };
  });

  // Tick playback clock once per second while actively playing or holding an optimistic seek.
  $effect(() => {
    if (!view || !pageVisible) return;
    const holding = seekHold !== null && nowMs < seekHold.expiresAt;
    if ((view.playing !== 'playing' || view.position === null) && !holding) return;
    const timer = setInterval(() => {
      nowMs = Date.now();
      if (seekHold && nowMs >= seekHold.expiresAt) seekHold = null;
    }, 1000);
    return () => clearInterval(timer);
  });

  function controlLabel(name: MediaControlName): string {
    switch (name) {
      case 'Play':
        return t('now_playing.play');
      case 'Pause':
        return t('now_playing.pause');
      case 'PlayPause':
        return t('now_playing.play_pause');
      case 'Stop':
        return t('now_playing.stop');
      case 'Previous':
        return t('now_playing.previous');
      case 'Next':
        return t('now_playing.next');
      case 'Shuffle':
        return t('now_playing.shuffle');
      case 'Repeat':
        return t('now_playing.repeat');
      case 'Mute':
        return t('now_playing.mute');
      case 'VolumeDown':
        return t('now_playing.volume_down');
      case 'VolumeUp':
        return t('now_playing.volume_up');
      case 'SeekTo':
        return t('now_playing.seek');
      default:
        return name;
    }
  }

  function reportControlError(control: MediaControlName, error: unknown): void {
    const reason = error instanceof Error ? error.message : String(error);
    snackbar.show(t('now_playing.control_failed', { control: controlLabel(control), reason }));
  }

  async function flushSeek(device: string, value: number): Promise<void> {
    if (seekInFlight) {
      pendingSeek = { device, value };
      return;
    }
    seekInFlight = true;
    try {
      await sendMediaControl(http, { device, control: 'SeekTo', value, live: true });
    } catch (error) {
      reportControlError('SeekTo', error);
    } finally {
      seekInFlight = false;
      const next = pendingSeek;
      pendingSeek = null;
      if (next) void flushSeek(next.device, next.value);
    }
  }

  async function sendControl(
    control: MediaControlName,
    extra: Partial<MediaControlRequest> = {},
  ): Promise<void> {
    if (!view) return;
    if (control === 'VolumeUp' || control === 'VolumeDown' || control === 'Mute') {
      try {
        await sendMediaControl(http, { device: view.device, control, live: true, ...extra });
      } catch (error) {
        reportControlError(control, error);
      }
      return;
    }
    if (busy) return;
    busy = true;
    try {
      await sendMediaControl(http, {
        device: view.device,
        control,
        live: true,
        ...extra,
      });
    } catch (error) {
      reportControlError(control, error);
    } finally {
      busy = false;
    }
  }

  function onSeekInput(event: Event): void {
    const target = event.currentTarget as HTMLInputElement;
    dragSeconds = Number(target.value);
  }

  function onSeekCommit(event: Event): void {
    const target = event.currentTarget as HTMLInputElement;
    const value = Math.round(Number(target.value));
    dragSeconds = null;
    if (view && Number.isFinite(value)) {
      const now = Date.now();
      nowMs = now;
      seekHold = {
        device: view.device,
        title: view.title,
        value,
        expiresAt: now + MEDIA_SEEK_HOLD_MS,
      };
      void flushSeek(view.device, value);
    }
  }
</script>

{#if view}
  <section class="np-card" aria-labelledby={`${uid}-title`}>
    <div class="np-main">
      <div class="np-art">
        {#if coverPath}
          <HubImage
            src={coverPath}
            alt={t('now_playing.cover_alt', {
              title: view.title ?? sourceLabel ?? t('now_playing.title'),
            })}
            size={88}
            http={imageHttp}
            onerror={() => (failedCoverHash = view.coverHash)}
          />
        {:else}
          <div class="np-art-fallback" aria-hidden="true">
            <Icon paths={paths.musicNote} size={24} />
          </div>
        {/if}
      </div>

      <div class="np-body">
        <div class="np-meta">
          <span class="np-state" class:is-playing={view.playing === 'playing'}>
            <span class="np-dot" aria-hidden="true"></span>
            {view.playing === 'playing' ? t('now_playing.playing') : t('now_playing.paused')}
          </span>
          {#if sourceLabel}
            <span class="np-source">{sourceLabel}</span>
          {/if}
        </div>
        <h2 id={`${uid}-title`} class="np-title">
          {view.title ?? view.app ?? t('now_playing.title')}
        </h2>
        {#if detailLine}
          <p class="np-detail">{detailLine}</p>
        {/if}
      </div>
    </div>

    {#if shownPos !== null || view.duration !== null}
      <div class="np-progress">
        {#if canSeek && view.duration !== null}
          <input
            type="range"
            class="np-seek"
            min="0"
            max={view.duration}
            step="1"
            value={shownPos ?? 0}
            aria-label={t('now_playing.seek')}
            aria-valuetext={t('now_playing.seek_value', {
              elapsed: formatMediaTime(shownPos ?? 0),
              duration: formatMediaTime(view.duration),
            })}
            oninput={onSeekInput}
            onchange={onSeekCommit}
          />
        {:else}
          <div
            class="np-bar"
            role="progressbar"
            aria-label={t('now_playing.seek')}
            aria-valuemin={0}
            aria-valuemax={view.duration ?? undefined}
            aria-valuenow={shownPos ?? undefined}
          >
            <div
              class="np-bar-fill"
              style:width={progressPct !== null ? `${progressPct}%` : '0%'}
            ></div>
          </div>
        {/if}
        <div class="np-times">
          <span>{shownPos !== null ? formatMediaTime(shownPos) : '0:00'}</span>
          {#if view.duration !== null}
            <span>{formatMediaTime(view.duration)}</span>
          {/if}
        </div>
      </div>
    {/if}

    {#if hasTransport || hasVolume}
      <div class="np-controls">
        {#if hasTransport}
          <div class="np-transport">
            {#if hasMediaControl(view.controls, 'Shuffle')}
              <IconButton
                aria-label={t('now_playing.shuffle')}
                title={t('now_playing.shuffle')}
                aria-pressed={view.shuffle === true}
                variant={view.shuffle ? 'solid' : 'ghost'}
                onclick={() =>
                  void sendControl('Shuffle', {
                    value: view.shuffle === null ? -1 : view.shuffle ? 0 : 1,
                  })}
              >
                {#snippet icon()}<Icon paths={paths.shuffle} size={20} />{/snippet}
              </IconButton>
            {/if}
            {#if hasMediaControl(view.controls, 'Previous')}
              <IconButton
                aria-label={t('now_playing.previous')}
                title={t('now_playing.previous')}
                variant="ghost"
                onclick={() => void sendControl('Previous')}
              >
                {#snippet icon()}<Icon paths={paths.previous} size={20} />{/snippet}
              </IconButton>
            {/if}
            {#if hasMediaControl(view.controls, 'PlayPause')}
              <span class="np-play">
                <IconButton
                  aria-label={t('now_playing.play_pause')}
                  title={view.playing === 'playing'
                    ? t('now_playing.pause')
                    : t('now_playing.play')}
                  variant="solid"
                  onclick={() => void sendControl('PlayPause')}
                >
                  {#snippet icon()}
                    <Icon paths={view.playing === 'playing' ? paths.pause : paths.play} size={24} />
                  {/snippet}
                </IconButton>
              </span>
            {:else if view.playing === 'playing' && hasMediaControl(view.controls, 'Pause')}
              <span class="np-play">
                <IconButton
                  aria-label={t('now_playing.pause')}
                  title={t('now_playing.pause')}
                  variant="solid"
                  onclick={() => void sendControl('Pause')}
                >
                  {#snippet icon()}<Icon paths={paths.pause} size={24} />{/snippet}
                </IconButton>
              </span>
            {:else if hasMediaControl(view.controls, 'Play')}
              <span class="np-play">
                <IconButton
                  aria-label={t('now_playing.play')}
                  title={t('now_playing.play')}
                  variant="solid"
                  onclick={() => void sendControl('Play')}
                >
                  {#snippet icon()}<Icon paths={paths.play} size={24} />{/snippet}
                </IconButton>
              </span>
            {/if}
            {#if hasMediaControl(view.controls, 'Stop')}
              <IconButton
                aria-label={t('now_playing.stop')}
                title={t('now_playing.stop')}
                variant="ghost"
                onclick={() => void sendControl('Stop')}
              >
                {#snippet icon()}<Icon paths={paths.stop} size={20} />{/snippet}
              </IconButton>
            {/if}
            {#if hasMediaControl(view.controls, 'Next')}
              <IconButton
                aria-label={t('now_playing.next')}
                title={t('now_playing.next')}
                variant="ghost"
                onclick={() => void sendControl('Next')}
              >
                {#snippet icon()}<Icon paths={paths.next} size={20} />{/snippet}
              </IconButton>
            {/if}
            {#if hasMediaControl(view.controls, 'Repeat')}
              <IconButton
                aria-label={repeatLabel}
                title={repeatLabel}
                aria-pressed={view.repeat === 'one' || view.repeat === 'all'}
                variant={view.repeat === 'one' || view.repeat === 'all' ? 'solid' : 'ghost'}
                onclick={() => void sendControl('Repeat', { value: nextRepeatValue(view.repeat) })}
              >
                {#snippet icon()}<Icon paths={paths.repeat} size={20} />{/snippet}
              </IconButton>
            {/if}
          </div>
        {/if}

        {#if hasVolume}
          <div class="np-volume">
            {#if hasMediaControl(view.controls, 'Mute')}
              <IconButton
                aria-label={t('now_playing.mute')}
                title={t('now_playing.mute')}
                aria-pressed={view.muted === true}
                variant={view.muted ? 'solid' : 'ghost'}
                onclick={() => void sendControl('Mute', { value: -1 })}
              >
                {#snippet icon()}
                  <Icon paths={view.muted ? paths.muted : paths.speaker} size={20} />
                {/snippet}
              </IconButton>
            {/if}
            {#if hasMediaControl(view.controls, 'VolumeDown')}
              <IconButton
                aria-label={t('now_playing.volume_down')}
                title={t('now_playing.volume_down')}
                variant="ghost"
                onclick={() => void sendControl('VolumeDown')}
              >
                {#snippet icon()}<Icon paths={paths.volumeDown} size={20} />{/snippet}
              </IconButton>
            {/if}
            {#if view.volume !== null}
              <span class="np-vol-pct">
                {t('now_playing.volume_percent', { percent: Math.round(view.volume * 100) })}
              </span>
            {/if}
            {#if hasMediaControl(view.controls, 'VolumeUp')}
              <IconButton
                aria-label={t('now_playing.volume_up')}
                title={t('now_playing.volume_up')}
                variant="ghost"
                onclick={() => void sendControl('VolumeUp')}
              >
                {#snippet icon()}<Icon paths={paths.volumeUp} size={20} />{/snippet}
              </IconButton>
            {/if}
          </div>
        {/if}
      </div>
    {/if}
  </section>
{/if}

<style>
  .np-card {
    display: flex;
    flex-direction: column;
    gap: var(--space-3);
    padding: var(--space-4);
    border-radius: var(--radius-card);
    background: var(--card);
    border: 1px solid color-mix(in srgb, var(--outline) 28%, transparent);
  }

  .np-main {
    display: flex;
    align-items: center;
    gap: var(--space-4);
    min-width: 0;
  }

  .np-art {
    flex: 0 0 88px;
    width: 88px;
    height: 88px;
    border-radius: var(--radius-key);
    overflow: hidden;
    background: var(--primary-container);
    color: var(--on-primary-container);
    display: flex;
    align-items: center;
    justify-content: center;
  }

  .np-art :global(img) {
    width: 100%;
    height: 100%;
    object-fit: cover;
    display: block;
  }

  .np-art-fallback {
    display: flex;
    align-items: center;
    justify-content: center;
    width: 100%;
    height: 100%;
  }

  .np-body {
    flex: 1 1 auto;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: var(--space-1);
  }

  .np-meta {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--space-2);
    font-size: var(--size-overline);
    font-weight: 600;
    letter-spacing: 0.04em;
    text-transform: uppercase;
  }

  .np-state {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    color: var(--text-variant);
  }

  .np-state.is-playing {
    color: var(--primary);
  }

  .np-dot {
    width: 7px;
    height: 7px;
    border-radius: var(--radius-full);
    background: currentColor;
  }

  .np-source {
    color: var(--text-variant);
  }

  .np-title {
    margin: 0;
    font-size: var(--size-card-title);
    font-weight: 600;
    line-height: 1.25;
    color: var(--text);
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .np-detail {
    margin: 0;
    font-size: var(--size-subtitle);
    color: var(--text-variant);
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .np-progress {
    display: flex;
    flex-direction: column;
    gap: var(--space-1);
  }

  .np-seek {
    width: 100%;
    min-height: 24px;
    accent-color: var(--primary);
    cursor: pointer;
    margin: 0;
  }

  .np-bar {
    height: 6px;
    border-radius: var(--radius-full);
    background: color-mix(in srgb, var(--outline) 35%, transparent);
    overflow: hidden;
  }

  .np-bar-fill {
    height: 100%;
    border-radius: var(--radius-full);
    background: var(--primary);
    transition: width 250ms linear;
  }

  .np-times {
    display: flex;
    justify-content: space-between;
    font-size: var(--size-caption);
    color: var(--text-variant);
    font-variant-numeric: tabular-nums;
  }

  .np-controls {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: var(--space-2);
  }

  .np-transport,
  .np-volume {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: var(--space-1);
  }

  .np-play :global(.icon-button[data-variant='solid']) {
    background: var(--primary);
    color: var(--on-primary);
  }

  .np-play :global(.icon-button[data-variant='solid']:hover:not(:disabled)) {
    background: var(--primary);
    filter: brightness(1.08);
  }

  .np-vol-pct {
    min-width: 3ch;
    text-align: center;
    font-size: var(--size-caption);
    font-weight: 600;
    color: var(--text-variant);
    font-variant-numeric: tabular-nums;
  }

  @media (max-width: 599.98px) {
    .np-art {
      flex: 0 0 64px;
      width: 64px;
      height: 64px;
    }

    .np-title {
      font-size: var(--size-row);
    }

    .np-controls {
      justify-content: flex-start;
    }
  }
</style>
