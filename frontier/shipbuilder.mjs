import { stationPlan } from './station.mjs';
import { blueprint, components, stationComponents, assess } from './modules.mjs';
import { drawAssembly, stamp } from './assembly.mjs';

const tones={
  bridge:'#8cecd0',frame:'#aec3db',hangar:'#f7c98b',
  hub:'#8cecd0',drill:'#ffc680',slipway:'#85cfff',workshop:'#ff9774',
  drive:'#85cfff','drive+':'#daafff',mining:'#ffc680',cargo:'#b9df94',
  refinery:'#ff9774',battery:'#ff90a1'
};
const short={mining:'Drones',cargo:'Cargo',refinery:'Forge',battery:'Battery','drive+':'Crystal'};
function icon(kind){
  const c=el('canvas','part');
  c.width=c.height=112;
  c.setAttribute('aria-hidden','true');
  c.getContext('2d').drawImage(stamp(kind),0,0,c.width,c.height);
  return c;
}
const price=cost=>Object.entries(cost).filter(([,n])=>n).map(([k,n])=>n+' '+k).join(' · ');
const el=(tag,cls,text='')=>Object.assign(document.createElement(tag),{className:cls,textContent:text});
const button=(label,onclick)=>Object.assign(el('button','',label),{type:'button',onclick});

