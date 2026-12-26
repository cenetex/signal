import { test, expect, type Page } from '@playwright/test';
import { spawn, execFileSync, type ChildProcess } from 'node:child_process';
import { readdirSync } from 'node:fs';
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
  const cases = readdirSync('frontier').filter(name => name.endsWith('.test.mjs'));
  execFileSync(process.execPath, ['--test', ...cases.map(name => 'frontier/' + name)],
    {stdio:'inherit', timeout:30000});
});

async function fitStarter(page:Page, reload=false) {
  await expect(page.locator('#starmap')).toBeHidden();
  await expect(page.getByRole('heading',{name:'Build your ship'})).toBeVisible();
  await expect(page.locator('#partDetail')).toHaveText('Crafted parts');
  await expect(page.locator('#fitStatus')).toContainText('Mining laser');
  await expect(page.locator('#parts button').first()).toContainText('×1');
  await expect(page.locator('[data-joint]')).toHaveCount(6);
  if (reload) {
    await page.getByRole('button',{name:'Tractor',exact:true}).click();
    await page.locator('[data-joint="0,1"]').click();
    await page.getByRole('button',{name:'Undo'}).click();
    await expect(page.locator('#parts button').last()).toContainText('×1');
    await page.getByRole('button',{name:'Mining laser',exact:true}).click();
  }
  await page.locator('[data-joint="1,0"]').click();
  if (reload) await page.reload();
  await expect(page.locator('#fitStatus')).toContainText('Tractor');
  await expect(page.locator('[data-joint]')).toHaveCount(5);
  await page.locator('[data-joint="0,1"]').click();
  await page.getByRole('button',{name:'Launch tug'}).click();
  await expect(page.locator('#refit')).toBeHidden();
}

for (const phone of [false,true]) {
  test('frontier starts in flight and retains a real tow at ' + (phone ? '390px' : '1280px'), async ({page}) => {
    const errors: string[] = [];
    page.on('pageerror', e => errors.push(e.message));
    await page.setViewportSize(phone ? {width:390,height:844} : {width:1280,height:720});
    await page.goto(url);
    await fitStarter(page,phone);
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
    // The tug starts pointed away from home. A fresh brake from rest reverses.
    if (phone) {
      const stop = page.locator('#stop');
      await expect(stop).toHaveText('Reverse');
      await stop.hover();
      await page.mouse.down();
    } else await page.keyboard.down('s');
    await expect(page.locator('#drive')).toHaveText('REV');
    await expect(page.locator('#credits')).toHaveText('12',{timeout:12000});
    if (phone) await page.mouse.up();
    else await page.keyboard.up('s');
    await expect(page.locator('#drive')).toHaveText('IDLE');
    await expect(page.locator('#speed')).toHaveText('0 m/s');
    await page.locator('#menu').click();
    await expect(page.locator('#log')).toContainText('1 load refined');
    await page.locator('#join').click();
    await expect(page.locator('#mode')).toHaveText(/^CREW [1-8]/);
    await page.locator('#crew').click();
    await page.locator('#solo').click();
    await expect(page.locator('#credits')).toHaveText('12');
    expect(errors).toEqual([]);
  });
}

