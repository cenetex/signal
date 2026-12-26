import { count } from './station.mjs'
import { deposits } from './geology.mjs'

export const raw=['ferrite','copper','silica','gas','jewel']
export const parts=['frame','motor','controller']
export const goods=[...raw,'plate','coil','wafer',...parts]
export const levelOf=g=>(g.ships||[]).reduce((n,s)=>Math.max(s.level,n),0)
export const unlock=key=>key==='jewel'?3:key==='gas'?2:1
export const refined={ferrite:'plate',copper:'coil',silica:'wafer'}

// A mine is a physical pickup point. Its opening shipment exists once,
// independent of the bins at the exchange and of civilian stores.
export function depot(s){
  if(!s.mine){
    s.mine={ferrite:0,copper:0,silica:0,gas:0,jewel:0}
    const veins=deposits(s)
    if(s.pop) for(const key of veins) if(unlock(key)===1)
      s.mine[key]=key===veins[0]?2:1
  }
  return s.mine
}
export function available(s,key){
  if(!goods.includes(key)) return 0
  return (s.mine?.[key]||0)+(s.yard?.[key]||0)
}

// Only local production earns freight pay. A previously imported lot
// may be moved again, but cannot earn another fee on each round trip.
export function payable(s,key,count){
  return Math.min(count,(s.mine?.[key]||0)+Math.min(s.produced?.[key]||0,s.yard?.[key]||0))
}
export function withdraw(s,key,count){
  if(!Number.isSafeInteger(count)||count<1||available(s,key)<count) return false
  const mined=Math.min(s.mine?.[key]||0,count)
  if(mined) s.mine[key]-=mined
  if(count>mined){
    s.yard[key]-=count-mined
    if(s.produced?.[key]) s.produced[key]=Math.max(0,s.produced[key]-(count-mined))
  }
  return true
}

export function extract(g,s){
  if(!s.pop || !s.visited || !s.ships || s.minedAt===g.turn) return
  const depth=levelOf(g)
  if(!depth) return
  s.minedAt=g.turn
  const mine=depot(s)
  const veins=deposits(s).filter(k=>depth>=unlock(k))
  const drones=g.stars[g.location]===s && !g.voyage &&
    g.helms?.at(-1)?.ship.modules?.includes('mining')
  // Primary seams run each watch. Secondary seams share a scanner.
  const add=key=>{ if(key && mine[key]<12) mine[key]++ }
  const drills=count(s,'drill')
  for(let i=0;i<drills;i++) add(veins[0])
  if(veins.includes('jewel') && g.turn%8===0) add('jewel')
  const secondary=veins.slice(1).filter(key=>key!=='jewel')
  if(secondary.length && g.turn%2===0){
    const key=secondary[(g.turn/2-1)%secondary.length]
    add(key)
  }
  if(drones) add(veins.filter(k=>unlock(k)===1).sort((a,b)=>mine[a]-mine[b])[0])
}
