import { describe, expect, it } from 'vitest';
import { hasOwnPicture } from './catalog-match';

describe('hasOwnPicture', () => {
  it('tells a stored picture from a keyword the app draws', () => {
    expect(hasOwnPicture('device_12345.png')).toBe(true);
    expect(hasOwnPicture('custom_tv.png')).toBe(true);
    expect(hasOwnPicture('bulb_on.png')).toBe(true);
    expect(hasOwnPicture('xbox.png')).toBe(false);
    expect(hasOwnPicture('generic.png')).toBe(false);
    expect(hasOwnPicture('xbox')).toBe(false);
    expect(hasOwnPicture(undefined)).toBe(false);
    expect(hasOwnPicture('')).toBe(false);
  });
});
