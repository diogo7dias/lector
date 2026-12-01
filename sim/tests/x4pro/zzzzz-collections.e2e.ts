import { test, expect } from 'e2e';

// Library Shelves & Collections on X4 Pro (touch S3): long-press a book in Library,
// create a named collection ("sf") from Collections, switch to the Shelves tab, open "sf"
// as a filtered list containing only that book, and open it.
test('Library collections: create named shelf from book actions and open filtered list', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const busy = screen.getByTestId('busy');
  const frames = screen.getByTestId('frames');
  const panel = screen.getByRole('img', { name: 'Device screen' });
  const home = screen.getByRole('button', { name: 'Home' });
  await expect(activity).not.toHaveText('', { timeout: 120_000 });
  if ((await activity.textContent()) !== 'Home') {
    await home.click();
    await expect(activity).toHaveText('Home', { timeout: 30_000 });
  }

  const settle = () => expect(busy).toHaveText('no', { timeout: 60_000 });
  const tap = async (x: number, y: number) => {
    await panel.tap({ position: { x, y } });
    await settle();
  };
  const ink = async (x: number, y: number, w: number, h: number) =>
    (await (await fetch(`${app.baseUrl}/ink/${x}/${y}/${w}/${h}`)).json()).ink as number;
  const log = async () => (await fetch(`${app.baseUrl}/log`)).text();

  await tap(240, 570); // Library
  await expect(activity).toHaveText('Library', { timeout: 30_000 });
  await expect.poll(() => ink(0, 60, 480, 120), { timeout: 60_000 }).toBeGreaterThan(1_000);
  // All books view renders multiple rows below row 0.
  expect(await ink(0, 180, 480, 200), 'full Library lists multiple books').toBeGreaterThan(1_000);

  // Long-press first book row to open File Actions popup.
  const beforeHold = (await frames.textContent()) ?? '';
  const held = await fetch(`${app.baseUrl}/tap/200/128?ms=900`, { method: 'POST' });
  expect(held.ok).toBe(true);
  await expect(frames).not.toHaveText(beforeHold, { timeout: 30_000 });
  await settle();

  // Tap Collections (3rd row in popup), then + New Collection (2nd row in Collections popup).
  await tap(240, 420);
  await tap(240, 440);
  await expect(activity).toHaveText('KeyboardEntry', { timeout: 30_000 });

  // Type "sf" and tap OK.
  await tap(115, 580); // s
  await tap(200, 580); // f
  await tap(420, 705); // OK

  // Switch to Shelves tab (4th button in bottom tab bar) and open "sf" (row 2: after New Collection, Favourites).
  await tap(420, 730);
  await tap(240, 165);
  // Filtered shelf shows the sub-header ("sf") and exactly one book row, nothing below it.
  await expect.poll(() => ink(0, 100, 480, 70), { timeout: 30_000 }).toBeGreaterThan(500);
  expect(await ink(0, 180, 480, 200), 'shelf holds only the one added book').toBe(0);

  // Open the book from the filtered shelf and return Home.
  const openStart = (await log()).length;
  await tap(200, 138);
  await expect(activity).toHaveText('EpubReader', { timeout: 60_000 });
  const openedPath = /\[LIB\] open (\S+)/.exec((await log()).slice(openStart))?.[1];
  expect(openedPath, 'opened book from shelf').toMatch(/^\/.+\.epub$/);
  await home.click();
  await expect(activity).toHaveText('Home', { timeout: 30_000 });

  expect(await log()).not.toMatch(/Guru Meditation|abort\(\)|Backtrace/);
});
