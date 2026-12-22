import { checkpointInPage } from './local-checkpoint';
import { test, expect, Page } from '@playwright/test';

async function call(page: Page, name: string, result = 'number', values: number[] = []) {
  return page.evaluate(({ name, result, values }) => {
    const mod = (window as any).Module;
    return mod.ccall(name, result, values.map(() => 'number'), values);
  }, { name, result, values });
}
async function ready(page: Page, touch = false) {
  await page.goto(`/play.html?singleplayer=1&smoke=1${touch ? '&touch=1' : ''}`);
  await page.waitForFunction(() => (window as any).SignalGameWasmReady === true);
  await expect(page.locator('#loading')).toHaveClass('done');
  await page.locator('canvas').focus();
}
async function fixture(page: Page, state: number) {
  expect(await call(page, 'set_smoke_loop_state', 'number', [state])).toBe(1);
}
async function hint(page: Page) { return call(page, 'get_hud_hint_text', 'string'); }

for (const viewport of [{width: 1280, height: 720}, {width: 390, height: 844}]) {
  test(`relay construction stays on the founder's next step at ${viewport.width}px`, async ({ page }) => {
    const touch = viewport.width < 500;
    await page.setViewportSize(viewport);
    await ready(page, touch);
    // Each fixture also checks the world-space waypoint, including its absence
    // when the public station exists but the private survey has no site tag.
    await fixture(page, 72);
    expect(await hint(page)).toContain('Order a Signal Relay at Kepler');
    await fixture(page, 73);
    expect(await hint(page)).toContain(touch ? 'TAP [Tow]' : 'HOLD [SPACE]');
    await fixture(page, 74);
    expect(await hint(page)).toContain(`Tow relay to Outpost 4. Place ${touch ? '[Place]' : '[E]'}`);
    await fixture(page, 75);
    expect(await hint(page)).toContain('frame press at Kepler. 18/48 frames. 0 aboard. 30 to collect.');
    await fixture(page, 76);
    expect(await hint(page)).toContain(`Dock ${touch ? '[Dock]' : '[E]'} at Outpost 4. 18/48 frames. 12 aboard. 18 to collect.`);
    await fixture(page, 77);
    expect(await hint(page)).toContain('Waiting for Kepler to confirm your relay site.');
    await fixture(page, 78);
    expect(await hint(page)).toContain(`Supply ${touch ? '[Sell]' : '[S]'} at Outpost 4`);
  });

  test(`incoming rock warns before impact at ${viewport.width}px`, async ({ page }) => {
    await page.setViewportSize(viewport);
    await ready(page, viewport.width < 500);
    await fixture(page, 83);
    await expect.poll(() => call(page, 'signal_smoke_impact_warning')).toBe(2);
    await fixture(page, 84);
    await expect.poll(() => call(page, 'signal_smoke_impact_warning')).toBe(0);
    expect(await call(page, 'signal_smoke_impact_packets')).toBe(1);
  });

  test(`GULL-7 rescue returns to the route at ${viewport.width}px`, async ({ page }) => {
    const touch = viewport.width < 500;
    await page.setViewportSize(viewport);
    await ready(page, touch);
    await fixture(page, 79);
    expect(await hint(page)).toContain(`marked rock 350 u, 90 deg left. Hold ${touch ? '[Mine]' : '[M]'}`);
    await fixture(page, 80);
    expect(await hint(page)).toContain('requires L3 laser');
    await fixture(page, 82);
    expect(await hint(page)).toContain('Another pilot has the call');
    await fixture(page, 81);
    expect(await hint(page)).toContain('GULL-7 inbound');
  });

  test(`relay siting and shuttle guidance at ${viewport.width}px`, async ({ page }) => {
    await page.setViewportSize(viewport);
    await ready(page, viewport.width < 500);
    await fixture(page, 67);
    expect(await hint(page)).toMatch(/OUTSIDE GAP .*Gap signal [0-4]?\d%.*50%/);
    await fixture(page, 69);
    expect(await hint(page)).toContain('SITE BLOCKED :: Too close');
    await fixture(page, 66);
    const preview = await hint(page);
    expect(preview).toMatch(/COVERS GAP .*Gap signal [5-9]\d%/);
    expect(preview).toContain(viewport.width < 500 ? '[Lock]' : '[E]');
    await fixture(page, 68);
    expect(await hint(page)).toContain('GULL-7 inbound');
    await fixture(page, 70);
    expect(await hint(page)).toContain('GULL-7 cleared Blackglass. Wait for the Helios receipt.');
    await fixture(page, 71);
    expect(await hint(page)).toMatch(/Weak point \d+ u, 90 deg left/);
  });

  test(`chosen work and story guide at ${viewport.width}px`, async ({ page }, info) => {
    await page.setViewportSize(viewport);
    await ready(page, viewport.width < 500);
    await fixture(page, 43);
    await fixture(page, -1);
    expect(await hint(page)).toContain('requires L2 laser');
    expect(await hint(page)).toContain(viewport.width < 500 ? '[Story guide]' : '[G] Story');
    if (viewport.width < 500) await page.getByRole('button', { name: 'Story guide', exact: true }).click();
    else await page.keyboard.press('g');
    await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(1);
    await expect.poll(() => hint(page), {timeout: 8000}).toContain('STORY // THE CALL');
    await page.screenshot({path: info.outputPath(`story-${viewport.width}.png`)});
    // Selecting a station job is the explicit choice to follow Work again.
    await page.keyboard.press('1');
    await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(0);
    await expect.poll(() => hint(page), {timeout: 8000}).toContain('requires L2 laser');
    await page.screenshot({path: info.outputPath(`work-${viewport.width}.png`)});
    await page.keyboard.press('g');
    await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(1);
    await fixture(page, 45);
    expect(await call(page, 'signal_station_credit_perception_summary', 'string')).toContain('Prospect: buy > haul');
    await page.screenshot({path: info.outputPath(`credit-guide-${viewport.width}.png`)});
  });
}

