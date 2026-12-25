import { rank } from './classes.mjs';
import { drawAtlas, portrait } from './atlas.mjs';
import { count } from './station.mjs';
import { openBuilder } from './shipbuilder.mjs';
import { goods, raw, parts, available, levelOf, unlock } from './materials.mjs';
import { deposits, mineralColor } from './geology.mjs';
import { cargoLimit } from './passage.mjs';
import { actions } from './society.mjs';

// A distant pin is a preview. Reservations are always for a single direct sailing.
// Break shortest-route ties by the combined risk of ambush along the way.
export function plot(g,to) {
  const open=[{ids:[g.location],risk:0}], seen=new Set();
  while(open.length) {
    open.sort((a,b)=>a.ids.length-b.ids.length || a.risk-b.risk);
    const {ids,risk}=open.shift(), last=ids.at(-1);
    if(last===to) return ids;
    if(seen.has(last)) continue;
    seen.add(last);
    for(const next of g.stars[last].links) if(!seen.has(next)) {
      const s=g.stars[next];
      const chance=s.stale || s.danger==null ? 0.5 : s.danger/100;
      open.push({ids:[...ids,next],risk:risk+(1-risk)*chance});
    }
  }
  return [];
}

const el=(tag,cls='',text='')=>{
  const e=document.createElement(tag);
  e.className=cls;
  e.textContent=text;
  return e;
};
function button(label,fn,cls='') {
  const b=el('button',cls,label);
  b.type='button';
  b.onclick=fn;
  return b;
}
function flag(f={name:'Rumour',symbol:'?',color:'#b7deff'},label=f.name) {
  const mark=el('span','pennant',f.symbol+' '+label);
  mark.style.color=f.color;
  return mark;
}
const cap=t=>el('div','bearing',t);
const note=t=>el('div','detail',t);
const words=t=>el('p','',t);
const risk=s=>s.stale?el('span','caution','Stale report'):
  s.known===1?el('span','caution',s.hint):el('span',s.danger>35?'hazard':s.danger?'caution':'clear',s.danger?s.danger+'% ambush':'Clear');
const time=n=>Math.ceil(n)+'s';

