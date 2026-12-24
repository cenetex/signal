// Base-32 addresses, least significant sector first. Omit the unbounded
// chain of leading zeroes. Looking at a parent never constructs its children.
import { society } from './society.mjs'
import { galaxy } from './galaxy.mjs'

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
  if(!address) return {name:'Prospect',owner:0,patrol:1,danger:0}
  const h=hash(seed,address)
  const root=['Ash','Grey','High','Dusk','Deep','Moth','Pale','Glass','Iron','Rose','Dawn','Cold','Red','Star','Sun','Black']
  const end=['fall','gate','haven','watch','sea','well','light','hold','crest','tide','wind','wake','mere','spire','ford','reach']
  const name=root[(h>>>4)%16]+end[(h>>>12)%16]+' '+(h%997+1)
  const kind=parseInt(address.replace(/^0+/,'')[0],32)
  const owner=kind===4?1:kind===5?0:kind===6?4:(h>>>7)%5
  const patrol=owner>0 && owner<4?1:0
  return {name,owner,patrol,danger:patrol?0:owner===4?100:30}
}
export function universe(seed=7) {
  return {...society(seed),clock:0,belts:{},voyage:null,address:'',root:seed,archive:{},
    level:1,scaleName:scaleName(1),areaName:'Prospect Reach',passengerName:passengers(1)}
}
export function scale(g,level) {
  if(level===1) return g
  const outer=g.address.slice(level-1)
  const location=parseInt(g.address[level-2]||'0',32)
  const stars=galaxy(hash(g.root,level+'-'+outer))
  for(const s of stars) {
    const address=destination(g.address,level,s.id)
    const port=hub(g.root,address)
    const visited=address===g.address?g:g.archive[address]
    const entry=visited?.stars[0]
    Object.assign(s,port,{address,known:visited?2:1,stock:entry?.stock??8,ships:entry?.ships??0,
      owner:entry?.owner??port.owner,danger:entry?.danger??port.danger,patrol:entry?.patrol??port.patrol,
      type:level===2?'Sector':level===3?'Cluster':'Region '+(level-1),relic:false})
  }
  return {...g,level,location,stars,fleets:[],scaleName:scaleName(level),passengerName:passengers(level),
    areaName:stars[0].name+' · '+(level===2?'Sectors':level===3?'Clusters':'Scale '+level)}
}

// Economy, wreckage, radio memories and belts belong to a sector. The pilot,
// allegiances and research travel. Only the active sector needs a live clock.
export function enter(g,address) {
  if(g.address===address) return
  const {stars,fleets,dragon,turn,log,belts}=g
  g.archive[g.address]={stars,fleets,dragon,turn,log,belts}
  const seed=hash(g.root,address)
  const port=hub(g.root,address)
  let region=g.archive[address]
  if(region) delete g.archive[address]
  else {
    const fresh=society(seed)
    const center=fresh.stars[0]
    Object.assign(center,port,{guards:port.patrol,goblins:port.owner===4?4:0,
      visited:false,rumour:'',stock:8})
    if(port.owner===4) fresh.dragon.demand++
    region={stars:fresh.stars,dragon:fresh.dragon,log:[],belts:{},turn:1,fleets:[]}
  }
  Object.assign(g,region,{address,seed,location:0,areaName:port.name+' Reach'})
}
