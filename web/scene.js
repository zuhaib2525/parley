import * as THREE from 'three';
import { EffectComposer } from 'three/examples/jsm/postprocessing/EffectComposer.js';
import { RenderPass } from 'three/examples/jsm/postprocessing/RenderPass.js';
import { ShaderPass } from 'three/examples/jsm/postprocessing/ShaderPass.js';
import { UnrealBloomPass } from 'three/examples/jsm/postprocessing/UnrealBloomPass.js';
import { OutputPass } from 'three/examples/jsm/postprocessing/OutputPass.js';
import { LineSegments2 } from 'three/examples/jsm/lines/LineSegments2.js';
import { LineSegmentsGeometry } from 'three/examples/jsm/lines/LineSegmentsGeometry.js';
import { LineMaterial } from 'three/examples/jsm/lines/LineMaterial.js';
import * as shaders from './shaders.js';

const MANY = 5;
const BRICKS = 24;
const TRAIL = 18;
const { Vector3, Color } = THREE;
const mix = (a, b, t) => a + (b - a) * t;
const add = { transparent: true, depthWrite: false, blending: THREE.AdditiveBlending };

// One colour for each term, so that a change of leader can be seen in the logs.
const TERMS = ['#ffb84d', '#4fd6c2', '#ff7f6b', '#9d8bff', '#f4e285', '#5cb3ff'].map((c) => new Color(c));
const RED = new Color('#ff1f2e');
export const termColor = (term) => `#${TERMS[(term - 1) % TERMS.length].getHexString()}`;

const PLACES = {
  3: [[-11.5, 1.5], [0, -6.5], [11.5, 1.5]],
  5: [[-17, 3], [-9.5, -6.5], [0, -11], [9.5, -6.5], [17, 3]],
};

function stripes() {
  const canvas = Object.assign(document.createElement('canvas'), { width: 256, height: 512 });
  const g = canvas.getContext('2d');
  for (let i = 0; i < 7; i++) {
    g.fillStyle = i % 2 ? '#a93226' : '#e9dcc4';
    g.fillRect(0, (i * 512) / 7, 256, 512 / 7 + 1);
  }
  // Weather runs down the walls.
  for (let i = 0; i < 900; i++) {
    g.fillStyle = `rgba(${Math.random() < 0.7 ? '20,18,30' : '255,250,235'},${Math.random() * 0.09})`;
    g.fillRect(Math.random() * 256, Math.random() * 512, 1 + Math.random() * 2, 10 + Math.random() * 90);
  }
  const texture = new THREE.CanvasTexture(canvas);
  texture.colorSpace = THREE.SRGBColorSpace;
  return texture;
}

function rock(seed) {
  const shape = new THREE.IcosahedronGeometry(2.5, 5);
  const p = shape.attributes.position;
  const v = new Vector3();
  for (let i = 0; i < p.count; i++) {
    v.fromBufferAttribute(p, i);
    const n = Math.sin(v.x * 2.1 + seed) * Math.cos(v.z * 2.7 - seed) + 0.6 * Math.sin(v.y * 4.3 + v.x * 3.1 + seed * 2);
    v.multiplyScalar(1 + n * 0.10);
    v.y = v.y > 0 ? v.y * 0.42 : v.y * 0.7;
    p.setXYZ(i, v.x, v.y, v.z);
  }
  shape.computeVertexNormals();
  return shape;
}

// A flash of lightning as a list of pieces, each thinner than the one it comes from.
function bolt(from, to, spread, depth = 0) {
  let line = [from, to];
  for (let s = spread; s > 0.12; s *= 0.52) {
    line = line.flatMap((p, i) => {
      if (i === 0) return [p];
      const middle = line[i - 1].clone().lerp(p, 0.5);
      middle.x += (Math.random() - 0.5) * s;
      middle.y += (Math.random() - 0.5) * s * 0.4;
      middle.z += (Math.random() - 0.5) * s;
      return [middle, p];
    });
  }
  const pieces = [line];
  for (let i = 0; depth < 2 && i < (depth ? 2 : 6); i++) {
    const start = line[Math.floor(Math.random() * line.length * 0.7)];
    const end = start.clone().add(new Vector3((Math.random() - 0.5) * 13, -4 - Math.random() * 7, (Math.random() - 0.5) * 9).multiplyScalar(depth ? 0.45 : 1));
    pieces.push(...bolt(start, end, spread * 0.45, depth + 1));
  }
  return pieces;
}

