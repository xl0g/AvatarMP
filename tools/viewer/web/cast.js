// Cast (.cast) reader: https://github.com/dtzxporter/cast
// Parses the node tree, then builds three.js models (skinned meshes) and animation samplers.
import * as THREE from 'three';

const NODE_NAMES = {
  0x746F6F72: 'root', 0x6C646F6D: 'model', 0x6873656D: 'mesh', 0x72696168: 'hair',
  0x68736C62: 'blendshape', 0x6C656B73: 'skeleton', 0x656E6F62: 'bone', 0x64686B69: 'ikhandle',
  0x74736E63: 'constraint', 0x6D696E61: 'animation', 0x76727563: 'curve',
  0x564F4D43: 'curvemodeoverride', 0x6669746E: 'notificationtrack', 0x6C74616D: 'material',
  0x656C6966: 'file', 0x726C6F63: 'color', 0x74736E69: 'instance', 0x6174656D: 'metadata',
};

// Property type ids are stored as u16; two-character ids ('v2') read back as 'v' << 8 | '2'.
const PROP_TYPES = {
  0x62: ['b', 1], 0x68: ['h', 2], 0x69: ['i', 4], 0x6C: ['l', 8], 0x66: ['f', 4], 0x64: ['d', 8],
  0x73: ['s', 0], 0x7632: ['v2', 8], 0x7633: ['v3', 12], 0x7634: ['v4', 16],
};

const utf8 = new TextDecoder('utf-8');

function readArray(buf, off, type, count) {
  // Copy into an aligned buffer so typed arrays work on any offset.
  const bytes = { b: 1, h: 2, i: 4, l: 8, f: 4, d: 8, v2: 8, v3: 12, v4: 16 }[type] * count;
  const copy = buf.slice(off, off + bytes);
  switch (type) {
    case 'b': return new Uint8Array(copy);
    case 'h': return new Uint16Array(copy);
    case 'i': return new Uint32Array(copy);
    case 'l': return new BigUint64Array(copy);
    case 'f': return new Float32Array(copy);
    case 'd': return new Float64Array(copy);
    default: return new Float32Array(copy); // v2/v3/v4: flat floats
  }
}

function parseNode(buf, view, off) {
  const id = view.getUint32(off, true);
  const size = view.getUint32(off + 4, true);
  const hash = view.getBigUint64(off + 8, true);
  const propCount = view.getUint32(off + 16, true);
  const childCount = view.getUint32(off + 20, true);
  const node = { type: NODE_NAMES[id] || `0x${id.toString(16)}`, hash, props: {}, children: [] };
  let p = off + 24;
  for (let i = 0; i < propCount; i++) {
    const tid = view.getUint16(p, true);
    const nameSize = view.getUint16(p + 2, true);
    const count = view.getUint32(p + 4, true);
    p += 8;
    const name = utf8.decode(new Uint8Array(buf, p, nameSize));
    p += nameSize;
    const t = PROP_TYPES[tid];
    if (!t) throw new Error(`cast: unknown property type 0x${tid.toString(16)} (${name})`);
    if (t[0] === 's') {
      const bytes = new Uint8Array(buf, p);
      let e = 0;
      while (bytes[e] !== 0) e++;
      node.props[name] = utf8.decode(bytes.subarray(0, e));
      p += e + 1;
    } else {
      node.props[name] = { type: t[0], data: readArray(buf, p, t[0], count), count };
      p += t[1] * count;
    }
  }
  for (let i = 0; i < childCount; i++) {
    const child = parseNode(buf, view, p);
    child.node.parent = node;
    node.children.push(child.node);
    p = child.end;
  }
  return { node, end: off + size };
}

export function parseCast(buf) {
  const view = new DataView(buf);
  if (view.getUint32(0, true) !== 0x74736163) throw new Error('not a cast file');
  const rootCount = view.getUint32(8, true);
  const roots = [];
  let off = 16;
  for (let i = 0; i < rootCount; i++) {
    const r = parseNode(buf, view, off);
    roots.push(r.node);
    off = r.end;
  }
  return roots;
}

const scalar = (prop, def) => (prop && typeof prop === 'object' ? (prop.type === 'l' ? prop.data[0] : prop.data[0]) : def);
const vec = (prop) => (prop && typeof prop === 'object' ? Array.from(prop.data) : null);

function* walk(node, type) {
  for (const c of node.children) {
    if (c.type === type) yield c;
    yield* walk(c, type);
  }
}

export function castMeta(roots) {
  for (const r of roots) for (const m of walk(r, 'metadata')) return { up: m.props.up || 'y', author: m.props.a || '' };
  return { up: 'y', author: '' };
}

