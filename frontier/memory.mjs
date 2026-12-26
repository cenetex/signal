// The transient effect stream is not a journal. Capture names and places
// while they are known. A departed pilot's work stays on the station.
const milestones = new Set(['link','rescue','discovery','fabrication','build','founded','trade','mail','death']);

function bond(pilot, owner, points, words) {
  pilot.bonds ??= {};
  const memory = pilot.bonds[owner.id] ??= { trust:0, visits:0 };
  memory.trust = Math.min(5, Math.max(-3, memory.trust + points));
  memory.words = words;
  memory.visits = (memory.visits ?? 0)+1;
}

export function remember(w, e, actor) {
  const hit = e.type === 'hit' && e.throwerId;
  if (!hit && !milestones.has(e.type)) return;
  const site = e.siteId && w.sites?.find(s=>s.id===e.siteId);
  const owner = site && w.npcs.find(n=>n.id===site.owner);
  const player = w.players.find(p=>p.id===actor.id);
  let line;
  if (hit) {
    const thrower = w.players.find(p=>p.id===e.throwerId);
    if (!thrower || !w.npcs.includes(actor)) return;
    bond(thrower,actor,-3,'I remember the rock you put through my hull.');
    line = thrower.name+' hit '+actor.name+' with thrown ore.';
  } else if (e.type === 'rescue') {
    const gull = w.npcs[0];
    if (player) bond(player,gull,2,'I heard your tug before I could see the lights.');
    line = actor.name+' brought '+gull.name+' back onto the air.';
  } else if (e.type === 'link') {
    const s = w.stations.find(s=>s.x===e.x && s.y===e.y);
    line = actor.name+' restored '+(s?.name ?? 'a relay')+'.';
  } else if (e.type === 'death') {
    line = actor.name+' lost a hull. '+e.text+'.';
  } else if (site && owner) {
    // A final installation emits both build and founded on the same tick.
    if (e.type === 'build' && site.built===3) return;
    let words, change = 1;
    if (e.type === 'discovery') {
      words = 'You found the wreck that will become '+site.name+'.';
      line = actor.name+' found a derelict at '+site.name+'.';
      site.surveyor = actor.name;
    } else if (e.type === 'fabrication') {
      words = 'Your ferrite made it into the frame press.';
      line = actor.name+' supplied a frame for '+site.name+'.';
      change = 0;
    } else if (e.type === 'build' || e.type === 'founded') {
      const part = ['beacon','repair dock','market'][site.built-1];
      site.builders ??= [];
      site.builders[site.built-1] = actor.name;
      words = ['You gave us a voice.','You made it safe to dock.','You opened our market.'][site.built-1];
      if (e.type === 'founded') {
        line = actor.id===owner.id ? owner.name+' towed in the last frame and opened '+site.name+'.'
          : actor.name+' delivered the last frame. '+owner.name+' opened '+site.name+'.';
      } else line = actor.name+' installed the '+part+' at '+site.name+'.';
    } else if (e.type === 'mail') {
      words = 'You brought the first letters across the dark.'
      line = actor.name+' carried letter '+w.post.length+' to '+site.name+'.'
      if (w.post.length===4) line += ' The express lane is open.'
    } else if (e.type === 'trade') {
      words = 'You brought ore when our bins ran dry.';
      line = actor.name+' supplied '+site.name+'.';
      // Reward relief, not every sale made to an already stocked market.
      if (site.stock !== 1) return;
    }
    if (player && words) bond(player,owner,change,words);
  }
  if (!line) return;
  w.history ??= [];
  w.chronicleVersion = (w.chronicleVersion ?? 0)+1;
  w.history.push({id:e.id,tick:e.tick,line,siteId:site?.id});
  if (w.history.length>36) w.history.shift();
}
