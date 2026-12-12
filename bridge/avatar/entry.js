// Draws an OpenBot agent avatar with the same library and rules OpenBot uses
// (packages/brand/src/bloub-avatar.ts in the app), for bridge/avatar/render.mjs.
import { render } from "@solidjs/web";
import { createComponent, flush } from "solid-js";
import { PlushBot } from "@norbert_bodziony/bloub/plush";
import { EXPRESSIONS, COLOR_BY_ID } from "@norbert_bodziony/bloub";

const AUTOMATIC_COLORS = ["rouge", "orange", "ambre", "vert", "turquoise", "bleu", "violet", "rose"];
const SEEDED = ["cercle", "galet", "squircle", "capsule", "triangle", "hexagone", "nuage", "goutte", "carre", "losange", "pentagone"];
const SUPPORTED = SEEDED.filter((s) => s !== "goutte");
const NAMED = { fantome: "squircle", meduse: "galet", poulpe: "nuage" };
const HUE_COLORS = { 0: "rouge", 30: "orange", 55: "ambre", 100: "#8ece34", 150: "vert", 185: "turquoise", 215: "bleu", 245: "#5d67ee", 280: "violet", 320: "rose" };
const hex = (c) => (c.startsWith("#") ? c : COLOR_BY_ID.get(c).hex);

function stableIndex(value, length) {
  let hash = 2166136261;
  for (let i = 0; i < value.length; i++) { hash ^= value.charCodeAt(i); hash = Math.imul(hash, 16777619); }
  return (hash >>> 0) % length;
}
export function profile(seed, hue, color) {
  const named = /:([a-z]+):(?:face|flat):\d+$/.exec(seed)?.[1];
  let shape = named && NAMED[named] ? named : SEEDED[stableIndex(`${seed}:shape`, SEEDED.length)];
  if (shape === "goutte") shape = SUPPORTED[stableIndex(`${seed}:shape:replacement`, SUPPORTED.length)];
  const expression = EXPRESSIONS[stableIndex(`${seed}:expression`, EXPRESSIONS.length)].id;
  const c = color ?? (hue == null ? AUTOMATIC_COLORS[stableIndex(`${seed}:color`, AUTOMATIC_COLORS.length)] : HUE_COLORS[hue]);
  return { shape, expression, color: hex(c) };
}

let dispose;
// mood: OpenBot's PLUSH_MOODS / ACTIVITY_MOODS entry {state, expression}
window.show = (agent, mood, size) => {
  const p = profile(agent.avatarSeed ?? agent.id, agent.avatarHue ?? null, agent.avatarColor ?? null);
  dispose?.();
  const el = document.getElementById("a");
  el.innerHTML = "";
  dispose = render(() => createComponent(PlushBot, {
    size, shape: p.shape, color: p.color,
    expression: mood.expression ?? p.expression, state: mood.state,
    assetBase: "./assets/", ariaLabel: "",
  }), el);
  flush();
  return p;
};
