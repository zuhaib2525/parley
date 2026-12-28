// Compiles the C++ and puts everything into one page: docs/index.html.
// Needs the WASI SDK (https://github.com/WebAssembly/wasi-sdk) in $WASI_SDK_PATH.

import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { build } from 'esbuild';

const sdk = process.env.WASI_SDK_PATH ?? '/opt/wasi-sdk';
const sources = ['codec', 'node', 'replica', 'storage', 'store'].map((name) => `../src/${name}.cc`);
execFileSync(`${sdk}/bin/clang++`, [
  ...['--target=wasm32-wasip1', '-mexec-model=reactor', '-std=c++20', '-O2', '-fno-exceptions'],
  ...['live.cc', ...sources, '../sim/disk.cc', '-Wl,--strip-all', '-o', 'program.wasm'],
], { stdio: 'inherit' });

const { outputFiles } = await build({
  entryPoints: ['main.js'],
  bundle: true,
  minify: true,
  write: false,
  format: 'esm',
  target: 'es2022',
  loader: { '.wasm': 'binary' },
  alias: { 'program.wasm': './program.wasm' },
  legalComments: 'none',
});

const font = (family, file, weight) => {
  const data = readFileSync(`node_modules/${file}`).toString('base64');
  return `@font-face { font-family: ${family}; font-weight: ${weight}; src: url(data:font/woff2;base64,${data}) format('woff2'); }`;
};
const fonts = [
  font('Gloock', '@fontsource/gloock/files/gloock-latin-400-normal.woff2', 400),
  font("'Instrument Sans Variable'", '@fontsource-variable/instrument-sans/files/instrument-sans-latin-wght-normal.woff2', '400 700'),
].join('\n');

const page = readFileSync('index.html', 'utf8')
  .replace('/*FONTS*/', () => fonts)
  .replace('/*SCRIPT*/', () => outputFiles[0].text.replaceAll('</script', '<\\/script'));
writeFileSync('../docs/index.html', page);
console.log(`docs/index.html, ${Math.round(page.length / 1024)} KB`);
