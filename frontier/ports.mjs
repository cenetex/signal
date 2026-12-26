// Physical neighbourhoods share the port's political and economic state.
// The active sector has at most 32 stars. Trace only connected, settled
// trade partners, so two unrelated outposts cannot finance one flagship.
export function district(g) {
  const s=g.stars[g.location]
  const kind=s.owner===4 || s.goblins ? 'dragon' :
    !s.pop || s.stock===0 && s.scrap>=4 ? 'ruin' :
    s.owner!==g.faction && s.patrol ? 'occupied' :
    s.development>=2 || s.citadel || s.specialty==='Metalworks' ? 'industrial':'frontier'
  return {kind,name:s.name,owner:s.owner,patrol:s.patrol,danger:s.danger,
    color:g.empires[s.owner].color,seed:(g.seed^Math.imul(1619,s.id+1))>>>0}
}

export function network(g) {
  const linked=new Set([g.location])
  const lines=(g.routes||[]).filter(r=>r.active && r.delivered>0 &&
    g.stars[r.from]?.pop && g.stars[r.to]?.pop)
  for(const id of linked) for(const r of lines){
    if(r.from===id) linked.add(r.to)
    if(r.to===id) linked.add(r.from)
  }
  return [...linked].map(i=>g.stars[i])
}

export function foundation(g,level){
  if(level<3) return ''
  const partners=network(g)
  if(partners.length<2){
    const local=g.routes?.find(r=>r.active && (r.from===g.location || r.to===g.location))
    return local?'Await the first delivery · '+local.status:
      'X · Assign a captain to a surveyed neighbour. Fly there by carrier to survey it.'
  }
  if(level>=4 && partners.filter(p=>p.pop>=2).length<2)
    return 'Supply two linked ports until each has at least 2 residents.'
  if(level>=5 && partners.length<3)
    return 'Link a third settled port. Fly there by carrier and assign its captain a return run.'
  if(level>=5 && !g.leader)
    return 'X · Take command at a friendly port with 8 trust and 2 local favours.'
  return ''
}

// Later launches leave useful infrastructure at the actual launch port.
export function establish(g,level){
  const s=g.stars[g.location]
  if(level<3) return 'Yard reinforced'
  if(level%3===0){
    s.citadel=true
    s.guards=Math.max(s.guards,1)
    return 'Citadel guard stationed at '+s.name
  }
  if(level%3===1){
    const colony=network(g).reduce((a,b)=>a.pop<=b.pop?a:b)
    colony.pop++
    colony.cores++
    g.dragon.forged++
    return colony.name+' · +1 resident, +1 core'
  }
  for(const p of network(g)) p.escort=Math.max(p.escort,6)
  return 'Network patrol · 6 watches'
}
