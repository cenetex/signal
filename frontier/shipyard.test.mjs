import test from 'node:test';
import assert from 'node:assert/strict';
import { slipway } from './paint.mjs';
import { convoy } from './leviathan.mjs';
import { armada } from './armada.mjs';

test('progress moves the crane without rebuilding the private hull or leaking transforms',()=>{
  let canvases=0, depth=0, clips=0;
  const draw=()=>{};
  const context=canvas=>new Proxy({
    canvas, globalAlpha:1,
    save(){ depth++; },restore(){ depth--; },clip(){ clips++; },
    createRadialGradient(){ return {addColorStop:draw}; },
    drawImage(image,...args){
      assert.ok(image.width && image.height);
      assert.ok(args.every(Number.isFinite));
    }
  },{get:(obj,key)=>obj[key]??draw});
  const old=globalThis.document;
  globalThis.document={createElement(){ canvases++;return {getContext(){return context(this);}}; }};
  try{
    const c=context({});
    for(const level of [1,2]) for(const capacity of [48,96,192]){
      const yard={level,capacity,stage:'building',progress:0,color:'#af86ff',flag:2};
      slipway(c,yard,0);
      const before=canvases;
      const cuts=clips;
      slipway(c,{...yard,progress:.54},1);
      slipway(c,{...yard,stage:'moored',progress:1,name:'Rook'},2);
      assert.equal(clips,cuts+1);
      assert.equal(canvases,before);
      const vessel={...yard,x:0,y:0,owned:true,loaded:38,patrol:1,phase:'warp'};
      const render=level===1?convoy:armada;
      render(c,vessel,3);
      const warm=canvases;
      render(c,vessel,4);
      assert.equal(canvases,warm);
      assert.equal(depth,0);
    }
  }finally{
    if(old===undefined) delete globalThis.document;
    else globalThis.document=old;
  }
});