test('a dispatched mine survives reload and sends copper back to Prospect', async ({page}) => {
  const state=execFileSync(process.execPath,['--input-type=module','-e',`
    import { universe } from './frontier/scales.mjs'
    import { deliver } from './frontier/economy.mjs'
    import { inventory } from './frontier/yards.mjs'
    import { runBay } from './frontier/bay.mjs'
    import { attach, fittingSite } from './frontier/refit.mjs'
    const g=universe()
    attach(g,fittingSite(g),'laser',1,0)
    attach(g,fittingSite(g),'tractor',0,1)
    g.tug.bay.launched=true
    runBay(g.tug.bay,360)
    deliver(g,'ore')
    g.rigFlown=true
    Object.assign(inventory(g),{frame:2,coil:1})
    attach(g,fittingSite(g),'cargo',-1,0)
    console.log(JSON.stringify(g))
  `],{encoding:'utf8'});
  await page.addInitScript(data=>{
    if(!localStorage.getItem('signal.passage.1')) localStorage.setItem('signal.passage.1',data);
  },state);
  await page.goto(url);
  await expect(page.locator('#objective')).toHaveText('Build Cinder mine');
  await expect(page.locator('#dispatchMine')).toContainText('Dispatch · Cinder');
  await page.keyboard.press('f');
  await expect(page.locator('#dispatchMine')).toBeHidden();
  await expect(page.locator('#objective')).toContainText('Assembling Cinder');
  await page.reload();
  await expect(page.locator('#credits')).toHaveText('50',{timeout:18000});
  await expect.poll(()=>page.evaluate(()=>JSON.parse(localStorage.getItem('signal.frontier.1')!).line.loads),
    {timeout:12000}).toBeGreaterThan(0);
  await expect(page.locator('#progress')).toHaveText('1 / 3');
});

test('frontier portable solo edition has no server dependency', async ({page,request}) => {
  const response = await request.get(url + 'solo.html');
  expect(response.ok()).toBeTruthy();
  const html = await response.text();
  expect(html).not.toContain('src="./game.mjs"');
  await page.goto('data:text/html;charset=utf-8,' + encodeURIComponent(html));
  await fitStarter(page);
  await expect(page.locator('#objective')).toHaveText('Fracture the asteroid');
  await page.keyboard.press('x');
  await expect(page.locator('#starmap [data-star="0"]')).toBeVisible();
  await page.locator('[data-up]').click();
  await expect(page.locator('[data-level="2"]')).toContainText('Warships');
  await page.keyboard.press('Escape');
  await page.locator('#menu').click();
  await expect(page.locator('#join')).toBeDisabled();
});

test('surveying Haven records the pilot and leaves the relay route open', async ({page}) => {
  // Start on approach. The browser performs the survey on its first simulation step.
  const save = execFileSync(process.execPath, ['--input-type=module', '-e', `
    import { createWorld, addPlayer } from './frontier/sim.mjs';
    const world = createWorld();
    world.stage = 1;
    world.need = 2;
    world.stations[1].online = true;
    world.npcs[0].distress = false;
    const pilot = addPlayer(world, 'local', 'Rook');
    pilot.x = world.sites[0].x;
    pilot.y = world.sites[0].y;
    process.stdout.write(JSON.stringify(world));
  `], { encoding:'utf8' });
  await page.addInitScript(value => localStorage.setItem('signal.frontier.1', value), save);
  await page.setViewportSize({ width:390, height:844 });
  await page.goto(url);
  await expect(page.locator('#frequency')).toContainText('HAVEN');
  await page.locator('#route').click();
  await expect(page.locator('#route-haven')).toContainText('Cinder press → beacon');
  await expect(page.locator('#route-farwatch')).toBeDisabled();
  await page.locator('#logTab').click();
  await expect(page.locator('#register')).toContainText('Surveyed by Rook');
  await expect(page.locator('#journal')).toContainText('Rook found a derelict at Haven.');
  await page.locator('#routesTab').click();
  await page.locator('#relayRoute').click();
  await expect(page.locator('#sender')).toHaveText('PROSPECT');
});

test('Corridor Post resumes after the chart and keeps a separate solo save', async ({page}) => {
  const errors: string[] = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.setViewportSize({width:390,height:844});
  await page.goto(url);
  await fitStarter(page);
  await page.locator('#menu').click();
  await page.locator('#chapter').click();
  await expect(page.locator('#objective')).toHaveText('Take the letter');
  await page.locator('#route').click();
  await expect(page.locator('#mailRoute')).toHaveAttribute('aria-pressed','true');
  await expect(page.locator('#route-haven')).toHaveAttribute('aria-pressed','false');
  await page.locator('#mailRoute').click();
  await page.locator('#tool').click();
  await expect(page.locator('#objective')).toHaveText('Deliver to Farwatch');
  await page.locator('#menu').click();
  await page.locator('#chapter').click();
  await expect(page.locator('#objective')).toHaveText('Fracture the asteroid');
  await page.locator('#menu').click();
  await page.locator('#chapter').click();
  await expect(page.locator('#objective')).toHaveText('Deliver to Farwatch');
  await page.reload();
  await expect(page.locator('#objective')).toHaveText('Deliver to Farwatch');
  expect(errors).toEqual([]);
});

