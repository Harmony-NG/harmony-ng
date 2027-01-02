<script lang="ts">
  import Button from '../../../lib/components/Button.svelte';
  import HubImage from '../../../lib/components/HubImage.svelte';
  import SectionLabel from '../../../lib/components/SectionLabel.svelte';
  import { t } from '../../../lib/i18n/index.svelte';
  import { cardPictureUrl, resizeCardPicture } from '../../../lib/icons/card-picture';
  import { decodeImage, type ResizedIcon } from '../../../lib/icons/custom-icon';

  /**
   * The device's card picture (docs/API.md 1.8 and 3.2): a picture of the device for its card on
   * the Remote screen, in place of the drawing of its kind. Chosen from a file and resized here;
   * Save uploads it (as `card_<id>.png`) and names it, so leaving without saving leaves nothing on
   * the Hub. Remove takes effect on Save too, when the Hub deletes the file.
   */
  interface Props {
    /** The file name the form holds, `''` for none. */
    value: string;
    onchange: (file: string) => void;
    /** A picture chosen here and not yet saved. */
    pending: ResizedIcon | null;
    onpick: (picture: ResizedIcon | null) => void;
  }

  let { value, onchange, pending, onpick }: Props = $props();

  let reading = $state(false);
  let problem = $state('');
  let fileInput = $state<HTMLInputElement>();
  /**
   * The address of the stored picture that did not load (deleted, or a configuration from another
   * Hub). An upload or a delete gives the file a new address, so a new picture of the same name
   * is tried again.
   */
  let failed = $state('');
  const url = $derived(value ? cardPictureUrl(value) : '');

  async function chosen(file: File | undefined): Promise<void> {
    if (!file) return;
    problem = '';
    reading = true;
    try {
      let image: HTMLImageElement;
      try {
        image = await decodeImage(file);
      } catch {
        problem = t('device_settings.card_picture_not_image');
        return;
      }
      const picture = resizeCardPicture(image);
      if (!picture) problem = t('device_settings.card_picture_too_large');
      else onpick(picture);
    } finally {
      reading = false;
      if (fileInput) fileInput.value = '';
    }
  }

  function remove(): void {
    onpick(null);
    onchange('');
  }

  const shown = $derived(!!pending || (!!url && failed !== url));
</script>

<div class="card-picture">
  <SectionLabel label={t('device_settings.card_picture')} id="ds-card-picture" level={3} />
  <p class="help">{t('device_settings.card_picture_help')}</p>
  {#if pending}
    <div class="preview">
      <img src={pending.dataUrl} alt={t('device_settings.card_picture')} height="96" />
    </div>
  {:else if url && failed !== url}
    <div class="preview">
      <HubImage
        src={url}
        alt={t('device_settings.card_picture')}
        size={96}
        onerror={() => (failed = url)}
      />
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
    <Button variant="outlined" disabled={reading} onclick={() => fileInput?.click()}>
      {shown ? t('device_settings.card_picture_replace') : t('device_settings.card_picture_choose')}
    </Button>
    {#if value || pending}
      <Button variant="text" disabled={reading} onclick={remove}>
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

  .preview img,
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
