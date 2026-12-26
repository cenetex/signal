import { commissionMine, minePlan, runSupply } from './supply.mjs';
import { lineShip } from './lineart.mjs';
import { constructionBay, runBay } from './bay.mjs';
import { missingTools } from './parts.mjs';
import { openRefit } from './refit.mjs';
import { depot, levelOf } from './materials.mjs';
import { partsGuide, tugPerformance, commitLayout } from './modules.mjs';
import { stationPlan } from './station.mjs';
import { configureGeology, mineralName, mineralColor, lockHint } from './geology.mjs';
import { convoy, assign, lanes } from './convoys.mjs';
import { encodeRealm, decodeRealm } from './storage.mjs';
import { district, network } from './ports.mjs';
import { operation, sortHint, filterNames, filterOrder } from './factory.mjs';
import { runWorks, receiveTow, industry, collect, resolveWork, deliver, automate, pickup } from './economy.mjs';
import { active, layer, rank, dock, inReach, latch, undock, castOff, takeWatch, registerFleet, projectView } from './descent.mjs';
import { fieldGuide, flyField, setTraffic, bindDepot } from './range.mjs';
import { createWorld, addPlayer, step, DT, target, hazard, reach, INTAKE, FIT_COST, ensureFrontier, orePrice, SURVEY, FREIGHT_FEE, MAIL_FEE, MAIL_LEGS, postalWorld, express } from './sim.mjs';
import { broadcast, dispatch, moduleName, project, letters, postalRoute, postalGuide } from './pilotage.mjs';
import { paint } from './paint.mjs';
import { flightInput, follow } from './flight.mjs';
import { notebook, market, exchange, survey } from './intel.mjs';
import { openMap } from './chart.mjs';
import { universe, enter, passengers } from './scales.mjs';
import { pulse, deed, decree } from './society.mjs';
import { hullProgress, yardOrder, yardView, unload, inventory, shortage } from './yards.mjs';
import { WATCH, charter, reserve, passage, dockable, forecast, raider, repel } from './passage.mjs';
import { belt, carry } from './belts.mjs';
import { radio } from './audio.mjs';

const $ = id => document.getElementById(id);
const ctx = $('space').getContext('2d', { alpha:false });
const panel = $('panel'), sound = radio(), keys = new Set(), buttons = new Map();
const camera = {x:192,y:0,width:0,height:0,zoom:1};
const orders = document.querySelector('.orders');
let radioEdge, chartEdge;
function measureHud() {
  radioEdge = orders.getBoundingClientRect();
  chartEdge = $('route').getBoundingClientRect();
}
const observer = new ResizeObserver(measureHud);
observer.observe(orders);
observer.observe($('route'));
const touch = matchMedia('(pointer:coarse),(max-width:660px)');
const dist = (a,b) => Math.hypot(a.x-b.x, a.y-b.y);
const clamp = (v,lo,hi) => Math.min(hi,Math.max(lo,v));
let pendingFit;
let sectorHistory = [];
let route = '';
let shortFlight = location.hash==='#post';
const routeKey = () => 'signal.route.' + (crew ? 'crew' : shortFlight ? 'post' : 'solo');
const saveKey = () => shortFlight ? 'signal.frontier.post.1' : 'signal.frontier.1';
let world, id, pilot, socket, crew = false, ready = false, retry, seq, queue = [];
let cursor = 0, until = 0, notice = '', impulse = null, tap = false, stick = null;
let frameTime = performance.now(), accumulator = 0, redrawAt = 0, saveAt = 0, resetAt = 0;
function read(key, session=false) {
  try { return (session ? sessionStorage : localStorage).getItem(key); } catch { return null; }
}
function store(key,value,session=false) {
  try { (session ? sessionStorage : localStorage).setItem(key,value); return true; }
  catch { return false; }
}
function text(id,value) {
  const el = $(id);
  if (el.textContent !== String(value)) el.textContent = value;
}
function size() {
  const dpr = Math.min(devicePixelRatio,2);
  camera.width = innerWidth;
  camera.height = innerHeight;
  $('space').width = Math.round(innerWidth*dpr);
  $('space').height = Math.round(innerHeight*dpr);
  ctx.setTransform(dpr,0,0,dpr,0,0);
  measureHud();
  refit?.resize();
}
function announce(message,ms=2400) {
  notice = message;
  until = performance.now() + ms;
}
const starMap=$('starmap');
const universeKey='signal.passage.1';
let realm;
const cruising=()=>!crew && !shortFlight;
const voyage=()=>cruising()?realm?.voyage:null;
const aboard=()=>voyage() && voyage().phase!=='waiting';
const field=()=>cruising()?active(realm):null;
const helm=()=>field()?.ship??pilot;
const reducedMotion=matchMedia('(prefers-reduced-motion: reduce)');
let seeking=false, transfer=null, refit=null;
const canRefit=()=>ready && cruising() && !transfer && !voyage() && !pilot.respawn &&
  (!field() || realm.ships?.some(s=>s.id===field().ship.id));
const needsLaser=()=>canRefit() && !field() && !pilot.handling.laser &&
  !(pilot.handling.tractor && (pilot.tow || target(world,pilot)?.kind==='ore'));
let reveal=null;
function finishFit(){
  if(reveal) return;
  if(refit.kit){
    if(missingTools(realm.tug.layout).length) return;
    const first=!realm.tug.bay.launched;
    realm.tug.bay.launched=true;
    save();
    if(first && !realm.address && realm.location===0 && dist(pilot,{x:192,y:0})<1 &&
       !reducedMotion.matches){
      reveal={start:performance.now(),ticks:0};
      $('refit').classList.add('launching');
      release();
      return;
    }
  }
  closeFit();
}
function closeFit(){
  refit.close();
  refit=null;
  release();
  frameTime=performance.now();
  redrawAt=0;
}
function buildShip(){
  if(refit || !canRefit() || starMap.open || panel.open) return;
  release();
  sound.engine(null);
  refit=openRefit(realm,helm(),target=>{
    if(target==='tug') fitTug();
    if(target!==undefined) sound.event({type:'snap'});
    save();
  },finishFit);
}
$('buildShip').onclick=buildShip;

function hatch(out=false) {
  if(!cruising() || panel.open || starMap.open || voyage() || transfer) return;
  const before=field(), b=dock(realm);
  if(!out && b.building) {
    const job=projectView(realm);
    const needsLine=job.requires && field()?.mission==='patrol' && !convoy(realm);
    if(!realm.stars[realm.location].yard?.job && realm.ships?.length) return plot();
    announce(job.label+' · '+(needsLine?job.requires:job.hint),4400);
    return;
  }
  if(!out && (pilot.tow || pilot.beam || pilot.respawn)) {
    announce(pilot.tow?'Deliver or release your tow before docking.':'Finish recovery or release the cutter first.');
    return;
  }
  if(!out && !inReach(helm(),b)){
    seeking=!seeking;
    announce(seeking?'Bay targeted · Fly to the mint ring to latch.':'Approach cancelled.');
    return;
  }
  const changed=out?undock(realm,pilot):latch(realm,pilot);
  if(!changed) return;
  const after=field();
  transfer={out,start:performance.now(),outer:out?after:before,bay:out?dock(realm):b};
  if(out) captureDeck();
  seeking=false;
  release();
  impulse=null;
  redrawAt=0;
  announce(out?'↑ Undocked · '+rank(layer(realm)):'↓ Command transferred · '+after.ship.name);
  save();
}
$('latch').onclick=()=>hatch();
$('undock').onclick=()=>hatch(true);

function saveRealm(){
  if(!store(universeKey,encodeRealm(realm)))
    announce('Storage unavailable · Keep this tab open',4000);
}
function plot(){
  if (!cruising() || panel.open || starMap.open || transfer || refit) return;
  release();
  sound.engine(null);
  save();
  openMap(starMap,realm,{
    scale:level=>notebook(realm,level),
    depth:layer(realm),
    next:rank(layer(realm)+1),
    project:()=>projectView(realm),
    routes:()=>lanes(realm),
    linked:()=>network(realm).length,
    commitLayout:(layout,target)=>{
      const news=commitLayout(realm,layout,target);
      if(target==='tug') fitTug();
      saveRealm();
      return news;
    },
    automate:mode=>{
      const news=automate(realm,mode);
      saveRealm();
      return news;
    },
    dispatch:(to,order)=>{
      const news=assign(realm,to,order);
      const paid=collect(realm,pilot);
      save();
      return [news,paid].filter(Boolean).join(' · ');
    },
    credits:()=>pilot.credits,
    offers:level=>market(realm,level),
    trade:(level,kind,id)=>{
      const result=exchange(realm,pilot,level,kind,id);
      save();
      return result;
    },
    yard:()=>yardView(realm),
    order:(kind,layout)=>{
      const news=yardOrder(realm,kind,layout);
      saveRealm();
      return news;
    },
    sailing:(to,level,command)=>charter(realm,to,pilot,level,command),
    book:(to,level,command)=>{
      if(to!==null && level!==Math.max(1,layer(realm))) return;
      if(!reserve(realm,to,pilot,level,command)) return;
      seeking=false;
      if(to!==null) {
        realm.voyage.commandDepth=layer(realm);
        const s=notebook(realm,level).stars[to];
        realm.voyage.brief=s.stale?'Stale report':s.hint || 'Survey · '+s.danger+'% ambush risk';
      }
      starMap.close();
      saveRealm();
    },
    act:kind=>{
      if(aboard()) return 'Orders resume after landing.';
      const news=decree(realm,kind);
      const paid=collect(realm,pilot);
      save();
      return [news,paid].filter(Boolean).join(' · ');
    },
    seed:seed=>{
      if(aboard()) return;
      const previous=pilot;
      seeking=false;
      realm=universe(seed);
      starMap.close();
      if(world.tint) {solo(); carry(previous,pilot);}
      else {surveyBelt();fitTug();}
      save();
    }
  });
}
$('starsButton').onclick=plot;
starMap.onclose=()=>{
  if(field()) bindDepot(field(),depot(realm.stars[realm.location]),pickup(realm));
  release();
  frameTime=performance.now();
  redrawAt=0;
};
function save() {
  if(cruising() && realm) saveRealm();
  if(world?.tint) return;
  if (!crew && world && !store(saveKey(),JSON.stringify(world)))
    text('info','Saving unavailable in this browser. Keep the tab open to continue.');
}