export class Scene {
  constructor(canvas, calm) {
    this.calm = calm;
    this.renderer = new THREE.WebGLRenderer({ canvas, antialias: false, powerPreference: 'high-performance' });
    this.renderer.toneMapping = THREE.ACESFilmicToneMapping;
    this.renderer.toneMappingExposure = 1.12;
    this.scene = new THREE.Scene();
    this.camera = new THREE.PerspectiveCamera(42, 1, 0.1, 400);
    this.pointer = new THREE.Vector2();
    this.gaze = new THREE.Vector2();
    this.time = 0;
    this.quality = 2;
    this.slow = 0;
    this.flash = 0;
    this.shake = 0;
    this.shock = 0;
    this.glitch = 0;
    this.strikeAt = new Vector3(0, 30, -20);
    this.towers = [];
    this.flights = [];
    this.sparks = [];
    this.bolts = [];
    this.rings = [];
    this.world = new THREE.Group();
    this.scene.add(this.world);

    this.uniforms = {
      time: { value: 0 },
      flash: { value: 0 },
      strike: { value: this.strikeAt },
      eye: { value: this.camera.position },
      lampAt: { value: Array.from({ length: MANY }, () => new Vector3(0, -999, 0)) },
      lampColor: { value: Array.from({ length: MANY }, () => new Color(0)) },
      rock: { value: Array.from({ length: MANY }, () => new THREE.Vector2(999, 999)) },
    };
    const dome = new THREE.Mesh(
      new THREE.SphereGeometry(300, 48, 24),
      new THREE.ShaderMaterial({ uniforms: this.uniforms, vertexShader: shaders.sky.vertex, fragmentShader: shaders.sky.fragment, side: THREE.BackSide, depthWrite: false }),
    );
    const water = new THREE.PlaneGeometry(260, 270, 300, 310).rotateX(-Math.PI / 2).translate(0, 0, -15);
    const sea = new THREE.Mesh(water, new THREE.ShaderMaterial({ uniforms: this.uniforms, vertexShader: shaders.sea.vertex, fragmentShader: shaders.sea.fragment }));
    sea.frustumCulled = false;
    this.scene.add(dome, sea);

    this.scene.add(new THREE.HemisphereLight('#3a4a86', '#070b18', 0.75));
    const moon = new THREE.DirectionalLight('#8fa8ff', 0.85);
    moon.position.set(-14, 22, 16);
    this.bang = new THREE.PointLight('#cdd4ff', 0, 90, 1.1);
    this.scene.add(moon, this.bang);

    this.addRain();
    this.dots = this.addPoints(9000);

    this.composer = new EffectComposer(this.renderer, new THREE.WebGLRenderTarget(1, 1, { type: THREE.HalfFloatType, samples: 4 }));
    this.composer.addPass(new RenderPass(this.scene, this.camera));
    this.bloom = new UnrealBloomPass(new THREE.Vector2(1, 1), 0.62, 0.72, 0.62);
    this.composer.addPass(this.bloom);
    this.composer.addPass(new OutputPass());
    this.finish = new ShaderPass(shaders.finish);
    this.composer.addPass(this.finish);
    this.resize();
  }

  resize() {
    const { clientWidth: w, clientHeight: h } = this.renderer.domElement;
    const ratio = Math.min(devicePixelRatio, this.quality);
    this.renderer.setPixelRatio(ratio);
    this.renderer.setSize(w, h, false);
    this.composer.setPixelRatio(ratio);
    this.composer.setSize(w, h);
    this.camera.aspect = w / h;
    // Narrow windows need a wider lens and more distance to show all towers.
    this.camera.fov = this.camera.aspect < 0.8 ? 62 : 42;
    this.distance = Math.max(1, (this.camera.aspect < 0.8 ? 0.95 : 1.45) / this.camera.aspect);
    this.camera.updateProjectionMatrix();
    this.dots.material.uniforms.scale.value = h * ratio * 1.25;
    for (const b of this.bolts) b.line.material.resolution.set(w, h);
  }