// Edits are local snapshots. Only Apply touches the port ledger or the ship.
export function openBuilder(map,realm,order,commit){
  const station=order==='station', building=order && !station;
  const anchor=station?'hub':'bridge';
  const parts=station?stationComponents:components;
  const byKind=new Map(parts.map(c=>[c.kind,c]));
  const subject=station?realm.stars[realm.location]:order||realm.helms.at(-1).ship;
  const start=structuredClone(station?stationPlan(subject):blueprint(subject));
  let layout=start, selected=station?'drill':'drive', moving=null;
  const history=[];
  const dialog=el('dialog','designer');
  dialog.setAttribute('aria-label',station?'Station designer':'Ship designer');
  const header=el('div','draft-title');
  const cancel=button('Cancel',()=>dialog.close());
  header.append(el('h2','',(station?'Station · ':building?'Design · ':'Rebuild · ')+subject.name),cancel);
  const palette=el('div','palette');
  const tools=el('div','tools');
  const board=el('div','blueprint');
  const hint=el('div','detail');
  const drawing=el('div','drawing');
  const undo=button('Undo',()=>{if(history.length){layout=history.pop();moving=null;render();}});
  const reset=button('Reset',()=>edit(start));
  const clear=button(station?'Hub only':'Bridge only',()=>edit(layout.filter(p=>p.kind===anchor)));
  const remove=button('Remove',()=>edit(layout.filter(p=>p!==moving)));
  tools.append(undo,reset,clear,remove);
  drawing.append(tools,board,hint);
  const preview=el('div','preview');
  const canvas=el('canvas','model');
  canvas.width=560;
  canvas.height=410;
  const ctx=canvas.getContext('2d');
  const stats=el('div','readings');
  preview.append(canvas,stats);
  const footer=el('div','estimate');
  const quote=el('div','detail');
  quote.setAttribute('role','status');
  const apply=button(building?'Start build':'Apply changes',()=>{
    dialog.close();
    commit(layout);
  });
  apply.dataset.apply='';
  footer.append(quote,apply);
  dialog.append(el('style','',rules),header,palette,drawing,preview,footer);
  dialog.onclose=()=>dialog.remove();
  dialog.onkeydown=e=>{
    if(e.code==='KeyX') e.stopPropagation();
    if(e.code==='KeyZ' && (e.ctrlKey||e.metaKey)){e.preventDefault();undo.click();}
  };

  function edit(next){
    history.push(layout);
    layout=next;
    moving=null;
    render();
  }
  function at(x,y){return layout.find(p=>p.x===x && p.y===y);}
  function snap(x,y){
    const tile=at(x,y);
    if(tile){
      moving=tile===moving?null:tile;
      render();
      return;
    }
    edit([...layout.filter(p=>p!==moving),{x,y,kind:moving?.kind??selected}]);
  }
  for(const {kind,name,benefit,cost} of parts){
    if(kind===anchor) continue;
    const choice=button(name,()=>{selected=kind;moving=null;render();});
    choice.dataset.fit=kind;
    choice.style.setProperty('--tone',tones[kind]);
    choice.prepend(icon(kind));
    choice.title=benefit+' · '+price(cost);
    palette.append(choice);
  }
  for(let y=-2;y<=2;y++) for(let x=-3;x<=3;x++){
    const cell=button('',()=>snap(x,y));
    cell.dataset.snap=x+','+y;
    board.append(cell);
  }
  function render(){
    const {capacity,thrust,turn,cost,salvage,limit,reason,drills,slipways,workshops}=assess(realm,layout,order);
    const part=byKind.get(moving?.kind??selected);
    for(const b of palette.children) b.setAttribute('aria-pressed',!moving&&selected===b.dataset.fit);
    for(const b of board.children){
      const [x,y]=b.dataset.snap.split(',').map(Number);
      const tile=at(x,y);
      const open=!tile && layout.some(p=>p!==moving && Math.abs(p.x-x)+Math.abs(p.y-y)===1);
      b.toggleAttribute('data-open',open);
      b.disabled=tile?tile.kind===anchor:!open;
      if(tile){
        if(b.dataset.part!==tile.kind){
          b.dataset.part=tile.kind;
          b.style.setProperty('--tone',tones[tile.kind]);
          b.replaceChildren(icon(tile.kind),el('span','',short[tile.kind]??byKind.get(tile.kind).name));
        }
      } else {
        delete b.dataset.part;
        b.textContent=open?'+':'';
      }
      b.setAttribute('aria-pressed',tile===moving);
      b.title=(tile?byKind.get(tile.kind).name:open?'Place '+part.name:'Empty')+' · '+x+', '+y;
      b.setAttribute('aria-label',b.title);
    }
    remove.disabled=!moving;
    clear.disabled=layout.length===1;
    undo.disabled=!history.length;
    reset.disabled=layout===start;
    hint.replaceChildren(el('b','clear',part.name+' · '),document.createTextNode(moving?
      'Choose + to move this part for free, or remove it.':
      part.benefit+' · '+price(part.cost)),el('div','',moving?'Tap again to deselect.':'Tap + to connect. Select a part to move it.'+(station?'':' Bow →')));
    ctx.save();
    ctx.clearRect(0,0,canvas.width,canvas.height);
    ctx.translate(canvas.width/2,canvas.height/2);
    drawAssembly(ctx,layout,540,subject.color??realm.empires[realm.faction].color);
    ctx.restore();
    const readings=station?[['Drills',drills],['Workshops',workshops],['Slipways',slipways]]:
      [['Berths',capacity],['Thrust',thrust+'%'],['Turn',turn+'%']];
    stats.replaceChildren(...[['Parts',layout.length+' / '+limit],...readings].map(([key,value])=>{
      const row=el('div','',key);
      row.append(el('b','',value));
      return row;
    }));
    quote.replaceChildren(el('b','',price(cost)||'No parts needed'),el('div',reason?'caution':'',reason||
      (building?'The yard can start with partial stock.':price(salvage)?'Recover '+price(salvage):'Move existing parts for free.')));
    apply.disabled=!!reason || (!building && layout===start);
  }
  render();
  map.append(dialog);
  dialog.showModal();
}