// Transit and the off-screen economy both run on the fixed step. The ship
// is in the clamps from boarding through emergence, never drifting offscreen.
// At capital scale the same booking is launched at the exchange.
function approach(f){
  const port=f.ports[0], p=f.ship;
  const gap=Math.max(0,1-port.r/Math.max(1,dist(port,p)));
  return {x:(p.x-port.x)*gap,y:(p.y-port.y)*gap};
}
function crossing(input){
  const g=realm,v=g.voyage;
  const boarding=field()?approach(field()):pilot;
  if(v?.phase==='waiting' && !dockable(boarding)) input.action=false;
  const effect=passage(g,boarding,input);
  if(!v){
    runWorks(g);
    if(world.line?.industrial){
      const line=world.line;
      const first=line.first;
      const returned=runSupply(g,world);
      if(returned && first) announce(world.stations[line.last].name+' → Prospect · +1 '+returned);
      if(field() && world.serial>cursor) events(world);
    }
  }
  runBay(g.tug.bay);
  if(g.clock%WATCH===0){
    const news=pulse(g);
    const yardNews=industry(g);
    if(world.geology?.level!==levelOf(g)) surveyBelt();
    const paid=collect(g,pilot);
    if(yardNews || paid) announce([yardNews,paid].filter(Boolean).join(' · '),4500);
    else if(news && !v && performance.now()>until) announce(news,4500);
  }
  if(!v){
    if(field()) return false;
    const raid=raider(g);
    if(repel(raid,pilot,input,reach(pilot))){
      announce(deed(g,'defend',g.location,raid.fleet.ships),4000);
      pilot.credits+=12;
      save();
    }
    return false;
  }
  if(effect==='missed') announce('Departure missed · Holding your next berth');
  if(v.phase==='waiting') return false;
  if(effect==='depart') survey(g,v.level);
  if(effect==='drop'){
    const previous=pilot;
    if(!world.tint) store(saveKey(),JSON.stringify(world));
    castOff(g);
    if(v.level>1) enter(g,v.port.address,industry);
    const target=v.level>1?0:v.to;
    const news=deed(g,'visit',target);
    survey(g,v.level);
    if(target || g.address) sync(g.belts[target]??=belt(g,g.stars[target]),'local');
    else solo();
    carry(previous,pilot);
    document.body.classList.toggle('expedition',!!world.tint);
    announce(v.raiders.length?'BLACKWAKE · Boarding run':news,2900);
    save();
  } else if(effect==='release'){
    let news='';
    if(v.lost) news=deed(g,'loss',g.location,v.lost);
    if(v.repelled){
      pilot.credits+=v.repelled*6;
      news=deed(g,'defend',g.location,v.repelled)+' · +'+v.repelled*6+' CR';
    }
    if(v.owned) {
      const log=[];
      if(v.level===2 && !v.lost) log.push(deed(g,'screen'));
      if(v.freight) {
        const key=v.mineral||'ferrite';
        const accepted=unload(g,g.stars[g.location],key,v.freight);
        const fee=4*Math.min(accepted,v.payable??accepted);
        pilot.credits+=fee;
        log.push(accepted+' '+key+' unloaded · +'+fee+' CR');
        if(accepted<v.freight) log.push('Excess cargo queued');
      }
      if(v.lost) log.push(v.lost+' ships lost');
      if(v.repelled) log.push('Defence +'+6*v.repelled+' CR');
      news=log.join(' · ');
    }
    takeWatch(g,v);
    g.voyage=null;
    const paid=collect(g,pilot);
    if(news || paid) announce([news,paid].filter(Boolean).join(' · '),4600);
    camera.reset=true;
    pilot.pressed=input.action;
    release();
    save();
  }
  return true;
}
function surveyBelt(){
  if(!cruising() || !realm) return;
  const s=realm.stars[realm.location];
  configureGeology(world,s,levelOf(realm));
  if(s.yard) inventory(realm,s);
  if(levelOf(realm)) depot(s);
}
function fitTug(){
  // Local belts share the campaign's control pod. Never save a second copy.
  Object.defineProperties(pilot,{
    layout:{value:realm.tug.layout,configurable:true,enumerable:false},
    handling:{value:tugPerformance(realm.tug.layout,!realm.tug.bay),configurable:true,enumerable:false}
  });
}
function sync(next,pid) {
  world = ensureFrontier(next,cruising() && !next.tint);
  surveyBelt();
  route = read(routeKey()) || '';
  id = pid;
  pilot = world.players.find(p => p.id === id);
  if(cruising()) fitTug();
  cursor = world.serial;
  camera.reset = true;
  impulse = null;
  notice = '';
  ready = true;
  redrawAt = 0;
}
function solo(fresh=false) {
  pendingFit = undefined;
  crew = false;
  clearTimeout(retry);
  socket?.close();
  socket = null;
  let state;
  if (!fresh) {
    try { state = JSON.parse(read(saveKey())); } catch { /* New flight */ }
  }
  const resumed=Array.isArray(state?.players) && state.players[0]?.id==='local' &&
    state.stations?.length && state.rocks && state.npcs && state.events;
  if (!resumed) {
    state = shortFlight ? postalWorld() : createWorld();
    if (!shortFlight) addPlayer(state,'local','Kestrel');
  }
  if (fresh) store(routeKey(),'');
  if(!shortFlight && !realm){
    try {realm=decodeRealm(read(universeKey));} catch {}
    if(!realm?.belts || realm.stars?.length!==32) {
      realm=universe();
      // Pre-campaign saves already fly a pod with both tools inside.
      if(resumed) realm.tug.bay=null;
    }
    registerFleet(realm);
  }
  // A restarted sector has three fresh mine sites. Reset their dedicated
  // tool bins too, while keeping the pilot's fittings and main yard.
  if(fresh && !shortFlight && !realm.address && !realm.location && realm.tug.bay?.launched){
    realm.tug.bay=constructionBay();
    realm.tug.bay.launched=true;
    for(const line of realm.tug.bay.lines) line.stock--;
  }
  sync(shortFlight ? state : realm.belts[realm.location] || state,'local');
  document.body.classList.toggle('expedition',!!world.tint);
  text('mode',shortFlight ? 'POST' : 'SOLO');
  save();
  if(cruising() && !field() && location.hash!=='#map' && realm.tug.bay &&
      (!realm.tug.bay.launched || missingTools(realm.tug.layout).length)) buildShip();
}
function events(w) {
  for (const e of w.events) {
    if (e.id <= cursor) continue;
    cursor = e.id;
    if (e.playerId !== id && !['link','rescue','sell','discovery','build','founded','fabrication','trade','mail'].includes(e.type)) continue;
    if ((e.type==='founded' && w.sites.every(s=>s.online) && !w.post.length) || (e.type==='mail' && e.playerId===id)) {
      route=w.post.length===MAIL_LEGS?'':'mail';
      store(routeKey(),route);
    }
    if (e.text && e.type !== 'break') {
      const actor = [...w.players,...w.npcs].find(p=>p.id===e.playerId);
      const prefix = actor && e.playerId!==id && !e.text.startsWith(actor.name) ? actor.name+' · ' : '';
      announce(prefix+e.text,e.type === 'rescue' ? 5200 : 2400);
    }
    if (e.playerId === id && ['hit','bump'].includes(e.type))
      impulse = { ...e, at:performance.now() };
    if (!crew && !shortFlight) {
      const kind={sell:'ore',trade:'ore',link:'build',build:'build',fabrication:'build',mail:'rescue',rescue:'rescue'}[e.type];
      if(kind && e.playerId===id){
        const service=deed(realm,kind);
        const news=e.type==='sell'?receiveTow(realm,e):deliver(realm,kind,1,e.mineral||'ferrite');
        if(world.geology?.level!==levelOf(realm)) surveyBelt();
        if(!realm.rigFlown && realm.stars[realm.location].rigId) until=0;
        else announce(news||service,2200);
        save();
      }
    }
    sound.event(e,w.stage);
  }
}
function connect(attempt=0) {
  if (!crew) return;
  ready = false;
  seq = 0;
  queue = [];
  text('mode',attempt ? 'RETRY' : 'LINKING');
  const ws = socket = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://')+location.host+'/crew');
  let reject = '';
  const timer = setTimeout(() => { if (socket === ws && !ready) ws.close(); },6500);
  ws.onopen = () => ws.send(JSON.stringify({type:'join',name:$('pilot').value,token:read('crew-key') || read('crew-key',true)}));
  let identity;
  ws.onmessage = ({data}) => {
    if (ws !== socket) return;
    const msg = JSON.parse(data);
    if (msg.type === 'error') reject = msg.message;
    if (msg.type === 'welcome') {
      identity = msg.id;
      if (!store('crew-key',msg.token)) store('crew-key',msg.token,true);
    }
    if (msg.type !== 'state' || !identity) return;
    // History is sent only on changes. Speculative ticks can never
    // mutate this snapshot or write a permanent record of a predicted hit.
    if (msg.world.history) sectorHistory = msg.world.history;
    msg.world.history = sectorHistory.slice();
    if (!ready) {
      clearTimeout(timer);
      sync(msg.world,identity);
      announce('Crew channel open');
      attempt = 0;
    } else {
      // Only confirmed events make sound. Replay unacknowledged controls
      // against the latest authoritative snapshot without firing effects.
      world = ensureFrontier(msg.world);
      events(world);
      queue = queue.filter(input => input.seq > msg.ack);
      for (const input of queue) predict(input);
      pilot = world.players.find(p => p.id === id);
    }
    text('mode','CREW '+world.players.length);
  };
  ws.onclose = () => {
    clearTimeout(timer);
    if (ws !== socket || !crew) return;
    ready = false;
    if (reject === 'Pilot already connected' && attempt>0 && attempt<9) {
      retry = setTimeout(() => connect(attempt+1),3500);
    } else if (reject || attempt >= 9) {
      solo();
      announce((reject || 'Crew unavailable')+' · Solo flight restored',4500);
    } else retry = setTimeout(() => connect(attempt+1),Math.min(3500,500*2**attempt));
  };
}
function release() {
  tap = false;
  buttons.clear();
  keys.clear();
  stick = null;
}
function equipment() {
  const online = [...world.stations,...world.sites].find(s => s.online && dist(s,pilot)<=INTAKE);
  const active = world.stage>0 && online && !pilot.respawn && ready;
  $('equipment').hidden = !world.stage;
  for (const fit of ['winch','shield']) {
    $(fit).disabled = !active || pilot.credits<FIT_COST || pilot.fit===fit;
    $(fit).setAttribute('aria-pressed',String(fit===pilot.fit));
  }
  const status = pilot.fit ? pilot.fit.toUpperCase()+' fitted' : 'Standard tug';
  text('yard',status+' · '+(active ? '40 CR to switch. One slot.' : 'Fly inside a live ring to refit.'));
}
for (const fit of ['winch','shield']) $(fit).onclick = () => {
  pendingFit=fit;
  panel.close();
};
let tab = 'ship';
let journalVersion = -1;
const systems = ['Beacon','Dock','Market'];
function track(value) {
  if(cruising()) delete realm.tug.tracking;
  route=value;
  store(routeKey(),value);
  panel.close();
  announce(value==='mail' ? 'Tracking the post' : value==='relay' ? (world.line?.industrial?'Tracking the next mine':'Tracking the relay chain') : 'Following the founder’s signal');
}
function page(name) {
  tab=name;
  for (const key of ['ship','routes','log']) {
    $(key+'View').hidden = name!==key;
    $(key+'Tab').setAttribute('aria-pressed',String(key===name));
  }
  $('reset').hidden=name!=='ship';
  $('map').hidden=name==='log';
  panel.scrollTop=0;
  journalVersion=-1;
  stations();
}
function node(tag, content) {
  const el=document.createElement(tag);
  el.textContent=content;
  return el;
}
function stations() {
  if (tab==='ship') return;
  if (world.tint && tab==='routes') return;
  const selected = project(world,pilot,route);
  if (tab==='routes') {
    const job=postalRoute(world,pilot,route);
    const mail=$('mailRoute');
    mail.hidden=!world.sites.every(s=>s.online);
    if (!mail.hidden) {
      const n=world.post.length;
      const complete=n===MAIL_LEGS;
      mail.setAttribute('aria-pressed',String(!!job));
      mail.firstElementChild.textContent=complete?'Express lane open':'Corridor post · '+n+'/'+MAIL_LEGS;
      mail.children[1].textContent=complete?'Tow along the lights · +'+FREIGHT_FEE+' CR for local ore at the far market.':
        world.sites[n%2].name+' → '+world.sites[1-n%2].name+' · '+MAIL_FEE+' CR';
      mail.lastElementChild.textContent=complete?'Read the four letters →':'Carry all four letters to open the express lane.';
    }
    const chain=$('relayRoute');
    chain.setAttribute('aria-pressed',String(!selected));
    chain.disabled=!world.need;
    const plan=cruising() && minePlan(realm,world);
    chain.lastElementChild.textContent=plan?plan.site.name+' · '+plan.recipe+' → '+plan.ore+' mine':
      world.need?world.stations[world.stage+1].name+' · '+world.stock+'/'+world.need+' loads at Prospect':
      'All three mines online';
    for (const site of world.sites) {
      const pilotName = world.npcs.find(n=>n.id===site.owner);
      const parent = world.stations[site.parent];
      const bond = pilot.bonds?.[site.owner];
      let row = $('route-'+site.id);
      if (!row) {
        row = node('button','');
        row.id='route-'+site.id;
        row.className='contract';
        row.append(node('b',''),node('span',''),node('em',''));
        row.onclick=()=>track(site.id);
        $('contracts').append(row);
      }
      row.disabled=!parent.online;
      row.setAttribute('aria-pressed',String(!job && selected?.id===site.id));
      const [name,activity,details]=row.children;
      name.textContent=pilotName.name+'  /  '+(site.discovered ? site.name : 'Unknown return');
      activity.textContent=pilotName.job+' · '+pilotName.credits+' CR · Trust '+(bond?.trust ?? 0);
      details.textContent=!parent.online ? 'Restore '+parent.name+' to receive this signal.' :
        !site.discovered ? 'Survey the echo beyond '+parent.name+'  ·  +20 CR' :
        site.online ? 'Bid '+orePrice(site,pilot)+' CR  ·  '+site.stock+' loads in stock' :
        parent.name+' press → '+moduleName(site)+'  ·  '+site.built+'/3 fitted';
    }
  } else {
    const records = crew ? sectorHistory : world.history;
    if (journalVersion===world.chronicleVersion) return;
    journalVersion=world.chronicleVersion;
    $('postbag').hidden=!world.post.length;
    $('letters').replaceChildren(...world.post.map(({by},i)=>{
      const entry=node('article','');
      const from=world.sites[i%2], to=world.sites[1-i%2];
      const author=world.npcs.find(n=>n.id===from.owner);
      entry.append(node('small','0'+(i+1)+'  /  '+from.name+' → '+to.name),
        node('h3',letters[i].title),node('p',letters[i].body),
        node('footer',author.name+'   ·   Carried by '+by));
      return entry;
    }));
    $('register').replaceChildren();
    for (const site of world.sites) {
      const npc=world.npcs.find(n=>n.id===site.owner), memory=pilot.bonds?.[site.owner];
      const entry=node('article','');
      entry.append(node('b',npc.name+'  /  '+(site.discovered?site.name:'Uncharted')+' · Trust '+(memory?.trust ?? 0)));
      if (memory) entry.append(node('p','“'+memory.words+'”'));
      if (site.surveyor) entry.append(node('p','Surveyed by '+site.surveyor));
      site.builders?.forEach((name,i)=>entry.append(node('p',systems[i]+' · '+name)));
      $('register').append(entry);
    }
    const rows=records.slice().reverse().map(record=>{
      const line=node('li',record.line);
      const seconds=Math.floor(record.tick/60);
      line.prepend(node('time',Math.floor(seconds/60)+':'+String(seconds%60).padStart(2,'0')));
      return line;
    });
    $('journal').replaceChildren(...(rows.length?rows:[node('li','No transmissions recorded yet.')]));
  }
}
$('mailRoute').onclick=()=>world.post.length===MAIL_LEGS?page('log'):track('mail');
const intro=$('intro').textContent;
$('chapter').onclick=()=>{
  if (crew) return;
  save();
  shortFlight=!shortFlight;
  if (/^https?:$/.test(location.protocol))
    history.replaceState(null,'',location.pathname+location.search+(shortFlight?'#post':''));
  panel.close();
  solo();
};
$('relayRoute').onclick=()=>track('relay');
for (const key of ['ship','routes','log']) $(key+'Tab').onclick=()=>page(key);

