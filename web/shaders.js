export const waves = `
  uniform float time;
  // Direction, steepness and length of each wave.
  const vec4 W[6] = vec4[6](
    vec4(1.0, 0.25, 0.17, 19.0), vec4(0.7, 0.8, 0.15, 11.0), vec4(-0.35, 1.0, 0.13, 7.1),
    vec4(1.0, -0.6, 0.12, 4.3), vec4(-0.9, 0.3, 0.09, 2.6), vec4(0.2, -1.0, 0.08, 1.7));
  vec3 swell(vec2 at, out vec3 normal) {
    vec3 p = vec3(at.x, 0.0, at.y), t = vec3(1.0, 0.0, 0.0), b = vec3(0.0, 0.0, 1.0);
    for (int i = 0; i < 6; i++) {
      vec2 d = normalize(W[i].xy);
      float k = 6.28318 / W[i].w, a = W[i].z / k, f = k * (dot(d, at) - sqrt(5.2 / k) * time);
      float s = sin(f), c = cos(f), h = W[i].z;
      p += vec3(d.x * a * c, a * s, d.y * a * c);
      t += vec3(-d.x * d.x * h * s, d.x * h * c, -d.x * d.y * h * s);
      b += vec3(-d.x * d.y * h * s, d.y * h * c, -d.y * d.y * h * s);
    }
    normal = normalize(cross(b, t));
    return p;
  }`;

const noise = `
  float hash(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
  float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
  }
  float fbm(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 6; i++) { v += a * noise(p); p = mat2(1.6, 1.2, -1.2, 1.6) * p; a *= 0.5; }
    return v;
  }`;

export const sky = {
  vertex: `varying vec3 way; void main() { way = position; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }`,
  fragment: `
    varying vec3 way; uniform float time, flash; uniform vec3 strike;
    ${noise}
    void main() {
      vec3 d = normalize(way);
      float h = max(d.y, 0.0);
      vec3 c = mix(vec3(0.070, 0.050, 0.098), vec3(0.014, 0.024, 0.066), smoothstep(0.0, 0.30, h));
      c = mix(c, vec3(0.005, 0.009, 0.028), smoothstep(0.25, 0.9, h));
      c += vec3(0.36, 0.13, 0.07) * exp(-h * 21.0) * (0.55 + 0.45 * smoothstep(-0.4, 0.9, d.x));
      // Clouds on a plane high above, thicker towards the horizon.
      vec2 p = d.xz / (h + 0.13) * 1.15;
      float a = fbm(p * 0.85 + vec2(time * 0.012, time * 0.005));
      float b = fbm(p * 1.9 + a * 1.8 - vec2(time * 0.02, 0.0));
      float cloud = smoothstep(0.36, 0.80, a * 0.62 + b * 0.5) * smoothstep(0.004, 0.075, h);
      vec2 grid = d.xz / (h + 0.4) * 90.0, cell = floor(grid);
      vec2 off = fract(grid) - 0.3 - 0.4 * vec2(hash(cell + 3.0), hash(cell + 9.0));
      float star = step(0.985, hash(cell)) * exp(-dot(off, off) * 90.0) * smoothstep(0.10, 0.4, h);
      c += star * vec3(0.9, 0.85, 0.75) * (0.55 + 0.45 * sin(time * 2.0 + hash(cell + 7.0) * 40.0)) * (1.0 - cloud);
      vec3 dark = mix(vec3(0.007, 0.010, 0.026), vec3(0.036, 0.036, 0.070), b);
      c = mix(c, dark, cloud * 0.92);
      float near = pow(max(dot(d, normalize(strike)), 0.0), 7.0);
      c += flash * vec3(0.62, 0.66, 1.0) * (near * (0.35 + 1.5 * b * cloud) + 0.10);
      gl_FragColor = vec4(c, 1.0);
    }`,
};