  addPoints(count) {
    const geometry = new THREE.BufferGeometry();
    const make = (name, size) => geometry.setAttribute(name, new THREE.BufferAttribute(new Float32Array(count * size), size).setUsage(THREE.DynamicDrawUsage));
    make('position', 3);
    make('size', 1);
    make('tint', 4);
    const material = new THREE.ShaderMaterial({ ...add, uniforms: { scale: { value: 1 } }, vertexShader: shaders.points.vertex, fragmentShader: shaders.points.fragment });
    const mesh = new THREE.Points(geometry, material);
    mesh.frustumCulled = false;
    mesh.renderOrder = 5;
    this.scene.add(mesh);
    let used = 0;
    const { position, size, tint } = geometry.attributes;
    return {
      material,
      put(p, s, c, a) {
        if (used === count || a <= 0.004) return;
        position.setXYZ(used, p.x, p.y, p.z);
        size.setX(used, s);
        tint.setXYZW(used++, c.r, c.g, c.b, a);
      },
      show() {
        geometry.setDrawRange(0, used);
        for (const attribute of [position, size, tint]) attribute.needsUpdate = true;
        used = 0;
      },
    };
  }

  addRain() {
    const drops = 2600;
    const at = new Float32Array(drops * 6);
    const end = new Float32Array(drops * 2);
    for (let i = 0; i < drops; i++) {
      const p = [(Math.random() - 0.5) * 70, Math.random() * 40, (Math.random() - 0.65) * 60];
      at.set([...p, ...p], i * 6);
      end[i * 2 + 1] = 1;
    }
    const geometry = new THREE.BufferGeometry();
    geometry.setAttribute('position', new THREE.BufferAttribute(at, 3));
    geometry.setAttribute('end', new THREE.BufferAttribute(end, 1));
    const material = new THREE.ShaderMaterial({
      ...add,
      uniforms: this.uniforms,
      vertexShader: `attribute float end; uniform float time; varying float a;
        void main() { vec3 p = position; float v = 34.0 + fract(p.x * 13.7) * 14.0; p.y = mod(p.y - time * v, 40.0) - 1.0;
          p.x -= (40.0 - p.y) * 0.16; p += end * vec3(-0.13, 0.85, 0.0); a = 1.0 - end; gl_Position = projectionMatrix * modelViewMatrix * vec4(p, 1.0); }`,
      fragmentShader: `varying float a; uniform float flash; void main() { gl_FragColor = vec4(vec3(0.42, 0.50, 0.72) * a * (0.17 + flash * 0.6), 1.0); }`,
    });
    const rain = new THREE.LineSegments(geometry, material);
    rain.frustumCulled = false;
    this.scene.add(rain);
  }

