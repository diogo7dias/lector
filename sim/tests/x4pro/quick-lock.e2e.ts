import { test, expect } from 'e2e';

// Bound to the Home key from the Buttons screen: firing it freezes the screen against
// touch and keys, and only the same gesture lets go.
test('Quick Lock ignores input until its own gesture fires again', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const frames = screen.getByTestId('frames');
  const busy = screen.getByTestId('busy');
  const panel = screen.getByRole('img', { name: 'Device screen' });
  const home = screen.getByRole('button', { name: 'Home' });
  const tapOnce = async (x: number, y: number) => {
    await panel.tap({ position: { x, y } });
    await expect(busy).toHaveText('no', { timeout: 30_000 });
  };
  await expect(activity).toHaveText('Home', { timeout: 120_000 });
  await tapOnce(240, 729); // Settings
  await tapOnce(240, 249); // Controls
  await tapOnce(100, 353); // Buttons
  await expect(activity).toHaveText('ButtonBindings', { timeout: 30_000 });
  await tapOnce(100, 168); // Home Button
  await tapOnce(100, 288); // Outside Book, Single Click
  await panel.tap({ position: { x: 100, y: 565 } }); // Quick Lock, in the action list
  await expect(busy).toHaveText('no', { timeout: 30_000 });

  const before = await frames.textContent();
  await home.click();
  await expect(frames).not.toHaveText(before ?? '', { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  const locked = await frames.textContent();
  // The Locked badge in the top right corner includes the unlock hint ("Locked · Press Home"),
  // so its solid black band extends well left of x=400.
  const badge = await (await fetch(`${app.baseUrl}/ink/400/10/70/25`)).json();
  expect(badge.ink / badge.area).toBeGreaterThan(0.4);
  const badgeHint = await (await fetch(`${app.baseUrl}/ink/345/10/55/25`)).json();
  expect(badgeHint.ink / badgeHint.area).toBeGreaterThan(0.4);

  await tapOnce(100, 368);
  await screen.getByRole('button', { name: 'Up' }).click();
  await panel.tap({ position: { x: 100, y: 128 } });
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  await expect(frames, 'nothing repaints while locked').toHaveText(locked ?? '');

  await home.click();
  await expect(frames).not.toHaveText(locked ?? '', { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  const unlocked = await frames.textContent();
  // A side key shows the black row: a repaint that opens nothing.
  await screen.getByRole('button', { name: 'Down' }).click();
  await expect(frames, 'input answers again').not.toHaveText(unlocked ?? '', { timeout: 30_000 });
  await expect(busy).toHaveText('no', { timeout: 30_000 });

  // The suites share one device: give the Home key back, and leave it on Home.
  await tapOnce(100, 288);
  await panel.tap({ position: { x: 100, y: 465 } }); // Home, in the action list
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  await home.click();
  await expect(activity).toHaveText('Home', { timeout: 30_000 });
});

// Built-in Power + Up chord works with no button binding setup, shows the unlock hint on the
// badge, blocks touch and keys while locked, unlocks with the same chord, and still allows
// Power-hold sleep and wake while locked.
test('Power + Up chord locks and unlocks without setup and still sleeps normally', async ({ app, screen }) => {
  await app.open('/');
  const activity = screen.getByTestId('activity');
  const frames = screen.getByTestId('frames');
  const busy = screen.getByTestId('busy');
  const asleep = screen.getByTestId('asleep');
  const panel = screen.getByRole('img', { name: 'Device screen' });
  await expect(activity).toHaveText('Home', { timeout: 120_000 });

  const chord = async () => {
    const response = await fetch(`${app.baseUrl}/chord/power/up`, { method: 'POST' });
    expect(response.ok).toBe(true);
    await expect(busy).toHaveText('no', { timeout: 30_000 });
  };

  const before = await frames.textContent();
  await chord();
  await expect(frames).not.toHaveText(before ?? '', { timeout: 30_000 });
  const locked = await frames.textContent();

  // "Locked · Power + Up" fills the top-right badge region.
  const badge = await (await fetch(`${app.baseUrl}/ink/350/10/120/25`)).json();
  expect(badge.ink / badge.area).toBeGreaterThan(0.4);

  // Touch and keys are ignored with zero repaints.
  await panel.tap({ position: { x: 240, y: 729 } });
  await screen.getByRole('button', { name: 'Down' }).click();
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  await expect(frames, 'nothing repaints while locked').toHaveText(locked ?? '');

  // Same chord unlocks; input answers again.
  await chord();
  await expect(frames).not.toHaveText(locked ?? '', { timeout: 30_000 });
  const unlocked = await frames.textContent();
  await screen.getByRole('button', { name: 'Down' }).click();
  await expect(busy).toHaveText('no', { timeout: 30_000 });
  await expect(frames, 'input answers after chord unlock').not.toHaveText(unlocked ?? '', { timeout: 30_000 });

  // Power hold while locked must still sleep and wake cleanly.
  await chord();
  await expect(frames).not.toHaveText(unlocked ?? '', { timeout: 30_000 });
  await screen.getByRole('button', { name: 'Power' }).click();
  await expect(activity).toHaveText('Sleep', { timeout: 30_000 });
  await expect(asleep).toHaveText('yes', { timeout: 60_000 });
  await screen.getByRole('button', { name: 'Power' }).click();
  await expect(asleep).toHaveText('no', { timeout: 120_000 });
  await expect(activity).not.toHaveText('Sleep', { timeout: 60_000 });
  if ((await activity.textContent()) !== 'Home') {
    await screen.getByRole('button', { name: 'Home' }).click();
    await expect(activity).toHaveText('Home', { timeout: 30_000 });
  }
});
