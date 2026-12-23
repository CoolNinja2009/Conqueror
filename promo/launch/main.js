// The frame loop: it draws a frame several times inside the shutter time and takes the average (motion blur and
// smooth edges). A little noise prevents bands in the shades.
import { THREE, W, H, DIST, clips, Clip, setGlyphs } from './engine.js';
import { DURATION, buildScenes, CUES, camera as camAt } from './scenes.js';

const Q = new URLSearchParams(location.search), PW = +Q.get('w') || W, PH = +Q.get('h') || H, SUB = +Q.get('sub') || 10, SHUTTER = .5;
THREE.ColorManagement.enabled = false;
const renderer = new THREE.WebGLRenderer({ antialias: false, powerPreference: 'high-performance' });
renderer.outputColorSpace = THREE.LinearSRGBColorSpace;
renderer.setSize(PW, PH, false);
renderer.autoClear = false;
renderer.sortObjects = false;
document.body.append(renderer.domElement);

const opt = { type: THREE.HalfFloatType, depthBuffer: false, minFilter: THREE.LinearFilter, magFilter: THREE.LinearFilter };
const one = new THREE.WebGLRenderTarget(PW, PH, { ...opt, type: THREE.UnsignedByteType, samples: 4 });
const sum = new THREE.WebGLRenderTarget(PW, PH, opt);
const fin = new THREE.WebGLRenderTarget(PW, PH, { ...opt, type: THREE.UnsignedByteType });
const cam = new THREE.PerspectiveCamera(2 * Math.atan(H / 2 / DIST) * 180 / Math.PI, W / H, 10, 9000);
const flatCam = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1), quad = new THREE.Mesh(new THREE.PlaneGeometry(2, 2)), flatScene = new THREE.Scene().add(quad);
const VS = 'varying vec2 u; void main(){ u = uv; gl_Position = vec4(position.xy, 0., 1.); }';
const addMat = new THREE.ShaderMaterial({ vertexShader: VS, uniforms: { t: { value: one.texture }, k: { value: 1 } }, depthTest: false, blending: THREE.CustomBlending, blendSrc: THREE.OneFactor, blendDst: THREE.OneFactor, blendSrcAlpha: THREE.OneFactor, blendDstAlpha: THREE.OneFactor, transparent: true,
  fragmentShader: 'varying vec2 u; uniform sampler2D t; uniform float k; void main(){ vec3 c = texture2D(t, u).rgb; gl_FragColor = vec4(c * c * k, k); }' });
const endMat = new THREE.ShaderMaterial({ vertexShader: VS, uniforms: { t: { value: sum.texture }, s: { value: 0 }, px: { value: new THREE.Vector2(PW, PH) } }, depthTest: false,
  fragmentShader: `varying vec2 u; uniform sampler2D t; uniform float s; uniform vec2 px;
    float h(vec2 p){ vec3 q = fract(vec3(p.xyx) * .1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
    void main(){ vec3 c = sqrt(max(texture2D(t, u).rgb, 0.)); vec2 p = u * vec2(1920., 1080.);
      c += (h(p * 3. + s) - .5) / 255.;
      gl_FragColor = vec4(c, 1.); }` });

const pass = (mat, target) => { quad.material = mat; renderer.setRenderTarget(target); renderer.render(flatScene, flatCam); };
const buf = new Uint8Array(PW * PH * 4);
let sent = null, count = 0;

const [glyphs, info] = await Promise.all(['/glyphs.json', '/frames/frames.json'].map((u) => fetch(u).then((r) => r.json())));
setGlyphs(glyphs);
for (const [k, v] of Object.entries(info)) new Clip(k, v);
const icon = await new THREE.TextureLoader().loadAsync('/res/icon.png');
icon.colorSpace = THREE.NoColorSpace; icon.anisotropy = 16;
const world = new THREE.Scene(), scenes = buildScenes(world, { icon });

function place(t) {
  for (const s of scenes) { s.g.visible = t >= s.a && t < s.b; if (s.g.visible) s.draw(t); }
  const c = camAt(t);
  cam.position.set(c.x, c.y, DIST + c.z);
  cam.rotation.set(0, 0, c.r);
}
window.__frame = async (t, name) => {
  for (const c of clips.values()) c.want = -1;
  place(t);
  await Promise.all([...clips.values()].map((c) => c.load(renderer)));
  renderer.setRenderTarget(sum); renderer.setClearColor(0, 0); renderer.clear();
  addMat.uniforms.k.value = 1 / SUB;
  for (let i = 0; i < SUB; i++) {
    const v = (i + .5) / SUB;
    place(t + v * SHUTTER / 60);   // the shutter opens at t, so a frame never has two scenes in it
    cam.setViewOffset(PW, PH, (i * .618) % 1 - .5, v - .5, PW, PH);
    renderer.setRenderTarget(one); renderer.setClearColor(0, 1); renderer.clear(); renderer.render(world, cam);
    pass(addMat, sum);
  }
  endMat.uniforms.s.value = Math.floor(t * 24) % 97;
  pass(endMat, fin);
  renderer.readRenderTargetPixels(fin, 0, 0, PW, PH, buf);
  // The next frame is drawn while this one is on its way. A Blob is about five times faster than the array itself.
  await sent;
  if (++count % 16 === 0) window.gc?.();   // without this, the old Blobs fill the memory of the browser
  sent = fetch('/' + name, { method: 'POST', body: new Blob([buf]) });
};
window.__flush = () => sent;
window.__cues = CUES;
window.__duration = DURATION;
window.__ready = true;