function menu(name="ship") {
  if(field() || ((world.tint || voyage()) && name==='routes') || aboard()) return plot();
  if (panel.open) return panel.close();
  release();
  sound.engine(null);
  text('reset','Restart solo');
  $('reset').disabled = crew || !!world.tint || !!voyage();
  const post=shortFlight && !crew;
  $('chapter').hidden=crew || !!world.tint || !!voyage();
  $('chapter').firstElementChild.textContent=post?'Return to the campaign':'Fly the mail route';
  $('chapter').lastElementChild.textContent=post?'Resume your main solo save.':'A short flight between two working stations · Separate save';
  text('briefing',post?'Four letters across the dark.':'Bring the corridor back.');
  text('intro',post?'Tap Tow or press Space to collect the capsule. Follow the marker to the other station. Read each delivery in the Logbook.':intro);
  if (post) text('reset','Restart post');
  $('solo').disabled = !crew;
  $('join').disabled = crew || !!world.tint || !!voyage() || !/^https?:$/.test(location.protocol);
  text('info',crew ? 'Crew flight continues. After 45 seconds away, rejoin from this browser with a fresh hull.'
    : !/^https?:$/.test(location.protocol) ? 'Offline flight · Run the sector server to fly with a crew.'
    : 'Solo flight paused. Join up to seven other pilots on this server.');
  equipment();
  $('offline').hidden = !/^https?:$/.test(location.protocol);
  panel.showModal();
  page(name);
  chart($('largeChart'),true);
}
$('pilot').value = read('callsign') || 'Kestrel';
$('fitting').onclick = $('menu').onclick = $('crew').onclick = () => menu('ship');
$('route').onclick = $('channel').onclick = () => {
  if(cruising() && (field()||realm.stars[realm.location].yard?.job)) plot();
  else menu('routes');
};
$('close').onclick = $('resume').onclick = () => panel.close();
$('sound').onclick = () => $('sound').setAttribute('aria-pressed',String(sound.toggle()));
$('modes').onsubmit = e => {
  e.preventDefault();
  if (crew || $('join').disabled) return;
  save();
  store('callsign',$('pilot').value);
  panel.close();
  crew = true;
  connect();
};
$('solo').onclick = () => { panel.close(); solo(); };
$('reset').onclick = () => {
  if (performance.now() < resetAt) {
    panel.close();
    solo(true);
    resetAt = 0;
  } else {
    resetAt = performance.now()+4000;
    text('reset','Confirm restart');
  }
};
panel.onclose = () => { release(); resetAt = 0; };
addEventListener('keydown', e => {
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  if(refit){
    if(reveal){e.preventDefault();return;}
    if(e.code==='Escape' || e.code==='KeyB'){
      e.preventDefault();
      if(!e.repeat) finishFit();
    }
    return;
  }
  if(starMap.open) {
    if(e.code==='KeyX' && !e.repeat && e.target.tagName!=='INPUT') starMap.close();
    return;
  }
  if(e.code==='KeyX' && !panel.open && !e.repeat) {plot(); return;}
  if (panel.open) {
    if (e.code === 'KeyM' && e.target !== $('pilot')) panel.close();
    return;
  }
  if(e.code==='KeyF'){
    if(!e.repeat) buildMine();
    return;
  }
  if(e.code==='KeyB' || (e.code==='Space' && needsLaser())){
    e.preventDefault();
    if(!e.repeat) buildShip();
    return;
  }
  if(cruising() && (e.code==='KeyE' || e.code==='KeyQ')){
    if(!e.repeat) hatch(e.code==='KeyQ');
    return;
  }
  if (e.code === 'KeyM' || e.code === 'Escape') {
    e.preventDefault();
    if (!e.repeat) menu(e.code==='KeyM' ? 'routes' : 'ship');
    return;
  }
  if (!/^(Key[WASD]|Arrow(Left|Right|Down|Up)|Space|Shift(Left|Right))$/.test(e.code)) return;
  e.preventDefault();
  if (e.repeat) return;
  if(aboard()){
    if(['KeyA','ArrowLeft'].includes(e.code)) voyage().side=-1;
    if(['KeyD','ArrowRight'].includes(e.code)) voyage().side=1;
  }
  sound.unlock();
  keys.add(e.code);
  if (e.code === 'Space') tap = true;
});
addEventListener('keyup', e => keys.delete(e.code));
addEventListener('blur',release);
addEventListener('pagehide',save);
document.addEventListener('visibilitychange',() => {
  if (document.hidden) { release(); sound.engine(null); save(); }
  frameTime = performance.now();
});
addEventListener('pointerdown',() => sound.unlock(),{passive:true});
addEventListener('resize',size);
// Independent pointers let one thumb steer while the other runs the engines.
const surface = $('space');
surface.onpointerdown = e => {
  if (refit || stick || e.button!==0) return;
  surface.setPointerCapture(e.pointerId);
  const p=helm();
  const dx=e.clientX-camera.width/2-(p.x-camera.x)*camera.zoom;
  const dy=e.clientY-camera.height/2-(p.y-camera.y)*camera.zoom;
  const onHull=canRefit() && Math.hypot(dx,dy)<=Math.max(23,p.r*camera.zoom);
  stick={id:e.pointerId,x:e.clientX,y:e.clientY,onHull};
};
surface.onpointermove = e => {
  if (stick?.id!==e.pointerId) return;
  const x=e.clientX-stick.x, y=e.clientY-stick.y;
  if(Math.hypot(x,y)>8) stick.onHull=false;
  stick.turn=Math.sign(x)*clamp((Math.abs(x)-9)/58,0,1);
  stick.thrust=clamp((-y-9)/52,0,1);
  stick.brake=y>22;
};
surface.onpointerup=e=>{
  if(stick?.id===e.pointerId && stick.onHull && Math.hypot(e.clientX-stick.x,e.clientY-stick.y)<=8) buildShip();
};
surface.onlostpointercapture = e => { if (stick?.id===e.pointerId) stick=null; };
for (const button of $('touch').querySelectorAll('button')) {
  button.onpointerdown = e => {
    if (e.button!==0 || buttons.has(button.id)) return;
    button.setPointerCapture(e.pointerId);
    buttons.set(button.id,e.pointerId);
    if (button.id==='tool') {
      if(needsLaser()){buildShip();return;}
      tap=true;
    }
    if(aboard() && (button.id==='left'||button.id==='right'))
      voyage().side=button.id==='left'?-1:1;
  };
  button.onlostpointercapture = e => {
    if (buttons.get(button.id)===e.pointerId) buttons.delete(button.id);
  };
}
function predict(input) {
  const controls = { [id]:input };
  for (const other of world.players) {
    if (other.id !== id && other.controls) controls[other.id] = other.controls;
  }
  step(world,controls);
}
function tick() {
  if (!ready || transfer || (!crew && panel.open)) return;
  const input = { ...flightInput(keys,buttons,stick), park:panel.open,
    action:tap || buttons.has('tool') || keys.has('Space') };
  tap = false;
  if (pendingFit) { input.fit = pendingFit; pendingFit = undefined; }
  if (crew) {
    if (socket.readyState !== WebSocket.OPEN) return;
    if (queue.length >= 30 || socket.bufferedAmount > 32768) { socket.close(); return; }
    input.seq = ++seq;
    socket.send(JSON.stringify({type:'input',...input}));
    queue.push(input);
  }
  if(cruising() && crossing(input)) return;
  if(seeking && cruising() && !voyage() && inReach(helm(),dock(realm))){
    seeking=false;
    hatch();
    return;
  }
  if(field()) {
    const local=realm.stars[realm.location];
    // The depot object is live. Re-evaluate cargo priority only when
    // stock, crew orders or location can change.
    if(!field().stock || realm.clock%WATCH===0) bindDepot(field(),depot(local),pickup(realm));
    setTraffic(field(),convoy(realm),district(realm));
    const work=flyField(field(),input);
    if(work) {
      const message=resolveWork(realm,pilot,work);
      bindDepot(field(),depot(local),pickup(realm));
      if(world.geology?.level!==levelOf(realm)) surveyBelt();
      if(message) announce(message,3800);
      save();
    }
    return;
  }
  if (crew) predict(input);
  else {
    if(input.action && cruising() && !pilot.beam && !pilot.tow){
      const mineral=guidedMine()?.mineral;
      if(realm.tug.tracking) input.mineral=partsGuide(realm)?.mineral;
      else if(mineral && target(world,pilot,mineral)) input.mineral=mineral;
    }
    step(world,{[id]:input});
    events(world);
  }
}

