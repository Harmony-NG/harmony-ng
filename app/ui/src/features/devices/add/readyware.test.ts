import { describe, expect, it } from 'vitest';
import { readReadyWare, readyWareCode, readyWareFinder, ReadyWareError } from './readyware';

const PRONTO = '0000 006d 0002 0000 0010 0020 0030 0040';
// Remote Finder's NEC/Samsung shape: header 0000 006D 0000 0021 + 67 durations (ends on a mark).
const NEC_67_DURATIONS = ['0155', '00AB', ...Array(32).fill(['0015', '0015']).flat(), '0015'];
const READYWARE_NEC = `0000 006D 0000 0021 ${NEC_67_DURATIONS.join(' ')}`;
// Remote Finder's Sony 12-bit shape: header 0000 0068 0000 000C + 25 durations (ends on a mark).
const SONY_25_DURATIONS = ['0060', '0018', ...Array(11).fill(['0030', '0018']).flat(), '0018'];
const READYWARE_SONY = `0000 0068 0000 000C ${SONY_25_DURATIONS.join(' ')}`;

describe('readyWareFinder', () => {
  it('opens Remote Finder on the search text (cut to 80 chars), or on its own', () => {
    expect(readyWareFinder('  Sony KDL ')).toBe(
      'https://readyware.net/signal-editor.html?q=Sony%20KDL#finder',
    );
    expect(readyWareFinder(' ')).toBe('https://readyware.net/signal-editor.html#finder');
    expect(readyWareFinder('x'.repeat(120))).toBe(
      `https://readyware.net/signal-editor.html?q=${'x'.repeat(80)}#finder`,
    );
  });
});

describe('readyWareCode', () => {
  it('takes learned, modulated Pronto, upper case, under a trimmed name', () => {
    expect(readyWareCode(' Power ', PRONTO)).toEqual({
      name: 'Power',
      code: PRONTO.toUpperCase(),
      detail: 'Pronto',
    });
    // The Hub cleans `<`, `>` and cuts at 127 bytes itself; the importer keeps valid Pronto names.
    expect(readyWareCode('<b>', PRONTO)?.name).toBe('<b>');
    expect(readyWareCode('a'.repeat(100), PRONTO)?.name).toHaveLength(100);
  });

  it('pads odd-length Remote Finder NEC and Sony frames with a 40 ms closing space', () => {
    const nec = readyWareCode('Power', READYWARE_NEC);
    expect(nec).not.toBeNull();
    const necWords = nec!.code.split(' ');
    expect(necWords).toHaveLength(72);
    expect(necWords.slice(0, 4)).toEqual(['0000', '006D', '0000', '0022']);
    expect(necWords[71]).toBe('05F1');

    const sony = readyWareCode('Power', READYWARE_SONY);
    expect(sony).not.toBeNull();
    const sonyWords = sony!.code.split(' ');
    expect(sonyWords).toHaveLength(30);
    expect(sonyWords.slice(0, 4)).toEqual(['0000', '0068', '0000', '000D']);
    expect(sonyWords[29]).toBe('063A');

    // Intro-only odd frame raises the intro pair count.
    const introOnly = readyWareCode('Intro', '0000 006D 0001 0000 0010 0020 0030');
    expect(introOnly?.code).toBe('0000 006D 0002 0000 0010 0020 0030 05F1');
  });

  it('refuses non-learned Pronto, bad carriers, wrong lengths, zero durations, and empty names', () => {
    expect(readyWareCode('Power', '0100 006D 0002 0000 0010 0020 0030 0040')).toBeNull();
    expect(readyWareCode('Power', '0000 0000 0002 0000 0010 0020 0030 0040')).toBeNull();
    expect(readyWareCode('Power', '0000 000F 0002 0000 0010 0020 0030 0040')).toBeNull();
    expect(readyWareCode('Power', '0000 0401 0002 0000 0010 0020 0030 0040')).toBeNull();
    expect(readyWareCode('Power', '0000 006D 0002 0000 0010 0020')).toBeNull();
    expect(readyWareCode('Power', '0000 006D 0002 0000 0010 0000 0030 0040')).toBeNull();
    expect(readyWareCode('', PRONTO)).toBeNull();
    expect(readyWareCode(7, PRONTO)).toBeNull();
  });
});

describe('readReadyWare', () => {
  it('reads a batch export (raw or code), counting each skip reason separately', () => {
    const text = JSON.stringify({
      commands: [
        { name: 'Power', raw: READYWARE_NEC },
        { name: 'power', raw: PRONTO },
        { name: 'Wifi', raw: 'not ir' },
        { name: 'Bad', raw: '' },
        'not an object',
        { name: 'Mute', code: PRONTO },
      ],
    });
    const found = readReadyWare(text);
    expect(found.commands.map((each) => each.name)).toEqual(['Power', 'Mute']);
    expect(found.skipped).toEqual({ duplicate: 1, notIr: 1, unusable: 2 });
  });

  it('reads an export of one command', () => {
    expect(readReadyWare(JSON.stringify({ name: 'Power', raw: PRONTO })).commands).toHaveLength(1);
  });

  it('refuses text that is not an export, or has no infrared command', () => {
    const key = (text: string) => {
      try {
        readReadyWare(text);
      } catch (failure) {
        return failure instanceof ReadyWareError ? failure.key : 'other';
      }
      return 'read';
    };
    expect(key('nope')).toBe('command_add.readyware_not_json');
    expect(key('[1]')).toBe('command_add.readyware_not_json');
    expect(key(JSON.stringify({ commands: [{ name: 'x', raw: '' }] }))).toBe(
      'command_add.readyware_none',
    );
  });
});
