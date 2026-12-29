import { render, screen, waitFor } from '@testing-library/svelte';
import userEvent from '@testing-library/user-event';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { appSnackbar } from '../../../lib/components/snackbar.svelte.js';
import { runningPlugin } from '../../../test/fixtures/plugins';
import { mockHubHttp } from '../../../test/mock-hub-http';
import PluginCard from './PluginCard.svelte';

afterEach(() => appSnackbar().clear());

describe('PluginCard', () => {
  it('is usable again when reading the list back fails after an action', async () => {
    const http = mockHubHttp(
      async () => ({}),
      async () => ({ ok: true }),
    );
    const onchanged = vi.fn(async () => {
      throw new Error('list unreadable');
    });
    render(PluginCard, { http, plugin: runningPlugin, canInstall: true, onchanged });

    await userEvent.click(screen.getByRole('button', { name: 'Restart Demo TV' }));

    await waitFor(() => expect(onchanged).toHaveBeenCalled());
    await waitFor(() =>
      expect(screen.getByRole('button', { name: 'Restart Demo TV' })).toBeEnabled(),
    );
  });

  it('shows an update badge and link to Updates when an update is available', async () => {
    const http = mockHubHttp(
      async () => ({}),
      async () => ({ ok: true }),
    );
    const props = {
      http,
      plugin: runningPlugin,
      canInstall: true,
      onchanged: async () => undefined,
    };
    const { rerender } = render(PluginCard, { ...props, updateAvailable: null });

    expect(screen.queryByText('Update available')).toBeNull();
    expect(screen.queryByRole('link', { name: /in Updates/ })).toBeNull();

    await rerender({ ...props, updateAvailable: { version: '1.3.0', rebuild: false } });
    expect(screen.getByText('Update available')).toBeInTheDocument();
    expect(
      screen.getByRole('link', { name: 'Update to v1.3.0 in Updates Demo TV' }),
    ).toHaveAttribute('href', '#/settings/updates');

    await rerender({ ...props, updateAvailable: { version: '1.2.0', rebuild: true } });
    expect(screen.getByText('Rebuild for this Hub')).toBeInTheDocument();
    expect(
      screen.getByRole('link', { name: 'Update to v1.2.0 in Updates Demo TV' }),
    ).toHaveAttribute('href', '#/settings/updates');
  });
});