  build(count) {
    this.world.clear();
    this.flights = [];
    this.walls ??= stripes();
    const iron = new THREE.MeshStandardMaterial({ color: '#1a2036', roughness: 0.5, metalness: 0.6 });
    const roof = new THREE.MeshStandardMaterial({ color: '#8c2a22', roughness: 0.55 });
    const stone = new THREE.MeshStandardMaterial({ color: '#232a3f', roughness: 0.9, flatShading: true });
    const wall = new THREE.MeshStandardMaterial({ map: this.walls, roughness: 0.75 });
    this.towers = PLACES[count].map(([x, z], id) => {
      const group = new THREE.Group();
      group.position.set(x, 0, z);
      const put = (shape, material, y) => {
        const mesh = new THREE.Mesh(shape, material);
        mesh.position.y = y;
        mesh.userData.id = id;
        group.add(mesh);
        return mesh;
      };
      const outline = [[1.05, 0], [0.98, 0.3], [0.82, 1.6], [0.7, 3.2], [0.62, 4.6], [0.6, 5.2]].map(([r, y]) => new THREE.Vector2(r, y));
      put(rock(id * 3.7 + 1), stone, 0.15);
      put(new THREE.LatheGeometry(outline, 40), wall, 0.9);
      put(new THREE.CylinderGeometry(0.95, 0.72, 0.22, 32), iron, 6.2);
      const rail = put(new THREE.TorusGeometry(0.92, 0.025, 6, 40), iron, 6.62);
      rail.rotation.x = Math.PI / 2;
      for (let i = 0; i < 12; i++) {
        const post = put(new THREE.CylinderGeometry(0.018, 0.018, 0.36, 5), iron, 6.46);
        post.position.x = Math.cos((i / 12) * 6.283) * 0.92;
        post.position.z = Math.sin((i / 12) * 6.283) * 0.92;
        const bar = put(new THREE.CylinderGeometry(0.022, 0.022, 0.86, 5), iron, 6.78);
        bar.position.x = Math.cos((i / 12) * 6.283) * 0.47;
        bar.position.z = Math.sin((i / 12) * 6.283) * 0.47;
      }
      put(new THREE.ConeGeometry(0.72, 0.62, 32), roof, 7.5);
      put(new THREE.SphereGeometry(0.09, 12, 8), iron, 7.86);
      const glass = new THREE.MeshBasicMaterial({ color: '#000000' });
      put(new THREE.SphereGeometry(0.33, 24, 16), glass, 6.78);
      const windows = new THREE.MeshBasicMaterial({ color: '#000000' });
      for (const [y, r] of [[2.4, 0.86], [3.9, 0.72], [5.2, 0.645]]) {
        const pane = put(new THREE.PlaneGeometry(0.2, 0.34), windows, y);
        pane.position.z = r + 0.02;
      }
      const light = new THREE.PointLight('#ffc36b', 0, 26, 1.6);
      light.position.y = 6.8;
      group.add(light);
      const beams = new THREE.Group();
      beams.position.y = 6.8;
      const cone = new THREE.CylinderGeometry(0.16, 2.6, 21, 40, 1, true).translate(0, -10.5, 0).rotateZ(Math.PI / 2);
      const ray = new THREE.ShaderMaterial({ ...add, side: THREE.DoubleSide, uniforms: { color: { value: new Color() }, power: { value: 0 } }, vertexShader: shaders.beam.vertex, fragmentShader: shaders.beam.fragment });
      for (const turn of [0, Math.PI]) {
        const half = new THREE.Mesh(cone, ray);
        half.rotation.y = turn;
        beams.add(half);
      }
      group.add(beams);

      // The log stands beside the tower, the newest entry on top.
      const bricks = new THREE.InstancedMesh(new THREE.BoxGeometry(1.25, 0.165, 0.5), new THREE.ShaderMaterial({ transparent: true, vertexShader: shaders.brick.vertex, fragmentShader: shaders.brick.fragment }), BRICKS);
      bricks.position.set(x < -1 ? -2.15 : 2.15, 1.35, 0.9);
      bricks.frustumCulled = false;
      for (let i = 0; i < BRICKS; i++) bricks.setColorAt(i, new Color(0));
      group.add(bricks);
      this.world.add(group);
      this.uniforms.rock.value[id].set(x, z);
      const lamp = new Vector3(x, 6.8, z);
      return { id, group, glass, windows, light, beams, ray, bricks, lamp, state: null, glow: 0, color: new Color('#ffc36b'), top: 0, heat: new Float32Array(BRICKS * 4), smoke: 0, bob: 0, turn: id * 1.3 };
    });
    for (let i = count; i < MANY; i++) {
      this.uniforms.lampAt.value[i].set(0, -999, 0);
      this.uniforms.lampColor.value[i].setRGB(0, 0, 0);
      this.uniforms.rock.value[i].set(999, 999);
    }
  }

  show(state) {
    state.nodes.forEach((node, id) => {
      const tower = this.towers[id];
      const before = tower.state;
      // An entry that has just come back glows for a moment.
      if (before?.log && node.log) {
        const old = before.last - before.log.length + 1;
        const now = node.last - node.log.length + 1;
        node.log.forEach((term, i) => {
          const was = before.log[now + i - old];
          if (was < 0 && term > 0) tower.heat[(now + i) % tower.heat.length] = 1;
        });
      }
      tower.state = node;
    });
  }

