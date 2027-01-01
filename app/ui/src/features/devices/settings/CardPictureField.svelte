<script lang="ts">
  import Button from '../../../lib/components/Button.svelte';
  import HubImage from '../../../lib/components/HubImage.svelte';
  import SectionLabel from '../../../lib/components/SectionLabel.svelte';
  import { t } from '../../../lib/i18n/index.svelte';
  import {
    cardPictureUrl,
    resizeCardPicture,
    uploadCardPicture,
  } from '../../../lib/icons/card-picture';
  import { decodeImage } from '../../../lib/icons/custom-icon';
  import { appHubHttp } from '../../../lib/services/app-hub';
  import type { HubHttpClient } from '../../../lib/services/http';
  import { errorMessage } from '../../../lib/util/errors';

  /**
   * The device's card picture (docs/API.md 1.8 and 3.2): a picture of the device for its card on
   * the Remote screen, in place of the drawing of its kind. Chosen from a file, resized here and
   * uploaded at once as `card_<id>.png`: a device without one names it once its settings are
   * saved, one that has it shows the new picture at once. Remove takes effect on Save, when the
   * Hub deletes the file.
   */
  interface Props {
    deviceId: string;
    /** The file name the form holds, `''` for none. */
    value: string;
    onchange: (file: string) => void;
    http?: Pick<HubHttpClient, 'post'>;
  }

  let { deviceId, value, onchange, http = appHubHttp }: Props = $props();

  let uploading = $state(false);
  let problem = $state('');
  let fileInput = $state<HTMLInputElement>();

  async function chosen(file: File | undefined): Promise<void> {
    if (!file) return;
    problem = '';
    uploading = true;
    try {
      let image: HTMLImageElement;
      try {
        image = await decodeImage(file);
      } catch {
        problem = t('device_settings.card_picture_not_image');
        return;
      }
      const picture = resizeCardPicture(image);
      if (!picture) {
        problem = t('device_settings.card_picture_too_large');
        return;
      }
      onchange(await uploadCardPicture(http, deviceId, picture));
    } catch (error) {
      problem = t('icons.upload_error', { error: errorMessage(error) });
    } finally {
      uploading = false;
      if (fileInput) fileInput.value = '';
    }
  }
</script>

<div class="card-picture">
  <SectionLabel label={t('device_settings.card_picture')} id="ds-card-picture" level={3} />
  <p class="help">{t('device_settings.card_picture_help')}</p>
  {#if value}
    <div class="preview">
      <HubImage src={cardPictureUrl(value)} alt={t('device_settings.card_picture')} size={96} />
    </div>
  {/if}
  <div class="actions">
    <input
      bind:this={fileInput}
      type="file"
      accept="image/*"
      hidden
      onchange={(event) => chosen(event.currentTarget.files?.[0])}
    />
    <Button variant="outlined" disabled={uploading} onclick={() => fileInput?.click()}>
      {value ? t('device_settings.card_picture_replace') : t('device_settings.card_picture_choose')}
    </Button>
    {#if value}
      <Button variant="text" disabled={uploading} onclick={() => onchange('')}>
        {t('device_settings.card_picture_remove')}
      </Button>
    {/if}
  </div>
  {#if problem}<p class="help problem" role="alert">{problem}</p>{/if}
</div>

<style>
  .card-picture {
    margin-top: var(--space-4);
  }

  .preview {
    display: grid;
    justify-items: start;
    margin-bottom: var(--space-2);
  }

  .preview :global(img) {
    width: auto;
    height: 96px;
    object-fit: contain;
  }

  .actions {
    display: flex;
    flex-wrap: wrap;
    gap: var(--space-2);
  }

  .help {
    margin: 0 0 var(--space-2);
    color: var(--text-variant);
    font-size: var(--size-label);
    line-height: 1.5;
  }

  .problem {
    margin-top: var(--space-2);
    color: var(--error);
  }
</style>
