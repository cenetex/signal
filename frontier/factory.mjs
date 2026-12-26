import { adjacent } from './hex.mjs'

export const filterOrder=['ferrite','silica','copper']
export const filterNames=['Iron','Silica','Copper']
const bin=24
const stages=[
  ['plate',2,'frame',1,'Frame pressed'],
  ['ferrite',1,'plate',2,'2 iron ingots'],
  ['copper',1,'coil',2,'2 copper coils'],
  ['silica',1,'wafer',2,'2 silicon wafers']
]

// Each crusher has three successive gates. The order follows the physical
// chain from the intake. In a triangle prefer the earlier fitted gate.
function bank(layout,head){
  const gates=layout.filter(p=>p.kind==='sorter')
  let best=[]
  function walk(tile,path){
    if(path.length>best.length) best=path
    if(path.length===filterOrder.length) return
    for(const gate of gates) if(!path.includes(gate) && adjacent(tile,gate)) walk(gate,[...path,gate])
  }
  walk(head,[])
  return best
}

// Every rock contains a rich seam, two traces and inert gangue. Two
// retained grains make one product. An odd grain waits in its own bin.
export function sortBatch(input,filters,grit={}){
  const [a,b]=filterOrder.filter(key=>key!==input)
  const mix=[input,a,input,'slag',input,b,input,'slag']
  const recovered={},dumped={},outputs={},rest={...grit}
  const enabled=filterOrder.slice(0,filters.length)
  for(const key of mix){
    const bin=enabled.includes(key)?recovered:dumped
    bin[key]=(bin[key]||0)+1
  }
  for(const [key,n] of Object.entries(recovered)){
    const count=n+(grit[key]||0)
    const product=stages.find(row=>row[0]===key)[2]
    if(count>=2) outputs[product]=Math.floor(count/2)
    rest[key]=count%2
  }
  return {mix,filters:filters.map(({x,y})=>({x,y})),recovered,dumped,outputs,rest}
}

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

export function factoryLine(layout){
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
    if(press){
      intake.reverse()
      const filters=bank(layout,intake[0])
      if(filters.length!==layout.filter(p=>p.kind==='sorter').length){
        reason='Connect sorters in a row from the crusher'
        continue
      }
      return {intake,press,filters,reason:''}
    }
    reason='Link smelter to press'
  }
  return {reason}
}

export function factoryStatus(layout){
  return factoryLine(layout).reason
}

// Raw lots arriving from a tow or a shuttle stay outside spendable stock.
// Store the pose with the lot so a busy crane can pick it up later.
export function feed(s,input,source){
  if(!['ferrite','copper','silica'].includes(input)) return false
  const queue=s.infeed??=[]
  if((s.yard?.[input]||0)+queue.filter(a=>a.input===input).length>=bin) return false
  queue.push({input,source})
  return true
}

// Incoming ships have already spent the ore. Hold excess outside
// the active bins, just as the port does for other arriving freight.
export function receiveLot(s,input,source){
  if(feed(s,input,source)) return true
  s.overflow??={}
  s.overflow[input]=(s.overflow[input]||0)+1
  return false
}

export function processing(s,input){
  return (s.flow?.input===input || s.infeed?.some(a=>a.input===input))
}

export function operation(flow,clock){
  if(!flow?.input) return ''
  if(clock>=flow.end) return 'Output full'
  if(flow.input==='plate') return clock<flow.feedEnd?'Feeding the press':'Pressing a frame'
  if(clock<flow.grabEnd) return 'Grabbing '+flow.input
  if(clock<flow.crushEnd) return 'Crushing '+flow.input
  if(clock<flow.feedEnd) return 'Feeding the furnace'
  if(clock<flow.heatEnd) return 'Smelting '+flow.input
  return flow.kind==='plate'?'Casting ingots':flow.kind==='coil'?'Winding copper':'Cutting wafers'
}

// A batch owns its inputs until the product clears the machine. A full bin
// blocks the exit, never discards a load. Old saves already credited output.
export function stepFactory(s,layout,tick,onFinish){
  const y=s.yard, flow=s.flow
  if(!y || tick<flow?.end) return
  if(flow){
    if(flow.input){
      if(y[flow.kind]+flow.make>bin) return
      y[flow.kind]+=flow.make
      if(flow.kind==='frame'){
        s.produced??={}
        s.produced.frame=Math.min(y.frame,(s.produced.frame||0)+1)
      }
    }
    delete s.flow
    if(flow.input) onFinish?.(flow)
  }
  const hopper=s.infeed
  // A non-starter slipway controls its own bill of materials. Towed ore
  // can still be processed for it without spending its reserved ingots.
  if(y.job && !y.job.starter && !hopper?.length) return
  const next=hopper?.find(a=>{
    const stage=stages.find(row=>row[0]===a.input)
    return stage && y[stage[2]]<=bin-stage[3]
  })
  for(const [input,take,kind,make,text] of stages){
    const pressing=kind==='frame', lot=next?.input===input?next:null
    if(pressing && y.job && !y.job.starter) continue
    if(!lot && (y[input]<take || (!pressing && (next || y.job)))) continue
    if(y[kind]>bin-make) continue
    const rig=factoryLine(layout)
    if(rig.reason) return
    const path=(pressing?rig.press:rig.intake).map(({x,y})=>({x,y}))
    if(lot) hopper.splice(hopper.indexOf(lot),1)
    else y[input]-=take
    const grabEnd=tick+(pressing?0:56), crushEnd=grabEnd+(pressing?0:40)
    const feedEnd=crushEnd+36+12*(path.length-2)
    const heatEnd=feedEnd+(pressing?34:54), end=heatEnd+(pressing?0:24)
    return s.flow={from:path[0],to:path.at(-1),path,start:tick,grabEnd,crushEnd,feedEnd,heatEnd,end,
      input,source:lot?.source,towed:pressing?flow?.kind==='plate' && flow.towed:lot?.source?.towed,kind,make,text}
  }
}
