import { adjacent } from './hex.mjs'

// All settled ports, including old saves, begin with a working district.
// The shared plan stays read-only until an edit is committed to the star.
const district=Object.freeze([
  {x:0,y:0,kind:'hub'},
  {x:-1,y:0,kind:'slipway'},
  {x:1,y:0,kind:'drill'},
  {x:0,y:1,kind:'workshop'},
  {x:-1,y:1,kind:'refinery'},
  {x:-2,y:1,kind:'hangar'},
  {x:-1,y:-1,kind:'reactor'},
  {x:-2,y:-1,kind:'anchor'},
  {x:-2,y:0,kind:'drive'}
].map(Object.freeze))

export function stationPlan(s){
  return s.station??district
}

export function count(s,kind){
  return stationPlan(s).reduce((n,tile)=>n+Number(tile.kind===kind),0)
}

// Old player-edited districts have no engine, power or intake. Keep
// their coordinates. Fill free faces of the press first, then the rim.
export function restoreDistrict(s){
  const layout=s.station
  if(!layout || layout.some(p=>p.kind==='drive')) return
  const cells=[]
  for(let y=-2;y<=2;y++) for(let x=-3;x<=3;x++){
    if(!layout.some(p=>p.x===x && p.y===y)) cells.push({x,y})
  }
  for(const part of district.slice(4)){
    if(layout.some(p=>p.kind===part.kind)) continue
    const source=part.kind==='refinery'?'workshop':part.kind==='hangar'?'refinery':''
    const candidates=cells.filter(c=>layout.some(p=>(!source||p.kind===source) && adjacent(c,p)))
    const cell=candidates.find(c=>c.x===part.x && c.y===part.y)??candidates[0]
    if(!cell) continue
    layout.push({...cell,kind:part.kind})
    cells.splice(cells.indexOf(cell),1)
  }
}
