// Loads the compiled C++ and gives its functions JavaScript shapes.

export async function load(bytes) {
  let memory;
  const nothing = () => 0;
  // Only used to print a message before a failed assertion ends the program.
  const fd_write = (fd, list, count, done) => {
    const view = new DataView(memory.buffer);
    let size = 0;
    let line = '';
    for (let i = 0; i < count; i++) {
      const at = view.getUint32(list + 8 * i, true);
      const length = view.getUint32(list + 8 * i + 4, true);
      line += new TextDecoder().decode(new Uint8Array(memory.buffer, at, length));
      size += length;
    }
    console.error(line);
    view.setUint32(done, size, true);
    return 0;
  };
  const proc_exit = (code) => {
    throw new Error(`the program has ended with ${code}`);
  };
  const system = new Proxy({ fd_write, proc_exit }, { get: (known, name) => known[name] ?? nothing });
  const { instance } = await WebAssembly.instantiate(bytes, { wasi_snapshot_preview1: system });
  const c = instance.exports;
  memory = c.memory;
  c._initialize();
  const read = (at) => JSON.parse(new TextDecoder().decode(new Uint8Array(memory.buffer, at, c.size())));
  return {
    begin: c.begin,
    step: c.step,
    crash: c.crash,
    start: c.start,
    rot: c.rot,
    isolate: c.isolate,
    join: c.join,
    events: () => read(c.events()),
    state: () => read(c.state()),
  };
}
