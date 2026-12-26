import { factoryLine } from './factory.mjs'
import { constructionBay } from './bay.mjs'
import { hexPoint, adjacent } from './hex.mjs'
// All coordinates are local to the bridge. The bow points right.
export const components=[
  {kind:'bridge',name:'Bridge',benefit:'Command centre',cost:{frame:1,controller:1},mass:.34},
  {kind:'frame',name:'Frame',benefit:'Lightweight connector',cost:{frame:1},mass:.06},
  {kind:'drive',name:'Drive',benefit:'Adds thrust',cost:{motor:1},mass:.24},
  {kind:'hangar',name:'Hangar',benefit:'+48 berths',cost:{frame:1,motor:1,controller:1},mass:.36},
  {kind:'mining',name:'Mining drones',benefit:'+1 local lot per watch',cost:{controller:1},mass:.06},
  {kind:'cargo',name:'Cargo racks',benefit:'+2 lots per load',cost:{frame:1},mass:.12},
  {kind:'sorter',name:'Ore sorter',benefit:'Iron → silica → copper',cost:{frame:1},mass:.09},
  {kind:'refinery',name:'Smelter',benefit:'Ore → ingots',cost:{motor:1},mass:.18},
  {kind:'battery',name:'Twin battery',benefit:'Double fire · 440 m',cost:{motor:1,controller:1},mass:.09},
  {kind:'reactor',name:'Reactor',benefit:'Power the line',cost:{motor:1,controller:1},mass:.22},
  {kind:'anchor',name:'Anchor',benefit:'Moor to rock',cost:{frame:1},mass:.12},
  {kind:'slipway',name:'Slipway',benefit:'Assemble hulls',cost:{frame:2,motor:1},mass:.21},
  {kind:'drill',name:'Drill',benefit:'Mine at anchor',cost:{frame:1,motor:1},mass:.18},
  {kind:'workshop',name:'Frame press',benefit:'2 ingots → frame',cost:{motor:1,controller:1},mass:.16},
  {kind:'drive+',name:'Crystal drive',benefit:'Boost thrust and turns',cost:{motor:1,gas:1,jewel:1},mass:.1}
]
export const stationComponents=[
  {...components[0],kind:'hub',name:'Control',cost:{}},...components.slice(1)
]
// Each pod ships with two reusable tools. Their mass is included in the
// control package. Neither can be broken down for industrial materials.
export const starterTools=[
  {kind:'laser',name:'Mining laser',benefit:'Cuts rock into ore',cost:{},mass:0},
  {kind:'tractor',name:'Tractor',benefit:'Catches loose cargo',cost:{},mass:0}
]
export const tugComponents=[
  {...components[0],name:'Control',benefit:'Manoeuvring jets'},
  ...starterTools,
  ...components.filter(p=>['frame','drive','drive+'].includes(p.kind)),
  {...components.find(p=>p.kind==='cargo'),benefit:'Tow at 255 m/s'},
  {...components.find(p=>p.kind==='mining'),name:'Laser amplifier',benefit:'Double cut rate'}
]
export const controlPod=()=>({name:'Tug',level:0,bay:constructionBay(),layout:[{kind:'bridge',x:0,y:0}]})
export const missingTools=layout=>starterTools.filter(t=>!layout.some(p=>p.kind===t.kind))
export const isTool=kind=>starterTools.some(t=>t.kind===kind)
const byKind=new Map([...components,...stationComponents,...starterTools].map(o=>[o.kind,o]))
const repeat=new Set(['frame','drive','hangar','cargo','sorter'])
export const copyLayout=parts=>parts.map(({kind,x,y})=>({kind,x,y}))

// The starter wreck doubles as a quick build. Legacy extensions already
// increased capacity, so recover their hangars only once.
export function blueprint(ship){
  if(ship.layout) return copyLayout(ship.layout)
  const parts=[{kind:'bridge',x:0,y:0},{kind:'drive',x:-2,y:0},
    {kind:'hangar',x:-1,y:0},{kind:'frame',x:1,y:0}]
  const extra=['hangar','hangar','hangar'].slice(0,Math.max(0,Math.floor((ship.capacity||48)/48)-1))
  for(const kind of ship.modules?.slice(4)||[]) if(byKind.has(kind) && !isTool(kind)) extra.push(kind)
  const pads=[[0,1],[0,-1],[-1,1],[-1,-1],[1,1],[1,-1],[-2,1]]
  extra.forEach((kind,i)=>parts.push({kind,x:pads[i][0],y:pads[i][1]}))
  return parts
}