export function openMap(dialog,realm,{sailing,book,act,seed,scale,credits,offers,trade,yard,order,depth=0,next,project,routes,linked,dispatch,commitLayout,automate}) {
  const voyage=realm.voyage;
  const routeLevel=Math.max(1,depth);
  let g,home,level,ships,helm,freight,mineral,expanded='';
  const localPort=()=>realm.stars[realm.location];
  const command=()=>helm?{id:helm.id,freight,mineral}:null;
  const style=el('style','',rules);
  const mast=el('div','mast'), rail=el('div','rail'), left=el('div','space-chart');
  const host=el('div','sky'), key=el('div','legend');
  const resume=button('Resume flight  ×',()=>dialog.close(),'resume');
  resume.dataset.resume='';
  const back=button('',()=>pick(home.id),'back');
  back.dataset.home='';
  const sizes=el('div','sizes');
  const wider=button('',()=>zoom(level+1));
  const closer=button('',()=>zoom(level-1));
  const legend=el('div','class-key');
  legend.setAttribute('aria-live','polite');
  wider.dataset.up='';
  closer.dataset.down='';
  sizes.setAttribute('role','group');
  sizes.setAttribute('aria-label','Preview routes');
  sizes.append(closer,legend,wider);
  const watch=el('span','watch','Watch '+realm.turn+' · '+time(40-(realm.clock||0)%2400/60));
  watch.title='Flight time pauses on the map.';
  const status=el('div','identity');
  mast.append(el('h2','','Star map'),back,sizes,watch,status,resume);
  const guide=el('div','caption','Dotted lanes need a survey. Dashes mark patrol gaps. Solid lanes have escorts.');
  left.append(host,key,guide);
  const report=el('div','report');
  report.setAttribute('role','status');
  dialog.replaceChildren(style,mast,left,rail);
  dialog.showModal();
  function zoom(next) {
    if(next<1 || (voyage && next!==(voyage.level||1))) return;
    level=next;
    ships=(realm.ships||[]).filter(ship=>ship.level===level);
    helm=ships.at(-1);
    freight=false;
    refresh();
    back.textContent='▷ '+home.name;
    back.title='Locate '+home.name;
    closer.textContent='↑ '+rank(level-1);
    wider.textContent=rank(level+1)+' ↓';
    closer.title=level===1?'Tugs stay inside the system':'Preview '+rank(level-1)+' routes';
    wider.title='Preview '+rank(level+1)+' routes';
    wider.disabled=!!voyage;
    closer.disabled=!!voyage || level===1;
    legend.dataset.level=String(level);
    host.classList.toggle('wide',level>1);
    legend.replaceChildren(el('b','',g.scaleName),el('div','',g.areaName));
    key.replaceChildren(...g.empires.map(e=>flag(e,e.name.split(' ')[0])));
    host.replaceChildren();
    pick(home.id);
  }
  function refresh() {
    g=scale(level);
    home=g.stars[g.location];
  }
  function manifest(route) {
    return route.name+' · '+route.loaded+' / '+route.capacity+' '+g.passengerName;
  }
  function pick(selected,feedback='',freightOrder=false) {
    if(feedback) refresh();
    const s=g.stars[selected], local=selected===home.id, e=g.empires[s.owner];
    const path=plot(g,selected);
    const shipments=level===1?(realm.routes||[]).filter(r=>r.cargo):[];
    drawAtlas(host,g,selected,path,pick,shipments);
    guide.textContent=shipments.length?'Freighters show direction. Mint carries freight. Red signals trouble.':'Dotted lanes need a survey. Dashes mark patrol gaps. Solid lanes have escorts.';
    const f=realm.empires[realm.faction];
    status.replaceChildren(flag(f,(realm.leader?'Command · ':'')+f.name),note('Trust '+f.trust));
    const title=el('div','port');
    const titleText=el('div');
    const position=local?(level===1?'Your port':'Your '+s.type.toLowerCase()):path.length===2?'Direct lane':(path.length-1)+' jumps';
    titleText.append(flag(e),el('h2','',s.name),note(position+' · '+(level===1?(s.known===2?s.type:'Unsurveyed'):g.areaName)));
    title.append(titleText,portrait(s));
    const detail=el('div','lane-state');
    const protection=s.escort?'Escort · '+s.escort+' watches':s.truce?'Truce · '+s.truce+' watches':
      s.patrol?'Patrol × '+s.patrol:'No patrol';
    if(s.known===2) detail.append(note(protection));
    detail.append(risk(s));
    rail.replaceChildren(title,detail);
    if(!voyage && ((local && level===routeLevel) || (level===1 && s.known===2))){
      const geology=el('div','geology');
      for(const mineral of deposits(local && level===routeLevel?localPort():s)){
        const locked=unlock(mineral)>1 && unlock(mineral)>levelOf(realm);
        const tag=el('span','',mineral+(locked?(mineral==='gas'?' · Warship':' · Citadel'):''));
        tag.style.color=mineralColor({mineral});
        geology.append(tag);
      }
      rail.append(geology);
    }
    if(s.specialty) detail.prepend(note(s.specialty));
    if(!local) {
      const age=s.age===0?'This watch':s.age===1?'1 watch ago':s.age+' watches ago';
      rail.append(note(s.source+' · '+age));
      if(s.known===2) rail.append(note(s.ships+' ships · '+s.stock+' supplies'+(s.relic?' · Relic':'')+
        (s.stale?' · Last risk '+s.danger+'%':'')));
    }
    for(const f of g.fleets.filter(f=>f.to===selected)) {
      rail.append(el('div',f.kind==='raid'?'hazard':'caution',
        g.empires[f.owner].name+' '+f.kind+' from '+g.stars[f.from].name+' next watch.'));
    }
    if(!voyage && local && level===routeLevel){
      const job=project();
      rail.append(cap('Build '+job.label),note(job.hint));
      if(job.level===2 && !localPort().feeder && localPort().mine?.ferrite>=2 &&
        localPort().mine.copper && localPort().mine.silica)
        rail.append(el('div','clear','Mine depot · Enough ore for an automatic shuttle.'));
      if(job.requires && job.requires!==job.hint) rail.append(el('div','caution',job.requires));
      if(job.line && !job.line.includes(job.requires || '—')) rail.append(note(job.line));
      if(depth+1<job.level && !job.hint.startsWith('Dock into')) rail.append(note('E · Dock into '+next+' to take command.'));
      if(depth) rail.append(note('Q · Undock to pilot your '+rank(depth-1)+'.'));
      rail.append(shipyard());
    }
    if(!voyage && local && level===routeLevel && realm.ships?.length) rail.append(lines());
    if(!voyage && level===routeLevel && ships.length) rail.append(bridge(selected));
    if(voyage) {
      const waiting=voyage.phase==='waiting';
      rail.append(cap((waiting?'Reserved':'In transit')+' · '+g.stars[voyage.to].name),note(manifest(voyage)));
      if(waiting) {
        rail.append(words(voyage.owned?'Dock within 245 m. Hold Space to launch on your signal.':'Hold Space or Board within 245 m of the port. Missed berths roll over.'),button('Cancel reservation',()=>book(null,level)));
      }
    } else if(level!==routeLevel) {
      rail.append(cap('Chart preview'),words(level>routeLevel?
        'Build your '+rank(depth+1)+' at the orbital yard. Press E at its bay to take command.':
        'Press Q to undock into your '+rank(depth-1)+'.'));
    } else if(local) {
      rail.append(cap('Departures · '+home.name));
      for(const id of s.links) rail.append(berth(id));
      rail.append(note(depth?'Hold Space at the exchange to depart.':helm?'Choose a lane. Hold Space within 245 m of port to launch.':'Reserve a berth, then board at the port. Timetables pause here.'));
    } else if(path.length>1) {
      const next=path[1], ferry=sailing(next,level,command());
      rail.append(cap(path.length>2?'First leg · transfer at each stop':'Next departure'));
      if(path.length>2) rail.append(words(path.map(i=>g.stars[i].name).join(' → ')));
      if(level===1) rail.append(words(manifest(ferry)));
      rail.append(berth(next),
        note('Hold Space or Board within 245 m of '+realm.stars[realm.location].name+' to embark.'));
    }
    report.textContent=feedback;
    if(freightOrder) rail.querySelector('.lines').append(report);
    else if(expanded==='redesign') rail.querySelector('.redesign').after(report);
    else if(expanded && rail.querySelector('[data-section="'+expanded+'"]')) rail.querySelector('[data-section="'+expanded+'"]').append(report);
    else rail.append(report);

    if(!voyage && level===routeLevel) {
      const orders=offers(level).filter(o=>local?o.kind==='sell':o.id===selected);
      rail.append(cap('Survey exchange · '+credits()+' CR'));
      for(const {kind,id,price} of orders) {
        const buy=kind==='buy';
        const label=buy?'Buy '+g.stars[id].name+' survey':'Sell '+g.stars[id].name+' copy';
        const b=button(label+' · '+(buy?'−':'+')+price+' CR',()=>pick(selected,trade(level,kind,id)));
        b.dataset[kind]=String(id);
        b.disabled=buy && credits()<price;
        rail.append(b);
      }
      if(local) rail.append(note('Select a tip to buy a survey. Fly the route yourself to sell a copy to another flag. Prices fall each watch.'));
      else if(orders.some(o=>o.kind==='buy')) rail.append(note('Includes patrols, ambush risk and onward lanes. You can fly on a tip for free.'));
      else if(!s.firsthand) rail.append(note(s.known===1?'Buy a survey at a neighbouring port.':'Visit to collect a survey you can sell.'));
      else if(!orders.length) rail.append(note(s.age>=6?'Too old to sell. Visit again for a new survey.':'No bid from '+g.empires[home.owner].name+'.'));
    }
    if(level>1 || !local || level!==routeLevel) {
      if(level>1) {
        rail.append(cap(g.scaleName),words('Each hangar carries 48 '+g.passengerName+'. Dock to take command. Undock to return.'));
      }
      if(!local) rail.append(button('▷  Return to '+home.name+' on map',()=>pick(home.id),'back'));
      if(!local || level!==routeLevel || voyage) {
        rail.scrollTop=0;
        return;
      }
    }
    // The marker on a sector chart is its hub. Issue orders to the real
    // underlying port, even if the pilot is currently away from the hub.
    contacts(realm.stars[realm.location]);
    if(feedback) report.scrollIntoView({block:'nearest'});
    else rail.scrollTop=0;
  }
  function lines(){
    const box=el('section','lines');
    const local=realm.stars[realm.location];
    const rows=routes();
    const title=el('div','lane-state');
    const count=linked();
    title.append(el('strong','','Freight · '+local.name),el('span','',count===1?'1 port':count+' linked ports'));
    box.append(title);
    for(const {to,name,reason,route} of rows){
      if(!route && reason) continue;
      const live=route?.active;
      const order=choose('Freight to '+name,['auto',...goods.filter(k=>available(local,k)||deposits(local).includes(k)&&unlock(k)<=levelOf(realm)||parts.includes(k))],
        key=>key==='auto'?'Auto · Fill shortages':key+' · '+available(local,key)+' ready');
      const b=button(live?'Stand down':route?.cargo?'In transit':'Assign '+local.captain,
        ()=>pick(home.id,dispatch(to,order.value),true),live?'stop-line':'');
      b.dataset.route=String(to);
      b.disabled=!!reason;
      const lane=el('div','lane-state');
      lane.append(el('b','',(route?.to===local.id?'From ':'To ')+name),b);
      box.append(lane);
      if(!live && !route?.cargo) box.append(order);
      if(route){
        box.append(el('div',route.threat?'hazard':'detail',route.captain+' · '+route.status),
          note(route.delivered+' delivered · '+route.lost+' lost'));
        if(route.threat && route.attack?.scheduled){
          const target=realm.stars[route.attack.target], nest=realm.stars[route.attack.base];
          if(target.cores && !nest.paid) box.append(el('div','hazard',target.name+' core at risk · '+nest.name+' owes the dragon.'));
        }
      } else box.append(note('1 lot per watch · Local production earns 2 CR'));
    }
    const blocked=rows.filter(row=>!row.route && row.reason);
    if(blocked.length && !rows.some(row=>row.route?.active)) {
      const tip=blocked.find(row=>row.reason.startsWith('Fly to'))||blocked[0];
      if(blocked.length===rows.length) box.append(note(tip.reason+'.'+(depth>1?' Undock to your carrier for star travel.':'')));
    }
    if(rows.some(row=>row.route?.cargo)) box.append(note('Escort by warship · '+time(40-realm.clock%2400/60)+' to arrival · Map paused'));
    return box;
  }
  function contacts(s) {
    const e=realm.empires[s.owner], f=realm.empires[realm.faction];
    if(!voyage) {
      const options=actions(realm,s.id);
      if(options.length) {
        rail.append(cap(s.name+' · '+s.captain));
        const controls=el('div','orders-here');
        for(const {kind,label,reason} of options) {
          const b=button(label,()=>pick(home.id,act(kind)));
          b.dataset.action=kind;
          b.disabled=!!reason;
          if(reason) b.append(note(reason));
          controls.append(b);
        }
        rail.append(controls);
      }
    }
    rail.append(cap(e.name+' · '+(g.leader && s.owner===g.faction?'Your command':e.leader)),
      note('Trust '+e.trust+' · Local favours '+s.renown+' · Tech '+e.tech),
      note(s.stock+' supplies · '+s.ships+' ships · '+s.pop+' people'));
    if(!g.leader) rail.append(words('Deliver ore for 2 trust plus 1 local favour. Take command at 8 trust with 2 favours at one port.'));
    if(e.tech<3) rail.append(note(['Deep mining','Modular yards','Patrol relays'][e.tech]+' · '+e.science+' / '+60*(e.tech+1)+' research'));
    if(s.rumour) rail.append(words(s.rumour));
    const d=g.dragon;
    rail.append(cap('Dragon tribute · due watch '+d.due),
      note(d.paid+' / '+d.demand+' paid · '+d.hoard+' hoarded'),
      note(s.scrap+' scrap · '+s.cores+' cores · '+s.goblins+' void goblins'),
      words('Void goblins feed on scrap. Each nest owes one core to the dragon. Blackwake raids exposed ports for payment.'));
    const local=realm.log.filter(item=>item.star===s.id || item.star===null);
    if(local.length) {
      rail.append(cap('Radio traffic'));
      for(const item of local.slice(0,3)) rail.append(words(item.text));
    }
    rail.append(note(watch.textContent+' · '+f.name+' · Trust '+f.trust));
    if(!voyage && level===1) rail.append(rechart());
  }
  function bridge(selected) {
    const box=el('div','bridge');
    const select=el('select');
    select.setAttribute('aria-label','Choose ship');
    select.dataset.command='';
    select.append(el('option','','Public passage'));
    for(const ship of ships) select.append(el('option','',ship.name+' · '+ship.capacity+' '+g.passengerName));
    select.selectedIndex=ships.indexOf(helm)+1;
    select.onchange=()=>{
      helm=ships[select.selectedIndex-1];
      freight=false;
      pick(selected);
    };
    box.append(cap('Your fleet · '+g.scaleName),select);
    if(helm) {
      const keys=goods.filter(k=>available(localPort(),k));
      if(!keys.includes(mineral)) mineral=keys[0]||'ferrite';
      const limit=cargoLimit(realm,helm,mineral);
      if(keys.length){
        const load=choose('Cargo to load',keys,k=>k+' · '+available(localPort(),k)+' ready');
        load.value=mineral;
        load.onchange=()=>{mineral=load.value;freight=false;pick(selected);};
        box.append(load);
      }
      const cargo=button(!limit?'No cargo available':(freight?'✓ ':'')+'Load '+limit+' '+mineral,()=>{
        freight=!freight;
        pick(selected);
      });
      cargo.dataset.freight='';
      cargo.disabled=!limit;
      cargo.setAttribute('aria-pressed',String(freight));
      box.append(cargo,note(level===2?'Double firepower. A lossless drop leaves a three-watch patrol.':'Local production earns 4 CR per lot. Transferred stock travels unpaid.'));
    }
    return box;
  }
  function choose(label,keys,format){
    const input=el('select');
    input.setAttribute('aria-label',label);
    for(const key of keys){
      const option=el('option','',format(key));
      option.value=key;
      input.append(option);
    }
    return input;
  }
  function section(id,label){
    const view=el('details','work');
    view.dataset.section=id;
    view.open=expanded===id;
    view.append(el('summary','',label));
    view.ontoggle=()=>{
      if(!view.isConnected) return;
      if(view.open) expanded=id;
      else if(expanded===id) expanded='';
    };
    return view;
  }
  function shipyard() {
    const y=yard();
    const box=el('section','yard');
    box.dataset.yard='';
    const head=el('div','lane-state');
    head.append(el('strong','','Orbital yard'),el('span','',y.stage));
    box.append(head);
    if(y.level) {
      const bar=el('progress');
      bar.value=y.progress;
      bar.max=1;
      bar.setAttribute('aria-label','Ship construction');
      box.append(bar);
    }
    const s=localPort();
    if(y.level) box.append(note(y.lines[0]));
    const bins=el('div','bins');
    for(const mineral of raw){
      if(unlock(mineral)>levelOf(realm) && unlock(mineral)>1 && !s.yard?.[mineral]) continue;
      const tile=el('div',mineral===y.need?'wanted':'');
      tile.style.setProperty('--mineral',mineralColor({mineral}));
      tile.append(el('b','',String(s.yard?.[mineral]||0)),el('span','',mineral));
      bins.append(tile);
    }
    box.append(bins);
    const active=realm.helms?.at(-1)?.ship;
    function redesign(label,target){
      const b=button(label,()=>openBuilder(dialog,realm,target,layout=>{
        expanded='redesign';
        pick(home.id,commitLayout(layout,target));
        expanded='';
      }),'redesign');
      b.dataset[target||'redesign']='';
      box.append(b);
    }
    if(active && realm.ships?.some(h=>h.id===active.id)) redesign('Rebuild '+active.name,null);
    if(s.pop) redesign('Design station · '+s.name,'station');
    const plans=y.orders.filter(o=>!o.starter && !o.reason && o.kind!=='cancel' && (depth || o.kind!=='warship'));
    if(plans.length){
      const custom=el('div','custom');
      const select=choose('Vessel class',plans.map(o=>o.kind),kind=>plans.find(o=>o.kind===kind).name);
      select.value=plans.find(p=>p.level===depth+1)?.kind??plans[0].kind;
      const design=button('Design ship',()=>openBuilder(dialog,realm,plans[select.selectedIndex],layout=>{
        expanded='build';
        pick(home.id,order(select.value,layout));
      }));
      design.dataset.design='';
      custom.append(select,design);
      box.append(custom);
    }
    const detail=section('build',y.level?'Parts and build order':'Quick builds · Recipes');
    detail.open=expanded==='build'||(!realm.ships?.length && !expanded);
    for(const line of y.lines.slice(y.level?2:1)) detail.append(note(line));
    if(y.level) box.append(note('Resume flight for the next shift · '+time(40-realm.clock%2400/60)));
    const controls=el('div','orders-here');
    for(const {kind,label,reason} of y.orders) {
      if(kind==='warship' && !depth && !reason) {
        controls.append(note('Dock into your carrier to commission a warship.'));
        continue;
      }
      const b=button(label,()=>{expanded='build';pick(home.id,order(kind));});
      b.dataset.build=kind;
      b.disabled=!!reason;
      if(reason) b.append(note(reason));
      controls.append(b);
    }
    detail.append(controls);
    box.append(detail);
    if(s.pop && levelOf(realm)){
      const line=section('works','Mine depot · '+(s.feeder?s.output==='off'?'Paused':s.output+' line':'Automation'));
      const stock=deposits(s).map(k=>(s.mine?.[k]||0)+' '+k).join(' · ');
      const cycles=count(s,'workshop');
      line.append(note(stock),note('Haul to the exchange by carrier. Shuttle capacity · '+cycles+(cycles===1?' lot':' lots')+' per watch.'));
      const priority=choose('Preferred mine load',['auto',...deposits(s).filter(k=>unlock(k)<=levelOf(realm))],
        key=>key==='auto'?'Load for shortages':'Prefer '+key);
      priority.value=s.pickup||'auto';
      priority.onchange=()=>run(priority.value);
      line.append(priority);
      if(s.overflow && Object.keys(s.overflow).length) line.append(note('Queued · '+Object.entries(s.overflow).map(([key,n])=>n+' '+key).join(' · ')));
      if(s.blocked && s.output!=='off') line.append(el('div','caution',s.blocked));
      const run=key=>{expanded='works';pick(home.id,automate(key));};
      if(!s.feeder){
        const install=button('Build shuttle · 1 frame, 1 motor, 1 controller',()=>run('install'));
        install.dataset.shuttle='';
        line.append(install);
        if(s.mine?.ferrite>=2 && s.mine.copper && s.mine.silica){
          const onsite=button('Build at mine · 2 ferrite, 1 copper, 1 silica',()=>run('mine'));
          onsite.dataset.onsite='';
          line.append(onsite);
        }
      } else {
        const mode=choose('Shuttle output',['yard',...parts,'off'],k=>k==='yard'?'Feed shipyard':k==='off'?'Pause': 'Make '+k+'s');
        mode.value=s.output;
        mode.onchange=()=>run(mode.value);
        line.append(mode);
      }
      box.append(line);
    }
    if(realm.ships?.some(ship=>ship.level===2) && level===1)
      box.append(button('Warship routes ↓',()=>zoom(2),'back'));
    return box;
  }
  function berth(id) {
    const s=g.stars[id], route=sailing(id,level,command());
    const b=button('',()=>book(id,level,command()),'berth');
    b.dataset.berth=String(id);
    b.disabled=!!route.reason;
    b.title=route.reason || manifest(route);
    b.append(flag(g.empires[s.owner],s.name),risk(s),el('b','',helm?'Launch':'Book · '+time(route.seconds)));
    b.append(note(manifest(route)));
    if(route.reason) b.append(note(route.reason));
    return b;
  }
  function rechart() {
    const more=el('details');
    const input=el('input');
    input.type='number';
    input.min=1; input.max=4294967295;
    input.value=g.root;
    input.setAttribute('aria-label','Galaxy seed');
    let armed=false;
    const reset=button('Replace chart',()=>{
      if(!input.reportValidity()) return;
      if(!armed) {
        armed=true;
        reset.textContent='Confirm replacement';
        return;
      }
      seed(Number(input.value));
    });
    input.required=true;
    input.oninput=()=>{armed=false;reset.textContent='Replace chart';};
    const row=el('div','seed');
    row.append(input,reset);
    more.append(el('summary','','Chart seed · '+g.root),
      words('Replacing the chart clears ships, yards, faction progress and all away ports. Your Prospect flight is kept.'),row);
    return more;
  }
  zoom(voyage?.level||routeLevel);
}

