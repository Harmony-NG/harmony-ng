import { ICON_KEYWORDS } from './item-icons';

/**
 * Whether the item's stored icon is a picture of its own: an uploaded file, or a stock image the
 * Hub keeps. A keyword (`xbox.png`, `generic.png`) or nothing is not.
 */
export function hasOwnPicture(icon: string | undefined): boolean {
  if (!icon) return false;
  const base = icon.split('/').pop()!.toLowerCase();
  if (!base.endsWith('.png')) return false;
  const stem = base.replace(/\.png$/, '').replace(/_(small|smallon|on)$/, '');
  // A keyword's file name (what the legacy editors stored for a keyword) is drawn, not stored.
  return !KEYWORD_NAMES.has(stem);
}

const KEYWORD_NAMES: ReadonlySet<string> = new Set([...ICON_KEYWORDS, 'generic', 'default']);