export function checkLayout(layout,target=false){
  const tug=target==='tug', station=!tug && !!target
  if(!Array.isArray(layout) || !layout.length || layout.length>35) return 'Use the 7 × 5 grid'
  const grid=new Set(), kinds=new Set()
  const catalogue=tug?tugComponents:station?stationComponents:components
  const anchor=station?'hub':'bridge'
  const counts={}
  for(const cell of layout){
    const {kind,x,y}=cell||{}
    if(!catalogue.some(c=>c.kind===kind)) return 'Unknown component'
    if(!Number.isInteger(x)||!Number.isInteger(y)||Math.abs(x)>3||Math.abs(y)>2) return 'Outside the grid'
    if(kind===anchor && (x||y)) return 'Centre the '+anchor
    if(grid.has(x+10*y)) return 'Overlapping components'
    if(kinds.has(kind) && !repeat.has(kind) && (!station||kind===anchor))
      return 'One '+catalogue.find(p=>p.kind===kind).name+' per ship'
    counts[kind]=(counts[kind]||0)+1
    if(kind==='sorter' && counts[kind]>3) return 'All three filters fitted'
    if((kind==='hangar'||station&&kind!=='frame') && counts[kind]>4) return 'Maximum four '+kind+'s'
    kinds.add(kind)
    grid.add(x+10*y)
  }
  if(!kinds.has(anchor)) return 'Add the '+anchor
  const queue=[layout.find(p=>p.kind===anchor)]
  grid.delete(0)
  for(const a of queue) for(const b of layout){
    if(adjacent(a,b) && grid.delete(b.x+10*b.y)) queue.push(b)
  }
  if(grid.size) return 'Connect every part edge to edge'
  if(tug) return ''
  if(!kinds.has('drive')) return 'Add a drive'
  if(!counts.hangar) return 'Add a hangar'
  if(counts.sorter) return factoryLine(layout).reason
  return ''
}

// Deeper layers require more materials for command systems. All other
// costs come from the individual tiles. A refit reuses matching parts.
export function billOf(layout,level,previous=[]){
  const delta=new Map()
  for(const {kind} of previous) delta.set(kind,(delta.get(kind)||0)-1)
  for(const {kind} of layout) delta.set(kind,(delta.get(kind)||0)+1)
  const cost={},salvage={}
  for(const [kind,n] of delta){
    if(isTool(kind)) continue
    if(n<0){
      const key=kind==='mining'?'wafer':['frame','cargo','hangar','slipway','drill','sorter'].includes(kind)?'plate':'coil'
      salvage[key]=(salvage[key]||0)-n
      continue
    }
    if(!n) continue
    for(const [key,num] of Object.entries(byKind.get(kind).cost)) cost[key]=(cost[key]||0)+num*n
    if(kind==='bridge' && level>=2){
      const extra=level===2?2:Math.min(9,level-1)
      for(const key of ['frame','motor','controller']) cost[key]=(cost[key]||0)+extra
      if(level>=3) cost.gas=Math.min(4,level-2)
      if(level>=4) cost.jewel=1
    }
  }
  return {cost,salvage}
}

// A long spar swings slower than a compact block of equal mass. Drives
// add thrust with diminishing returns. Memoize immutable flight layouts.
const cache=new WeakMap()
export function performanceOf(layout){
  if(!layout) return {thrust:100,turn:100}
  if(cache.has(layout)) return cache.get(layout)
  let mass=0,moment=0,boost=1,drives=0,capacity=0
  for(const {kind,x,y} of layout){
    const m=byKind.get(kind).mass
    mass+=m
    const point=hexPoint(x,y)
    moment+=m*(point.x**2+point.y**2)
    if(kind==='drive') drives++
    if(kind==='drive+') boost=1.45
    if(kind==='hangar') capacity+=48
  }
  const power=Math.sqrt(drives)*boost
  const pct=f=>Math.round(Math.max(.22,Math.min(1.8,f))*100)
  const result={capacity,thrust:drives?pct(power/mass):0,turn:pct(boost*1.276/(mass+.2*moment))}
  cache.set(layout,result)
  return result
}

export function tugPerformance(layout,integrated=false){
  // The control pod carries its own small manoeuvring jets.
  const stats=performanceOf(layout)
  // A tug carries a light external rack, not a carrier's freight bay.
  const mass=layout.reduce((sum,p)=>sum+(p.kind==='cargo'?.03:byKind.get(p.kind).mass),0)
  const drive=layout.filter(p=>p.kind==='drive').length
  const boost=layout.some(p=>p.kind==='drive+')?1.45:1
  return {...stats,laser:integrated||layout.some(p=>p.kind==='laser'),
    tractor:integrated||layout.some(p=>p.kind==='tractor'),thrust:Math.min(180,Math.round(100*boost*(.34+.48*Math.sqrt(drive))/mass)),
    turn:Math.min(130,Math.round(34*boost/mass)),cutter:layout.some(p=>p.kind==='mining'),
    rack:layout.some(p=>p.kind==='cargo')}
}