test('the helm turns in place, boosts, coasts, brakes and backs up', async ({page}) => {
  await page.goto(url+'#post');
  const drive=page.locator('#drive');
  await expect(page.locator('#objective')).toHaveText('Take the letter');
  await page.keyboard.down('ArrowLeft');
  await expect(drive).toHaveText('TURN');
  await page.keyboard.up('ArrowLeft');
  await expect(page.locator('#speed')).toHaveText('0 m/s');
  await page.keyboard.down('Shift');
  await page.keyboard.down('ArrowUp');
  await expect(drive).toHaveText('BOOST');
  await expect(page.locator('#speed')).not.toHaveText('0 m/s');
  await page.keyboard.up('ArrowUp');
  await page.keyboard.up('Shift');
  await expect(drive).toHaveText('DRIFT');
  await page.keyboard.down('ArrowDown');
  await expect(drive).toHaveText('HOLD');
  await expect(page.locator('#speed')).toHaveText('0 m/s');
  await page.keyboard.up('ArrowDown');
  await expect(drive).toHaveText('IDLE');
  await page.keyboard.down('ArrowDown');
  await expect(drive).toHaveText('REV');
  await page.keyboard.up('ArrowDown');
});

test('the cockpit map previews deeper routes and restores a carrier reservation on mobile', async ({page}) => {
  const errors: string[] = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.setViewportSize({width:390,height:844});
  await page.goto(url + '#map');
  const chart=page.locator('#starmap');
  await expect(chart.locator('[data-star]')).toHaveCount(4);
  await expect(chart.locator('[data-rumour]')).toHaveCount(3);
  await expect(chart.locator('[data-berth="4"]')).toContainText('Escort reported');
  await expect(chart.locator('[data-berth="6"]')).toContainText('Raiders reported');
  await chart.locator('[data-star="6"]').click();
  await expect(chart.locator('[data-buy="6"]')).toBeVisible();
  await expect(chart).not.toContainText('100% ambush');
  await chart.locator('[data-up]').click();
  await expect(chart.locator('[data-level="2"]')).toContainText('Warships');
  await expect(chart.locator('[data-berth]')).toHaveCount(0);
  await chart.locator('[data-down]').click();
  await chart.locator('[data-berth="4"]').click();
  await expect(page.locator('#objective')).toContainText('Board for');
  await page.reload();
  await expect(chart.locator('[data-level="1"]')).toBeVisible();
  await expect(chart.locator('[data-up]')).toBeDisabled();
  await chart.locator('[data-resume]').click();
  await page.keyboard.press('Space');
  await expect(page.locator('#drive')).toHaveText(/ABOARD|WARP/);
  await expect(page.locator('#speed')).toContainText('tugs');
  await page.keyboard.press('x');
  await expect(chart.locator('[data-action]')).toHaveCount(0);
  expect(errors).toEqual([]);
});

test('a commission survives reload and the cockpit shows the next yard shift', async ({page}) => {
  const errors: string[] = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.goto(url+'#map');
  const yard=page.locator('[data-yard]');
  await expect(yard.locator('[data-build="warship"]')).toBeDisabled();
  await yard.locator('[data-section="build"] summary').click();
  await yard.locator('[data-build="carrier"]').click();
  await expect(yard).toContainText('Carrier · Needs ferrite');
  await page.reload();
  await expect(yard).toContainText('6 / 7 fitted');
  await page.locator('[data-resume]').click();
  await expect(page.locator('#quote')).toContainText('Next shift');
  await expect(page.locator('#routeLabel')).toHaveText('ORBITAL YARD');
  expect(errors).toEqual([]);
});

