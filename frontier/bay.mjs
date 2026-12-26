// Prospect's two production lines have dedicated supply bins. Finished
// hardware waits at the end of each belt until the pilot takes it.
const jobs={
  laser:{ore:'silica',product:'wafer',part:'controller'},
  tractor:{ore:'ferrite',product:'plate',part:'motor'}
}
const cycle=360

function advance(line,ticks){
  const {ore,product,part}=jobs[line.kind]
  const y=line.bin
  if(!line.active){
    if(line.stock) return
    // Each lot makes two intermediates. Outpost orders put the saved
    // offcuts back on the belt at the workshop, past the smelter.
    if(y[ore] && y.copper){
      y[ore]--
      y.copper--
      line.ticks=0
    }else if(y[product] && y.coil) line.ticks=120
    else return
    line.active=true
  }
  const prev=line.ticks
  line.ticks=Math.min(cycle,prev+ticks)
  line.progress=line.ticks/cycle
  if(prev<120 && line.ticks>=120){
    y[product]+=2
    y.coil+=2
  }
  if(prev<240 && line.ticks>=240){
    y[product]--
    y.coil--
    y[part]++
  }
  if(line.ticks===cycle){
    y[part]--
    line.stock++
    line.active=false
  }
}

export function constructionBay(){
  const lines=Object.entries(jobs).map(([kind,{ore,product,part}])=>{
    const line={kind,stock:0,active:false,bin:{[ore]:2,copper:2,[product]:0,coil:0,[part]:0}}
    advance(line,cycle)
    return line
  })
  return {lines,launched:false}
}

export function runBay(bay,ticks=1){
  if(!bay?.launched) return
  for(const line of bay.lines) if(!line.stock) advance(line,ticks)
}