const mint = '#94ffe0', gold = '#ffbd71', red = '#ff7868';
function guidedMine(){
  if(!cruising() || !world.line || field() || realm.tug.tracking || (route && route!=='relay')) return null;
  if(!world.stage && !route && (!realm.rigFlown || !realm.tug.refitted)) return null;
  return minePlan(realm,world);
}
function canDispatch(){
  if(!canRefit() || field() || !world.line || pilot.tow || pilot.beam) return null;
  const plan=minePlan(realm,world);
  return plan?.ready?plan:null;
}
function buildMine(){
  const plan=canDispatch();
  if(!plan || !commissionMine(realm,world,pilot)) return;
  announce(plan.site.name+' · Construction order accepted');
  sound.event({type:'snap'});
  redrawAt=0;
  save();
}
$('dispatchMine').onclick=buildMine;
function guidance() {
  if(voyage() && !pilot.respawn) {
    const f=field();
    const result=forecast(realm,f?approach(f):pilot,touch.matches);
    if(f && !aboard()){
      result.goal=f.ports[0];
      if(!dockable(approach(f))) result.hint='Fly to '+result.goal.name+' to jump.';
    }
    return result;
  }
  if(seeking && cruising()) {
    const goal=dock(realm);
    return {goal,verb:field()?'Hold':'Mine',title:'Dock · '+goal.name,
      hint:'Fly to the mint bay. '+(touch.matches?'Tap again':'Press E again')+' to cancel.'};
  }
  const local=cruising() && realm.stars[realm.location];
  const work=local?.flow, operationName=operation(work,realm?.clock);
  const filterHint=sortHint(work,realm?.clock);
  if(field()){
    const f=field(), ship=f.ship;
    // While moored, put the impact countdown in the amber transmission
    // line so it never hides the press or a newly affordable filter.
    if(f.warning && !ship.anchored) return {goal:null,title:f.warning,hint:touch.matches?'Thrust clear':'W · Thrust clear',verb:'Hold'};
    if(ship.anchored) {
      const y=realm.stars[realm.location].yard, rock=f.rocks.find(r=>r.id===f.anchorRock?.id);
      const frames=y?.frame||0;
      if(frames && ship.rig && !realm.tug.refitted)
        return {goal:null,title:'Frame ready',hint:touch.matches?'Undock to fit cargo racks':'Q · Undock to fit cargo racks',verb:'Hold'};
      if(ship.rig && frames && realm.tug.refitted){
        const gates=ship.modules.filter(k=>k==='sorter').length;
        if(gates<3) return {goal:null,title:'Fit the '+filterNames[gates].toLowerCase()+' filter',
          hint:(touch.matches?'Build':'B · Build')+' · 1 frame · Filter '+(gates+1)+' of 3',verb:'Hold'};
      }
      if(operationName && ship.rig) return {goal:null,title:operationName,hint:filterHint ||
        (work.kind==='frame'?'2 ingots → 1 frame':'Output · '+work.text),verb:'Hold'};
      if(ship.rig && realm.tug.tracking && ship.modules.filter(k=>k==='sorter').length===3)
        return {goal:null,title:'All filters online',hint:touch.matches?'Undock to mine':'Q · Undock to mine',verb:'Hold'};
      const status=rock?.ore===0?'Seam empty':!ship.modules?.includes('drill')?'Anchored':
        y?.ferrite>=24?'Ore bins full':frames?'Drilling · '+frames+(frames===1?' frame':' frames'):'Drilling';
      return {goal:null,title:status,hint:touch.matches?'Thrust to release':'W · Release anchor',verb:'Hold'};
    }
    if(ship.modules?.includes('anchor') && !ship.thrust && !f.cargo && f.rocks.some(r=>!r.drifter && dist(ship,r)<ship.r+r.r+80))
      return {goal:null,title:'Anchor in reach',hint:touch.matches?'Brake to anchor':'S · Brake to anchor',verb:'Hold'};
    const guide=fieldGuide(f);
    if(!touch.matches) guide.hint=guide.hint.replace(/^Hold fire/,'Hold Space').replace(/^Press (Load|Refine)/,'Press Space').replace(/^Unload /,'Space · Unload ');
    return guide;
  }
  const REACH = reach(pilot);
  const cargo = world.rocks.find(a=>a.id === pilot.tow);
  const contact = target(world,pilot);
  const key = touch.matches ? 'Mine' : 'Space';
  const move = touch.matches ? 'Turn, then thrust' : 'Turn with A/D, thrust with W';
  const choice = (goal,title,hint,verb) => ({goal,title,hint,verb});
  if(cruising() && !pilot.respawn && !cargo && !pilot.beam && realm.tug.bay){
    const tool=missingTools(realm.tug.layout)[0];
    if(tool) return choice(null,'Fit the '+tool.name.toLowerCase(),
      (touch.matches?'Tap your pod':'B · Build')+' · '+tool.benefit,pilot.handling.laser?'Mine':'Build');
  }
  const raid=cruising() && raider(realm);
  if(raid && !pilot.tow && !pilot.beam && !pilot.respawn) {
    const close=dist(pilot,raid)<=REACH;
    return choice(raid,'Blackwake raid · '+raid.seconds+'s',close?
      'Hold '+(touch.matches?'Cut':'Space')+' to cut the tow lines.':'Fly within '+REACH+' m of the raiders to intercept.','Cut');
  }
  if (pilot.respawn) return choice(null,'Hull lost','Back at port in '+Math.ceil(pilot.respawn)+' s','Wait');
  if(operationName && !cargo && !pilot.beam && dist(pilot,world.stations[0])<235 &&
     (local.yard?.job?.starter || work.towed)){
    return choice(null,operationName,filterHint || (work.kind==='frame'?(local.yard?.job?.starter?'Fitting the refinery frame':'2 ingots → 1 frame'):
      work.input==='ferrite'?'Ferrite → 2 ingots → 1 frame':work.input==='copper'?'Copper → 2 windings':'Silica → 2 wafers'),'Mine');
  }
  if(cruising() && !realm.rigFlown && !cargo && !pilot.beam && realm.stars[realm.location].rigId && dock(realm).rig){
    const rig=dock(realm);
    return choice(rig,'Refinery online',inReach(pilot,rig)?(touch.matches?'Tap Dock to take command':'E · Take command'):'Fly into the refinery ring','Mine');
  }
  if(cruising() && !realm.tug.tracking && !realm.tug.refitted && realm.rigFlown && !cargo && !pilot.beam && !route &&
      realm.stars[realm.location].yard?.frame && dist(pilot,world.stations[0])<INTAKE)
    return choice(null,'Build cargo racks',touch.matches?'Tap your tug · Tow faster':'B · Spend 1 frame to tow faster','Mine');
  // Do not send a pilot after a seam whose rich fraction would be vented.
  if(local?.rigId && realm.rigFlown && !cargo && !pilot.beam && (!route || route==='relay') &&
      (realm.tug.refitted || realm.tug.tracking || world.stage) && !world.line?.order){
    const needed=realm.tug.tracking?partsGuide(realm)?.mineral:guidedMine()?.mineral;
    const gate=filterOrder.indexOf(needed);
    if(gate>=0){
      const rig=dock(realm), gates=rig.rig?rig.modules?.filter(k=>k==='sorter').length:undefined;
      if(gates<=gate){
        const label=filterNames[gates].toLowerCase();
        return choice(rig,'Add the '+label+' filter',
          (inReach(pilot,rig)?touch.matches?'Dock':'E · Dock':'Return to the rig')+' · '+(touch.matches?'Build':'B')+' · Filter '+(gates+1)+' of 3','Mine');
      }
    }
  }
  if(cruising() && realm.tug.tracking && !cargo && !pilot.beam){
    const guide=partsGuide(realm);
    if(guide){
      const {part,mineral}=guide;
      if(!mineral) return choice(null,part.name+' ready',touch.matches?'Tap your tug':'B · Build on your tug','Mine');
      const seam=target(world,pilot,mineral,Infinity);
      if(!seam) return choice(null,'No local '+mineral,'Open Build to stop tracking.','Mine');
      const loose=seam.kind==='ore', close=dist(pilot,seam)<=REACH;
      return choice(seam,mineralName(seam)+' for '+part.name.toLowerCase(),
        close?(loose?'Tap '+(touch.matches?'Tow':'Space'):'Hold '+key+' to cut'):
          move+' within '+REACH+' m.',loose?'Tow':'Mine');
    }
  }
  if(cruising() && pilot.beam){
    const cutting=world.rocks.find(a=>a.id===pilot.beam);
    if(cutting) return choice(cutting,'Cutting '+mineralName(cutting).toLowerCase(),
      pilot.handling.tractor?'Hold '+key+' until the tractor catches.':'Hold '+key+' · Fit the tractor to tow.','Mine');
  }
  if(!cargo && !pilot.beam && world.line && (!route || route==='relay')){
    const l=world.line;
    if(l.order && l.target===l.order.target){
      const dest=world.stations[l.target];
      const title={assembly:'Assembling',outbound:'Shipping to',install:'Installing at'}[l.phase];
      const drone=lineShip(world);
      return choice({...drone,kind:'constructor'},title+' '+dest.name,
        Math.round(l.progress*100)+'% · '+(l.industrial?dest.name+' will supply '+l.freight:'Restoring the relay'),'Mine');
    }
    if(l.phase==='return' && l.first){
      return choice({...lineShip(world),kind:'hauler'},world.stations[l.target].name+' online',
        'First '+l.freight+' shipment inbound','Mine');
    }
    const plan=guidedMine();
    if(plan){
      const {site,mineral,recipe,ore,ready,reason}=plan;
      if(ready) return choice(null,'Build '+site.name+' mine',
        (touch.matches?'Tap Dispatch':'F · Dispatch')+' · '+recipe,'Mine');
      if(reason) return choice(null,site.name+' · '+reason,recipe+' → '+ore+' mine','Mine');
      const seam=target(world,pilot,mineral,Infinity);
      if(seam){
        const loose=seam.kind==='ore', close=dist(pilot,seam)<=REACH;
        const action=loose?(touch.matches?'Tap Tow':'Tap Space'):'Hold '+key;
        return choice(seam,mineralName(seam)+' for '+site.name,
          (close?action:touch.matches?'Fly to the marker':'A/D turn · W thrust')+' · '+recipe,loose?'Tow':'Mine');
      }
    }
  }
  if(cruising() && !cargo && contact?.kind==='rock'){
    const hint=lockHint(world,contact,pilot);
    if(hint) return choice(contact,mineralName(contact),hint,'Mine');
    if(contact.mineral!=='ferrite') return choice(contact,
      (contact.mineral==='gas'?'Skim ':pilot.beam?'Cutting ':'Mine ')+mineralName(contact),
      'Hold '+key+' to collect. Tow the load to port.','Mine');
  }
  if(cruising() && cargo?.kind==='ore' && (cargo.mineral && cargo.mineral!=='ferrite' || realm.tug.tracking || (guidedMine() && !cargo.origin)))
    return choice(world.stations[0],'Deliver '+mineralName(cargo),'Fly through the ring to unload.','Throw');
  if(world.tint) {
    const name=world.stations[0].name;
    if(cargo) return choice(world.stations[0],'Return to '+name,'Hold reverse from rest, then release inside the ring.','Throw');
    if(contact?.kind==='ore') return choice(contact,'Take '+mineralName(contact),'Tap the tool to tow.','Tow');
    const star=realm.stars[realm.location];
    const rock=contact||world.rocks.reduce((a,b)=>!a||dist(pilot,b)<dist(pilot,a)?b:a,null);
    return choice(rock,'Mine for '+star.name,contact?'Hold '+key+' to cut. Haul ore home to earn trust.':'Close to '+REACH+' m. Each delivery builds local support.','Mine');
  }
  const mail=postalRoute(world,pilot,route);
  if (mail) return postalGuide(world,pilot,mail,contact,touch.matches,MAIL_FEE);
  if (contact?.kind==='mail' && !pilot.beam)
    return choice(contact,'Take the letter',(touch.matches?'Tap Tow':'Press Space')+' to start the mail run.','Tow');
  const site=project(world,pilot,route);
  if (site) return dispatch(world,pilot,site,contact,{
    touch:touch.matches, price:orePrice(site,pilot), reach:REACH, survey:SURVEY, freight:FREIGHT_FEE
  });
  if (contact?.kind==='frame' && !cargo)
    return choice(contact,'Collect the frame',touch.matches?'Tap Tow to latch.':'Press Space to latch.','Tow');
  if (cargo)
    return choice(world.stations[0],'Tow the ore home',
      !world.delivered && dist(pilot,world.stations[0])>100 ?
        (touch.matches?'Hold Reverse from rest. Release to stop.':'Hold S from rest. Release inside Prospect to stop.') : 'Fly through Prospect’s ring.','Throw');
  if (!contact && world.stage && !pilot.fit && pilot.credits>=FIT_COST && !pilot.beam &&
      [...world.stations,...world.sites].some(s=>s.online && dist(pilot,s)<=INTAKE))
    return choice(null,'Refit available','Open your credit balance to fit a winch or shield.',contact?.kind==='rock'?'Mine':'Tow');
  const inUse = a => world.players.some(p=>p.tow === a.id) || world.npcs.some(p=>p.tow === a.id);
  if (contact?.kind === 'ore')
    return choice(contact,'Latch '+mineralName(contact),touch.matches ? 'Tap Tow to secure the ore.' : 'Press Space to secure the ore.','Tow');
  const focus = world.rocks.find(a=>a.id===pilot.beam) || contact;
  if (focus) return choice(focus,pilot.beam ? 'Cutting ferrite' : 'Fracture the asteroid',
    cruising() && !pilot.handling.tractor?'Hold '+key+' · Fit the tractor to tow.':
    cruising() && !world.delivered?'Hold '+key+' · Your tractor catches the ore.':
    'Hold '+key+' until the tether catches.','Mine');
  const nearest = world.rocks.filter(a=>!a.flight && !inUse(a)).reduce(
    (a,b) => !a || dist(b,pilot)<dist(a,pilot) ? b : a,null);
  return choice(nearest,'Find ferrite',move+' within '+REACH+' m of a rock.','Mine');
}
function hud(now,guide) {
  const f=field(), ship=helm();
  document.body.classList.toggle('commanding',!!f);
  document.body.classList.toggle('quiet',cruising() && !guide.radio && !route && !voyage());
  document.body.classList.toggle('relay',!!(world.stage || world.line?.order) && !f && !world.tint);
  document.body.classList.toggle('damaged',pilot.hull<100 || pilot.signal<.95);
  document.body.classList.toggle('working',!!(f?.cargo||f?.core||f?.convoy));
  $('hatches').hidden=!cruising() || !!voyage() || !!transfer;
  $('undock').hidden=!f;
  $('buildShip').hidden=!canRefit();
  const mine=canDispatch();
  $('dispatchMine').hidden=!mine;
  if(mine) text('mineName','Dispatch · '+mine.site.name);
  if(cruising() && !voyage()){
    const b=dock(realm);
    $('latch').hidden=!!b.building;
    const label=seeking?'Cancel':inReach(ship,b)?'↓ Dock':'↓ Target';
    const job=b.building?projectView(realm):null;
    const build=job && (job.progress>0||job.need?job.label:'Build · '+job.name);
    text('bayLabel',build||label+' · '+rank(b.level));
    text('surfaceClass',f?rank(f.level-1):'');
    $('latch').classList.toggle('moored',!b.building && inReach(ship,b));
    $('latch').setAttribute('aria-pressed',String(seeking));
  }
  const station = world.stations[world.stage+1];
  $('starsButton').hidden=crew || shortFlight;
  const first = world.npcs[0]?.distress;
  const site=project(world,pilot,route);
  const here=cruising()?realm.stars[realm.location]:null;
  const house=here && realm.empires[here.owner];
  const radio = guide.radio || (world.tint ? {name:here.captain.toUpperCase(),frequency:here.name.toUpperCase()+' · '+house.symbol,
    quote:here.rumour||house.name+' · '+house.trust+' trust · '+here.renown+' favours'} : null) || (site ? broadcast(world,pilot,site) : {
    name:first ? 'GULL-7' : 'PROSPECT',
    frequency:first ? 'DISTRESS' : world.line?.industrial && station ? station.name.toUpperCase()+' MINE' : station ? station.name.toUpperCase()+'   '+world.stock+'/'+world.need : 'ALL LINKS LIVE',
    quote:first ? '“My engines are fine. I can’t hear home.”' : '“Get the drill running. We’ll bring the ore home.”'
  });
  const last=world.post.at(-1);
  if (f && !voyage()) {
    radio.name=f.ship.name.toUpperCase();
    radio.frequency=rank(f.level).toUpperCase()+' CAPTAIN';
    radio.quote=f.mission==='freight'?(f.cargo?f.cargo+(f.refined?' refined ':' ')+(f.mineral||'ferrite'):'Empty hold')+
      ' · '+f.ship.loaded+' '+passengers(f.level)+' · '+f.runs+(f.runs===1?' delivery':' deliveries'):
      f.mission==='recovery'?(f.core?'Core aboard · '+f.core:f.runs+(f.runs===1?' core delivered':' cores delivered')):
      f.ship.loaded+' '+passengers(f.level)+' · '+f.runs+(f.runs===1?' convoy saved':' convoys saved');
    const job=projectView(realm);
    const cargo=convoy(realm);
    if(cargo && f.mission==='patrol'){
      radio.quote=cargo.captain+' · '+cargo.from+' → '+cargo.to+' · '+cargo.cargo+' '+cargo.mineral+' · '+Math.ceil((WATCH-realm.clock%WATCH)/60)+'s';
    }
    if(!cargo || f.mission!=='patrol'){
      const inbound=realm.routes?.find(r=>r.to===realm.location && r.cargo && r.mineral===job.need);
      if(job.need) radio.quote+=' · Need '+job.need+(inbound?' · '+inbound.captain+' inbound':'');
      else if(here.yard?.job) radio.quote+=' · '+(job.requires||job.label);
      else radio.quote+=' · X for yard';
    }
  } else if (!voyage() && last && world.tick-last.tick < 420) {
    radio.name=world.post.length%2?'GULL-7':'FINCH';
    radio.frequency='LOGBOOK · '+world.post.length+' / '+MAIL_LEGS;
    radio.quote='“'+letters[world.post.length-1].body+'”';
  }
  text('sender',radio.name); text('frequency',radio.frequency); text('quote',radio.quote);
  text('objective',guide.title);
  text('hint',!f && express(world,pilot)?'Express lane · '+guide.hint:guide.hint);
  const speed=Math.hypot(ship.vx,ship.vy);
  const engine=ship.anchored?'MOORED':ship.reverse?'REV':ship.braking?(speed>0?'BRAKE':'HOLD'):ship.boost?'BOOST':
    ship.thrust?'THRUST':speed>0?'DRIFT':ship.turn?'TURN':'IDLE';
  text('speed',aboard()?voyage().loaded+' '+passengers(voyage().level):Math.round(speed)+' m/s');
  text('drive',aboard()?voyage().phase.toUpperCase():engine);
  text('helmVerb',aboard()?'Aim':'Turn');
  document.body.classList.toggle('clamped',!!aboard());
  text('stop',ship.reverse || (!ship.braking && speed===0) ? 'Reverse' : 'Brake');
  text('verb',guide.verb);
  text('tool',guide.verb);
  text('progress',guide.radio ? world.post.length+' / '+MAIL_LEGS : site?.discovered ? site.built+' / 3' : world.stage+' / 3');
  const line=world.line;
  let freight='RELAY CHAIN';
  if(line?.industrial){
    freight=line.phase==='return'?line.freight.toUpperCase()+' INBOUND':
      line.phase==='outbound'?'→ '+world.stations[line.target].name.toUpperCase():
      line.phase==='assembly'?'ASSEMBLY':line.phase==='install'?'INSTALLING':'MINES ONLINE';
  }
  text('routeLabel',guide.radio ? 'CORRIDOR POST' : site?.discovered ? site.name.toUpperCase() : freight);
  text('credits',pilot.credits);
  const available = world.stage && !pilot.fit && pilot.credits>=FIT_COST &&
    [...world.stations,...world.sites].some(s=>s.online && dist(pilot,s)<=INTAKE);
  $('fitting').classList.toggle('available',Boolean(available));
  for (const [key,value] of [['hp',pilot.hull],['link',pilot.signal*100]]) {
    const amount = Math.round(value)+'%';
    text(key,amount);
    $(key+'Bar').style.setProperty('--value',amount);
    $(key+'Bar').style.setProperty('--tone',value < 30 ? red : mint);
  }
  const warning = f?null:hazard(world,pilot);
  text('transmission',!ready ? 'Link interrupted · synchronising' : warning?.lethal ?
    'EVADE  /  LETHAL IMPACT' : f?.warning && f.ship.anchored ?
    f.warning+(touch.matches?' · Thrust clear':' · W to thrust clear') : now < until ? notice :
    here?.lastSort && realm.clock-here.lastSort.at<150 ? here.lastSort.message : '');
  if(!f && !world.tint && !voyage()){
    if(world.stage || world.line?.order || guide.radio || route || !cruising()) chart($('chart'),false);
  }
  else { text('routeLabel','STAR MAP'); text('progress','W'+realm.turn); }
  document.body.classList.toggle('passenger',!!voyage());
  if(f && !voyage()){
    text('routeLabel','STAR MAP');
    text('progress',f.ship.loaded+' / '+f.ship.capacity);
  } else if(here?.yard?.job && !voyage()) {
    const y=yardView(realm);
    text('routeLabel','ORBITAL YARD');
    text('progress',Math.floor(y.progress*100)+'%');
    if(!guide.radio) {
      text('sender',here.name.toUpperCase());
      text('frequency',y.stage.toUpperCase());
      text('quote',y.lines[0]+' · Next shift in '+Math.ceil((WATCH-realm.clock%WATCH)/60)+'s');
    }
  }
  if(f) text('sectorName',here.name.toUpperCase()+' · '+rank(f.level).toUpperCase());
  else if(here) text('sectorName',here.name.toUpperCase()+' · '+realm.empires[realm.faction].symbol+' '+(realm.leader?'COMMAND':'W'+realm.turn));
  else text('sectorName','BROKEN CORRIDOR');
  if (panel.open) { chart($('largeChart'),true); equipment(); stations(); }
}
function chart(canvas,big) {
  const g = canvas.getContext('2d'), width = canvas.width, height = canvas.height;
  // Use a common (undistorted) scale for signal circles and routes.
  const scale = Math.min(width/3990,height/2420);
  const x = p=>width*.48 + (p.x-1230)*scale, y = p=>height*.5 + (p.y+150)*scale;
  g.clearRect(0,0,width,height);
  function disc(obj,r,fill) {
    g.beginPath(); g.arc(x(obj),y(obj),r,0,Math.PI*2); g.fillStyle=fill; g.fill();
  }
  function lane(a,b,color,dashed) {
    g.setLineDash(dashed?[7,7]:[]);
    g.strokeStyle=color; g.lineWidth=big?3:2;
    g.beginPath();g.moveTo(x(a),y(a));g.lineTo(x(b),y(b));g.stroke();
    g.setLineDash([]);
  }
  function label(o,value,color,offset) {
    if (!big) return;
    g.font='bold 25px monospace'; g.textAlign='center';g.fillStyle=color;
    g.fillText(value,x(o),y(o)+offset);
  }
  for (const s of [...world.stations,...world.sites]) {
    if (!s.online && !s.built) continue;
    disc(s,s.range*scale,'#6fffd50d');
    g.strokeStyle='#92ebd326'; g.lineWidth=1; g.stroke();
  }
  if (world.sites.every(s=>s.online)) {
    const [a,b]=world.sites, t=world.post.length/MAIL_LEGS;
    lane(a,b,'#ff90ac77',true);
    if (t) lane(a,{x:a.x+(b.x-a.x)*t,y:a.y+(b.y-a.y)*t},'#ff90ac',false);
  }
  for (const a of world.rocks) disc(a,['frame','mail'].includes(a.kind) ? 8 : Math.max(1,a.r*scale*.44),
    a.origin || a.kind==='mail'?'#ff90ac':a.mineral?mineralColor(a):a.kind === 'rock' ? '#8fa2b04d' : a.kind==='frame' ? '#d1b6ff' : gold);
  for (const [i,s] of world.stations.entries()) {
    if (i) lane(world.stations[i-1],s,s.online ? mint : '#718597',!s.online);
    const color = s.online ? mint : i===world.stage+1 ? gold : '#92a2b4';
    disc(s,big?13:8,color);disc(s,big?8:5,'#081525');
    label(s,s.name.split(' ')[0].toUpperCase(),color,i===1 || i===3 ? -30 : 47);
  }
  const job=postalRoute(world,pilot,route);
  const selected=job ? (job.carrier?job.to:job.from) : project(world,pilot,route);
  for (const s of world.sites) {
    const parent=world.stations[s.parent];
    if (!parent.online) continue;
    const color = s.online ? mint : s.discovered ? '#d1b6ff' : gold;
    lane(parent,s,color,!s.built);
    if (s===selected) {
      disc(s,big?24:12,'#ffffff15');
      g.strokeStyle=color; g.lineWidth=1.5; g.stroke();
    }
    disc(s,big?11:6,color);
    label(s,s.discovered ? s.name.toUpperCase() : 'ECHO',color,s.y<0 ? -30 : 46);
  }
  const drone=lineShip(world);
  if(drone){
    const l=world.line, tone=l.phase==='return'?mineralColor({mineral:l.freight}):gold;
    disc(drone,big?12:8,'#061224');
    disc(drone,big?9:6,tone);
  }
  for (const p of [...world.npcs,...world.players]) {
    if (p !== pilot) disc(p,big?7:4,p.distress?red:'#93bcde');
  }
  g.save();
  g.translate(clamp(x(pilot),9,width-9),clamp(y(pilot),9,height-9));
  g.rotate(pilot.angle);g.fillStyle='#fff';
  const r = big?17:10;
  g.beginPath();g.moveTo(r,0);g.lineTo(-r,r*.7);g.lineTo(-r,-r*.7);g.fill();g.restore();
  const unit=world.line?.industrial?' mine':' relay';
  if (big) text('log',world.stage+unit+(world.stage===1?'':'s')+' online · '+world.delivered+
    (world.delivered===1 ? ' load' : ' loads')+' refined · '+pilot.credits+' CR');
}
function cues(goal,view,pilot=helm()) {
  const {width:w,height:h,zoom:z} = view;
  const x = a=>w/2+(a.x-view.x)*z, y = a=>h/2+(a.y-view.y)*z;
  ctx.save();
  ctx.shadowBlur=5;ctx.shadowColor='#01050a';
  ctx.font = 'bold 11px ui-monospace, monospace';
  ctx.textAlign='center';
  if (goal) {
    // Clip the ray from the ship, not the centre of the moving viewport.
    const px=x(pilot), py=y(pilot), dx=x(goal)-px, dy=y(goal)-py;
    const angle = Math.atan2(dy,dx);
    const ring=field() || goal.kind==='dock'?Math.min(44,goal.r*z):goal.r*z;
    const margin = Math.min(w*0.21,ring+20);
    const top = Math.min(h*0.24,116);
    const bottom = touch.matches ? Math.min(h*0.3,180) : top;
    let bounds = Math.max(1,Math.abs(dx)/Math.max(30,(dx>0?w-px:px)-margin),
      Math.abs(dy)/Math.max(30,dy>0?h-py-bottom:py-top));
    // Keep the pointer on the ship-to-goal line, clear of both HUD corners.
    for (const box of [radioEdge,chartEdge]) {
      if (!box.width || box.top<h/2) continue;
      const gx=px+dx/bounds, gy=py+dy/bounds;
      if (gx<box.left-32 || gx>box.right+32 || gy<box.top-35) continue;
      if (dy>0 && py<box.top-60) bounds=Math.max(bounds,dy/(box.top-40-py));
      else if (dx>0 && px<box.left-50) bounds=Math.max(bounds,dx/(box.left-34-px));
      else if (dx<0 && px>box.right+50) bounds=Math.max(bounds,-dx/(px-box.right-34));
    }
    const xx = px+dx/bounds, yy = py+dy/bounds;
    const r = ring+10, color = goal.kind==='raider'?red:goal.origin || goal.kind==='mail' ? '#ff90ac' : goal.kind === 'rock' ? gold : mint;
    ctx.strokeStyle=ctx.fillStyle=color;
    ctx.lineWidth=1.6;
    ctx.save(); ctx.translate(xx,yy);
    if (bounds>1) {
      ctx.rotate(angle);
      ctx.beginPath();ctx.moveTo(-6,-7);ctx.lineTo(6,0);ctx.lineTo(-6,7);ctx.stroke();
      ctx.rotate(-angle);
      ctx.fillText(Math.round(dist(pilot,goal))+' m',0,24);
    } else {
      for (let i=0;i<4;i++) {
        ctx.beginPath();ctx.moveTo(-r+11,-r);ctx.lineTo(-r,-r);ctx.lineTo(-r,-r+11);ctx.stroke();
        ctx.rotate(Math.PI/2);
      }
      const label = goal.kind==='dock'?rank(goal.level).toUpperCase()+' BAY':field() && goal.name?goal.name.toUpperCase():goal.kind==='raider'?'BLACKWAKE':goal===voyage()?'BERTH':goal.owner && goal.parent ? (goal.discovered ? goal.name.toUpperCase() : 'ECHO') :
        goal.origin ? 'EXPRESS' : goal.kind==='mail' ? 'MAIL' : goal.kind==='frame' ? 'FRAME' : goal.kind === 'rock' ? mineralName(goal).toUpperCase() : goal.kind==='constructor'?'BUILDER':goal.kind==='hauler'?'FREIGHT': goal.kind === 'ore' ? mineralName(goal).toUpperCase() : 'INTAKE';
      ctx.fillText(label+'  '+Math.round(dist(goal,pilot))+' m',0,-r-10);
      if (pilot.beam && pilot.beam===goal.id) {
        ctx.fillStyle='#314356';ctx.fillRect(-r,r+9,r*2,4);
        ctx.fillStyle=gold;ctx.fillRect(-r,r+9,r*2*(1-goal.hp/goal.maxHp),4);
      }
    }
    ctx.restore();
  }
  // The small winged circle follows velocity even while the nose turns.
  const speed=Math.hypot(pilot.vx,pilot.vy);
  if (speed>12 && !pilot.respawn) {
    const offset=pilot.r*z+17+Math.min(speed*0.19,66);
    ctx.save();
    ctx.translate(x(pilot)+pilot.vx/speed*offset,y(pilot)+pilot.vy/speed*offset);
    ctx.globalAlpha=Math.min(0.92,(speed-12)/45);
    ctx.strokeStyle=pilot.braking ? gold : mint;
    ctx.lineWidth=1.6;
    ctx.beginPath(); ctx.arc(0,0,4,0,Math.PI*2);
    ctx.moveTo(-10,0); ctx.lineTo(-4,0); ctx.moveTo(4,0); ctx.lineTo(10,0);
    ctx.moveTo(0,-4); ctx.lineTo(0,-8); ctx.stroke();
    ctx.restore();
  }
  const warning = field()?null:hazard(world,pilot);
  if (warning) {
    ctx.lineWidth=3;ctx.strokeStyle=warning.lethal?red:gold;
    for (let i=0;i<(warning.lethal?2:1);i++) {
      ctx.beginPath();
      ctx.arc(x(pilot),y(pilot),pilot.r*z+9+warning.seconds*54+i*7,warning.angle-.62,warning.angle+.62);
      ctx.stroke();
    }
  }
  ctx.restore();
}
function slipway(g) {
  const job=g.stars[g.location].yard?.job;
  if(job) {
    const {level,capacity,progress}=hullProgress(g.stars[g.location].yard);
    return {level,capacity,progress,layout:job.layout,stage:'building',flag:job.owner,color:g.empires[job.owner].color};
  }

}