test('the mobile helm can load ore and launch a commissioned warship', async ({page}) => {
  const errors: string[] = [];
  page.on('pageerror', e => errors.push(e.message));
  // Produce the saved fleet with real shifts, without idling for thirteen watches in Chromium.
  const fleet=execFileSync(process.execPath,['--input-type=module','-e',`
    import { universe } from './frontier/scales.mjs'
    import { pulse } from './frontier/society.mjs'
    import { yardOrder, advanceYards, receiveFreight } from './frontier/yards.mjs'
    const g=universe()
    for(const kind of ['carrier','warship']){
      for(const key of ['ferrite','copper','silica']) receiveFreight(g,8,key)
      yardOrder(g,kind)
      for(let i=0;i<12&&g.stars[0].yard.job;i++){ pulse(g); advanceYards(g) }
    }
    console.log(JSON.stringify(g))
  `],{encoding:'utf8'});
  await page.addInitScript(data=>localStorage.setItem('signal.passage.1',data),fleet);
  await page.setViewportSize({width:390,height:844});
  await page.goto(url+'#map');
  const chart=page.locator('#starmap');
  await expect(chart.locator('[data-command]')).toHaveValue(/Carrier/);
  await chart.locator('[data-resume]').click();
  await page.locator('#latch').click();
  await expect(page.locator('#undock')).toBeVisible();
  await expect(page.locator('#frequency')).toContainText('CARRIER CAPTAIN');
  await page.locator('#latch').click();
  await expect(page.locator('#objective')).toContainText('Dock');
  await page.keyboard.down('w');
  await expect(page.locator('#frequency')).toContainText('WARSHIP CAPTAIN',{timeout:10000});
  await page.keyboard.up('w');
  await expect(page.locator('#undock')).toBeVisible();
  await page.keyboard.press('x');
  await expect(chart.locator('[data-command]')).toHaveValue(/Warship/);
  await chart.locator('[data-section="fleet"] summary').click();
  await chart.locator('[data-freight]').click();
  await expect(chart.locator('[data-freight]')).toHaveAttribute('aria-pressed','true');
  await chart.locator('[data-berth="4"]').click();
  await expect(page.locator('#objective')).toContainText('Command Prospect Warship');
  await page.keyboard.press('Space');
  await expect(page.locator('#drive')).toHaveText(/ABOARD|WARP/);
  await expect(page.locator('#speed')).toContainText('carriers');
  expect(errors).toEqual([]);
});

test('reloading the carrier preserves command until the tug undocks', async ({page}) => {
  await page.goto(url);
  await fitStarter(page);
  await expect(page.locator('#latch')).toBeHidden();
  await page.keyboard.press('e');
  await expect(page.locator('#undock')).toBeHidden();
  await page.keyboard.down('Space');
  await expect(page.locator('#objective')).toHaveText('Tow the ore home',{timeout:15000});
  await page.keyboard.up('Space');
  await page.keyboard.down('s');
  await expect(page.locator('#credits')).toHaveText('12',{timeout:12000});
  await page.keyboard.up('s');
  await expect(page.locator('#latch')).toBeVisible({timeout:14000});
  await expect(page.locator('#latch')).toContainText('Carrier');
  await page.keyboard.press('e');
  await page.keyboard.down('w');
  await expect(page.locator('#frequency')).toContainText('CARRIER CAPTAIN',{timeout:7000});
  await page.keyboard.up('w');
  await expect(page.locator('#undock')).toBeVisible();
  await page.reload();
  await expect(page.locator('#frequency')).toContainText('CARRIER CAPTAIN');
  await page.keyboard.press('q');
  await expect(page.locator('#latch')).toBeVisible();
  await expect(page.locator('#undock')).toBeHidden();
  await expect(page.locator('#credits')).toHaveText('12');
});

