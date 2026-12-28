// Liquid metal: a slowly flowing surface (domain-warped noise with raised,
// rounded ridges along its contours), shaded two ways and blended by uLight.
// Dark: a mirror in a dark studio, two soft silver-blue lights above and a royal
// navy glow bouncing up from below; mostly glossy black, highlights only where
// the surface curves. Light: white pearl with a thin-film rainbow sheen whose hue
// follows the surface's angle and height, like a holographic wrap.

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
uniform float uLight;     // 0 dark chrome, 1 white opal (eased between)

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

// Brightness and color of the studio seen in reflected direction r.
vec3 studio(vec3 r) {
  float tilt = smoothstep(0.06, 0.6, 1.0 - r.z);   // flat areas face the dark room and stay black
  float key = pow(max(dot(r, normalize(vec3(-0.55, 0.62, 0.56))), 0.0), 18.0);
  float strip = pow(max(dot(r, normalize(vec3(0.72, 0.12, 0.68))), 0.0), 80.0);
  float band = exp(-pow((r.y - 0.52) / 0.05, 2.0)) * tilt;   // a long softbox: thin highlight lines
  float navy = pow(max(dot(r, normalize(vec3(0.15, -0.75, 0.62))), 0.0), 3.0) * tilt;
  float rim = smoothstep(0.65, 0.98, 1.0 - r.z);
  vec3 c = vec3(0.002, 0.003, 0.008);
  c += key * vec3(0.66, 0.74, 0.92) * 0.85;
  c += strip * vec3(0.95, 1.0, 1.1);
  c += band * vec3(0.36, 0.44, 0.66);
  c += navy * vec3(0.05, 0.11, 0.42);                       // royal navy bounce light
  c += rim * vec3(0.03, 0.06, 0.16);
  return c;
}

// Pastel rainbow, as from a thin film: t is the film's phase.
vec3 rainbow(float t) {
  return 0.5 + 0.5 * cos(6.28318 * (t + vec3(0.0, 0.33, 0.67)));
}

// White opal seen in reflected direction r, at surface height h and position p.
vec3 opal(vec3 r, float h, vec2 p) {
  float tilt = smoothstep(0.02, 0.7, 1.0 - r.z);           // where the surface turns away
  float key = pow(max(dot(r, normalize(vec3(-0.55, 0.62, 0.56))), 0.0), 8.0);
  float strip = pow(max(dot(r, normalize(vec3(0.72, 0.12, 0.68))), 0.0), 70.0);
  float band = exp(-pow((r.y - 0.5) / 0.07, 2.0)) * tilt;
  float under = pow(max(dot(r, normalize(vec3(0.15, -0.75, 0.62))), 0.0), 2.0) * tilt;
  // pearl body, shading to a soft lavender grey where it curves away
  vec3 c = vec3(0.962, 0.958, 0.972) - tilt * vec3(0.1, 0.11, 0.075) - under * vec3(0.06, 0.07, 0.035);
  // the sheen: soft bands of pastel color, strongest where the metal curves,
  // sliding as it flows; flat areas stay close to white
  float film = 0.7 * h + 0.5 * (0.6 * r.x + 0.45 * r.y) + 0.18 * p.x + 0.12 * p.y + uTime * 0.006;
  vec3 tint = mix(vec3(1.0), rainbow(film * 1.2), 0.42);
  c *= mix(vec3(1.0), tint, 0.1 + 0.5 * tilt * tilt);
  c += key * vec3(1.0, 0.99, 0.97) * 0.3;
  c += strip * 0.55;
  c += band * 0.16 * mix(vec3(1.0), rainbow(film * 1.2 + 0.5), 0.4);
  return c;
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

  vec2 uv = frag / uRes;
  float vig = pow(length(uv - 0.5) * 1.25, 2.0);
  float calm = smoothstep(0.0, 1.0, uScroll);               // calmer further down, so the data reads clearly

  vec3 dark = vec3(0.0), light = vec3(0.0);
  if (uLight < 0.999) {
    dark = studio(r);
    dark.b = mix(dark.b, studio(normalize(r + vec3(FRINGE, -FRINGE, 0.0))).b * 1.08, 0.6);
    dark = 1.0 - exp(-dark * 1.2);                           // soft highlight roll-off
    dark = mix(dark, vec3(0.006, 0.01, 0.026), calm * 0.5);
    dark *= 1.0 - 0.32 * vig;
  }
  if (uLight > 0.001) {
    light = clamp(opal(r, h0, p), 0.0, 1.0);
    light = mix(light, vec3(0.955, 0.948, 0.968), calm * 0.55);
    light *= 1.0 - 0.09 * vig * vec3(1.0, 1.06, 0.92);       // a faint lavender edge
  }
  vec3 col = mix(dark, light, uLight);
  col += (grain(frag + fract(uTime) * 61.0) - 0.5) * mix(0.024, 0.014, uLight);
  outColor = vec4(col, 1.0);
}`;
