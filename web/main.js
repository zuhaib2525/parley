import program from 'program.wasm';
import { load } from './cluster.js';
import { Scene, termColor } from './scene.js';
import { Sound } from './sound.js';

const $ = (id) => document.getElementById(id);
const calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
const cluster = await load(program);
const scene = new Scene($('view'), calm);
const sound = new Sound();

const name = (id) => `Server ${id + 1}`;
const Type = { preVote: 0, preVoteReply: 1, vote: 2, voteReply: 3, append: 4, appendReply: 5, snapshot: 6, fetch: 7, fetched: 8 };

let servers = 3;
let state;
let labels = [];
let chaos = 0;
let isolated = null;
let leaderless = 0;
let noticed = false;
let stuck = false;

// What happens is told one sentence at a time, and each stays long enough to be read.
const story = {
  waiting: [],
  until: 0,
  say(text, now = false) {
    if (now) {
      this.waiting = [];
      this.until = 0;
    }
    if (this.waiting.length > 2) this.waiting.shift();
    this.waiting.push(text);
  },
  step(time) {
    if (time < this.until || !this.waiting.length) return;
    const text = this.waiting.shift();
    this.until = time + 1500 + text.length * 28;
    $('story').classList.add('change');
    setTimeout(() => {
      $('story').textContent = text;
      $('story').classList.remove('change');
    }, 260);
  },
};

function begin(count) {
  servers = count;
  isolated = null;
  leaderless = 0;
  noticed = stuck = false;
  $('cut').setAttribute('aria-pressed', false);
  $('cut').textContent = 'Cut its cables';
  $('size').textContent = count === 3 ? '5 servers' : '3 servers';
  cluster.begin(count, Math.random() * 2 ** 32);
  // There should be a leader when the curtain rises.
  do cluster.step(500);
  while (!cluster.state().nodes.some((node) => node.leads));
  cluster.events();
  scene.build(count);
  labels.forEach((label) => label.remove());
  labels = Array.from({ length: count }, (_, id) => {
    const label = document.createElement('div');
    label.className = 'label';
    label.innerHTML = `<b>${name(id)}</b><span></span>`;
    document.body.append(label);
    return label;
  });
  state = cluster.state();
  story.say(count === 3 ? 'Three servers. Any one of them may die, and nothing is lost.' : 'Five servers. Any two of them may die, and nothing is lost.', true);
}

const up = () => state.nodes.filter((node) => node.up).length;
const leader = () => state.nodes.findIndex((node) => node.up && node.leads && !node.cut);
const enough = () => state.nodes.filter((node) => node.up && !node.cut).length > servers / 2;
const anyone = () => {
  const alive = state.nodes.flatMap((node, id) => (node.up ? [id] : []));
  return alive[Math.floor(Math.random() * alive.length)];
};

function strike(id) {
  if (!state.nodes[id].up) {
    cluster.start(id);
    return;
  }
  const led = state.nodes[id].leads;
  cluster.crash(id);
  scene.strike(id);
  sound.thunder();
  const left = up() - 1;
  if (left <= servers / 2) {
    story.say(`${left === 0 ? 'Every server is down' : 'Most servers are down'}. The database pauses, because a guess could be wrong. It goes on when they are back.`, true);
    stuck = true;
  } else if (led) {
    story.say(`${name(id)} was the leader, and it is gone.`, true);
  } else {
    story.say(`${name(id)} is down. Most servers are still there, so nothing stops.`, true);
  }
}

function rot(id) {
  if (id === undefined) return;
  if (!cluster.rot(id)) {
    story.say('That would have destroyed the last good copy. No system survives that, so this page won’t do it.', true);
    return;
  }
  scene.spoil(id);
  sound.crackle();
  story.say(`Part of the data of ${name(id)} is destroyed.`, true);
}

function cut() {
  if (isolated !== null) {
    cluster.join();
    story.say(`${name(isolated)} is connected again.`, true);
    isolated = null;
  } else {
    isolated = leader() >= 0 ? leader() : anyone();
    if (isolated === undefined) return void (isolated = null);
    cluster.isolate(isolated);
    story.say(`${name(isolated)} is cut off. It still runs, but alone it may not confirm anything.`, true);
    sound.snap();
  }
  $('cut').textContent = isolated === null ? 'Cut its cables' : 'Mend the cables';
  $('cut').setAttribute('aria-pressed', isolated !== null);
}

const looks = {
  [Type.append]: (event) => (event.entries ? ['#ffc46a', 0.75] : ['#8f7a5c', 0.12]),
  [Type.appendReply]: () => ['#58d8d0', 0.2],
  [Type.preVote]: () => ['#a58bff', 0.8],
  [Type.preVoteReply]: () => ['#a58bff', 0.45],
  [Type.vote]: () => ['#d38bff', 1],
  [Type.voteReply]: () => ['#d38bff', 0.7],
  [Type.snapshot]: () => ['#ffffff', 2.4],
  [Type.fetch]: () => ['#ff5a5a', 0.7],
  [Type.fetched]: () => ['#7dffb2', 1.5],
};