// Blend the frozen deck view through the last part of the zoom. Take
// just one frame per transfer, then release it with the transfer state.
function captureDeck(){
  const deck=document.createElement('canvas');
  deck.width=ctx.canvas.width;
  deck.height=ctx.canvas.height;
  deck.getContext('2d').drawImage(ctx.canvas,0,0);
  transfer.deck=deck;
}

// Track the actual incoming craft into the bay. Both scenes use the same
// hull silhouette at the handover. Reverse the camera path on undocking.
function changeFrame(now,view) {
  const {outer,bay:b,out,start}=transfer;
  const elapsed=clamp((now-start)/880,0,1);
  const t=out?1-elapsed:elapsed;
  if(elapsed>=1){ transfer=null; camera.reset=true; return false; }
  const u=t*t*(3-2*t), p=outer?.ship??pilot;
  const child={...p,x:p.x+(b.x-p.x)*Math.min(1,u*2),y:p.y+(b.y-p.y)*Math.min(1,u*2),
    angle:p.angle*(1-u),thrust:false,boost:false};
  const zoom=outer?capitalZoom(view):tugZoom(view);
  const end=capitalZoom(view)*(b.level===1?200/544:224/850);
  const scene={...view,field:outer?{...outer,ship:child}:null,dock:b,
    x:p.x+(b.x-p.x)*u,y:p.y+(b.y-p.y)*u,zoom:zoom*(1-u)+end*u};
  // The smaller craft sinks into the bay. Anchored hex outlines recede
  // through the same perspective in reverse when the pilot undocks.
  const blend=clamp((t-.58)/.42,0,1);
  if(blend && !transfer.deck){
    const ship=helm();
    paint(ctx,world,pilot,{...view,x:ship.x,y:ship.y,zoom:capitalZoom(view)},now/1000);
    captureDeck();
  }
  paint(ctx,world,child,scene,now/1000);
  if(blend){
    ctx.save();
    ctx.globalAlpha=blend*blend*(3-2*blend);
    ctx.drawImage(transfer.deck,0,0,view.width,view.height);
    ctx.restore();
  }
  ctx.save();
  ctx.translate(view.width/2+(b.x-scene.x)*scene.zoom,view.height/2+(b.y-scene.y)*scene.zoom);
  ctx.strokeStyle=out?'#ffc274':'#91ffdf';
  ctx.lineWidth=1.5;
  for(let i=0;i<3;i++){
    const phase=(u+i*.27)%1;
    const r=24+phase**2*Math.min(view.width,view.height)*.52;
    ctx.globalAlpha=Math.sin(t*Math.PI)*Math.sin(phase*Math.PI)*.45;
    ctx.beginPath();
    for(let k=0;k<6;k++) ctx.lineTo(r*Math.sin(k*Math.PI/3),r*Math.cos(k*Math.PI/3));
    ctx.closePath();
    ctx.stroke();
  }
  ctx.restore();
  return true;
}
const capitalZoom=({width:w,height:h})=>clamp(Math.min(w/1560,h/910),.4,1.4);
const tugZoom=({width:w,height:h})=>Math.max(.6,w<660?Math.min(w/430,h/500):Math.min(2.55,w/700,h/462));
function frame(now) {
  if(starMap.open) {frameTime=now;requestAnimationFrame(frame);return;}
  const elapsed = clamp((now-frameTime)/1000,0,.1);
  frameTime = now;
  if(!refit) accumulator += elapsed;
  while (accumulator >= DT) { tick(); accumulator-=DT; }
  const {width:w,height:h} = camera;
  const f=field(), ship=helm();
  const base = f?capitalZoom(camera):tugZoom(camera);
  const subject=pilot.beam && world.rocks.find(a=>a.id===pilot.beam);
  const close=subject && dist(pilot,subject)<150 && Math.hypot(pilot.vx,pilot.vy)<42;
  const v=voyage();
  const locked=aboard();
  const berth=v && (locked || !f && dist(pilot,v)<510);
  const zoomOut=berth?(locked?1:clamp(1-(dist(pilot,v)-245)/265,0,1)):0;
  const bay=cruising() && !realm.address && !realm.location && !f && !v && realm.tug.bay;
  const centre={x:192,y:0};
  const inBay=bay?clamp(1-dist(pilot,centre)/125,0,1):0;
  const bayZoom=Math.min(w/318,h/262);
  const flightZoom=base+inBay*(Math.max(base,bayZoom*.76)-base);
  const zoom=flightZoom*(close?(inBay?1.08:1.31):1)*(1-zoomOut)+Math.min(w/2190,h/1360)*zoomOut;
  camera.zoom = camera.reset ? zoom : camera.zoom + (zoom-camera.zoom)*(1-Math.exp(-elapsed*4));
  if(!refit) follow(camera,ship,elapsed,touch.matches);
  const view = {...camera};
  if(cruising()){
    view.star=realm.stars[realm.location];
    if(view.star.pop) view.station=stationPlan(view.star);
    view.flow=view.star.flow;
    view.region=district(realm);
    if(f && !v){
      const s=view.star, y=s.yard, need=y?.job?shortage(realm,s):'';
      view.region.industry={active:!!y?.job||!!s.feeder,stage:need?'Needs '+need:s.blocked||'',
        progress:y?.job?hullProgress(y).progress:0};
      if(!f.stock || starMap.open) bindDepot(f,depot(s),pickup(realm));
      setTraffic(f,convoy(realm),view.region);
    }
    view.house=realm.empires[view.star.owner];
    view.raid=raider(realm);
    view.voyage=v;
    view.seed=realm.seed;
    view.field=f;
    if(!v) {
      view.dock=dock(realm);
      if(view.dock.rig) view.station=view.dock.layout;
      if(!f) view.yard=slipway(realm);
    }
    view.clock=realm.clock;
    view.due=realm.dragon.due-realm.turn;
  }
  // Bring the working deck into frame only while watching a handoff.
  // Free flight, manual thrust and distant automated loads keep their camera.
  const watching=!reducedMotion.matches && !v && !f && !refit && !pilot.tow && !subject && !pilot.thrust &&
    (view.flow?.towed || view.star?.yard?.job?.starter && view.flow?.input) &&
    dist(pilot,world.stations[0])<130 && Math.hypot(pilot.vx,pilot.vy)<85;
  camera.watch=(camera.watch||0)+((watching?1:0)-(camera.watch||0))*(1-Math.exp(-elapsed*5));
  if(!f && !v && !refit && camera.watch>.001){
    const focus=camera.watch;
    // Leave room below the crusher for the last gate and its waste plume.
    view.x+=(-39-view.x)*focus;
    view.y+=(60-view.y)*focus;
    view.zoom+=(Math.max(view.zoom,Math.min(w/400,h/320))-view.zoom)*focus;
  }
  if(berth){
    view.x+=(v.x-view.x)*zoomOut;
    view.y+=(v.y+42-view.y)*zoomOut;
  }
  // Zoom about the midpoint of the tow, keeping the beam and the tug in frame.
  if (close) {
    const fraction=Math.max(0,1-base/view.zoom);
    view.x+=((pilot.x+subject.x)/2-view.x)*fraction;
    view.y+=((pilot.y+subject.y)/2-view.y)*fraction;
  }
  view.radio=radioEdge;
  if (impulse) {
    const t = (now-impulse.at)/310;
    if (t>=1) impulse=null;
    else {
      const d = 14*impulse.power*Math.cos(7*t)*(1-t)**2/zoom;
      view.x+=d*Math.cos(impulse.angle);view.y+=d*Math.sin(impulse.angle);
    }
  }
  if(bay) view.bay=bay;
  refit?.frame(view);
  if(reveal){
    const t=clamp((now-reveal.start)/2200,0,1);
    // Start the grab once the hoppers have emerged from behind the editor.
    const steps=Math.floor(Math.max(0,t-.38)*132);
    runBay(bay,steps-reveal.ticks);
    reveal.ticks=steps;
    const u=clamp((t-.08)/.67,0,1);
    const ease=u*u*(3-2*u);
    // Keep the mounted tool in the same place as the walls fall away.
    view.zoom*=Math.pow(bayZoom/view.zoom,ease);
    view.y+=(centre.y-view.y)*ease;
    view.exposure=clamp(t*3,0,1);
    if(t===1){
      reveal=null;
      Object.assign(camera,{...centre,zoom:bayZoom,reset:false,cruise:0});
      closeFit();
    }
  }
  if(!transfer || !changeFrame(now,view)) paint(ctx,world,pilot,view,now/1000);
  if(refit){requestAnimationFrame(frame);return;}
  const guide = guidance();
  if(!transfer && !aboard()) cues(guide.goal,view);
  if (now >= redrawAt) {
    hud(now,guide);
    sound.engine(ready && !panel.open && !document.hidden ? ship : null);
    redrawAt=now+65;
  }
  if (now >= saveAt) { save(); saveAt=now+2500; }
  requestAnimationFrame(frame);
}
size();
solo();
window.addEventListener('hashchange',()=>{ if(location.hash==='#map') plot(); });
if(location.hash==='#map') plot();
requestAnimationFrame(frame);
