import { test, expect } from 'e2e';

// Shared by keys-only boards (X3, X4): Power + Up locks and unlocks with no setup, ignores
// keys with zero repaints while locked, and leaves Home on Browse Files for the next file.
export function quickLockChordTests() {
  test('Power + Up chord locks and unlocks without setup', async ({ app, screen }) => {
    await app.open('/');
    const activity = screen.getByTestId('activity');
    const frames = screen.getByTestId('frames');
    const busy = screen.getByTestId('busy');
    await expect(activity).toHaveText('Home', { timeout: 60_000 });

    const chord = async () => {
      const response = await fetch(`${app.baseUrl}/chord/power/up`, { method: 'POST' });
      expect(response.ok).toBe(true);
      await expect(busy).toHaveText('no', { timeout: 60_000 });
    };

    const before = await frames.textContent();
    await chord();
    await expect(frames).not.toHaveText(before ?? '', { timeout: 30_000 });
    const locked = await frames.textContent();

    await screen.getByRole('button', { name: 'Down' }).click();
    await screen.getByRole('button', { name: 'Confirm' }).click();
    await expect(busy).toHaveText('no', { timeout: 60_000 });
    await expect(frames, 'nothing repaints while locked').toHaveText(locked ?? '');
    await expect(activity).toHaveText('Home');

    await chord();
    await expect(frames).not.toHaveText(locked ?? '', { timeout: 30_000 });
    const unlocked = await frames.textContent();

    await screen.getByRole('button', { name: 'Down' }).click();
    await expect(busy).toHaveText('no', { timeout: 60_000 });
    await expect(frames, 'input answers again').not.toHaveText(unlocked ?? '', { timeout: 30_000 });
    await screen.getByRole('button', { name: 'Up' }).click();
    await expect(busy).toHaveText('no', { timeout: 60_000 });
  });
}