function happened(event, speed) {
  const { what, node, amount } = event;
  if (what === 'send') {
    const [color, strength] = looks[amount](event);
    scene.fly(node, event.to, event.ms / 1000 / speed, color, strength, event.lost);
  } else if (what === 'lead') {
    const waited = leaderless / 1000;
    scene.ring(node, termColor(amount));
    sound.horn();
    story.say(waited > 1 ? `${name(node)} is the new leader. Work goes on after ${waited.toFixed(1)} seconds.` : `${name(node)} leads.`);
    leaderless = 0;
    noticed = stuck = false;
  } else if (what === 'start') {
    scene.ring(node, amount ? '#ff3b3b' : '#9fd4ff');
    story.say(amount ? `${name(node)} is back. It notices that data is missing, and asks the others.` : `${name(node)} is back, and gets what it missed.`);
  } else if (what === 'repaired') {
    scene.ring(node, '#7dffb2');
    scene.spray(scene.towers[node].lamp, 90, new scene.towers[node].color.constructor('#7dffb2'), 4, 0.35, 1.6);
    sound.chime();
    story.say(`${name(node)} has everything back. The others had copies.`);
  }
}

function hud() {
  $('written').textContent = state.written.toLocaleString('en');
  $('checked').textContent = state.checked.toLocaleString('en');
  $('wrong').textContent = state.wrong;
  $('wrong').className = state.wrong ? 'bad' : 'none';
  state.nodes.forEach((node, id) => {
    const [x, y] = scene.place(id);
    labels[id].style.transform = `translate(${x}px, ${y}px) translate(-50%, -100%)`;
    const damaged = node.up && node.log.some((term) => term < 0);
    const role = !node.up ? 'down' : damaged ? 'repairing its disk' : node.cut ? 'cut off' : node.leads ? 'leads' : node.follows ? 'follows' : 'looks for a leader';
    labels[id].lastChild.textContent = role;
    labels[id].style.opacity = node.up ? 1 : 0.55;
  });
}

function storm(time) {
  if (!chaos || time < chaos) return;
  chaos = time + 1600 + Math.random() * 2600;
  const dice = Math.random();
  if (isolated !== null && dice < 0.5) return cut();
  if (dice < 0.5) return strike(Math.random() < 0.5 && leader() >= 0 ? leader() : anyone() ?? 0);
  if (dice < 0.78) return rot(anyone());
  if (isolated === null) cut();
}

let last = performance.now();
function frame(time) {
  requestAnimationFrame(frame);
  const passed = Math.min(60, time - last);
  last = time;
  const speed = 1;
  cluster.step(passed * speed);
  for (const event of cluster.events()) happened(event, speed);
  state = cluster.state();
  if (leader() < 0) {
    leaderless += passed;
    if (leaderless > 1300 && !noticed && enough() && up() > servers / 2 && !stuck) {
      noticed = true;
      story.say('The others notice the silence, and vote for a new leader.');
    }
  } else {
    leaderless = 0;
  }
  storm(time);
  scene.show(state);
  scene.draw(passed / 1000);
  scene.pace(passed / 1000);
  hud();
  story.step(time);
}

$('strike').onclick = () => strike(leader() >= 0 ? leader() : anyone() ?? 0);
$('cut').onclick = cut;
$('rot').onclick = () => {
  const followers = state.nodes.flatMap((node, id) => (node.up && !node.leads ? [id] : []));
  rot(followers.length ? followers[Math.floor(Math.random() * followers.length)] : anyone());
};
$('chaos').onclick = () => {
  chaos = chaos ? 0 : performance.now();
  $('chaos').setAttribute('aria-pressed', Boolean(chaos));
  $('chaos').textContent = chaos ? 'Calm the storm' : 'All at once';
};
$('size').onclick = () => begin(servers === 3 ? 5 : 3);
$('sound').onclick = () => $('sound').setAttribute('aria-pressed', sound.toggle());
$('help').onclick = () => $('about').showModal();
$('view').onclick = (event) => {
  const id = scene.pick(event.clientX / innerWidth, event.clientY / innerHeight);
  if (id !== null) strike(id);
};
addEventListener('pointermove', (event) => scene.pointer.set((event.clientX / innerWidth) * 2 - 1, 1 - (event.clientY / innerHeight) * 2));
addEventListener('resize', () => scene.resize());

begin(3);
story.say('Three servers keep the same data. The golden one leads.', true);
story.say('Strike it with lightning. Nothing will be lost.');
if (!location.hash.includes('still')) $('about').showModal();
if (!location.hash.includes("still")) requestAnimationFrame(frame);
// For tests.
window.parley = { scene, cluster, strike, rot, cut, frame, begin, get state() { return state; } };
