// Everything is synthesised, so there are no files to load.

export class Sound {
  toggle() {
    if (!this.context) this.open();
    this.on = !this.on;
    this.out.gain.setTargetAtTime(this.on ? 0.8 : 0, this.context.currentTime, 0.2);
    return this.on;
  }

  open() {
    const c = (this.context = new AudioContext());
    this.out = c.createGain();
    this.out.gain.value = 0;
    this.out.connect(c.destination);
    this.noise = c.createBuffer(1, c.sampleRate * 4, c.sampleRate);
    const data = this.noise.getChannelData(0);
    for (let i = 0; i < data.length; i++) data[i] = Math.random() * 2 - 1;
    // Rain and, an octave of noise lower, the sea.
    this.wind('highpass', 2600, 0.035, 0);
    const swell = this.wind('lowpass', 260, 0.16, 0);
    const slow = c.createOscillator();
    const depth = c.createGain();
    slow.frequency.value = 0.11;
    depth.gain.value = 0.07;
    slow.connect(depth).connect(swell.gain);
    slow.start();
  }

  wind(type, frequency, volume, length) {
    const c = this.context;
    const source = c.createBufferSource();
    source.buffer = this.noise;
    source.loop = true;
    const filter = c.createBiquadFilter();
    filter.type = type;
    filter.frequency.value = frequency;
    const gain = c.createGain();
    gain.gain.value = volume;
    source.connect(filter).connect(gain).connect(this.out);
    source.start(0, Math.random() * 3);
    if (length) source.stop(c.currentTime + length);
    return { gain: gain.gain, frequency: filter.frequency };
  }

  tone(type, from, to, volume, length, delay = 0) {
    const c = this.context;
    const at = c.currentTime + delay;
    const osc = c.createOscillator();
    const gain = c.createGain();
    osc.type = type;
    osc.frequency.setValueAtTime(from, at);
    osc.frequency.exponentialRampToValueAtTime(to, at + length);
    gain.gain.setValueAtTime(0, at);
    gain.gain.linearRampToValueAtTime(volume, at + Math.min(0.03, length / 4));
    gain.gain.exponentialRampToValueAtTime(0.0001, at + length);
    osc.connect(gain).connect(this.out);
    osc.start(at);
    osc.stop(at + length);
  }

  thunder() {
    if (!this.on) return;
    const now = this.context.currentTime;
    const crack = this.wind('highpass', 900, 0.7, 0.5);
    crack.gain.exponentialRampToValueAtTime(0.001, now + 0.35);
    const roll = this.wind('lowpass', 420, 1.1, 4);
    roll.frequency.exponentialRampToValueAtTime(60, now + 3.4);
    roll.gain.exponentialRampToValueAtTime(0.001, now + 3.8);
    this.tone('sine', 70, 28, 0.9, 1.6);
  }

  crackle() {
    if (!this.on) return;
    for (let i = 0; i < 16; i++) this.tone('square', 90 + Math.random() * 1500, 60, 0.05, 0.05, i * 0.04 + Math.random() * 0.03);
  }

  snap() {
    if (this.on) this.tone('sawtooth', 900, 50, 0.16, 0.35);
  }

  horn() {
    if (!this.on) return;
    for (const f of [98, 147, 196.5]) this.tone('triangle', f, f * 0.995, 0.16, 2.2);
  }

  chime() {
    if (!this.on) return;
    [523, 659, 784, 1047].forEach((f, i) => this.tone('sine', f, f, 0.11, 1.4, i * 0.09));
  }
}