// Keep the viewing plane mounted while changing pins so the pilot's pan is retained.
const rules=`
#starmap{
  --rule:#87a9c338;--text:#b5c9db;
  --hex:polygon(50% 0,100% 25%,100% 75%,50% 100%,0 75%,0 25%);
  width:min(98vw,1540px);height:min(96dvh,1040px);max-width:100vw;max-height:100dvh;
  padding:0;overflow:hidden;background:#060e1b;border-color:#425a71;touch-action:pan-x pan-y;
  grid-template-columns:minmax(0,1fr) clamp(344px,29vw,410px);grid-template-rows:auto minmax(0,1fr);
}
#starmap[open]{display:grid}
#starmap::backdrop{background:#030711de}
#starmap button{letter-spacing:.2px}
#starmap button:focus-visible{outline:2px solid var(--ice);outline-offset:-2px}
#starmap h2{margin:0;color:#f4fbff}
#starmap .mast{
  display:flex;align-items:center;gap:clamp(8px,1.35vw,20px);grid-column:1/-1;border-bottom:1px solid var(--rule);
  padding:10px 16px;background:linear-gradient(110deg,#183246,#0b1524 60%);white-space:nowrap
}
#starmap .mast h2{font:700 15px/1 var(--mono);text-transform:uppercase;letter-spacing:2.1px}
#starmap .watch{color:var(--text)}
#starmap .sizes{display:flex;align-items:center;justify-content:center;gap:5px;margin-inline:auto;min-width:0}
#starmap .sizes button{
  padding:0 14px;color:var(--ice);font-weight:bold;min-width:0;display:block;
  text-overflow:ellipsis;overflow:hidden;background:#15364a;border:0;
  clip-path:polygon(10px 0,calc(100% - 10px) 0,100% 50%,calc(100% - 10px) 100%,10px 100%,0 50%);
}
#starmap .sizes button:is(:enabled:hover,:focus-visible){background:var(--ice);color:var(--ink)}
#starmap .class-key{text-align:center;line-height:1.4;min-width:108px}
#starmap .class-key b{letter-spacing:1px;text-transform:uppercase;text-shadow:0 0 16px #ffb8546b}
#starmap .class-key div{font-size:11px;color:var(--text)}
#starmap .class-key div,#starmap .class-key b,#starmap .mast .back{display:block;text-overflow:ellipsis;overflow:hidden;max-width:16vw}
#starmap .class-key b{color:var(--amber)}
#starmap .identity{margin-left:auto;display:flex;align-items:baseline;gap:12px}
#starmap .resume{margin-left:auto;background:#193c40;border-color:#76d9cc80;color:var(--ice);font-weight:bold}
#starmap .resume:hover{background:#285058}
#starmap .back{border-color:transparent;color:var(--ice);font-weight:bold}
#starmap .mast .back{border-color:var(--rule)}
#starmap .space-chart{display:flex;flex-direction:column;min-width:0;min-height:0;background:#040917}
#starmap .rail,#starmap .sky{overflow:auto;min-width:0;min-height:0;touch-action:pan-x pan-y;overscroll-behavior:contain;scrollbar-width:thin;scrollbar-color:#406579 #080f1c}
#starmap .sky{flex:1;display:grid;align-items:center;grid-template-columns:minmax(0,1fr)}
#starmap [data-atlas]{margin:auto;max-width:calc((min(96dvh,1040px) - 142px) / .66)}
#starmap .wide [data-atlas] button[data-star] span{letter-spacing:0;font-size:clamp(9px,1.32cqw,13px)}
#starmap .wide [data-atlas] button[data-star]:is(:focus-visible,:hover,[aria-pressed=true]) span{max-width:none;z-index:3}
#starmap .legend{display:flex;gap:6px 18px;justify-content:center;align-items:center;flex-wrap:wrap;padding:8px 10px 4px;border-top:1px solid var(--rule)}
#starmap .caption{color:var(--text);padding:4px 10px 10px;text-align:center;font-size:11px}
#starmap .rail{border-left:1px solid var(--rule);background:linear-gradient(152deg,#16334a,#0b1626 44%);padding:17px;display:flex;flex-direction:column;gap:9px}
#starmap .rail>*{flex-shrink:0}
#starmap .port,#starmap .lane-state{display:flex;align-items:center;justify-content:space-between}
#starmap .lines{display:grid;gap:7px;border:1px solid #82eacd38;background:linear-gradient(110deg,#12393688,#0b1928);padding:12px;border-radius:8px}
#starmap .lines strong{color:var(--ice);font:bold 13px var(--mono)}
#starmap .lines .lane-state{gap:6px}
#starmap .lines .lane-state span{color:var(--text);font-size:11px}
#starmap .lines button{background:#154342;color:var(--ice);min-height:33px}
#starmap .lines .stop-line{background:transparent;color:var(--amber)}
#starmap .port h2{font-size:28px;margin:3px 0 4px}
#starmap .port-globe{
  width:84px;height:84px;display:block;clip-path:var(--hex);background:radial-gradient(#19324b,#071321);
}
#starmap .pennant{font-weight:700;letter-spacing:.3px}
#starmap .bearing{font:bold 11px/1.5 var(--mono);letter-spacing:1.3px;text-transform:uppercase;color:#8fc3dc;border-top:1px solid var(--rule);padding-top:13px;margin-top:4px}
#starmap .detail{font:12px/1.5 var(--mono);color:var(--text)}
#starmap p{margin:0;font:14px/1.42 system-ui;color:#d1dfee}
#starmap .hazard{color:#ff97a6}
#starmap .caution{color:#ffc48a}
#starmap .clear{color:var(--ice)}
#starmap .berth{
  min-height:47px;display:grid;grid-template-columns:1fr auto auto;gap:3px 8px;text-align:left;
  background:#0a1626;padding:7px 9px;font-size:11px;letter-spacing:0
}
#starmap .berth .pennant{font-size:12px;letter-spacing:0}
#starmap .berth b{color:#a6ffe0;background:#17423e;border-radius:4px;padding:7px}
#starmap .berth .detail{grid-column:1/-1}
#starmap .berth:hover{background:#132d36}
#starmap .berth:hover b{background:var(--ice);color:var(--ink)}
#starmap .yard,#starmap .bridge{display:grid;gap:6px;padding:11px;border-radius:8px;border:1px solid #67caaf59;background:linear-gradient(115deg,#103039,#0b1a2c)}
#starmap .yard strong{font:700 12px var(--mono);text-transform:uppercase;color:var(--ice);letter-spacing:1px}
#starmap .yard .lane-state{color:var(--amber);font:12px var(--mono);gap:6px}
#starmap .yard progress{width:100%;accent-color:var(--ice);height:9px}
#starmap .bridge .bearing{border:0;margin:0;padding:0}
#starmap .geology{display:flex;flex-wrap:wrap;gap:6px 13px;font:600 11px var(--mono);text-transform:uppercase}
#starmap .geology span:before{content:'';display:inline-block;width:9px;height:10px;background:currentColor;clip-path:var(--hex);margin-right:4px}
#starmap .bins{display:grid;grid-template-columns:repeat(auto-fit,minmax(46px,1fr));gap:4px}
#starmap .bins div{display:grid;gap:4px;text-align:center;padding:6px 1px;background:#061728;border-radius:4px;border-top:2px solid var(--mineral)}
#starmap .bins b{font:700 17px var(--mono);color:var(--mineral)}
#starmap .bins span{font:11px var(--mono);color:#cbdfeb}
#starmap .bins .wanted{outline:1px solid var(--mineral)}
#starmap .work{border-top:1px solid #7497a744;min-width:0}
#starmap .work summary{padding:7px 0;color:var(--ice);font:bold 12px var(--mono)}
#starmap .work>button{display:block;width:100%;margin:4px 0;white-space:normal;font:12px/1.5 var(--mono);padding:8px}
#starmap .work .orders-here{margin-top:7px}
#starmap .custom{display:grid;grid-template-columns:minmax(0,1fr) auto;gap:6px}
#starmap .redesign,#starmap .custom button{background:#154342;color:var(--ice);font-weight:bold}
#starmap .redesign:hover,#starmap .custom button:hover{background:#285058}
#starmap .custom select,#starmap .work select,#starmap .lines select,#starmap .bridge select{width:100%;min-width:0;font:600 13px var(--mono);padding:8px;color:var(--ice);background:#102338;border:1px solid var(--rule);border-radius:4px}
#starmap .bridge button[aria-pressed=true]{background:var(--ice);color:#071927}
#starmap .yard .orders-here button:last-child:nth-child(odd){grid-column:1/-1}
#starmap .orders-here{display:grid;grid-template-columns:1fr 1fr;gap:6px}
#starmap .orders-here button{padding:9px 6px;display:block;line-height:1.35;font-size:12px;min-height:44px}
#starmap .orders-here button:disabled{opacity:.75}
#starmap .orders-here .detail{margin-top:3px;font-size:11px}
#starmap .report{color:var(--amber);line-height:1.42}
#starmap .report:empty{display:none}
#starmap summary{cursor:pointer;color:var(--text);padding:12px 0}
#starmap .seed{display:flex;gap:7px;margin:10px 0}
@media(max-width:1220px){
  #starmap .identity .detail{display:none}
}
@media(max-width:1090px){
  #starmap .identity{display:none}
}
@media(max-width:945px){
  #starmap .watch{display:none}
  #starmap .mast{padding-inline:9px}
  #starmap .mast button{padding-inline:9px;font-size:11px}
}
@media(max-width:760px){
  #starmap{width:100vw;height:100dvh;border:0;border-radius:0;grid-template-columns:100%;grid-template-rows:auto min(38dvh,430px) minmax(0,1fr)}
  #starmap .mast{padding:6px 10px;gap:6px 8px;justify-content:space-between;flex-wrap:wrap}
  #starmap .mast h2{font-size:12px;letter-spacing:1px}
  #starmap .mast .back{margin-right:auto;max-width:30vw}
  #starmap .sizes{order:1;flex-basis:100%;justify-content:space-between}
  #starmap .sizes button{padding-inline:12px;max-width:30vw}
  #starmap .class-key div,#starmap .class-key b{max-width:35vw}
  #starmap .legend{font-size:10px;gap:4px 9px;padding:7px 2px}
  #starmap .caption{display:none}
  #starmap .rail{border-top:1px solid var(--rule);border-left:0;padding:12px 14px 18px;gap:6px}
  #starmap .port-globe{width:60px;height:60px}
  #starmap .rail .port h2{font-size:22px}
  #starmap .bearing{padding-top:7px}
  #starmap .berth{min-height:44px}
}
@media(max-height:510px) and (min-width:551px){
  #starmap{width:100vw;height:100dvh;grid-template-columns:minmax(0,1fr) 310px;grid-template-rows:auto minmax(0,1fr)}
  #starmap .mast{padding:5px 8px;gap:6px}
  #starmap .identity,#starmap .caption,#starmap .mast h2{display:none}
  #starmap .mast{flex-wrap:nowrap}
  #starmap .sizes{order:0;flex:auto}
  #starmap .class-key div,#starmap .class-key b,#starmap .mast .back{max-width:21vw}
}
`;
