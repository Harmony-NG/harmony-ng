/**
 * A device's card picture (docs/API.md 1.8 and 3.2, capability `device_card_picture`): a wider
 * picture of the device for its card on the Remote screen, resized in the page to a PNG the Hub
 * takes (16 KB at most, as every uploaded picture), and stored as `card_<id>.png`.
 */

import type { HubHttpClient } from '../services/http';
import { uploadedIconVersions } from '../services/customIcons';
import type { UploadCustomIconResponse } from '../services/types';
import { CUSTOM_ICON_MAX_BYTES, type ResizedIcon } from './custom-icon';

/** Widths tried in order: the first that fits is kept. The card shows it at most 205 px wide. */
const WIDTHS = [320, 280, 240, 200, 160, 128] as const;

/** The image at `width` pixels, its proportions kept. */
function draw(image: HTMLImageElement, width: number): ResizedIcon {
  const ownWidth = image.naturalWidth || width;
  const ownHeight = image.naturalHeight || width;
  const scale = Math.min(1, width / ownWidth);
  const canvas = document.createElement('canvas');
  canvas.width = Math.max(1, Math.round(ownWidth * scale));
  canvas.height = Math.max(1, Math.round(ownHeight * scale));
  const context = canvas.getContext('2d');
  if (!context) throw new Error('No canvas');
  context.imageSmoothingQuality = 'high';
  context.drawImage(image, 0, 0, canvas.width, canvas.height);
  const dataUrl = canvas.toDataURL('image/png');
  const base64 = dataUrl.slice(dataUrl.indexOf(',') + 1);
  const padding = base64.endsWith('==') ? 2 : base64.endsWith('=') ? 1 : 0;
  return { dataUrl, base64, size: canvas.width, bytes: (base64.length / 4) * 3 - padding };
}

/**
 * The widest of the sizes that the Hub takes; `null` when even the smallest is too large (a
 * picture with much fine detail).
 */
export function resizeCardPicture(image: HTMLImageElement): ResizedIcon | null {
  for (const width of WIDTHS) {
    const picture = draw(image, width);
    if (picture.bytes <= CUSTOM_ICON_MAX_BYTES) return picture;
  }
  return null;
}

/** Uploads it as the device's card picture; resolves with the stored file name. */
export async function uploadCardPicture(
  http: Pick<HubHttpClient, 'post'>,
  deviceId: string,
  picture: ResizedIcon,
): Promise<string> {
  const reply = await http.post<UploadCustomIconResponse>('/api/custom-icons', {
    type: 'card',
    id: deviceId,
    image_base64: picture.base64,
  });
  uploadedIconVersions.set(reply.filename, Date.now());
  return reply.filename;
}

/**
 * Where the Hub serves it. A picture uploaded in this tab gets its time as `?v=`, so an image
 * the page already shows under the same name is read again.
 */
export function cardPictureUrl(file: string): string {
  const version = uploadedIconVersions.get(file);
  return `/assets/icons/${encodeURIComponent(file)}${version ? `?v=${version}` : ''}`;
}
