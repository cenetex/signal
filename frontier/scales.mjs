// Base-32 addresses, least significant sector first. Omit the unbounded
// chain of leading zeroes. Looking at a parent never constructs its children.
import { society, pulse } from './society.mjs'
import { galaxy, rng, placeName, habitatAt, populateRegion, regionalLayout } from './galaxy.mjs'

export const WATCH=2400
const sizes=['Tugs','Carriers','Warships','Citadels','Arks','Crownships']
export const scaleName=n=>sizes[n]||'Tier '+n+' vessels'
export const passengers=n=>scaleName(n-1).toLowerCase()
const normalize=address=>address.replace(/0+$/,'')
function hash(seed,key){
  let n=seed
  for(const digit of key) n=Math.imul(n^digit.charCodeAt(0),16777619)>>>0
  return n
}
export function destination(address,level,id) {
  return normalize('0'.repeat(level-2)+id.toString(32)+address.slice(level-1))
}
function hub(seed,address) {
  if(!address) return {name:'Prospect',owner:0,patrol:1,danger:0,color:'#91efb8',specialty:'Metalworks'}
  const h=hash(seed,address)
  // Sibling addresses differ by one digit. An odd stride per place picks
  // distinct stems, including the zero stop, at any depth.
  let index=0
  for(let i=0;i<address.length;i++) index+=parseInt(address[i],32)*(1+6*i)
  const pattern=Math.imul(seed,0x41c64e6d)
  const name=placeName((pattern&~1023)|(h&1023),index)
  const climate=Math.floor(rng(h^0xb4557ca1)()*4294967296)
  const specialty=['Metalworks','Hydroponics','Observatory','Core foundry'][climate%4]
  const kind=parseInt(address.replace(/^0+/,'')[0],32)
  const owner=kind===4?1:kind===5?0:kind===6?4:(h>>>7)%5
  const patrol=owner>0 && owner<4?1:0
  return {...habitatAt(climate,specialty),name,owner,patrol,danger:patrol?0:owner===4?100:30}
}
export function universe(seed=7) {
  return {...society(seed),clock:0,belts:{},routes:[],voyage:null,address:'',root:seed,archive:{},
    level:1,scaleName:scaleName(1),areaName:'Prospect Reach',passengerName:passengers(1)}
}
export function scale(g,level) {
  if(level===1) return g
  const outer=g.address.slice(level-1)
  const location=parseInt(g.address[level-2]||'0',32)
  const seed=hash(g.root,level+'-'+outer)
  const stars=galaxy(seed)
  regionalLayout(stars,seed)
  for(const s of stars) {
    const address=destination(g.address,level,s.id)
    const port=hub(g.root,address)
    const visited=address===g.address?g:g.archive[address]
    const entry=visited?.stars[0]
    // Previously visited ports can retain a name from an older atlas.
    Object.assign(s,port,{address,name:entry?.name??port.name,color:entry?.color??port.color,
      specialty:entry?.specialty??port.specialty,known:visited?2:1,stock:entry?.stock??8,ships:entry?.ships??0,
      owner:entry?.owner??port.owner,danger:entry?.danger??port.danger,patrol:entry?.patrol??port.patrol,
      type:level===2?'Sector':level===3?'Cluster':'Region '+(level-1),relic:entry?.relic??!!port.relic})
  }
  return {...g,level,location,stars,fleets:[],scaleName:scaleName(level),passengerName:passengers(level),
    areaName:stars[0].name+' · '+(level===2?'Sectors':level===3?'Clusters':'Scale '+level)}
}

// Count crossings of the same global watch boundary as live play. A jump
// one tick before the bell must not give patrols a free extra watch.
function catchUp(g,away,afterWatch){
  if(away<=0) return
  const now=g.clock
  // Settle at most eight tribute cycles per visit. Compress older whole
  // cycles, preserving the next reckoning and the phase of the local clock.
  const skipped=away>64?Math.ceil((away-64)/8)*8:0
  g.turn+=skipped
  g.dragon.due+=skipped
  const watch=Math.floor(now/WATCH)
  try {
    for(let i=away-skipped-1;i>=0;i--){
      g.clock=(watch-i)*WATCH
      pulse(g,true)
      afterWatch?.(g)
    }
  } finally {
    g.clock=now
  }
}

// Economy, captains, wreckage and belt damage are local. Personal ships,
// allegiances and research travel with the pilot.
export function enter(g,address,afterWatch) {
  if(g.address===address) return
  const {stars,fleets,dragon,turn,log,belts,routes=[]}=g
  const watch=Math.floor(g.clock/WATCH)
  g.archive[g.address]={stars,fleets,dragon,turn,log,belts,routes,departed:watch}
  const seed=hash(g.root,address)
  const port=hub(g.root,address)
  let region=g.archive[address]
  if(region) delete g.archive[address]
  else {
    const fresh=society(seed)
    populateRegion(fresh.stars,seed,port)
    const center=fresh.stars[0]
    Object.assign(center,port,{guards:port.patrol,goblins:port.owner===4?4:0,
      visited:false,rumour:'',stock:8})
    if(port.owner===4) fresh.dragon.demand++
    region={stars:fresh.stars,dragon:fresh.dragon,log:[],belts:{},turn:1,fleets:[]}
  }
  // Older saves have no departure timestamp. Resume their previous state.
  const {departed=watch,...local}=region
  Object.assign(g,{routes:[]},local,{address,seed,location:0,areaName:region.stars[0].name+' Reach'})
  catchUp(g,watch-departed,afterWatch)
}
