// Liquid chrome: a slowly flowing surface (domain-warped noise with raised,
// rounded ridges along its contours) shaded as a mirror in a dark studio with
// two soft lights. Dark theme: glossy black with chrome highlights where the
// surface curves. Light theme: brushed silver with soft dark folds.

export const vertex = /* glsl */ `#version 300 es
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}`;

export const fragment = /* glsl */ `#version 300 es
precision highp float;

uniform vec2 uRes;        // canvas size in pixels
uniform float uTime;      // seconds
uniform vec2 uPointer;    // 0..1, y up, smoothed
uniform float uPointerOn; // 0..1
uniform float uScroll;    // 0 at the top, 1 one screen down
uniform float uDark;      // 1 dark theme, 0 light

out vec4 outColor;

const float ZOOM = 1.05;   // larger is busier
const float FLOW = 0.035;  // flow speed
const float BUMP = 1.0;    // surface relief
const float FRINGE = 0.018; // faint cool fringe on highlights

vec2 hash2(vec2 p) {
  p = vec2(dot(p, vec2(127.1, 311.7)), dot(p, vec2(269.5, 183.3)));
  return fract(sin(p) * 43758.5453) * 2.0 - 1.0;
}

float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p), u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  float a = dot(hash2(i), f);
  float b = dot(hash2(i + vec2(1.0, 0.0)), f - vec2(1.0, 0.0));
  float c = dot(hash2(i + vec2(0.0, 1.0)), f - vec2(0.0, 1.0));
  float d = dot(hash2(i + vec2(1.0, 1.0)), f - vec2(1.0, 1.0));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

const mat2 ROT = mat2(1.6, 1.2, -1.2, 1.6);

float fbm(vec2 p) {
  float s = 0.0, a = 0.55;
  for (int i = 0; i < 3; i++) { s += a * noise(p); p = ROT * p; a *= 0.42; }
  return s;
}

float height(vec2 p, vec2 pp) {
  // the liquid swirls around the pointer
  vec2 d = p - pp;
  float pull = uPointerOn * 0.75 * exp(-dot(d, d) * 1.6);
  float c = cos(pull), s = sin(pull);
  p = pp + mat2(c, s, -s, c) * d;

  float t = uTime * FLOW;
  vec2 q = vec2(fbm(p * 0.85 + vec2(0.0, t)), fbm(p * 0.85 + vec2(5.2, 1.3) - t));
  float n = fbm(p * 0.75 + 1.25 * q + vec2(0.4 * t, -0.3 * t));
  // rounded ridges along two contours give the poured-metal tubes
  float r1 = exp(-pow((n - 0.06) / 0.11, 2.0));
  float r2 = exp(-pow((n + 0.2) / 0.07, 2.0));
  return 0.42 * n + 0.2 * r1 + 0.08 * r2 + uPointerOn * 0.06 * exp(-dot(d, d) * 4.0);
}

vec3 studioDark(vec3 r) {
  float tilt = smoothstep(0.06, 0.6, 1.0 - r.z);   // flat areas face the dark room and stay black
  float key = pow(max(dot(r, normalize(vec3(-0.55, 0.62, 0.56))), 0.0), 16.0);
  float strip = pow(max(dot(r, normalize(vec3(0.72, 0.12, 0.68))), 0.0), 70.0);
  float band = exp(-pow((r.y - 0.52) / 0.06, 2.0)) * tilt;   // a long softbox: thin highlight lines
  float rim = smoothstep(0.65, 0.98, 1.0 - r.z);
  vec3 c = vec3(0.003, 0.004, 0.007);
  c += key * vec3(0.84, 0.89, 0.98) * 1.2;
  c += strip * vec3(1.35, 1.4, 1.45);
  c += band * vec3(0.62, 0.68, 0.80);
  c += rim * vec3(0.04, 0.055, 0.09);
  return c;
}

vec3 studioLight(vec3 r) {
  float sky = smoothstep(-0.7, 0.8, r.y);
  float key = pow(max(dot(r, normalize(vec3(-0.5, 0.6, 0.62))), 0.0), 5.0);
  float fold = smoothstep(0.22, 0.7, 1.0 - r.z) * smoothstep(0.15, -0.55, r.y);
  float glint = pow(max(dot(r, normalize(vec3(0.62, 0.34, 0.71))), 0.0), 46.0);
  vec3 c = mix(vec3(0.48, 0.52, 0.59), vec3(0.80, 0.83, 0.88), sky);
  c += key * vec3(0.16, 0.17, 0.19);
  c = mix(c, vec3(0.10, 0.12, 0.16), fold * 0.8);
  return c + glint * 0.55;
}

vec3 studio(vec3 r) {
  return mix(studioLight(r), studioDark(r), uDark);
}

float grain(vec2 p) {
  return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

void main() {
  vec2 frag = gl_FragCoord.xy;
  float drift = uScroll * 0.4;                              // the metal drifts as you scroll
  vec2 p = (frag - 0.5 * uRes) / uRes.y * ZOOM - vec2(0.0, drift);
  vec2 pp = (uPointer - 0.5) * vec2(uRes.x / uRes.y, 1.0) * ZOOM - vec2(0.0, drift);

  float e = 1.5 / uRes.y * ZOOM;
  float h0 = height(p, pp);
  float hx = height(p + vec2(e, 0.0), pp);
  float hy = height(p + vec2(0.0, e), pp);
  vec3 n = normalize(vec3((h0 - hx) / e * BUMP, (h0 - hy) / e * BUMP, 1.0));
  vec3 r = reflect(vec3(0.0, 0.0, -1.0), n);

  vec3 col = studio(r);
  col.b = mix(col.b, studio(normalize(r + vec3(FRINGE, -FRINGE, 0.0))).b * 1.08, 0.6);

  // soft highlight roll-off in the dark theme
  col = mix(col, 1.0 - exp(-col * 1.25), uDark);

  // calmer further down the page, so the data reads clearly
  float calm = smoothstep(0.0, 1.0, uScroll) * 0.5;
  col = mix(col, mix(vec3(0.76, 0.79, 0.84), vec3(0.012, 0.016, 0.026), uDark), calm);

  vec2 uv = frag / uRes;
  col *= 1.0 - 0.3 * uDark * pow(length(uv - 0.5) * 1.25, 2.0);   // vignette in the dark theme
  col += (grain(frag + fract(uTime) * 61.0) - 0.5) * 0.024;
  outColor = vec4(col, 1.0);
}`;
