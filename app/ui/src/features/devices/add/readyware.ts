import type { MessageKey } from '../../../lib/i18n/index.svelte';
import { isRecord } from '../../../lib/util/guards';
import type { ImportCode } from './add-command';

/**
 * A ReadyWare "HarmonyNG batch .json" export (a Harmony-NG commands-batch body with `commands`, or
 * one command), each a name and its `raw` (or `code`) Pronto string. Only learned, modulated Pronto
 * is taken; a frame ending on a mark (one word past the header's pairs) gets a 40 ms closing space.
 * The file is untrusted: the screen shows names as text, the Hub cleans and cuts names to 127 bytes
 * in `clean_display_name()`, and `commands-batch` stores `raw` as it is until `ir_encode_pronto()`
 * checks it when sending.
 */

/** A file of more bytes is refused unread. */
export const READYWARE_FILE_LIMIT = 4_000_000;

/** Remote Finder, opened in the browser with the search text (cut to 80 characters, as the site does). */
export function readyWareFinder(query: string): string {
  const term = query.trim().slice(0, 80);
  const base = 'https://readyware.net/signal-editor.html';
  return term ? `${base}?q=${encodeURIComponent(term)}#finder` : `${base}#finder`;
}

/** A refusal of the file, as a message key of `command_add`. */
export class ReadyWareError extends Error {
  constructor(readonly key: MessageKey) {
    super(key);
    this.name = 'ReadyWareError';
  }
}

/** How many entries were skipped, by reason. */
export interface ReadyWareSkipped {
  readonly duplicate: number;
  readonly notIr: number;
  readonly unusable: number;
}

/** Carrier period in ns is `carrier * 241.246` (matches `ir_encode_pronto()`). */
function closingSpaceWord(carrier: number): string {
  const cycles = Math.round(40_000_000 / (carrier * 241.246));
  return Math.max(1, Math.min(0xffff, cycles)).toString(16).toUpperCase().padStart(4, '0');
}

/** The command as the import list shows it; null unless learned, modulated Pronto. */
export function readyWareCode(name: unknown, code: unknown): ImportCode | null {
  if (typeof name !== 'string' || typeof code !== 'string') return null;
  const label = name.trim();
  if (label === '') return null;
  const words = code.trim().split(/\s+/);
  if (words.length < 6 || words[0] !== '0000') return null;
  if (!words.every((word) => /^[0-9a-fA-F]{4}$/.test(word))) return null;
  const carrier = parseInt(words[1]!, 16);
  let intro = parseInt(words[2]!, 16);
  let repeats = parseInt(words[3]!, 16);
  if (carrier < 16 || carrier > 1024 || intro + repeats <= 0) return null;
  const expected = 4 + 2 * (intro + repeats);
  if (words.length === expected + 1) {
    // Remote Finder's NEC, Samsung and Sony exports end on a mark with pairs = floor(n / 2).
    if (repeats > 0) {
      if (repeats >= 0xffff) return null;
      repeats += 1;
    } else {
      if (intro >= 0xffff) return null;
      intro += 1;
    }
    words[2] = intro.toString(16).padStart(4, '0');
    words[3] = repeats.toString(16).padStart(4, '0');
    words.push(closingSpaceWord(carrier));
  } else if (words.length !== expected) {
    return null;
  }
  if (words.slice(4).includes('0000')) return null;
  return { name: label, code: words.join(' ').toUpperCase(), detail: 'Pronto' };
}

/** The commands of an export's text, and how many of its entries were skipped by reason. */
export function readReadyWare(text: string): {
  commands: ImportCode[];
  skipped: ReadyWareSkipped;
} {
  let data: unknown;
  try {
    data = JSON.parse(text);
  } catch {
    throw new ReadyWareError('command_add.readyware_not_json');
  }
  if (!isRecord(data) || Array.isArray(data)) {
    throw new ReadyWareError('command_add.readyware_not_json');
  }
  const rows = Array.isArray(data['commands']) ? (data['commands'] as unknown[]) : [data];
  const seen = new Set<string>();
  const commands: ImportCode[] = [];
  let duplicate = 0;
  let notIr = 0;
  let unusable = 0;
  for (const row of rows) {
    if (!isRecord(row)) {
      unusable += 1;
      continue;
    }
    const name = row['name'];
    const raw = row['raw'] ?? row['code'];
    if (
      typeof name !== 'string' ||
      name.trim() === '' ||
      typeof raw !== 'string' ||
      raw.trim() === ''
    ) {
      unusable += 1;
      continue;
    }
    const command = readyWareCode(name, raw);
    if (!command) {
      notIr += 1;
      continue;
    }
    const key = command.name.toLowerCase();
    if (seen.has(key)) {
      duplicate += 1;
      continue;
    }
    seen.add(key);
    commands.push(command);
  }
  if (commands.length === 0) throw new ReadyWareError('command_add.readyware_none');
  return { commands, skipped: { duplicate, notIr, unusable } };
}
