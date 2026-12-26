// Geology belongs to the star. Reloading a flight, changing hulls or
// opening the chart must never reroll a vein or consume the flight RNG.
const colors={ferrite:'#ff7b64',copper:'#ffbc47',silica:'#6adfff',gas:'#b58aff',jewel:'#ff72bd'}
export const mineralColor=body=>colors[body?.mineral]||colors.ferrite
export function mineralName(body){
  const key=body?.mineral||'ferrite'
  return key[0].toUpperCase()+key.slice(1)
}

export function deposits(s){
  if(s.id===0) return ['ferrite','copper','silica']
  const main=s.id===4?'silica':s.id===5?'copper':
    s.specialty==='Metalworks'?'ferrite':
    s.specialty==='Observatory' || s.type==='Desert'?'silica':'copper'
  const keys=[main,main==='ferrite'?'copper':'ferrite']
  if(s.id===5 || s.type==='Gas') keys.push('gas')
  if(s.id===4 || s.relic) keys.push('jewel')
  return keys
}

export function lockHint(world,body,pilot){
  if(body?.kind!=='rock') return ''
  const level=world.geology?.level||0
  if(body.mineral==='jewel' && level<3) return 'Jewel cutter · Launch a Citadel to unlock.'
  if(body.mineral==='gas'){
    if(level<2) return 'Gas skimmer · Launch a Warship to unlock.'
    if(pilot && Math.hypot(body.x-pilot.x,body.y-pilot.y)>body.r+28)
      return 'Fly into the violet cloud to collect gas.'
  }
  return ''
}

export function configureGeology(world,star,level=0){
  const keys=deposits(star)
  world.geology={keys,level}
  let i=0
  for(const a of world.rocks){
    if(a.kind==='ore') a.mineral??='ferrite' // preserve legacy tows
    if(a.kind!=='rock') continue
    // Seed each deposit within the first few bodies, then bias the belt
    // toward the primary resource. A jewel world has one active geode.
    a.mineral??=keys[i] || (i%5===4?keys[1]:i%6===5 && keys.includes('gas')?'gas':
      star.id===0 && i%5===2?'silica':keys[0])
    i++
  }
}

export function nextDeposit(world){
  const {keys}=world.geology
  const missing=keys.find(key=>!world.rocks.some(a=>a.kind==='rock' && a.mineral===key))
  return missing || keys[world.serial%4===0?1:0]
}
