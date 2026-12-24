import { drawAtlas, portrait } from './atlas.mjs'
import { campaign, command, income, holdings, yieldAt, works, techs, growthCost, defence,
  strength, standings, surveyCost, duration, bounty, flightTime, flightReward } from './empire.mjs'

export { campaign, flightReward }
const pages=['Galaxy','Colonies','Fleets','Research','Council','Legacy']
const el=(tag,cls,txt)=>{
  const b=document.createElement(tag)
  if(cls) b.className=cls
  if(txt!=null) b.textContent=txt
  return b
}
const line=(txt,cls='')=>el('div',cls,txt)
const group=(...nodes)=>{
  const row=line('','xrow')
  row.append(...nodes)
  return row
}
function button(label,fn,cls='',disabled=false){
  const b=el('button',cls,label)
  b.type='button'
  b.disabled=disabled
  b.onclick=fn
  return b
}
const panel=(title,eyebrow='')=>{
  const box=line('','xcard')
  if(eyebrow) box.append(line(eyebrow,'xcap'))
  box.append(el('h3','',title))
  return box
}
const detail=t=>el('p','',t)
const count=(n,noun)=>n+' '+noun+(n===1?'':'s')
const delta=n=>(n>=0?'+':'')+n
const summary=s=>'Metal '+s.metal+'  ·  Growth '+s.growth+'  ·  Science '+s.science
const status=(s,g)=>g.empires[s.owner]?.name ?? 'Free system'

