import { formatNumber, t } from '../../../lib/i18n/index.svelte';
import type { OtaView } from '../../../lib/services/rf-status';

/** The RF update under way in the user's words, for the slot card and the Updates screen. */
export function otaMessage(ota: OtaView): string {
  const system = ota.image === 'system';
  switch (ota.phase) {
    case 'preparing':
      return t(system ? 'rf.system_ota_preparing' : 'rf.ota_preparing');
    case 'sending':
      return t(system ? 'rf.system_ota_sending' : 'rf.ota_sending', {
        percent: ota.percent,
        sent: formatNumber(ota.sentKb),
        total: formatNumber(ota.totalKb),
      });
    case 'installing':
      return t(system ? 'rf.system_ota_installing' : 'rf.ota_installing');
    case 'failed':
      return t('rf.ota_failed', { error: ota.error });
    default:
      return '';
  }
}
