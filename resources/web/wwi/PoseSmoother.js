import WbVector3 from './nodes/utils/WbVector3.js';
import WbVector4 from './nodes/utils/WbVector4.js';

// The poses arrive a few times per second only. In between, the objects move from one pose to the next.
export default class PoseSmoother {
  #moves = new Map(); // node id -> {node, translation: [from, to, last], rotation: [from, to, last]}
  #interval = 60; // ms between the last updates, averaged
  #start = 0; // when the last update arrived

  get isMoving() {
    return this.#moves.size > 0;
  }

  // Call it before the poses of an update are added
  startUpdate() {
    this.finish();
    const now = performance.now();
    if (now - this.#start < 500)
      this.#interval += 0.2 * (now - this.#start - this.#interval);
    this.#start = now;
  }

  // Returns false if the node has to jump to the new value
  add(node, field, value) {
    const last = value;
    const from = node[field];
    if (typeof from === 'undefined')
      return false;
    if (field === 'translation') {
      const distance = Math.hypot(value.x - from.x, value.y - from.y, value.z - from.z);
      if (distance < 1e-6 || distance > 0.5)
        return false;
    } else {
      // only around the same axis: the axis of a joint does not change, neither does the one of a driving robot
      const cosine = from.x * value.x + from.y * value.y + from.z * value.z;
      if (Math.abs(cosine) < 0.9999)
        return false;
      let angle = cosine > 0 ? value.w : -value.w;
      angle -= 2 * Math.PI * Math.round((angle - from.w) / (2 * Math.PI));
      if (Math.abs(angle - from.w) > 0.8)
        return false;
      value = new WbVector4(from.x, from.y, from.z, angle);
    }
    let move = this.#moves.get(node.id);
    if (typeof move === 'undefined') {
      move = {node: node};
      this.#moves.set(node.id, move);
    }
    move[field] = [from, value, last];
    return true;
  }

  // Call it before each picture
  update() {
    const u = (performance.now() - this.#start) / this.#interval;
    if (u >= 1) {
      this.finish();
      return;
    }
    this.#moves.forEach(({node, translation, rotation}) => {
      if (translation) {
        const [a, b] = translation;
        node.translation = new WbVector3(a.x + u * (b.x - a.x), a.y + u * (b.y - a.y), a.z + u * (b.z - a.z));
      }
      if (rotation) {
        const [a, b] = rotation;
        node.rotation = new WbVector4(a.x, a.y, a.z, a.w + u * (b.w - a.w));
      }
    });
  }

  finish() {
    this.#moves.forEach(({node, translation, rotation}) => {
      if (translation)
        node.translation = translation[2];
      if (rotation)
        node.rotation = rotation[2];
    });
    this.#moves.clear();
  }

  clear() {
    this.#moves.clear();
  }
}
