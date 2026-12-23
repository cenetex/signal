// Tracks a destination, never commands a ship. The same guidance works for
// a human hauler and for a pilot meeting another tug on the way out.
const modules = ['beacon','repair dock','market'];
export const moduleName = site => modules[site.built];
export function project(w, p, route) {
  const cargo = w.rocks.find(a=>a.id===p.tow);
  if (cargo?.kind==='coil') return null;
  if (cargo?.kind==='frame') return w.sites.find(s=>s.id===cargo.siteId);
  const open = w.sites.filter(s=>w.stations[s.parent].online);
  if (route==='relay' && w.need) return null;
  return open.find(s=>s.id===route) || open.find(s=>!s.online) ||
    (w.need ? null : open.slice().sort((a,b)=>a.stock-b.stock)[0]);
}

export function dispatch(w,p,site,contact,{touch,price,reach,survey}) {
  const parent = w.stations[site.parent];
  const owner = w.npcs.find(n=>n.id===site.owner);
  const load = w.rocks.find(a=>a.id===p.tow);
  const part = moduleName(site);
  const frames = w.rocks.filter(a=>a.siteId===site.id);
  const ships = [...w.players,...w.npcs];
  const free = a=>!a.flight && !ships.some(n=>n.tow===a.id);
  const distance = a=>Math.hypot(a.x-p.x,a.y-p.y);
  const nearest = list=>list.reduce((a,b)=>!a || distance(b)<distance(a)?b:a,null);
  const tool = contact && contact.kind!=='rock' ? 'Tow':'Mine';
  const press = touch ? 'Tap Tow' : 'Press Space';
  const offer = (goal,title,hint,verb=tool)=>({goal,title,hint,verb});
  if (load?.kind==='frame')
    return offer(site,'Install the '+part,'Tow the frame through '+site.name+'’s centre.','Release');
  if (load) {
    if (site.online) return offer(site,'Supply '+site.name,'Ferrite bid · '+price+' CR per load','Throw');
    if (!site.discovered || frames.length+site.built>=3)
      return offer(w.stations[0],'Tow the ore home','Prospect still buys surplus ore.','Throw');
    return offer(parent,'Press a frame at '+parent.name,'Fly the ore through the ring.','Throw');
  }
  if (!site.discovered)
    return offer(site,'Trace the faint return','Pass within '+survey+' m of the echo to survey it.');
  if (contact?.kind==='frame') return offer(contact,'Collect the frame',press+' to hook the frame.');
  const frame = nearest(frames.filter(free));
  if (frame && !p.beam)
    return offer(frame,'Collect the frame','Approach the violet crate to hook it.');
  if (contact?.kind==='ore') return offer(contact,'Collect ferrite',press+' to secure the fragment.');
  if (site.built+frames.length===3 && !site.online && !p.beam) {
    const tug = ships.find(n=>frames.some(a=>a.id===n.tow));
    return offer(tug || site,'Meet the delivery',tug ? tug.name+' is hauling the '+part+'.' : 'Follow the last frame to '+site.name+'.');
  }
  if (contact?.kind==='rock' || p.beam) {
    const focus = w.rocks.find(a=>a.id===p.beam) || contact;
    return offer(focus,p.beam?'Cutting ferrite':'Mine for '+site.name,'Hold '+(touch?'Mine':'Space')+' until the tether catches.','Mine');
  }
  const goal = nearest(w.rocks.filter(r=>free(r) && (r.kind==='rock'||r.kind==='ore')));
  return offer(goal,site.online?'Supply '+site.name:'Ore for the '+part,
    'Close to '+reach+' m. '+(site.online?'Bid · '+price+' CR':'The press is at '+parent.name+'.'));
}

export function broadcast(w,p,site) {
  const npc = w.npcs.find(n=>n.id===site.owner);
  const trust = p.bonds?.[site.owner]?.trust ?? 0;
  const name = npc.name, gull = name==='GULL-7';
  const lines = gull ? [
    '“We could put a light here. One that stays on.”',
    '“I can hear you. Now give me somewhere to land.”',
    '“I’ve got a dock. Let’s open the shutters.”',
    '“I leave a light on for the ships coming in.”'
  ] : [
    '“The old survey keel is sound. We can build on it.”',
    '“I’ve marked the approach. We need a cradle.”',
    '“There’s room for a market on the south arm.”',
    '“I used to chart this place. Now I live here.”'
  ];
  const quote = trust<0 ? '“I remember that rock. Keep your distance.”' :
    !site.discovered ? gull ? '“There’s a second voice in the static.”' : '“Something out there is answering my ping.”' :
    site.online && !site.stock ? '“Bins are empty. I’ll pay for a tow.”' : lines[site.built];
  const status = !site.discovered ? 'ECHO' : site.online ? site.stock+' IN STOCK' : site.built+' / 3';
  return {name, quote, frequency:(site.discovered ? site.name.toUpperCase()+' · ' : '')+status};
}
