import { test, expect } from 'e2e';

// Library Shelves & Favourites on X4 (button-driven C3): hold Confirm on the first book,
// add it to built-in Favourites, switch to Shelves with Left, open Favourites as a filtered
// list (1 book), open the book and verify Back returns through Favourites -> Shelves -> Books -> Home.
test('Library collections: favourite a book and open Favourites via Shelves tab', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const busy = screen.getByTestId('busy');
  const frames = screen.getByTestId('frames');
  await expect(activity).toHaveText('Home', { timeout: 60_000 });

  const press = async (name: string, times = 1) => {
    for (let i = 0; i < times; i++) {
      await screen.getByRole('button', { name }).click();
      await expect(busy).toHaveText('no', { timeout: 60_000 });
    }
  };
  const log = async () => (await fetch(`${app.baseUrl}/log`)).text();

  // From Browse Files (where zzz-markdown-reader or a fresh boot leaves Home), Down -> Library.
  await press('Down');
  const openStart = (await log()).length;
  await press('Confirm');
  await expect(activity).toHaveText('Library', { timeout: 30_000 });
  await expect
    .poll(async () => (await log()).slice(openStart).includes('[LIB] row 0: '), { timeout: 60_000 })
    .toBe(true);

  const firstTitle = /\[LIB\] row 0: (.*?) \|/.exec((await log()).slice(openStart))?.[1];
  expect(firstTitle).toBeTruthy();

  // Move to row 1 (first book, an EPUB) and hold Confirm to open File Actions popup.
  await press('Down');
  const beforeHold = (await frames.textContent()) ?? '';
  const held = await fetch(`${app.baseUrl}/press/confirm?ms=3000`, { method: 'POST' });
  expect(held.ok).toBe(true);
  await expect(frames).not.toHaveText(beforeHold, { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 60_000 });

  // Popup rows for an EPUB: Book Info (0), Add to Favourites (1), Collections (2), Mark Read (3), Delete (4).
  await press('Down');
  await press('Confirm');

  // Move back to row 0 (Search all books) and press Left to wrap from Books -> Shelves.
  await press('Up');
  const beforeTab = (await frames.textContent()) ?? '';
  await press('Left');
  await expect(frames).not.toHaveText(beforeTab, { timeout: 30_000 });

  // Shelves list: row 0 = New Collection, row 1 = Favourites. Open Favourites.
  await press('Down');
  const favStart = (await log()).length;
  await press('Confirm');
  await expect
    .poll(async () => (await log()).slice(favStart).includes(`[LIB] row 0: ${firstTitle} |`), { timeout: 30_000 })
    .toBe(true);
  expect((await log()).slice(favStart), 'Favourites holds only the one added book').not.toContain('[LIB] row 1: ');

  // Open the favourited book and verify Back returns to Library (Favourites -> Shelves -> Books -> Home).
  await press('Confirm');
  await expect(activity).toHaveText('EpubReader', { timeout: 60_000 });
  await press('Back');
  await expect(activity).toHaveText('Library', { timeout: 30_000 });
  await press('Back'); // Favourites -> Shelves
  await press('Back'); // Shelves -> Books
  await press('Back'); // Books -> Home
  await expect(activity).toHaveText('Home', { timeout: 30_000 });

  expect(await log()).not.toMatch(/Guru Meditation|abort\(\)|Backtrace/);
});
