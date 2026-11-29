import { test, expect } from 'e2e';

// The X4 Classic: the X4 Pro board without touch, its panel on DC 14 / RST 10 / BUSY 18 and
// six front and side keys. The sim card's flash carries hw_calib/screenType=3, so the boot
// probe keeps the SSD1677 the model provides; UC8179 and UC8279 units stay device tests.
test('boots to Home on the SSD1677 and every key moves the UI', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const frames = screen.getByTestId('frames');
  const busy = screen.getByTestId('busy');
  await expect(activity).toHaveText('Home', { timeout: 120_000 });
  await expect(screen.getByTestId('controller')).toHaveText('SSD1677');
  const log = await (await fetch(`${app.baseUrl}/log`)).text();
  expect(log).toContain('X4C: keeping SSD1677 (screenType=3)');
  expect(log).toContain('X4 Classic display controller=0 busy pin=18');
  await expect.poll(async () => Number(await screen.getByTestId('ink').textContent())).toBeGreaterThan(5_000);

  const press = async (name: string) => {
    const before = await frames.textContent();
    await screen.getByRole('button', { name }).click();
    await expect(frames).not.toHaveText(before ?? '', { timeout: 30_000 });
    await expect(busy).toHaveText('no', { timeout: 60_000 });
  };
  await press('Confirm');
  await expect(activity).toHaveText('FileBrowser', { timeout: 30_000 });
  await press('Down');
  await press('Up');
  await press('Right');
  await press('Left');
  await press('Back');
  await expect(activity).toHaveText('Home', { timeout: 30_000 });
});

// Open the last book in the card's root, turn a page with the side key, and find the reader
// again after a power cycle.
test('opens a book, turns a page, and resumes it after a reboot', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const frames = screen.getByTestId('frames');
  const busy = screen.getByTestId('busy');
  await expect(activity).toHaveText('Home', { timeout: 60_000 });

  await screen.getByRole('button', { name: 'Confirm' }).click();
  await expect(activity).toHaveText('FileBrowser', { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 60_000 });
  await screen.getByRole('button', { name: 'Up' }).click();
  await expect(busy).toHaveText('no', { timeout: 60_000 });
  await screen.getByRole('button', { name: 'Confirm' }).click();
  await expect(activity).toHaveText('EpubReader', { timeout: 60_000 });
  await expect(busy).toHaveText('no', { timeout: 60_000 });

  const before = await frames.textContent();
  await screen.getByRole('button', { name: 'Down' }).click();
  await expect(frames).not.toHaveText(before ?? '', { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 60_000 });
  await expect.poll(async () => Number(await screen.getByTestId('ink').textContent())).toBeGreaterThan(5_000);

  await fetch(`${app.baseUrl}/reboot`, { method: 'POST' });
  await expect(activity).toHaveText('EpubReader', { timeout: 180_000 });
});

// The power key puts the reader to sleep (sleep screen, then deep sleep) and wakes it.
test('power sleeps and wakes', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const asleep = screen.getByTestId('asleep');
  const power = screen.getByRole('button', { name: 'Power' });
  await expect(activity).not.toHaveText('', { timeout: 120_000 });

  await power.click();
  await expect(activity).toHaveText('Sleep', { timeout: 30_000 });
  await expect(asleep).toHaveText('yes', { timeout: 60_000 });

  await power.click();
  await expect(asleep).toHaveText('no', { timeout: 120_000 });
  await expect(activity).not.toHaveText('Sleep', { timeout: 60_000 });
});