test('a warship sees the same freight assignment after a reload', async ({page}) => {
  const fleet=execFileSync(process.execPath,['--input-type=module','-e',`
    import { universe } from './frontier/scales.mjs'
    import { deed } from './frontier/society.mjs'
    import { commission } from './frontier/yards.mjs'
    import { active, dock, latch } from './frontier/descent.mjs'
    const g=universe()
    deed(g,'visit',5)
    deed(g,'visit',0)
    for(const level of [1,2]){
      commission(g,g.stars[0],{name:level===1?'Carrier':'Warship',level,capacity:48})
      const p=active(g)?.ship??{}
      const {x,y}=dock(g)
      Object.assign(p,{x,y})
      if(!latch(g,p)) throw Error('Could not reach the next helm')
    }
    console.log(JSON.stringify(g))
  `],{encoding:'utf8'});
  await page.addInitScript(data=>{
    const key='signal.passage.1';
    if(!localStorage.getItem(key)) localStorage.setItem(key,data);
  },fleet);
  await page.goto(url+'#map');
  const line=page.locator('#starmap [data-route="5"]');
  await expect(line).toContainText('Assign');
  await page.locator('[data-section="freight"] summary').click();
  const captain=(await line.innerText()).replace('Assign ','');
  await line.click();
  await expect(line).toHaveText('Stand down');
  await page.reload();
  await expect(line).toHaveText('Stand down');
  await expect(page.locator('#starmap .lines')).toContainText('1 ferrite due');
  await page.locator('[data-resume]').click();
  await expect(page.locator('#objective')).toContainText(captain);
  await expect(page.locator('#quote')).toContainText('Prospect → Brindle');
});

async function startCarrier(page: import('@playwright/test').Page) {
  const state=execFileSync(process.execPath,['--input-type=module','-e',`
    import { universe } from './frontier/scales.mjs'
    import { deliver } from './frontier/economy.mjs'
    import { latch } from './frontier/descent.mjs'
    const g=universe()
    deliver(g,'ore')
    latch(g,{x:192,y:0})
    deliver(g,'ore',1,'copper')
    console.log(JSON.stringify(g))
  `],{encoding:'utf8'});
  await page.addInitScript(data=>{
    if(!localStorage.getItem('signal.passage.1')) localStorage.setItem('signal.passage.1',data);
  },state);
  await page.goto(url+'#map');
}

test('a carrier can build a shuttle and snap a forge to the bridge', async ({page}) => {
  await startCarrier(page);
  const yard=page.locator('[data-yard]');
  await yard.locator('[data-section="works"] summary').click();
  await yard.locator('[data-onsite]').click();
  await expect(yard.getByLabel('Shuttle output')).toHaveValue('yard');
  await yard.locator('[data-redesign]').click();
  await page.locator('[data-fit="refinery"]').click();
  await page.locator('[data-snap="0,-1"]').click();
  await page.locator('[data-snap="0,-1"]').click();
  await page.locator('[data-snap="1,-1"]').click();
  await page.locator('[data-apply]').click();
  await page.reload();
  await expect(yard).toContainText('yard line');
  await yard.locator('[data-redesign]').click();
  await expect(page.locator('[data-snap="1,-1"]')).toHaveAttribute('data-part','refinery');
});

test('mobile yard can commission a twin-drive ship starting with the bridge', async ({page}) => {
  await page.setViewportSize({width:390,height:844});
  await startCarrier(page);
  await page.locator('[data-section="build"] summary').click();
  await page.getByLabel('Vessel class').selectOption('warship');
  await page.locator('[data-design]').click();
  await page.getByRole('button',{name:'Bridge only'}).click();
  await expect(page.locator('[data-apply]')).toBeDisabled();
  await expect(page.locator('[data-snap="1,1"]')).toBeDisabled();
  await expect(page.locator('[data-snap="-1,1"]')).toBeEnabled();
  await expect(page.locator('[data-snap][data-open]')).toHaveCount(6);
  for(const [kind,at] of [['hangar','-1,0'],['drive','-2,0'],['frame','1,0'],['drive','-1,1']]){
    await page.locator('[data-fit="'+kind+'"]').click();
    await page.locator('[data-snap="'+at+'"]').click();
  }
  await page.getByRole('button',{name:'Undo'}).click();
  await expect(page.locator('[data-part="drive"]')).toHaveCount(1);
  await page.locator('[data-snap="-1,-1"]').click();
  await page.locator('[data-apply]').click();
  await page.reload();
  await expect(page.locator('[data-yard]')).toContainText('Warship');
  const layout=await page.evaluate(()=>JSON.parse(localStorage.getItem('signal.passage.1')!).stars[0].yard.job.layout);
  expect(layout).toEqual(expect.arrayContaining([
    expect.objectContaining({kind:'drive',x:-2,y:0}),expect.objectContaining({kind:'drive',x:-1,y:-1})
  ]));
});

