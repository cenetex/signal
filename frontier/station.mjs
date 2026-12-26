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