// ---------------------------------------------------------------- models

function colorForName(name) {
  let h = 2166136261;
  for (let i = 0; i < name.length; i++) h = Math.imul(h ^ name.charCodeAt(i), 16777619);
  const hue = ((h >>> 0) % 360) / 360;
  return new THREE.Color().setHSL(hue, 0.25, 0.62);
}

// Returns { group, skinnedMeshes, bones, boneByName, rest, stats, materials }
export function buildModel(roots, opts = {}) {
  const group = new THREE.Group();
  const stats = { meshes: 0, vertices: 0, triangles: 0, bones: 0, skipped: 0 };
  const skinnedMeshes = [];
  const allBones = [];
  const textureLoads = [];
  for (const root of roots) {
    for (const model of walk(root, 'model')) {
      const mgroup = new THREE.Group();
      mgroup.name = model.props.n || 'model';
      group.add(mgroup);

      // Skeleton
      const skelNode = model.children.find((c) => c.type === 'skeleton');
      const bones = [];
      if (skelNode) {
        const boneNodes = skelNode.children.filter((c) => c.type === 'bone');
        for (const bn of boneNodes) {
          const b = new THREE.Bone();
          b.name = bn.props.n || `bone_${bones.length}`;
          const lp = vec(bn.props.lp), lr = vec(bn.props.lr), s = vec(bn.props.s);
          if (lp) b.position.fromArray(lp);
          if (lr) b.quaternion.fromArray(lr).normalize();
          if (s) b.scale.fromArray(s);
          b.userData.parentIndex = scalar(bn.props.p, 0xFFFFFFFF);
          bones.push(b);
        }
        bones.forEach((b, i) => {
          const pi = b.userData.parentIndex;
          if (pi !== 0xFFFFFFFF && pi !== -1 && pi < bones.length && pi !== i) bones[pi].add(b);
          else mgroup.add(b);
        });
      }
      mgroup.updateMatrixWorld(true);
      const skeleton = bones.length ? new THREE.Skeleton(bones) : null;
      stats.bones += bones.length;
      allBones.push(...bones);

      // Materials (color + optional texture files exported next to the model)
      const mats = new Map();
      for (const mn of model.children.filter((c) => c.type === 'material')) {
        const name = mn.props.n || 'material';
        const mat = new THREE.MeshStandardMaterial({
          color: colorForName(name), roughness: 0.75, metalness: 0.0, side: THREE.DoubleSide,
        });
        mat.name = name;
        const slotHash = mn.props.albedo || mn.props.diffuse;
        if (slotHash && opts.resolveTexture) {
          const want = slotHash.data[0];
          const file = mn.children.find((c) => c.type === 'file' && c.hash === want);
          if (file && file.props.p) textureLoads.push({ mat, path: file.props.p });
        }
        mats.set(mn.hash, mat);
      }

      // Meshes
      for (const mesh of model.children.filter((c) => c.type === 'mesh')) {
        const vp = mesh.props.vp, f = mesh.props.f;
        if (!vp || !f) { stats.skipped++; continue; }
        const vcount = vp.count;
        const geo = new THREE.BufferGeometry();
        geo.setAttribute('position', new THREE.BufferAttribute(vp.data, 3));
        if (mesh.props.vn && mesh.props.vn.count === vcount) geo.setAttribute('normal', new THREE.BufferAttribute(mesh.props.vn.data, 3));
        if (mesh.props.u0 && mesh.props.u0.count === vcount) {
          const uv = new Float32Array(mesh.props.u0.data);
          for (let i = 1; i < uv.length; i += 2) uv[i] = 1 - uv[i];
          geo.setAttribute('uv', new THREE.BufferAttribute(uv, 2));
        }
        // Faces: drop degenerate triangles.
        const src = f.data;
        const idx = new Uint32Array(src.length);
        let n = 0;
        for (let i = 0; i + 2 < src.length; i += 3) {
          const a = src[i], b = src[i + 1], c = src[i + 2];
          if (a === b || b === c || a === c) continue;
          idx[n++] = a; idx[n++] = b; idx[n++] = c;
        }
        geo.setIndex(new THREE.BufferAttribute(idx.subarray(0, n), 1));
        if (!geo.getAttribute('normal')) geo.computeVertexNormals();

        const mi = scalar(mesh.props.mi, 0);
        const wb = mesh.props.wb, wv = mesh.props.wv;
        const mat = mats.get(scalar(mesh.props.m, -1n)) || new THREE.MeshStandardMaterial({
          color: colorForName(mesh.props.n || 'mesh'), roughness: 0.75, side: THREE.DoubleSide,
        });
        let obj;
        if (skeleton && mi > 0 && wb && wv && wb.count >= vcount * mi) {
          // Keep the 4 strongest influences per vertex (three.js limit), renormalised.
          const si = new Uint16Array(vcount * 4), sw = new Float32Array(vcount * 4);
          const tmp = [];
          for (let v = 0; v < vcount; v++) {
            tmp.length = 0;
            for (let k = 0; k < mi; k++) {
              const w = wv.data[v * mi + k];
              if (w > 0) tmp.push([wb.data[v * mi + k], w]);
            }
            tmp.sort((x, y) => y[1] - x[1]);
            let sum = 0;
            for (let k = 0; k < 4 && k < tmp.length; k++) sum += tmp[k][1];
            for (let k = 0; k < 4 && k < tmp.length; k++) {
              si[v * 4 + k] = Math.min(tmp[k][0], bones.length - 1);
              sw[v * 4 + k] = sum > 0 ? tmp[k][1] / sum : 0;
            }
            if (!tmp.length) sw[v * 4] = 1;
          }
          geo.setAttribute('skinIndex', new THREE.BufferAttribute(si, 4));
          geo.setAttribute('skinWeight', new THREE.BufferAttribute(sw, 4));
          obj = new THREE.SkinnedMesh(geo, mat);
          obj.bind(skeleton, new THREE.Matrix4());
          skinnedMeshes.push(obj);
        } else {
          obj = new THREE.Mesh(geo, mat);
        }
        obj.name = mesh.props.n || 'mesh';
        obj.frustumCulled = false;
        mgroup.add(obj);
        stats.meshes++;
        stats.vertices += vcount;
        stats.triangles += n / 3;
      }
    }
  }
  const boneByName = new Map();
  for (const b of allBones) {
    if (!boneByName.has(b.name)) boneByName.set(b.name, []);
    boneByName.get(b.name).push(b);
  }
  const rest = new Map(allBones.map((b) => [b, { p: b.position.clone(), q: b.quaternion.clone(), s: b.scale.clone() }]));
  return { group, skinnedMeshes, bones: allBones, boneByName, rest, stats, textureLoads };
}

