import AxeBuilder from '@axe-core/playwright';
import { expect, test, type Page } from '@playwright/test';
import { activityState, fakeHub } from './fake-hub.ts';

const COVER_HASH = '0123456789abcdef';
// 1x1 warm amber PNG (small, valid image for cover-art rendering in E2E)
const COVER_PNG = Buffer.from(
  'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==',
  'base64',
);

const MEDIA_STATE = {
  device: '2002',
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
  coverHash: COVER_HASH,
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
};

async function routeMedia(page: Page, active = true) {
  const controls: unknown[] = [];
  await page.route('**/api/media/now-playing', (route) =>
    route.fulfill({
      json: active
        ? {
            ok: true,
            activity: '1001',
            device: '2002',
            position: 95,
            state: { ...MEDIA_STATE, duration: 331 },
          }
        : { ok: true, activity: '1001', device: null, position: null, state: null },
    }),
  );
  await page.route(`**/api/media/cover/${COVER_HASH}`, (route) =>
    route.fulfill({ status: 200, contentType: 'image/png', body: COVER_PNG }),
  );
  await page.route('**/api/media/control', (route) => {
    controls.push(route.request().postDataJSON());
    return route.fulfill({ json: { ok: true, device: '2002' } });
  });
  return { controls };
}

test('shows Now Playing card on running remote, sends controls, and passes axe', async ({
  page,
}) => {
  await fakeHub(page, activityState('1001', 2), { capabilities: ['now_playing'] });
  const media = await routeMedia(page, true);
  await page.goto('/#/remote');

  const card = page.getByRole('region', { name: 'Teardrop' });
  await expect(card).toBeVisible();
  await expect(card.getByText('Massive Attack · Mezzanine')).toBeVisible();
  await expect(card.getByText('Spotify · Amplifier')).toBeVisible();
  await expect(card.getByRole('img', { name: 'Album cover for Teardrop' })).toBeVisible();
  await expect(card.getByText('65%')).toBeVisible();

  await card.getByRole('button', { name: 'Next' }).click();
  await expect
    .poll(() => media.controls)
    .toEqual([{ device: '2002', control: 'Next', live: true }]);

  await card.getByRole('button', { name: 'Repeat: all' }).click();
  await expect
    .poll(() => media.controls.at(-1))
    .toEqual({
      device: '2002',
      control: 'Repeat',
      value: 0,
      live: true,
    });

  await card.getByRole('button', { name: 'Mute' }).click();
  await expect
    .poll(() => media.controls.at(-1))
    .toEqual({
      device: '2002',
      control: 'Mute',
      value: -1,
      live: true,
    });

  const results = await new AxeBuilder({ page }).include('section.np-card').analyze();
  expect(results.violations).toEqual([]);
});

test('hides Now Playing card when Hub lacks capability or nothing is playing', async ({ page }) => {
  await fakeHub(page, activityState('1001', 2));
  const media = await routeMedia(page, true);
  await page.goto('/#/remote');
  await expect(page.getByRole('heading', { name: 'Watch TV' })).toBeVisible();
  await expect(page.locator('section.np-card')).toHaveCount(0);
  expect(media.controls).toEqual([]);

  await page.unrouteAll();
  await fakeHub(page, activityState('1001', 2), { capabilities: ['now_playing'] });
  await routeMedia(page, false);
  await page.goto('/#/remote');
  await expect(page.getByRole('heading', { name: 'Watch TV' })).toBeVisible();
  await expect(page.locator('section.np-card')).toHaveCount(0);
});