const rules=`
#starmap .designer{
  --gap:clamp(12px,1.6vw,24px);
  width:min(96vw,1060px);max-width:100vw;max-height:96dvh;overflow:auto;
  padding:var(--gap);gap:var(--gap);align-items:center;
  background:radial-gradient(ellipse at 60% 15%,#142e40,#091725 68%);
  grid-template-columns:168px minmax(0,1fr) 23%;
  grid-template-areas:'head head head' 'palette drawing preview' 'foot foot foot';
}
#starmap .designer[open]{display:grid}
#starmap .designer::backdrop{background:#02070cdf}
#starmap .draft-title,#starmap .estimate,#starmap .tools{display:flex;justify-content:space-between;align-items:center;gap:6px}
#starmap .draft-title{grid-area:head;border-bottom:1px solid var(--rule);padding-bottom:12px}
#starmap .draft-title h2{font-size:clamp(16px,2vw,24px)}
#starmap .designer button{font:600 12px var(--mono);letter-spacing:0;padding:5px}
#starmap .draft-title button{padding-inline:12px}
#starmap .drawing{grid-area:drawing;display:grid;gap:10px}
#starmap .tools button{flex:auto}
#starmap .tools button:last-child:not(:disabled){color:#ffabb4}
#starmap .blueprint{display:grid;container-type:inline-size;grid-template-columns:repeat(7,1fr);gap:4px}
#starmap .blueprint button{min-width:0;min-height:0;aspect-ratio:1;font-size:clamp(10px,1.3vw,14px)}
#starmap .blueprint [data-open]{font-size:20px;color:#8ce8d1;border:1px dashed #81cac0a6}
#starmap .part{width:28px;height:28px;pointer-events:none}
#starmap .palette button{justify-content:flex-start;gap:6px}
#starmap .blueprint .part{position:absolute;top:0;left:50%;transform:translateX(-50%);width:80%;height:80%}
#starmap .blueprint [data-part] span{position:absolute;bottom:5%;font-size:clamp(9px,2cqw,12px);line-height:1}
@container (max-width:420px){
  #starmap .blueprint [data-part] span{display:none}
  #starmap .blueprint .part{width:100%;height:100%}
}
#starmap .blueprint [data-part]{position:relative;background:color-mix(in srgb,var(--tone) 17%,#0c1521);color:var(--tone);border:1px solid var(--tone);opacity:1}
#starmap .blueprint :is([data-part=bridge],[data-part=hub]){border:3px double var(--tone)}
#starmap .blueprint button:is([aria-pressed=true],:enabled:hover){background:var(--ice);color:var(--ink)}
#starmap .drawing .detail{min-height:4.5em}
#starmap .palette{grid-area:palette;display:grid;gap:6px}
#starmap .palette button{border-left:4px solid var(--tone);color:var(--tone)}
#starmap .palette [aria-pressed=true]{background:var(--tone);color:var(--ink)}
#starmap .preview{grid-area:preview}
#starmap .model{display:block;width:100%;height:auto;background:radial-gradient(#153149,#081423);border-radius:6px}
#starmap .readings>div{display:flex;justify-content:space-between;gap:4px;color:var(--text);padding:10px 0;border-bottom:1px solid var(--rule)}
#starmap .readings b{color:#f4fbff}
#starmap .estimate{grid-area:foot;border-top:1px solid var(--rule);padding-top:12px}
#starmap .estimate b{color:white}
#starmap .estimate button{background:var(--ice);color:var(--ink);padding:12px;flex-shrink:0}
@media(max-width:780px){
  #starmap .designer{width:min(100vw,500px);max-height:100dvh;gap:8px;grid-template-columns:minmax(0,1fr);grid-template-areas:'head' 'preview' 'drawing' 'palette' 'foot'}
  #starmap .draft-title{padding-bottom:6px}
  #starmap .preview{display:flex;align-items:center;gap:16px}
  #starmap .model{width:40%}
  #starmap .readings{flex:auto}
  #starmap .readings>div{padding:4px 0}
  #starmap .drawing{gap:6px}
  #starmap .blueprint{gap:3px}
  #starmap .blueprint button{padding:0}
  #starmap .palette{grid-template-columns:repeat(3,1fr);gap:4px}
  #starmap .palette button{font-size:11px;padding:2px;gap:2px;justify-content:center}
  #starmap .palette .part{width:20px;height:20px}
  #starmap .drawing .detail{min-height:4.5em;font-size:11px}
  #starmap .estimate{padding-top:6px}
}
`;