// ---------------------------------------------------------------- animations

function makeTrack(curve) {
  const kb = curve.props.kb, kv = curve.props.kv;
  if (!kb || !kv) return null;
  const frames = Float64Array.from(kb.data, Number);
  const prop = curve.props.kp;
  let values;
  if (prop === 'rq') {
    values = kv.data; // flat xyzw
  } else if (kv.type === 'f') {
    values = kv.data;
  } else {
    values = Float32Array.from(kv.data, Number);
  }
  return { node: curve.props.nn, prop, mode: curve.props.m || 'absolute', frames, values, count: frames.length };
}

function findKey(frames, t) {
  let lo = 0, hi = frames.length - 1;
  if (t <= frames[0]) return [0, 0, 0];
  if (t >= frames[hi]) return [hi, hi, 0];
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    if (frames[mid] <= t) lo = mid; else hi = mid;
  }
  const span = frames[hi] - frames[lo];
  return [lo, hi, span > 0 ? (t - frames[lo]) / span : 0];
}

const _qa = new THREE.Quaternion(), _qb = new THREE.Quaternion();

export function buildAnimation(roots) {
  for (const root of roots) {
    for (const anim of walk(root, 'animation')) {
      const fps = scalar(anim.props.fr, 30) || 30;
      const tracks = [];
      let lastFrame = 0;
      for (const c of anim.children) {
        if (c.type !== 'curve') continue;
        const t = makeTrack(c);
        if (!t || !t.count) continue;
        lastFrame = Math.max(lastFrame, t.frames[t.count - 1]);
        tracks.push(t);
      }
      const overrides = anim.children.filter((c) => c.type === 'curvemodeoverride').map((c) => ({
        node: c.props.nn, mode: c.props.m,
        t: !!scalar(c.props.ot, 0), r: !!scalar(c.props.or, 0), s: !!scalar(c.props.os, 0),
      }));
      const byNode = new Map();
      for (const t of tracks) {
        if (!byNode.has(t.node)) byNode.set(t.node, []);
        byNode.get(t.node).push(t);
      }
      return {
        name: anim.props.n || '', fps, frameCount: lastFrame + 1, duration: lastFrame / fps,
        looping: !!scalar(anim.props.lo, 0), tracks, byNode, overrides,
        notifications: anim.children.filter((c) => c.type === 'notificationtrack').map((c) => c.props.n),
      };
    }
  }
  throw new Error('no animation node in file');
}

function sampleScalar(t, frame) {
  const [a, b, f] = findKey(t.frames, frame);
  return t.values[a] + (t.values[b] - t.values[a]) * f;
}