export const sea = {
  vertex: `
    ${waves}
    varying vec3 at, up;
    void main() {
      vec3 n; at = swell(position.xz, n); up = n;
      gl_Position = projectionMatrix * viewMatrix * vec4(at, 1.0);
    }`,
  fragment: `
    #define MANY 5
    varying vec3 at, up;
    uniform float time, flash; uniform vec3 eye, lampAt[MANY], lampColor[MANY], strike; uniform vec2 rock[MANY];
    ${noise}
    void main() {
      vec2 q = at.xz;
      // Ripples too small for the mesh.
      float e = 0.07;
      float r0 = fbm(q * 1.5 + time * 0.35), rx = fbm((q + vec2(e, 0)) * 1.5 + time * 0.35), rz = fbm((q + vec2(0, e)) * 1.5 + time * 0.35);
      float far = length(eye - at);
      vec3 n = normalize(up + vec3(r0 - rx, 0.0, r0 - rz) * 4.2 * exp(-far * 0.016));
      vec3 v = normalize(eye - at);
      float fresnel = 0.03 + 0.97 * pow(1.0 - max(dot(n, v), 0.0), 5.0);
      vec3 deep = mix(vec3(0.002, 0.008, 0.018), vec3(0.006, 0.042, 0.062), smoothstep(-1.1, 1.5, at.y));
      vec3 mirror = reflect(-v, n);
      vec3 above = mix(vec3(0.085, 0.050, 0.078), vec3(0.010, 0.017, 0.045), smoothstep(0.0, 0.42, mirror.y));
      vec3 c = mix(deep, above, fresnel * 0.9);
      for (int i = 0; i < MANY; i++) {
        vec3 to = lampAt[i] - at; float d2 = dot(to, to); vec3 l = to / sqrt(d2);
        // The glitter below a light is long because every wave shows it once.
        vec3 half_ = normalize(l + v);
        float s = pow(max(dot(n, half_), 0.0), 210.0) * 3.4 + pow(max(dot(n, half_), 0.0), 26.0) * 0.10;
        c += lampColor[i] * (s + max(dot(n, l), 0.0) * 0.045) * 26.0 / (16.0 + d2 * 0.42);
        float shore = length(q - rock[i]);
        float ring = smoothstep(3.6, 1.9, shore + r0 * 1.2 - 0.25 * sin(time * 1.4 + r0 * 6.0));
        c += ring * vec3(0.17, 0.22, 0.28) * (0.2 + 0.5 * noise(q * 5.0 - time)) * step(-0.5, lampColor[i].r + 1.0);
      }
      float crest = smoothstep(0.62, 1.55, at.y + (r0 - 0.5) * 1.6);
      c += crest * vec3(0.10, 0.135, 0.18) * (0.35 + 0.65 * noise(q * 7.0));
      c += flash * vec3(0.30, 0.34, 0.55) * (0.16 + pow(max(dot(n, normalize(normalize(strike - at) + v)), 0.0), 40.0));
      vec3 haze = vec3(0.075, 0.047, 0.078);
      c = mix(c, haze, 1.0 - exp(-pow(far * 0.0105, 2.2)));
      gl_FragColor = vec4(c, 1.0);
    }`,
};

export const beam = {
  vertex: `varying vec2 at; varying float side;
    void main() { at = uv; vec4 p = modelViewMatrix * vec4(position, 1.0); vec3 n = normalize(normalMatrix * normal);
      side = abs(dot(n, normalize(-p.xyz))); gl_Position = projectionMatrix * p; }`,
  fragment: `varying vec2 at; varying float side; uniform vec3 color; uniform float power;
    void main() { float a = pow(clamp(at.y, 0.001, 1.0), 1.7) * pow(clamp(side, 0.001, 1.0), 1.6) * power; gl_FragColor = vec4(color * a, a); }`,
};

export const brick = {
  vertex: `varying vec2 at; varying vec3 tint; varying float light;
    void main() { at = uv; tint = instanceColor; light = 0.55 + 0.45 * normal.z + 0.5 * max(normal.y, 0.0);
      gl_Position = projectionMatrix * modelViewMatrix * instanceMatrix * vec4(position, 1.0); }`,
  // Glass that is lit from within, brightest along its edges. Antialiasing can ask for places
  // just outside of a face, hence the max.
  fragment: `varying vec2 at; varying vec3 tint; varying float light;
    void main() { vec2 d = max(min(at, 1.0 - at), 0.0) * vec2(7.0, 1.6); float edge = exp(-min(d.x, d.y) * 5.0);
      float sheen = 0.20 + 0.16 * smoothstep(0.2, 1.0, at.x + at.y * 0.6);
      gl_FragColor = vec4(tint * light * (sheen + edge * 1.25), 0.72); }`,
};

export const points = {
  vertex: `attribute float size; attribute vec4 tint; varying vec4 color; uniform float scale;
    void main() { color = tint; vec4 p = modelViewMatrix * vec4(position, 1.0); gl_PointSize = min(size * scale / -p.z, 220.0); gl_Position = projectionMatrix * p; }`,
  fragment: `varying vec4 color;
    void main() { float d = length(gl_PointCoord - 0.5) * 2.0; float a = exp(-d * d * 4.5) - 0.011; if (a <= 0.0) discard; gl_FragColor = vec4(color.rgb * color.a * a, a * color.a); }`,
};

export const finish = {
  uniforms: { tDiffuse: { value: null }, time: { value: 0 }, shock: { value: 0 }, glitch: { value: 0 } },
  vertexShader: `varying vec2 at; void main() { at = uv; gl_Position = vec4(position.xy, 0.0, 1.0); }`,
  fragmentShader: `
    varying vec2 at; uniform sampler2D tDiffuse; uniform float time, shock, glitch;
    float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
    void main() {
      vec2 p = at, m = at - 0.5;
      float row = floor(at.y * 46.0), jump = step(0.86, hash(vec2(row, floor(time * 17.0))));
      p.x += glitch * jump * (hash(vec2(row, floor(time * 17.0) + 3.0)) - 0.5) * 0.11;
      vec2 split = m * (0.0016 + shock * 0.016) + vec2(glitch * 0.006 * jump, 0.0);
      vec3 c = vec3(texture2D(tDiffuse, p + split).r, texture2D(tDiffuse, p).g, texture2D(tDiffuse, p - split).b);
      c *= 1.0 - dot(m, m) * 0.85;
      c += (hash(at * 913.0 + fract(time)) - 0.5) * 0.022;
      gl_FragColor = vec4(c, 1.0);
    }`,
};
