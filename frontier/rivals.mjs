// The settlers, archivists and raiders use the same order validator as a
// pilot. Each doctrine has a different opening and technology priority.
const studies = [
  [],
  ['drills','fusion','automation','armor','lasers','optics','carriers','archives','ascension'],
  ['optics','archives','drills','armor','ascension','fusion','lasers','automation','carriers'],
  ['armor','lasers','drills','carriers','fusion','automation','optics','archives','ascension']
]

const power = e => 10 + (e.tech.includes('lasers') ? 3 : 0) + (e.tech.includes('carriers') ? 3 : 0)
const best = (items, score) => items.map(item=>({item,value:score(item)}))
  .sort((a,b)=>b.value-a.value).map(entry=>entry.item)

export function plan(g,i,act,random) {
  const e = g.empires[i], relations = g.relations[i]
  const owns = s => s.owner===i
  const nearby = s => s.links.map(id=>g.stars[id])
  const colonies = g.stars.filter(owns)
  if (!colonies.length) return
  const frontier = () => g.stars.filter(s=>e.known[s.id] && !owns(s) && nearby(s).some(owns))

  // Save points for the next tier. An inexpensive detour every turn
  // would prevent anyone from finishing a branch.
  for (const key of studies[i]) {
    if (!e.tech.includes(key) && act({type:'research',key})) break
  }

  const edge = frontier()
  const free = s => s.owner<0
  const contacts = edge.filter(s=>e.known[s.id]===1)
  for (const s of best(contacts,s=>Number(free(s))+random())) {
    if (!e.tech.includes('optics') && e.credits<17 && edge.some(t=>free(t) && e.known[t.id]===2)) break
    act({type:'survey',id:s.id})
  }
  const value = s => s.ore*(i===1?3:1) + s.food + s.science*(i===2?3:1) +
    (s.relic ? i===2 ? 18 : 9 : 0) + s.links.length*(i===3?2:1) + random()
  const open = best(edge.filter(s=>free(s) && e.known[s.id]===2),value)
  const atWar = s => e.known[s.id] && s.owner>=0 && !owns(s) && relations[s.owner].status==='war'
  const embattled = edge.some(atWar)
  const ready = e.ready ?? 1
  for (const s of open) {
    if (g.turn<ready || (embattled && e.metal<30)) break
    if (!act({type:'colonize',id:s.id})) {
      colonies.push(s)
      break
    }
  }

  // Only neighbours on the empire's own chart influence foreign policy.
  const borders = frontier().filter(s=>s.owner>=0)
  const rivals = [...new Set(borders.map(s=>s.owner))]
  const size = id => g.stars.filter(s=>e.known[s.id] && s.owner===id).length
  const wars = () => relations.filter(r=>r?.status==='war').length
  const pressure = id => size(id)*2 + borders.filter(s=>s.owner===id).length - relations[id].trust/30
  // A buffer colony may have cut off the old front. Release the war
  // commitment when neither side still has an invading fleet in transit.
  for (const [id,r] of relations.entries()) {
    if (r?.status!=='war' || rivals.includes(id)) continue
    const crossing = g.fleets.some(f=>(f.owner===i && g.stars[f.to].owner===id) ||
      (f.owner===id && owns(g.stars[f.to])))
    if (!crossing) act({type:'peace',id})
  }
  for (const id of best(rivals,pressure)) {
    const r = relations[id]
    if (r.status==='war') {
      if (wars()>1 || colonies.length*2<size(id)) act({type:'peace',id})
      continue
    }
    if (r.status==='alliance') continue
    const threatened = size(id)>=8 || borders.some(s=>s.owner===id && e.known[s.id]===2 && s.relic && i===2)
    const aggressive = i===3 || threatened || (i===1 && !open.length && g.turn>=18)
    if (aggressive && !wars() && g.turn>=Math.max(r.until||0,id===0 ? 11 : 8)) {
      act({type:'war',id})
    } else if (!aggressive && r.trust>=35 && r.status==='peace') {
      act({type:'trade',id})
    } else if (i===2 && g.turn>=25 && r.trust>=70 && r.status==='trade') {
      act({type:'alliance',id})
    }
  }

  const incoming = s => g.fleets.filter(f=>f.to===s.id && f.owner!==i)
    .reduce((sum,f)=>sum+f.ships,0)
  const hot = s => nearby(s).some(atWar)
  const exposed = s => nearby(s).some(n=>e.known[n.id] && !owns(n) && !free(n))
  const priority = s => incoming(s)*10 + (hot(s)?8:exposed(s)?3:0) +
    (s.relic?2:0) + (s.buildings.includes('mine')?0:3) + random()
  const reserve = !wars() && g.turn+1>=(e.ready ?? 1) && open.some(free)
  for (const s of best(colonies.filter(s=>!s.queue),priority)) {
    const has = key => s.buildings.includes(key)
    const front = hot(s)
    let key
    if (incoming(s) || (front && s.ships<5)) key='ship'
    else if (i===2 && !has('lab')) key='lab'
    else if (!has('mine')) key='mine'
    else if ((front || i===3) && !has('port')) key='port'
    else if (exposed(s) && !has('fort')) key='fort'
    else if (front || (wars() && has('port'))) key='ship'
    else if (!has('lab') && e.tech.length<9) key='lab'
    else if (!has('farm') && s.pop<8) key='farm'
    else if (!has('port')) key='port'
    else if (s.ships<12 || wars()) key='ship'
    if (!key || (reserve && e.metal<36)) continue
    act({type:'build',id:s.id,key})
  }

  // Count known defenders already on the way. Concentrate reserves on
  // one lane before attacking instead of trickling ships into a fortress.
  const fleetPower = power(e)
  const spare = s => Math.max(0,s.ships-Math.max(exposed(s)?3:1,incoming(s)+1))
  const aims = []
  for (const target of borders.filter(s=>atWar(s) && e.known[s.id]===2)) {
    const enemy = g.empires[target.owner]
    const defense = (target.ships+incoming(target))*power(enemy) + 2*target.pop +
      (target.buildings.includes('fort')?30:0) + (enemy.tech.includes('armor')?10:0)
    if (g.fleets.some(f=>f.owner===i && f.to===target.id)) continue
    for (const from of nearby(target).filter(owns)) {
      const margin = spare(from)-defense/fleetPower
      aims.push({from,target,margin,score:margin+(target.relic?5:0)+size(target.owner)*0.5})
    }
  }
  const aim = best(aims,a=>a.score+(a.margin>0?20:0))[0]
  const send = (s,to) => act({type:'send',id:s.id,to:to.id,ships:spare(s)})
  if (aim?.margin>0) send(aim.from,aim.target)

  const aid = best(colonies,s=>incoming(s)-s.ships)[0]
  const rally = incoming(aid)>aid.ships ? aid : aim?.from ??
    best(colonies.filter(exposed),s=>nearby(s).filter(atWar).length*5 +
      nearby(s).filter(n=>e.known[n.id] && !owns(n) && !free(n)).length + (s.relic?2:0))[0]
  if (!rally) return
  // Breadth first over friendly systems. Each reserve moves at most one
  // hop. A severed pocket keeps its garrison until a lane reopens.
  const queue = [rally], seen = new Set(queue)
  for (const destination of queue) {
    for (const s of nearby(destination)) {
      if (!owns(s) || seen.has(s)) continue
      seen.add(s)
      queue.push(s)
      if (spare(s)>=2 && s!==aim?.from) send(s,destination)
    }
  }
}
