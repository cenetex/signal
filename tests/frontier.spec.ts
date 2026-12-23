import { test, expect } from '@playwright/test';
import { spawn, execFileSync, type ChildProcess } from 'node:child_process';
import { once } from 'node:events';
import { createInterface } from 'node:readline';
import { stripVTControlCharacters } from 'node:util';

let authority: ChildProcess;
let url: string;
test.beforeAll(async () => {
  authority = spawn(process.execPath, ['frontier/server.mjs'], {
    env: { ...process.env, PORT: '0', HOST:'127.0.0.1', FRONTIER_SAVE:'off' },
    stdio:['ignore', 'pipe', 'inherit']
  });
  // Playwright workers can force ANSI escapes around numeric console
  // arguments. A stdout chunk need not contain a complete line either.
  const lines = createInterface({ input: authority.stdout! });
  for await (const line of lines) {
    const port = stripVTControlCharacters(line).match(/listening on port (\d+)/);
    if (!port) continue;
    url = 'http://127.0.0.1:' + port[1] + '/frontier/';
    return;
  }
  throw Error('Sector server exited before announcing its port');
});
test.afterAll(async () => {
  if (authority?.exitCode === null) {
    const closed = once(authority, 'exit');
    authority.kill();
    await closed;
  }
});

test('frontier model and multiplayer protocol', () => {
  execFileSync(process.execPath, ['--test','frontier/sim.test.mjs','frontier/server.test.mjs'],
    {stdio:'inherit', timeout:30000});
});

for (const phone of [false,true]) {
  test('frontier starts in flight and retains a real tow at ' + (phone ? '390px' : '1280px'), async ({page}) => {
    const errors: string[] = [];
    page.on('pageerror', e => errors.push(e.message));
    await page.setViewportSize(phone ? {width:390,height:844} : {width:1280,height:720});
    await page.goto(url);
    await expect(page.locator('#objective')).toHaveText('Fracture the asteroid');
    if (phone) {
      const box = await page.locator('#tool').boundingBox();
      await page.mouse.move(box!.x + box!.width/2,box!.y + box!.height/2);
      await page.mouse.down();
    } else await page.keyboard.down('Space');
    await expect(page.locator('#objective')).toHaveText('Tow the ore home',{timeout:15000});
    if (phone) await page.mouse.up();
    else await page.keyboard.up('Space');
    await page.reload();
    await expect(page.locator('#objective')).toHaveText('Tow the ore home');
    await page.keyboard.down('a');
    await expect(page.locator('#credits')).toHaveText('12',{timeout:12000});
    await page.keyboard.up('a');
    await page.keyboard.down('Shift');
    await page.locator('#menu').click();
    await page.keyboard.up('Shift');
    await expect(page.locator('#log')).toContainText('1 load refined');
    await page.locator('#join').click();
    await expect(page.locator('#mode')).toHaveText(/^CREW [1-8]/);
    await page.locator('#crew').click();
    await page.locator('#solo').click();
    await expect(page.locator('#credits')).toHaveText('12');
    expect(errors).toEqual([]);
  });
}

test('frontier portable solo edition has no server dependency', async ({page,request}) => {
  const response = await request.get(url + 'solo.html');
  expect(response.ok()).toBeTruthy();
  const html = await response.text();
  expect(html).not.toContain('src="./game.mjs"');
  await page.goto('data:text/html;charset=utf-8,' + encodeURIComponent(html));
  await expect(page.locator('#objective')).toHaveText('Fracture the asteroid');
  await page.locator('#menu').click();
  await expect(page.locator('#join')).toBeDisabled();
});
