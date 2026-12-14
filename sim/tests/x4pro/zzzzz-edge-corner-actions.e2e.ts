import { test, expect } from 'e2e';

// Custom edge and corner touch actions (F12):
// - Bind Top-Left Corner -> Quick Panel and Left Edge Swipe -> Home in Settings > Controls > EDGES & CORNERS.
// - Tapping the top-left corner while reading opens Quick Panel without turning the page.
// - Swiping right from the top-left corner fires Left Edge Swipe (Home), never the corner tap.
// - A slow inward drag (>700 ms) from the left edge also fires Left Edge Swipe (Home), while
//   normal page-turn swipes and existing top-right bookmark tap keep working.
test('custom corner tap and edge swipe actions fire without gesture conflict', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const frames = screen.getByTestId('frames');
  const busy = screen.getByTestId('busy');
  const panel = screen.getByRole('img', { name: 'Device screen' });
  const home = screen.getByRole('button', { name: 'Home' });

  await expect(activity).not.toHaveText('', { timeout: 120_000 });
  if ((await activity.textContent()) !== 'Home') {
    await home.click();
    await expect(activity).toHaveText('Home', { timeout: 30_000 });
  }

  const settle = () => expect(busy).toHaveText('no', { timeout: 60_000 });
  const tapOnce = async (x: number, y: number) => {
    await panel.tap({ position: { x, y } });
    await settle();
  };
  const post = async (path: string) => {
    expect((await fetch(`${app.baseUrl}${path}`, { method: 'POST' })).ok).toBe(true);
    await settle();
  };
  const ink = async (x: number, y: number, w: number, h: number) =>
    (await (await fetch(`${app.baseUrl}/ink/${x}/${y}/${w}/${h}`)).json()).ink as number;
  const state = async () => (await (await fetch(`${app.baseUrl}/state`)).json()) as { frames: number; ink: number };
  const log = async () => (await fetch(`${app.baseUrl}/log`)).text();

  const openControls = async () => {
    await tapOnce(240, 729); // Settings
    await expect(activity).toHaveText('Settings', { timeout: 30_000 });
    await tapOnce(240, 249); // Controls (page 1/2 shows EDGES & CORNERS through Left Edge Swipe)
  };

  // Bind Top-Left Corner -> Quick Panel, Left Edge Swipe -> Home.
  await openControls();
  await tapOnce(150, 532); // Top-Left Corner
  await tapOnce(240, 515); // Quick Panel
  await tapOnce(150, 712); // Left Edge Swipe
  await tapOnce(240, 464); // Home
  await home.click();
  await expect(activity).toHaveText('Home', { timeout: 30_000 });

  // Open an EPUB by its Library row, which no earlier suite moves. Home's first row can be the
  // one-page TXT book, where the next swipe lands on End of Book and the corners do nothing.
  const openBook = async () => {
    await tapOnce(240, 570); // Library
    await expect(activity).toHaveText('Library', { timeout: 30_000 });
    await expect.poll(() => ink(0, 60, 480, 120), { timeout: 60_000 }).toBeGreaterThan(1_000);
    await tapOnce(240, 128); // JPEG Image Tests (test_jpeg_images.epub), always row 0
    await expect(activity).toHaveText('EpubReader', { timeout: 60_000 });
    await settle();
  };

  await openBook();
  // Advance one page with a mid-screen horizontal swipe to confirm normal page swipes still work.
  const beforeSwipe = (await state()).frames;
  await post('/swipe/420/400/60/400');
  await expect.poll(async () => (await state()).frames, { timeout: 30_000 }).toBeGreaterThan(beforeSwipe);
  const pageInk = await ink(0, 40, 480, 700);

  // 1. Top-left corner tap opens Quick Panel without turning the page.
  const beforeCorner = await state();
  await tapOnce(25, 25);
  await expect
    .poll(async () => Math.abs((await state()).ink - beforeCorner.ink), { message: 'Quick Panel opened', timeout: 30_000 })
    .toBeGreaterThan(5_000);
  await expect(activity).toHaveText('EpubReader');
  // Dismiss Quick Panel with a top-edge swipe; page underneath must be unchanged.
  await post('/swipe/240/5/240/400');
  await expect.poll(() => ink(0, 40, 480, 700), { message: 'same page after Quick Panel', timeout: 30_000 }).toBe(pageInk);

  // 2. Horizontal swipe starting inside the top-left corner fires Left Edge Swipe (Home),
  //    not the Top-Left Corner tap.
  await post('/swipe/20/25/220/25');
  await expect(activity, 'left-edge flick from top-left corner went Home').toHaveText('Home', { timeout: 30_000 });

  // 3. Slow inward drag (>700 ms) from the left edge also fires Left Edge Swipe (Home).
  await openBook();
  const beforeSlow = await frames.textContent();
  await post('/swipe/15/400/220/400?ms=1000');
  await expect(activity, 'slow left-edge drag went Home').toHaveText('Home', { timeout: 30_000 });
  expect(await frames.textContent()).not.toBe(beforeSlow);

  // Restore defaults so the shared card stays clean.
  await openControls();
  await tapOnce(150, 532); // Top-Left Corner
  await tapOnce(240, 88); // Disabled
  await tapOnce(150, 712); // Left Edge Swipe
  await tapOnce(240, 88); // Disabled
  await home.click();
  await expect(activity).toHaveText('Home', { timeout: 30_000 });

  expect(await log()).not.toMatch(/Guru Meditation|abort\(\)|Backtrace/);
});