  // A message on its way. `strength` makes important ones larger.
  fly(from, to, seconds, color, strength, lost) {
    const a = this.towers[from].lamp;
    const b = this.towers[to].lamp;
    const lift = 1.6 + a.distanceTo(b) * (0.13 + Math.random() * 0.07);
    const side = (Math.random() - 0.5) * 1.6;
    const middle = a.clone().lerp(b, 0.5).add(new Vector3(side, lift, side));
    this.flights.push({ curve: new THREE.QuadraticBezierCurve3(a, middle, b), t: 0, seconds, color: new Color(color), strength, lost });
  }

  spray(at, count, color, speed, size, life) {
    for (let i = 0; i < count; i++) {
      const way = new Vector3().randomDirection().multiplyScalar(speed * (0.25 + Math.random()));
      way.y = Math.abs(way.y) * 1.1;
      this.sparks.push({ at: at.clone(), way, color, size: size * (0.5 + Math.random()), life, age: Math.random() * life * 0.2, fall: 9 });
    }
  }

  ring(id, color) {
    const mesh = new THREE.Mesh(new THREE.RingGeometry(0.96, 1, 72), new THREE.MeshBasicMaterial({ ...add, color, side: THREE.DoubleSide }));
    mesh.position.copy(this.towers[id].lamp);
    mesh.rotation.x = -Math.PI / 2;
    this.scene.add(mesh);
    this.rings.push({ mesh, age: 0 });
  }

  strike(id) {
    const { lamp } = this.towers[id];
    const from = lamp.clone().add(new Vector3((Math.random() - 0.5) * 12, 27, -8));
    const line = [];
    const fine = [];
    bolt(from, lamp.clone().add(new Vector3(0, 1, 0)), 6).forEach((piece, i) => {
      for (let k = 1; k < piece.length; k++) (i ? fine : line).push(...piece[k - 1].toArray(), ...piece[k].toArray());
    });
    for (const [points, width] of [[line, 5.5], [fine, 1.8]]) {
      const material = new LineMaterial({ color: new Color(3.2, 3.3, 5), linewidth: width, transparent: true, depthWrite: false, blending: THREE.AdditiveBlending });
      const { clientWidth, clientHeight } = this.renderer.domElement;
      material.resolution.set(clientWidth, clientHeight);
      const mesh = new LineSegments2(new LineSegmentsGeometry().setPositions(points), material);
      mesh.frustumCulled = false;
      this.scene.add(mesh);
      this.bolts.push({ line: mesh, age: 0 });
    }
    this.flash = this.calm ? 0.25 : 1;
    this.shake = this.calm ? 0 : 1;
    this.shock = this.calm ? 0 : 1;
    this.strikeAt.copy(from);
    this.bang.position.copy(lamp).add(new Vector3(0, 2.5, 2));
    this.spray(lamp, 260, new Color('#ffd9a0'), 11, 0.34, 1.5);
    this.spray(lamp, 90, new Color('#b9c4ff'), 6, 0.55, 0.9);
    this.ring(id, '#cfd6ff');
    this.towers[id].smoke = 1;
  }

  spoil(id) {
    this.glitch = this.calm ? 0.15 : 1;
    this.spray(this.towers[id].lamp.clone().setY(3), 140, RED, 5, 0.36, 1.4);
  }

  pick(x, y) {
    const ray = new THREE.Raycaster();
    ray.setFromCamera(new THREE.Vector2(x * 2 - 1, 1 - y * 2), this.camera);
    let best = null;
    for (const { id, group } of this.towers) {
      const box = new THREE.Box3(new Vector3(-2.8, 0, -1.5).add(group.position), new Vector3(2.8, 8.4, 1.8).add(group.position));
      const hit = ray.ray.intersectBox(box, new Vector3());
      const d = hit?.distanceTo(this.camera.position);
      if (hit && (!best || d < best.d)) best = { id, d };
    }
    return best?.id ?? null;
  }

  // Where to put the label of a tower, in pixels.
  place(id) {
    const { group } = this.towers[id];
    const p = group.position.clone().setY(9.1).project(this.camera);
    const { clientWidth, clientHeight } = this.renderer.domElement;
    return [((p.x + 1) / 2) * clientWidth, ((1 - p.y) / 2) * clientHeight];
  }

