import test from 'node:test';
import assert from 'node:assert/strict';
import { remember } from './memory.mjs';

test('relations belong to a pilot, not a callsign, and the station remembers its builders', () => {
  const a = {id:'a',name:'Blue'}, b = {id:'b',name:'Blue'}, gull = {id:'npc1',name:'GULL-7'};
  const site = {id:'haven',owner:gull.id,name:'Haven',built:0};
  const w = {players:[a,b],npcs:[gull],sites:[site]};
  let id=0;
  function record(type,actor=a) {
    remember(w,{id:++id,tick:id*10,siteId:site.id,throwerId:'a',type},actor);
  }
  record('rescue');
  record('discovery');
  site.built=1;
  record('build');
  assert.equal(a.bonds.npc1.trust,4);
  record('hit',gull);
  assert.equal(a.bonds.npc1.trust,1);
  assert.equal(b.bonds,undefined);
  assert.equal(site.builders[0],'Blue');
  site.stock=2;
  record('trade');
  assert.equal(a.bonds.npc1.trust,1);
  for(let i=0;i<60;i++) record('hit',gull);
  assert.equal(a.bonds.npc1.trust,-3);
  assert.equal(w.history.length,36);
  assert.equal(w.chronicleVersion,64);
  assert.equal(JSON.parse(JSON.stringify(w)).sites[0].surveyor,'Blue');
});