test('the station designer keeps the hub fixed and saves moved drills', async ({page}) => {
  await page.goto(url+'#map');
  await page.locator('[data-section="build"] summary').click();
  await page.locator('[data-yard] [data-station]').click();
  await expect(page.locator('[data-snap="0,0"]')).toBeDisabled();
  await page.locator('[data-part="drill"]').click();
  await page.locator('[data-snap="0,-1"]').click();
  await page.locator('[data-apply]').click();
  await page.reload();
  await page.locator('[data-section="build"] summary').click();
  await page.locator('[data-yard] [data-station]').click();
  await expect(page.locator('[data-snap="0,-1"]')).toHaveAttribute('data-part','drill');
});

test('a pilot fits cargo racks and two filter hexes without opening the map', async ({page}) => {
  test.setTimeout(75000);
  await page.setViewportSize({width:390,height:844});
  await page.goto(url);
  await fitStarter(page);
  await page.keyboard.press('b');
  await expect(page.locator('[data-joint="-1,0"]')).toBeDisabled();
  await page.keyboard.press('Escape');
  await page.keyboard.down('Space');
  await expect(page.locator('#objective')).toHaveText('Tow the ore home',{timeout:15000});
  await page.keyboard.up('Space');
  await page.keyboard.down('s');
  await expect(page.locator('#credits')).toHaveText('12',{timeout:12000});
  await page.keyboard.up('s');
  await expect(page.locator('#objective')).toHaveText(/Grabbing ferrite|Crushing ferrite/);
  await expect(page.locator('#objective')).toHaveText('Smelting ferrite',{timeout:10000});
  await expect(page.locator('#objective')).toHaveText('Refinery online',{timeout:9000});
  await page.keyboard.press('e');
  await expect(page.locator('#objective')).toHaveText('Frame ready',{timeout:14000});
  await page.keyboard.press('q');
  await expect(page.locator('#undock')).toBeHidden();
  await expect(page.locator('#objective')).toHaveText('Build cargo racks');
  await page.locator('#buildShip').click();
  await expect(page.locator('#starmap')).toBeHidden();
  await page.locator('[data-joint="-1,0"]').click();
  await expect(page.locator('#fitStatus')).toHaveText('Cargo racks attached');
  await page.reload();
  await page.keyboard.press('b');
  await expect(page.locator('[data-joint="-1,0"]')).toHaveCount(0);
  await expect(page.locator('[data-joint="-2,0"]')).toBeVisible();
  await page.getByRole('button',{name:'Laser amplifier',exact:true}).click();
  await page.getByRole('button',{name:'Find copper'}).click();
  await expect(page.locator('#refit')).toBeHidden();
  await expect(page.locator('#objective')).toHaveText('Add the silica filter');
  await page.keyboard.press('e');
  await expect(page.locator('#objective')).toHaveText('Fit the silica filter',{timeout:14000});
  await page.locator('#buildShip').click();
  await expect(page.locator('#partDetail')).toContainText('Filter 2 · Silica');
  await page.locator('[data-joint="-1,2"]').click();
  await page.keyboard.press('Escape');
  await expect(page.locator('#objective')).toHaveText('Fit the copper filter',{timeout:14000});
  await page.locator('#buildShip').click();
  await page.locator('[data-joint="0,2"]').click();
  await expect(page.locator('#fitStatus')).toContainText('Only slag discarded');
  await page.keyboard.press('Escape');
  await page.keyboard.press('q');
  await expect(page.locator('#objective')).toHaveText('Copper for laser amplifier');
});
