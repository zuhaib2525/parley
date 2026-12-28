// An hour of trouble for the cluster on the page, in simulated time. Run build.js first.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { load } from './cluster.js';

const cluster = await load(readFileSync('program.wasm'));
const pick = (n) => Math.floor(Math.random() * n);

for (const servers of [3, 5]) {
  cluster.begin(servers, pick(2 ** 32));
  let refused = 0;
  for (let minute = 0; minute < 30; minute++) {
    for (let i = 0; i < 10; i++) {
      const id = pick(servers);
      [() => cluster.crash(id), () => cluster.start(id), () => (refused += !cluster.rot(id)), () => cluster.isolate(id), () => cluster.join()][pick(5)]();
      cluster.step(6000);
      cluster.events();
    }
  }
  cluster.join();
  const before = cluster.state();
  cluster.step(60_000);
  cluster.events();
  const after = cluster.state();
  console.log(`${servers} servers: ${after.written} writes, ${after.checked} reads checked, ${after.wrong} wrong, ${refused} disks spared`);
  assert.equal(after.wrong, 0);
  assert(after.written > before.written + 20, 'the cluster has not recovered');
  assert(after.nodes.every((node) => node.up && node.log.every((term) => term > 0)));
}