test('touch guide follows toggle controls and switches to keyboard prompts', async ({page}, info) => {
  await page.setViewportSize({width: 390, height: 844});
  await ready(page, true);
  await expect.poll(() => hint(page)).toContain('[Launch]');
  await fixture(page, 44);
  expect(await hint(page)).toContain('TAP [Tow]');
  await page.screenshot({path: info.outputPath('touch-tow.png')});
  await page.keyboard.press('ArrowLeft');
  expect(await hint(page)).toContain('HOLD [SPACE]');
  await page.getByRole('button', {name: 'Tow', exact: true}).click();
  await expect(page.getByRole('button', {name: 'Tow On', exact: true})).toBeVisible();
  expect(await hint(page)).toContain('TAP [Tow]');
  await page.getByRole('button', {name: 'Tow On', exact: true}).click();
  await fixture(page, 7);
  expect(await hint(page)).toContain('[Lock]');
  expect(await hint(page)).toContain('[Exit]');
  await page.setViewportSize({width: 1280, height: 720});
  await expect.poll(() => hint(page)).toContain('[E]');
  await page.setViewportSize({width: 390, height: 844});
  await expect.poll(() => hint(page)).toContain('[Lock]');
});

test('guide focus survives a normal local save and reload', async ({page}) => {
  test.setTimeout(90_000);
  await ready(page);
  await page.keyboard.press('g');
  await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(1);
  await expect.poll(() => call(page, 'signal_debug_auth_available'), {timeout: 20_000}).toBe(1);
  const checkpoint = await page.evaluate(checkpointInPage);
  expect(checkpoint.saved).toBeGreaterThan(checkpoint.before);
  await page.reload();
  await page.waitForFunction(() => (window as any).SignalGameWasmReady === true);
  await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(1);
  await page.keyboard.press('g');
  await expect.poll(() => call(page, 'signal_guide_story_focus')).toBe(0);
});

// Reproduce the ready window closing before the next external browser poll.
for (const fail of [false, true]) {
  test(`guide checkpoint completion ${fail ? 'reports storage failure' : 'survives an immediate next autosave'}`, async ({ page }) => {
    await page.goto('about:blank');
    await page.evaluate(fail => {
      const storage = { state: 1 };
      let saved = 1;
      (window as any).Module = {
        signalLocalPersistence: storage,
        ccall(name: string) {
          if (name === 'signal_debug_local_save_generation') return storage.state === 1 ? saved : 0;
          if (name === 'signal_save_local_world') {
            storage.state = 2;
            setTimeout(() => {
              saved++;
              storage.state = fail ? -1 : 1;
              // An immediate next save hides the completed generation from polling.
              if (!fail) storage.state = 2;
            }, 10);
            return 1;
          }
          throw new Error('Unexpected checkpoint call');
        },
      };
    }, fail);
    if (fail) await expect(page.evaluate(checkpointInPage)).rejects.toThrow('Local checkpoint failed with storage state -1');
    else expect(await page.evaluate(checkpointInPage)).toEqual({ before: 1, saved: 2 });
    expect(await page.evaluate(() => {
      const descriptor = Object.getOwnPropertyDescriptor((window as any).Module.signalLocalPersistence, 'state');
      return descriptor && 'value' in descriptor;
    })).toBe(true);
  });
}