function sampleQuat(t, frame, out) {
  const [a, b, f] = findKey(t.frames, frame);
  const v = t.values;
  _qa.set(v[a * 4], v[a * 4 + 1], v[a * 4 + 2], v[a * 4 + 3]);
  if (a === b || f === 0) return out.copy(_qa).normalize();
  _qb.set(v[b * 4], v[b * 4 + 1], v[b * 4 + 2], v[b * 4 + 3]);
  return out.copy(_qa).slerp(_qb, f).normalize();
}

// Mount clips (dir_*, ban_*) contain two rigs whose bone names overlap (C_pelvis, C_spine_01...).
// When a node has several curves for the same property, keep the one whose first key is closest
// to this model's rest pose.
function pickTracks(tracks, rest) {
  const byProp = new Map();
  for (const t of tracks) {
    if (!byProp.has(t.prop)) byProp.set(t.prop, []);
    byProp.get(t.prop).push(t);
  }
  const out = [];
  for (const [prop, list] of byProp) {
    if (list.length === 1 || !rest) { out.push(list[0]); continue; }
    let best = list[0], bestScore = Infinity;
    for (const t of list) {
      let score;
      if (prop === 'rq') {
        const v = t.values;
        const dot = Math.abs(v[0] * rest.q.x + v[1] * rest.q.y + v[2] * rest.q.z + v[3] * rest.q.w);
        score = 1 - Math.min(dot, 1);
      } else if (prop[0] === 't') {
        score = Math.abs(t.values[0] - rest.p[prop[1]]);
      } else if (prop[0] === 's') {
        score = Math.abs(t.values[0] - rest.s[prop[1]]);
      } else score = 0;
      if (score < bestScore) { bestScore = score; best = t; }
    }
    out.push(best);
  }
  return out;
}

// Binds an animation to a model: resolves bone names and per-bone curve modes.
export function bindAnimation(anim, model) {
  const lower = new Map();
  for (const [name, list] of model.boneByName) lower.set(name.toLowerCase(), list);
  const bindings = [];
  let matched = 0;
  const unmatched = [];
  let duplicates = 0;
  for (const [node, tracks] of anim.byNode) {
    const bones = model.boneByName.get(node) || lower.get(node.toLowerCase());
    if (!bones) { unmatched.push(node); continue; }
    matched++;
    for (const bone of bones) {
      const chosen = pickTracks(tracks, model.rest.get(bone));
      duplicates += tracks.length - chosen.length;
      bindings.push({ bone, tracks: chosen });
    }
  }
  // Mode overrides apply to the named bone and all of its descendants.
  const overrideFor = new Map();
  for (const o of anim.overrides) {
    for (const b of model.boneByName.get(o.node) || []) {
      b.traverse((d) => { if (d.isBone) overrideFor.set(d, o); });
    }
  }
  for (const bnd of bindings) bnd.override = overrideFor.get(bnd.bone) || null;
  return { bindings, matched, total: anim.byNode.size, unmatched, duplicates };
}

const _q = new THREE.Quaternion();

export function applyAnimation(bound, model, frame, opts = {}) {
  // Reset to rest pose, then apply curves.
  for (const [b, r] of model.rest) { b.position.copy(r.p); b.quaternion.copy(r.q); b.scale.copy(r.s); }
  for (const { bone, tracks, override } of bound.bindings) {
    const rest = model.rest.get(bone);
    const pos = bone.position;
    for (const t of tracks) {
      let mode = t.mode;
      if (override) {
        if (t.prop === 'rq' && override.r) mode = override.mode;
        else if (t.prop[0] === 't' && override.t) mode = override.mode;
        else if (t.prop[0] === 's' && override.s) mode = override.mode;
      }
      switch (t.prop) {
        case 'rq':
          sampleQuat(t, frame, _q);
          if (mode === 'absolute') bone.quaternion.copy(_q);
          else bone.quaternion.copy(rest.q).multiply(_q);
          break;
        case 'tx': case 'ty': case 'tz': {
          const axis = t.prop[1];
          // In place: root bones keep their rest position on the ground plane (up axis still animates).
          if (opts.inPlace && bone.parent && !bone.parent.isBone && axis !== (opts.upAxis || 'z')) break;
          const v = sampleScalar(t, frame);
          pos[axis] = mode === 'absolute' ? v : rest.p[axis] + v;
          break;
        }
        case 'sx': case 'sy': case 'sz': {
          const v = sampleScalar(t, frame);
          const axis = t.prop[1];
          bone.scale[axis] = mode === 'absolute' ? v : rest.s[axis] + v;
          break;
        }
        default: break;
      }
    }
  }
}
