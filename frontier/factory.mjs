import { adjacent } from './hex.mjs'

const shift=50, bin=24
const stages=[
  ['plate',2,'frame',1,'Frame pressed'],
  ['ferrite',1,'plate',2,'2 iron ingots'],
  ['copper',1,'coil',2,'2 copper coils'],
  ['silica',1,'wafer',2,'2 silicon wafers']
]

// Power crosses any joint. Freight needs an open face or a continuous
// run of structural frames and cargo holds between the two machines.
function route(layout,source,target,power=false){
  const queue=[[source]], seen=new Set([source])
  for(const path of queue){
    for(const part of layout){
      if(seen.has(part) || !adjacent(path.at(-1),part)) continue
      seen.add(part)
      if(target.includes(part.kind)) return [...path,part]
      if(power || part.kind==='frame' || part.kind==='cargo') queue.push([...path,part])
    }
  }
}

function line(layout){
  let reason='Add a smelter'
  for(const machine of layout){
    if(machine.kind!=='refinery') continue
    if(!route(layout,machine,['reactor'],true)){
      reason='Connect a reactor'
      continue
    }
    const intake=route(layout,machine,['hangar'])??route(layout,machine,['hub'])
    if(!intake){
      reason='Link dock to smelter'
      continue
    }
    const press=route(layout,machine,['workshop'])
    if(press) return {intake:intake.reverse(),press,reason:''}
    reason='Link smelter to press'
  }
  return {reason}
}

export function factoryStatus(layout){
  return line(layout).reason
}

// The ledger changes once, at the start of a transfer. Its saved end
// time also gates the next shift, including after a reload.
export function stepFactory(s,layout,tick){
  const y=s.yard
  if(!y || y.job || tick<s.flow?.end) return
  for(const [input,take,kind,make,text] of stages){
    if(!(y[input]>=take && y[kind]<=bin-make)) continue
    const rig=line(layout)
    if(rig.reason) return
    const pressing=kind==='frame'
    const path=(pressing?rig.press:rig.intake).map(({x,y})=>({x,y}))
    y[input]-=take
    y[kind]+=make
    if(pressing){
      s.produced??={}
      s.produced.frame=Math.min(y.frame,(s.produced.frame||0)+1)
    }
    s.flow={from:path[0],to:path.at(-1),path,start:tick,end:tick+shift,kind,text}
    return s.flow
  }
}
