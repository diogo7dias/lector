import { test, expect } from 'e2e';

// The light panel's free-space figure must follow changes to the card. HalStorage asks
// SDCardManager on every call; SDCardManager walks the FAT again once its figure is 20 s old.
// So a figure read 20 s after the last write is fresh, and a later delete must show within
// another 20 s. Runs last: it clears the reading cache and may file a book into Recents.
test('light panel free space rises after Clear Reading Cache', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const busy = screen.getByTestId('busy');
  const panel = screen.getByRole('img', { name: 'Device screen' });
  const home = screen.getByRole('button', { name: 'Home' });
  await expect(activity).not.toHaveText('', { timeout: 120_000 });
  if ((await activity.textContent()) !== 'Home') {
    await home.click(); // an earlier suite left a screen open
    await expect(activity).toHaveText('Home', { timeout: 30_000 });
  }

  const settle = () => expect(busy).toHaveText('no', { timeout: 60_000 });
  const log = async () => (await fetch(`${app.baseUrl}/log`)).text();
  const tap = async (x: number, y: number) => {
    await panel.tap({ position: { x, y } });
    await settle();
  };
  const ink = async (x: number, y: number, w: number, h: number) =>
    (await (await fetch(`${app.baseUrl}/ink/${x}/${y}/${w}/${h}`)).json()).ink as number;
  const goHome = async () => {
    await home.click();
    await settle();
    await expect(activity).toHaveText('Home', { timeout: 30_000 });
  };
  const lastStamp = async () => {
    const all = [...(await log()).matchAll(/^\[(\d+)\]/gm)];
    return Number(all[all.length - 1][1]);
  };
  // A pull down from the top edge opens the panel, which logs its figure; Home puts it away.
  const readPanel = async () => {
    const free = /^\[(\d+)\] \[INF\] \[PANEL\] SD free (\d+) KB/gm;
    const seen = [...(await log()).matchAll(free)].length;
    expect((await fetch(`${app.baseUrl}/swipe/240/5/240/400`, { method: 'POST' })).ok).toBe(true);
    await settle();
    await expect.poll(async () => [...(await log()).matchAll(free)].length, { timeout: 30_000 }).toBeGreaterThan(seen);
    const last = [...(await log()).matchAll(free)].pop()!;
    await goHome();
    return { at: Number(last[1]), kb: Number(last[2]) };
  };
  // The first figure read 20 s (firmware clock) after `since`.
  const freshAfter = async (since: number) => {
    let r = await readPanel();
    for (let i = 0; r.at < since + 20_000 && i < 40; i++) r = await readPanel();
    expect(r.at, 'a figure read 20 s after the last write').toBeGreaterThanOrEqual(since + 20_000);
    return r.kb;
  };

  // Open a book so the reading cache holds something to clear. Home's first row is whatever
  // an earlier suite read last (Markdown or TXT after zzz-markdown-reader); EPUB, Markdown and TXT
  // caches all sit in /.crosspoint, so any of the three readers will do.
  if ((await ink(0, 230, 480, 60)) > 500) {
    await tap(240, 259); // Home's first row
  } else {
    await tap(240, 517); // Browse Files
    await expect(activity).toHaveText('FileBrowser', { timeout: 30_000 });
    await tap(150, 248); // test_jpeg_images.epub
  }
  await expect(activity).toHaveText(/^(Epub|Markdown|Txt)Reader$/, { timeout: 60_000 });
  await settle();
  await goHome();
  const withCache = await freshAfter(await lastStamp());
  expect(withCache, 'free space read from the card').toBeGreaterThan(0);

  // Settings > System > Maintenance > Clear Reading Cache, confirmed with a second tap.
  await tap(240, 729);
  await tap(240, 323);
  await tap(420, 781);
  await tap(150, 733);
  await tap(150, 113);
  await expect(activity).toHaveText('ClearCache', { timeout: 30_000 });
  await tap(350, 735);
  await tap(350, 735);
  await expect.poll(() => ink(0, 712, 480, 48), { timeout: 60_000 }).toBe(0);
  await goHome();

  await expect.poll(async () => (await readPanel()).kb, { message: 'free space after the cache was cleared', timeout: 180_000 })
    .toBeGreaterThan(withCache);

  expect(await log()).not.toMatch(/Guru Meditation|abort\(\)|Backtrace/);
});
