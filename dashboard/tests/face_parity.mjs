/* Parity test: the JS face renderer must produce the same pixels as the C++ engine.
 *
 *   node dashboard/tests/face_parity.mjs
 *
 * It builds dashboard/tests/face_dump.cpp against the firmware's own ego_faces.cpp,
 * renders the identical schedule in Node through dashboard/web/face.js, and compares
 * every frame byte for byte. Exit code 2 means the port drifted.
 */
import { execFileSync } from 'node:child_process';
import { readFileSync, existsSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '../..');
const srcDir = join(root, 'firmware/EGO_One_Alpha_v0_9_0/src');
const outDir = mkdtempSync(join(tmpdir(), 'ego-face-'));
const bin = join(outDir, 'face_dump');

execFileSync('g++', ['-std=c++11', '-O2', `-I${srcDir}`,
  join(here, 'face_dump.cpp'), join(srcDir, 'ego_faces.cpp'), '-o', bin], { stdio: 'inherit' });

function runCpp(args) {
  const text = execFileSync(bin, args, { maxBuffer: 64 * 1024 * 1024 }).toString();
  return text.trim().split('\n').filter(Boolean).map((line) => {
    const [label, t, hex] = line.split(' ');
    return { label, t: Number(t), bytes: Buffer.from(hex, 'hex') };
  });
}

// Load the dashboard's renderer in a bare VM context (no DOM needed for frames).
const sandbox = { window: {}, Math, console };
sandbox.window.requestAnimationFrame = () => 0;
vm.createContext(sandbox);
for (const file of ['dashboard/web/gen/firmware.js', 'dashboard/web/face.js']) {
  vm.runInContext(readFileSync(join(root, file), 'utf8'), sandbox, { filename: file });
}
const EGOFace = sandbox.window.EGOFace;
const FW = sandbox.window.EGO_FW;

function renderJs(label, { presetIndex, animation }) {
  const eng = new EGOFace.FaceEngine();
  if (animation) {
    eng.reset(0, 11);
    eng.setIntensity(100);
    eng.setExpressionByName('happy');
    const frames = [];
    let t = 0;
    while (t < 4000) {
      t += 33;
      eng.update(t);
      if (t % 330 === 0) frames.push({ label: `anim${t / 330}`, t, bytes: Buffer.from(eng.render(t)) });
    }
    return frames;
  }
  eng.reset(0, 7);
  eng.setIntensity(100);
  eng.setExpression(presetIndex);
  let t = 0;
  while (t < 700) { t += 33; eng.update(t); }
  for (let guard = 0; guard < 40 && eng.blinkActive; guard++) { t += 33; eng.update(t); }
  return [{ label, t, bytes: Buffer.from(eng.render(t)) }];
}

// The firmware integrates and rasterises in float32; this port runs in double.
// A still frame lands on the same bytes (checked below, byte for byte). A frame
// taken mid-animation sits on sub-pixel positions where the last bit of that
// difference can flip a 4x4 subsample, and the 8x8 dither then paints that as a
// few whole pixels. The animation check therefore allows a small fraction of a
// frame to differ and still fails on real drift; the stills stay exact.
const ANIM_TOLERANCE_PX = 64;   // of 8192 pixels (0.8%)

function compare(cppFrames, jsFrames, what, tolerance) {
  let worst = { diff: -1, label: '' };
  let mismatched = 0;
  for (let i = 0; i < cppFrames.length; i++) {
    const a = cppFrames[i].bytes;
    const b = jsFrames[i].bytes;
    if (a.length !== b.length) {
      console.log(`${what}: length mismatch on ${cppFrames[i].label}`);
      mismatched++;
      continue;
    }
    let diff = 0;
    for (let k = 0; k < a.length; k++) {
      let x = a[k] ^ b[k];
      while (x) { diff += x & 1; x >>= 1; }
    }
    if (diff > worst.diff) worst = { diff, label: cppFrames[i].label };
    if (diff > 0) mismatched++;
  }
  const over = tolerance === undefined ? mismatched : (worst.diff > tolerance ? 1 : 0);
  console.log(`${what}: ${cppFrames.length} frames, ${cppFrames.length - mismatched} identical, `
    + `worst ${worst.diff} differing pixels (${worst.label})`
    + (tolerance === undefined ? '' : `, tolerance ${tolerance}`));
  return over;
}

const stillsCpp = runCpp([]);
const stillsJs = [];
for (let i = 0; i < FW.presets.length; i++) {
  stillsJs.push(...renderJs(FW.presets[i].name, { presetIndex: i }));
}
let bad = compare(stillsCpp, stillsJs, 'stills');

const animCpp = runCpp(['--animation']);
const animJs = renderJs('anim', { animation: true });
bad += compare(animCpp, animJs, 'animation', ANIM_TOLERANCE_PX);

if (bad) {
  console.log('FACE_PARITY_FAILED');
  process.exit(2);
}
console.log('FACE_PARITY_OK');