  drawTower(tower, dt) {
    const { state, id } = tower;
    if (!state) return;
    const up = state.up;
    const leads = up && state.leads;
    const alone = up && !state.follows;
    const flicker = alone ? 0.35 + 0.65 * Math.abs(Math.sin(this.time * 7 + id)) : 1;
    const goal = up ? (leads ? 1 : 0.5 * flicker) : 0;
    tower.glow = mix(tower.glow, goal, 1 - Math.exp(-dt * (goal < tower.glow ? 14 : 3)));
    const color = new Color(alone && !leads ? '#b59bff' : leads ? '#ffc36b' : '#9fd4ff');
    tower.color.lerp(color, 1 - Math.exp(-dt * 5));
    const { glow } = tower;
    tower.glass.color.copy(tower.color).multiplyScalar(0.03 + glow * 4.2);
    tower.windows.color.set('#ffb765').multiplyScalar(up ? 0.9 + 0.5 * glow : 0.015);
    tower.light.color.copy(tower.color);
    tower.light.intensity = glow * 70;
    tower.turn += dt * (leads ? 0.6 : 0.2);
    tower.beams.rotation.y = -tower.turn;
    tower.ray.uniforms.color.value.copy(tower.color);
    // From inside, a beam would fill the whole view. It turns into a flare instead.
    const way = tower.lamp.clone().sub(this.camera.position).normalize();
    const facing = Math.abs(Math.cos(tower.turn) * way.x + Math.sin(tower.turn) * way.z);
    const flare = THREE.MathUtils.smoothstep(facing, 0.6, 0.96);
    tower.ray.uniforms.power.value = glow * (leads ? 1.3 : 0.16) * (1 - flare);
    if (leads) this.dots.put(tower.lamp, 5 + flare * 7, tower.color, glow * flare * 0.3);
    this.uniforms.lampAt.value[id].copy(tower.lamp);
    this.uniforms.lampColor.value[id].copy(tower.color).multiplyScalar(glow * (leads ? 1.5 : 0.8));
    this.dots.put(tower.lamp, 3.4, tower.color, glow * 0.34);

    if (!up || tower.smoke > 0) {
      if (Math.random() < dt * 26) {
        const at = tower.lamp.clone().add(new Vector3((Math.random() - 0.5) * 0.5, 0.4, 0));
        this.sparks.push({ at, way: new Vector3(-0.7 + Math.random() * 0.4, 1.3 + Math.random(), 0), color: new Color('#5a5470'), size: 1.1, life: 2.6, age: 0, fall: 0, grow: 1.6 });
      }
      tower.smoke = Math.max(0, tower.smoke - dt * 0.6);
    }

    const log = state.log ?? tower.last?.log ?? [];
    const last = state.last ?? tower.last?.last ?? 0;
    if (up) tower.last = state;
    tower.top = Math.abs(last - tower.top) > 30 ? last : mix(tower.top, last, 1 - Math.exp(-dt * 7));
    const first = last - log.length + 1;
    const m = new THREE.Matrix4();
    const tint = new Color();
    for (let i = 0; i < BRICKS; i++) {
      const index = last - i;
      const term = log[index - first];
      const height = index - Math.max(1, tower.top - BRICKS + 3);
      const edge = Math.min(1, Math.max(0, (height + 1) / 5));
      if (term === undefined || edge <= 0) {
        m.makeScale(0, 0, 0);
      } else {
        const bad = term < 0;
        const heat = tower.heat[index % tower.heat.length];
        const wide = bad ? 0.82 + 0.25 * Math.random() : 1 + heat * 0.35;
        m.makeScale(wide, 1, 1).setPosition(bad ? (Math.random() - 0.5) * 0.16 : 0, height * 0.225, 0);
        tint.copy(bad ? RED : TERMS[(term - 1) % TERMS.length]);
        const sure = !up || index <= (state.commit ?? 0);
        const strength = up ? (bad ? 2.2 + Math.sin(this.time * 24) : sure ? 1.05 : 0.24 + 0.14 * Math.sin(this.time * 9)) : 0.05;
        tint.multiplyScalar(strength * edge + heat * 3.4);
      }
      tower.bricks.setMatrixAt(i, m);
      tower.bricks.setColorAt(i, tint);
    }
    for (let i = 0; i < tower.heat.length; i++) tower.heat[i] = Math.max(0, tower.heat[i] - dt * 0.8);
    tower.bricks.instanceMatrix.needsUpdate = true;
    tower.bricks.instanceColor.needsUpdate = true;
  }