for (const touch of [false, true]) {
  test(`first haul keeps a usable target and early-return step on ${touch ? 'touch' : 'desktop'}`, async ({page}, info) => {
    await page.setViewportSize(touch ? {width: 390, height: 844} : {width: 1280, height: 720});
    await ready(page, touch);
    expect(await hint(page)).toContain('LAUNCH FROM DOCK');
    expect(await hint(page)).toContain('TOW ORE TO A FURNACE');
    await page.screenshot({path: info.outputPath('first-haul-dock.png')});
    for (const state of [46, 47]) {
      await fixture(page, state);
      await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
      expect(await hint(page)).toContain('RED COMPASS PIP: Ferrite M (FE)');
      expect(await hint(page)).toContain(touch ? 'HOLD [Mine]' : 'HOLD [M]');
    }
    await page.screenshot({path: info.outputPath('first-haul-target.png')});
    if (touch) {
      await page.setViewportSize({width: 844, height: 390});
      await page.screenshot({path: info.outputPath('first-haul-landscape.png')});
      await page.setViewportSize({width: 390, height: 844});
    }
    await fixture(page, 49);
    expect(await hint(page)).toContain('ROCK TARGETED');
    await fixture(page, 48);
    expect(await hint(page)).toContain('LAUNCH FROM DOCK');
    expect(await hint(page)).toContain('FOLLOW THE RED COMPASS PIP');
    expect(await hint(page)).toContain(touch ? '[Launch]' : '[E]');
    await page.screenshot({path: info.outputPath('first-haul-return.png')});
    await fixture(page, 44);
    expect(await hint(page)).toContain(touch ? 'TAP [Tow]' : 'HOLD [SPACE]');
    await fixture(page, 20);
    expect(await hint(page)).toContain('GLOWING FURNACE');
  });
}

test('first scan keeps the first-haul action visible', async ({page}) => {
  await ready(page);
  await page.keyboard.press('e');
  await page.keyboard.down('w');
  await page.waitForTimeout(1200);
  await page.keyboard.up('w');
  await page.keyboard.press('h');
  await expect.poll(() => hint(page), {timeout: 2000}).toMatch(/RED COMPASS PIP|ROCK TARGETED/);
});

test.describe('coarse pointer guide layout', () => {
  test.use({hasTouch: true, viewport: {width: 932, height: 430}});
  test('station direction and guide fit a wide touch screen', async ({page}, info) => {
    await ready(page, true);
    await fixture(page, 46);
    expect(await page.evaluate(() => matchMedia('(pointer: coarse)').matches)).toBe(true);
    await expect(page.locator('.signal-touch-controls')).toHaveClass(/is-flight/);
    expect(await hint(page)).toContain('RED COMPASS PIP: Ferrite M (FE)');
    await page.screenshot({path: info.outputPath('first-haul-coarse-landscape.png')});
  });
});

test('Escape keeps browser flight and steering active', async ({page}, info) => {
  await ready(page);
  await page.keyboard.press('e');
  await expect.poll(() => call(page, 'get_player_docked')).toBe(0);
  await page.keyboard.press('Escape');
  const angle = await call(page, 'get_player_angle');
  await page.keyboard.down('d');
  try {
    await expect.poll(async () => Math.abs(await call(page, 'get_player_angle') - angle)).toBeGreaterThan(0.2);
  } finally {
    await page.keyboard.up('d');
  }
  expect(await call(page, 'get_player_docked')).toBe(0);
  expect(await hint(page)).toContain('SIGNAL // GUIDE');
  await page.screenshot({path: info.outputPath('flight-after-escape.png')});
});


for (const viewport of [{width: 1280, height: 720}, {width: 390, height: 844}]) {
  test(`active tractor explains pickup at ${viewport.width}px`, async ({page}, info) => {
    await page.setViewportSize(viewport);
    await ready(page, viewport.width < 500);
    const cases: [number, string][] = [
      [50, 'Mine rock into small fragments first'],
      [51, 'Move closer // target center inside 130u'],
      [52, 'Tow slots full // deliver or release cargo'],
      [53, 'Target held by another tractor // find a loose target'],
      [54, 'Move closer // scaffold pickup 80u'],
      [55, 'Target in range // tractor active'],
      [56, 'Tractor active // approach small fragments or cargo'],
      [57, 'Cargo reserved // choose loose cargo'],
      [58, 'Target in range // tractor active'],
      [59, 'Target held by another tractor // find a loose target'],
      [60, 'Target held by another tractor // find a loose target'],
      [61, 'Target held by another tractor // find a loose target'],
    ];
    for (const [state, expected] of cases) {
      await fixture(page, state);
      expect(await call(page, 'get_hud_action_text', 'string')).toBe(expected);
      expect(await hint(page)).toContain(expected);
      if (state === 50 || state === 54)
        await page.screenshot({path: info.outputPath(`tractor-${state}-${viewport.width}.png`)});
    }
  });
}