export function openCouncil(dialog,start,{save,fly,restart}) {
  let g=start, selected=g.location, source=null, page=g.outcome?'Legacy':'Galaxy', message='', confirm=''
  const top=line('','xtop'), tabs=line('','xtabs'), content=line('','xcontent')
  const feedback=line('','xnotice'),map=line('','xmap'), footer=line('','xfoot')
  feedback.setAttribute('role','status')
  dialog.replaceChildren(top,tabs,content,footer)
  dialog.showModal()
  const captain=()=>g.empires[0]
  function change(next){
    source=null
    page=next
    confirm=message=''
    content.scrollTop=0
    paint()
  }
  function pick(id) {
    content.scrollTop=0
    selected=id
    page='Galaxy'
    message=confirm=''
    paint()
  }
  function act(cmd,ok='Order confirmed') {
    const reason=command(g,cmd)
    message=reason || ok
    if(!reason){
      if(cmd.type==='end'){
        const threat=g.fleets.find(f=>f.owner && g.stars[f.to].owner===0 && g.relations[0][f.owner].status==='war')
        message=threat ? threat.ships+' hostile ships approaching '+g.stars[threat.to].name+' · '+threat.eta+'T'
          : g.briefing.find(r=>/War declared| fell to | held by |broadcasting/.test(r.text))?.text
            || g.briefing[0]?.text || 'Turn '+g.turn+' · Production collected'
      }
      if(cmd.type==='send' || cmd.type==='end') source=null
      if(g.outcome) page='Legacy'
      if(!save()) message='Storage unavailable. Keep this tab open.'
    }
    confirm=''
    paint()
  }
  function order(label,cmd,note,disabled=false,cls=''){
    return button(label,()=>act(cmd,note),cls,disabled||!!g.outcome)
  }
  function ask(label,cmd,token){
    return button(confirm===token?'Confirm '+label.toLowerCase():label,()=>{
      if(confirm===token) act(cmd,label+' · '+g.empires[cmd.id].name)
      else {confirm=token;paint()}
    },'xdanger',!!g.outcome)
  }
  function launch(s){
    const bonus=bounty(g,s)
    const box=line('','xflight')
    box.append(button((s.id===0?'Fly Prospect':'Fly '+s.name)+' ↗',()=>fly(s.id),'xsub'),
      detail(g.paid===g.turn?'Flight bonus collected this turn.':
        'First ore delivery this turn earns '+bonus.metal+' metal, '+bonus.credits+' credits and '+bonus.science+' science.'))
    return box
  }
  function production(s,box){
    const e=captain()
    if(s.queue){
      const k=s.queue.key
      box.append(group(line(works[k][0]+' · '+count(s.queue.left,'turn'),'xgold'),
        order('Cancel +'+Math.floor(works[k][1]*0.75)+' M',{type:'cancel',id:s.id},'Construction cancelled')))
    } else {
      const grid=line('','xbuild')
      for(const [key,[name,cost,,description]] of Object.entries(works)){
        if(s.buildings.includes(key)) continue
        const b=order(name,{type:'build',id:s.id,key},name+' started at '+s.name,e.metal<cost)
        b.append(line(cost+' M · '+duration(s,e,key)+'T','xmeta'))
        b.title=description
        grid.append(b)
      }
      box.append(grid)
    }
    if(s.buildings.length) box.append(detail(s.buildings.map(k=>works[k][0]).join(' · ')))
  }
  function governor(s,box){
    const choose=(type,selected,choices)=>group(...choices.map(([key,label])=>
      order(label,{type,id:s.id,key},s.name+' · '+label,false,selected===key?'xactive':'')))
    box.append(line('Focus','xcap'), choose('focus',s.focus,[['balanced','Growth'],['industry','Metal'],['science','Science']]),
      line('Governor','xcap'),choose('govern',s.policy||'manual',[['manual','Manual'],['develop','Develop'],['defend','Defend']]))
  }
  function movement(box,s) {
    const from=g.stars[source], e=captain()
    if(!from || from.owner!==0) {source=null;return}
    box.append(group(line('From '+from.name+' · '+count(from.ships,'ship')+'','xgold'),button('Cancel',()=>{source=null;pick(selected)})))
    if(!from.links.includes(s.id)) {
      box.append(detail('Choose a connected colony. One ship must stay on guard.'))
      box.append(group(...from.links.map(id=>button(g.stars[id].name,()=>pick(id)))))
      return
    }
    if(s.known<2 || s.owner<0) {box.append(detail('Survey the destination first. Charter a free world before sending a fleet.'));return}
    if(s.owner && g.relations[0][s.owner].status!=='war') {
      box.append(button('Open Council to declare war',()=>change('Council')))
      return
    }
    const slider=el('input','xslider')
    slider.type='range';slider.min=1;slider.max=from.ships-1;slider.value=slider.max
    slider.setAttribute('aria-label','Ships to launch')
    const forecast=line('','xmeta')
    const go=button('',()=>act({type:'send',id:source,to:s.id,ships:Number(slider.value)},'Ships en route to '+s.name),'xprimary',!!g.outcome)
    slider.oninput=()=>{
      const power=slider.value*strength(e)
      forecast.textContent='ETA '+flightTime(from,s,e)+'T · '+power+' power'+(s.owner?' vs '+defence(s,g.empires[s.owner])+' defence now':'')
      go.textContent=(s.owner?'Attack':'Transfer')+' · '+count(Number(slider.value),'ship')+''
    }
    slider.oninput()
    box.append(slider,forecast,go)
  }
  function inspector(s){
    const e=captain(), adjacent=s.links.some(id=>g.stars[id].owner===0)
    const box=panel(s.name,status(s,g)+'   /   '+(s.known===2?s.type:'Signal detected'))
    if(s.known===2) box.prepend(portrait(s))
    if(source!=null) movement(box,s)
    if(s.known===1){
      const cost=surveyCost(g,0,s)
      box.append(detail(adjacent?'A direct lane reaches this system. Survey its deposits before committing a charter.':'Deep scan from outside your borders. You need a connected colony to settle here.'),
        order('Survey · '+cost+' CR',{type:'survey',id:s.id},s.name+' surveyed',e.credits<cost,'xprimary'))
      return box
    }
    if(s.relic) {
      box.append(line('◆  Ancient transmitter'+(s.decoded?' · recovered':''),'xgold'))
      if(s.owner===0 && !s.decoded) {
        box.append(detail('Choose one cache. The transmitter stays in place.'),group(
          ...[['salvage','35 metal'],['study','30 science'],['awaken','5 ships']].map(([key,label])=>
            order(label,{type:'recover',key,id:s.id},label+' recovered'))))
      }
    }
    if(s.owner<0) {
      box.append(detail('Base deposits · '+s.ore+' ore · '+s.food+' food · '+s.science+' science'),
        detail('A charter establishes one settlement with two ships. A new charter is available three turns later.'),
        order(!adjacent?'Needs an adjacent colony':e.ready>g.turn?'Charter ready on turn '+e.ready:'Colonize · 18 M  12 CR',
          {type:'colonize',id:s.id},'Founded '+s.name,!adjacent||e.ready>g.turn||e.metal<18||e.credits<12,'xprimary'))
    } else {
      box.append(line(s.pop+' pop   ·   '+count(s.ships,'ship')+'   ·   '+defence(s,g.empires[s.owner])+' defence','xmeta'))
      if(s.owner===0) {
        const y=yieldAt(s,e)
        box.append(detail(summary(y)+' · '+delta(y.credits)+' CR'))
        if(source==null) box.append(group(button('Move fleet',()=>{source=s.id;paint()},'xsub',s.ships<2||!!g.outcome),
           button('Manage',()=>change('Colonies'))))
        box.append(line('Construction','xcap'))
        production(s,box)
        if(!g.outcome) box.append(launch(s))
      } else {
        box.append(detail('Relations · '+g.relations[0][s.owner].status),button('Open Council',()=>change('Council')))
      }
    }
    if(source==null && !(s.id===0 && e.surveyed===0)) box.append(line('Connected systems','xcap'),group(...s.links.map(id=>button(g.stars[id].name,()=>pick(id)))))
    return box
  }
  function galaxyView(){
    const layout=line('','xlayout'), left=line('','xleft'), side=line('','xside')
    const e=captain()
    const tip=source!=null?'Pick the next system for your fleet.':e.surveyed===0?
      'Survey a star linked to Prospect for 5 credits to reveal its resources.':
      holdings(g,0).length===1?'Choose a surveyed neighbour to found your second colony.':
      '◆ Relic    ▲ Ships    ▷ Tug    ·    Select a system to give orders.'
    left.append(line(tip,'xtip'),map)
    const key=group(...g.empires.map(e=>{
      const tag=line('● '+e.name,'xkey');tag.style.color=e.color;return tag
    }))
    left.append(key)
    side.append(inspector(g.stars[selected]))
    if(e.surveyed===0 && selected===0 && source==null) {
      const box=panel('First contact','Survey a neighbour')
      box.append(group(...g.stars[0].links.map(id=>button(g.stars[id].name,()=>pick(id),'xsub'))))
      side.prepend(box)
    }
    layout.append(left,side)
    content.replaceChildren(layout)
    drawAtlas(map,g,selected,source,pick)
  }
  function colonies(deck){
    const e=captain()
    deck.append(group(line('Exchange','xcap'),
      order('Buy 10 metal · 30 CR',{type:'buy'},'Bought 10 metal',e.credits<30,'xsub'),
      order('Sell 10 metal · 15 CR',{type:'sell'},'Sold 10 metal',e.metal<10)))
    deck.append(detail('Focus adds 2 metal or science at a cost of 2 growth. Develop builds infrastructure. Defend builds a bastion, shipyard, then ships. Governors spend at turn end, leaving 18 metal in reserve.'))
    const list=line('','xgrid')
    for(const s of holdings(g,0)){
      const box=panel(s.name,s.type+' · '+count(s.ships,'ship')+'')
      const y=yieldAt(s,e)
      box.append(detail(summary(y)+' · '+delta(y.credits)+' CR'),
        line(s.pop+' population · '+(s.pop===10?'Full':s.growth+' / '+growthCost(s)+' growth'),'xmeta'))
      governor(s,box)
      box.append(line('Construction','xcap'))
      production(s,box)
      box.append(button('Locate '+s.name,()=>pick(s.id),'xsub'))
      list.append(box)
    }
    deck.append(list)
  }
  function fleets(deck){
    const active=g.fleets.filter(f=>!f.owner || g.stars[f.to].owner===0 || (g.stars[f.from].known===2 && g.stars[f.to].known===2))
    deck.append(detail('Orders cross one lane at a time. Reinforcements land first. Attack power must exceed defence to capture a colony. Ties favour the defender. One ship stays behind.'))
    if(!active.length) deck.append(line('No visible fleets in transit','xgold'))
    for(const f of active) deck.append(button(g.empires[f.owner].name+' · '+count(f.ships,'ship')+' · '+(g.stars[f.from].known?g.stars[f.from].name:'Unknown')+' → '+g.stars[f.to].name+' · '+f.eta+'T',()=>pick(f.to),f.owner?'xdanger':'xsub'))
    deck.append(line('Garrisons   /   '+strength(captain())+' power per ship','xcap'))
    for(const s of holdings(g,0)) deck.append(group(button(s.name,()=>pick(s.id)),
      line(count(s.ships,'ship')+' · '+defence(s,captain())+' defence','xmeta'),
      button('Move fleet',()=>{source=s.id;pick(s.id)},'xsub',s.ships<2||!!g.outcome)))
  }
  function research(deck){
    deck.append(detail('Choose a discovery as soon as you have enough science. Each branch unlocks from top to bottom.'))
    const grid=line('','xgrid')
    const keys=Object.keys(techs)
    for(const [i,label] of ['Industry','Signals','Warfare'].entries()){
      const box=panel(label,'Research branch   0'+(i+1))
      for(const key of keys.slice(i*3,i*3+3)){
        const [title,cost,pre,desc]=techs[key],owned=captain().tech.includes(key)
        const locked=pre && !captain().tech.includes(pre)
        box.append(order(title+' · '+(owned?'Online':cost+' SCI'),{type:'research',key},title+' online',
          owned||locked||captain().science<cost,owned?'xactive':'xsub'),detail(desc))
      }
      grid.append(box)
    }
    deck.append(grid)
  }
  function council(deck){
    deck.append(detail('Trade earns 5 credits per turn. Alliances earn 7 credits and 3 science. Either builds 2 trust per turn. Opening truce lasts through turn 9. War lasts at least five turns.'))
    const grid=line('','xgrid')
    const ranks=standings(g)
    for(const e of g.empires.slice(1)){
      const id=e.id, r=g.relations[0][id], rank=ranks[id]
      const box=panel(e.name,rank.worlds?r.status+'   /   '+r.trust+' trust':'Eliminated')
      box.style.borderTopColor=e.color
      box.append(detail(e.style),line(rank.worlds+' worlds · '+count(rank.ships,'ship')+' · '+rank.relics+' relics','xmeta'))
      if(rank.worlds){
        if(r.status!=='war'){
          box.append(order('Grant 20 CR · +12 trust',{type:'gift',id},'Grant delivered',r.gift===g.turn||captain().credits<20||r.trust>=100))
          if(r.status==='peace') box.append(order('Open trade · 35 trust',{type:'trade',id},'Trade opened',r.trust<35,'xsub'))
          if(r.status==='trade') box.append(order('Alliance · 70 trust',{type:'alliance',id},'Alliance signed',r.trust<70,'xsub'))
          if(r.status!=='peace') box.append(order('End treaty',{type:'peace',id},'Treaty dissolved'))
          if(g.turn>=r.until) box.append(ask('Declare war',{type:'war',id},'war'+id))
          else box.append(line('Truce until turn '+r.until,'xmeta'))
        } else box.append(order(g.turn<r.since+5?'Talks on turn '+(r.since+5):'Make peace',{type:'peace',id},'Peace signed',g.turn<r.since+5,'xsub'))
        box.append(detail(e.tech.map(k=>techs[k][0]).join(' · ')||'No discoveries yet'))
      }
      grid.append(box)
    }
    deck.append(grid)
  }
  function legacy(deck){
    const ranks=standings(g), r=ranks[0]
    if(g.outcome){
      const {winner,reason}=g.outcome
      deck.append(el('h2','xgold',(winner===0?'Victory':winner==null?'Defeat':g.empires[winner].name+' wins')+' · '+reason))
    }
    const grid=line('','xgrid')
    const goals=panel('Paths to victory','Campaign · '+g.seed)
    goals.append(detail('Dominion · Hold 16 systems. You control '+r.worlds+'.'),
      detail('Final signal · Research Ascension, then hold four relic worlds for three turns. '+r.relics+' relics · '+(captain().transmit||0)+' / 3 turns.'),
      detail('United charter · Hold eight worlds. Ally with all remaining rivals, at least two.'),
      detail('Conquest · Be the last empire standing. Lose your final colony and the campaign ends.'),
      detail('On turn 100 the highest score wins. Worlds, population, ships, research, relics and alliances all count.'))
    const scores=panel('Standings','Current score')
    for (const row of ranks.sort((a,b)=>b.score-a.score)) {
      const e=g.empires[row.id],name=line(e.name+'   '+row.score,'xcap')
      name.style.color=e.color
      scores.append(name,detail(row.worlds+' systems · '+count(row.ships,'ship')+' · '+row.relics+' relics'))
    }
    const log=panel('Dispatches','Sector history')
    for(const item of g.log) log.append(detail('T'+item.turn+'   '+item.text))
    grid.append(goals,scores,log)
    deck.append(grid)
    const input=el('input')
    input.type='number'; input.min=1;input.max=4294967295
    input.placeholder='Random seed';input.setAttribute('aria-label','New galaxy seed')
    const reset=button('New campaign',()=>{
      if(!input.checkValidity()) return input.reportValidity()
      if(reset.dataset.armed!=='yes'){
        reset.dataset.armed='yes'
        reset.textContent='Replace strategy save?'
        return
      }
      g=campaign(Number(input.value)||Math.floor(Math.random()*4294967294)+1)
      restart(g)
      selected=0
      change('Galaxy')
    },'xdanger')
    goals.append(line('Start over   /   keeps Prospect flight','xcap'),group(input,reset))
  }
  function paint(){
    const e=captain(), rates=income(g,0)
    const cells=['metal','credits','science'].map(k=>{
      const cell=line(k,'xstat')
      cell.append(el('b','',e[k]),el('span','',delta(rates[k])))
      return cell
    })
    const flight=button('Flight ↗',()=>dialog.close(),'xsub')
    top.replaceChildren(line('SIGNAL','xbrand'),...cells,flight)
    if(g.location) top.append(button('Prospect ↗',()=>fly(0)))
    tabs.replaceChildren(...pages.map(label=>button(label,()=>change(label),label===page?'xactive':'')))
    if(page==='Report'){
      const deck=line('','xdeck')
      deck.append(el('h2','','Turn '+g.turn+' briefing'))
      const incoming=g.fleets.filter(f=>f.owner && g.stars[f.to].owner===0 && g.relations[0][f.owner].status==='war')
      for(const f of incoming) deck.append(button(g.empires[f.owner].name+' · '+count(f.ships,'ship')+' approaching '+g.stars[f.to].name+' · ETA '+f.eta+'T',()=>pick(f.to),'xdanger'))
      const events=g.briefing??g.log.filter(r=>r.turn===g.turn)
      for(const item of events) deck.append(item.star==null?detail(item.text):button(item.text,()=>pick(item.star)))
      if(!events.length) deck.append(detail(g.turn===1?g.log.at(-1).text:'Production collected. No new dispatches.'))
      deck.append(line('Colony charters','xcap'),detail(e.ready>g.turn?'Next charter on turn '+e.ready:'Available now · 18 metal, 12 credits'),
        line('Construction','xcap'))
      for(const s of holdings(g,0)) deck.append(button(s.name+' · '+(s.queue?works[s.queue.key][0]+' · '+s.queue.left+'T':'Idle'),()=>pick(s.id)))
      content.replaceChildren(deck)
    }
    else if(page==='Galaxy') galaxyView()
    else {
      const deck=line('','xdeck')
      deck.append(el('h2','',page))
      ;({Colonies:colonies,Fleets:fleets,Research:research,Council:council,Legacy:legacy})[page](deck)
      content.replaceChildren(deck)
    }
    feedback.textContent=g.outcome?g.outcome.reason:message||g.log[0].text
    const next=button(g.outcome?'Results':'End turn  →',()=>g.outcome?change('Legacy'):act({type:'end'}),'xprimary')
    next.id='endTurn'
    const turn=button('TURN '+String(g.turn).padStart(2,'0')+' ▤',()=>change(page==='Report'?'Galaxy':'Report'),'xturn')
    turn.title='Turn briefing'
    footer.replaceChildren(turn,feedback,next)
  }
  paint()
}