  // Gives up some sharpness if the machine cannot keep up.
  pace(dt) {
    this.slow = mix(this.slow, dt > 1 / 45 ? 1 : 0, 0.02);
    if (this.slow < 0.6 || this.quality <= 0.75) return;
    this.quality = Math.max(0.75, Math.min(this.quality, devicePixelRatio) * 0.8);
    this.slow = 0;
    this.resize();
  }

  draw(dt) {
    this.time += dt;
    this.uniforms.time.value = this.time;
    this.flash *= Math.exp(-dt * 4.2);
    const strobe = this.flash > 0.5 && !this.calm ? 0.7 + 0.3 * Math.sin(this.time * 60) : 1;
    this.uniforms.flash.value = this.flash * strobe;
    this.bang.intensity = this.flash * strobe * 420;
    this.shake *= Math.exp(-dt * 3.4);
    this.shock *= Math.exp(-dt * 3.2);
    this.glitch *= Math.exp(-dt * 1.7);
    this.finish.uniforms.time.value = this.time;
    this.finish.uniforms.shock.value = this.shock;
    this.finish.uniforms.glitch.value = this.glitch > 0.02 ? this.glitch : 0;

    this.gaze.lerp(this.pointer, 1 - Math.exp(-dt * 2));
    const swing = Math.sin(this.time * 0.09) * 0.16 + this.gaze.x * 0.22;
    const wide = this.towers.length === 5 ? 1.42 : 1;
    const reach = 29 * this.distance * wide;
    this.camera.position.set(Math.sin(swing) * reach, 6.6 + this.gaze.y * 2.2 + Math.sin(this.time * 0.5) * 0.25, Math.cos(swing) * reach);
    this.camera.position.x += Math.sin(this.time * 71) * this.shake * 0.35;
    this.camera.position.y += Math.sin(this.time * 83) * this.shake * 0.3;
    this.camera.lookAt(0, 5.0, -3);

    for (const tower of this.towers) this.drawTower(tower, dt);

    const p = new Vector3();
    this.flights = this.flights.filter((flight) => {
      flight.t += dt / flight.seconds;
      const end = flight.lost ? 0.5 : 1;
      if (flight.t >= end) {
        flight.curve.getPoint(end, p);
        if (flight.lost) this.spray(p, 9, new Color('#ff5a4a'), 2.6, 0.2, 0.6);
        return false;
      }
      for (let i = 0; i < TRAIL; i++) {
        const t = flight.t - i * 0.011 * (1 + flight.strength);
        if (t < 0) break;
        flight.curve.getPoint(t * t * (3 - 2 * t), p);
        const fade = (1 - i / TRAIL) ** 2;
        this.dots.put(p, (0.16 + 0.3 * flight.strength) * (0.4 + 0.9 * fade), flight.color, fade * (0.35 + flight.strength));
      }
      return true;
    });
    this.sparks = this.sparks.filter((s) => {
      s.age += dt;
      s.way.y -= s.fall * dt;
      s.at.addScaledVector(s.way, dt);
      if (s.age > s.life || s.at.y < -0.4) return false;
      const left = 1 - s.age / s.life;
      this.dots.put(s.at, s.size * (s.grow ? 1 + s.age * s.grow : left), s.color, s.grow ? left * 0.10 : left);
      return true;
    });
    this.bolts = this.bolts.filter((b) => {
      b.age += dt;
      b.line.material.opacity = Math.max(0, 1 - b.age * 2.3) * (0.55 + 0.45 * Math.random());
      if (b.age < 0.44) return true;
      this.scene.remove(b.line);
      b.line.geometry.dispose();
      b.line.material.dispose();
      return false;
    });
    this.rings = this.rings.filter((r) => {
      r.age += dt;
      r.mesh.scale.setScalar(1 + r.age * 9);
      r.mesh.material.opacity = Math.max(0, 1 - r.age / 1.1);
      if (r.age < 1.1) return true;
      this.scene.remove(r.mesh);
      r.mesh.geometry.dispose();
      r.mesh.material.dispose();
      return false;
    });
    this.dots.show();
    this.composer.render(dt);
  }
}
