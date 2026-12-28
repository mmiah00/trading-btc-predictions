import { useEffect, useRef } from "react";
import { fragment, vertex } from "./shader.ts";
import styles from "./LiquidMetal.module.css";

const SCALE = 0.5; // render at half resolution; the surface is smooth, so this costs nothing visible
const MAX_PIXELS = 1_400_000;
const FRAME_MS = 1000 / 30;

// The page's full-screen liquid chrome. Decorative only: hidden from screen
// readers, still for visitors who ask for reduced motion, and replaced by a CSS
// gradient where WebGL2 isn't available. It starts once the browser is idle and
// compiles in parallel where supported, so it never delays the page's data.
export function LiquidMetal() {
  const ref = useRef<HTMLCanvasElement>(null);

  useEffect(() => {
    const canvas = ref.current!;
    let stop = () => {};
    let started = false;
    const start = () => {
      started = true;
      stop = run(canvas);
    };
    const idle = typeof requestIdleCallback === "function" ? requestIdleCallback(start, { timeout: 600 }) : setTimeout(start, 60);
    return () => {
      if (!started) {
        if (typeof cancelIdleCallback === "function") cancelIdleCallback(idle);
        else clearTimeout(idle);
      }
      stop();
    };
  }, []);

  return <canvas ref={ref} className={styles.canvas} aria-hidden="true" />;
}

function run(canvas: HTMLCanvasElement): () => void {
  const fallback = () => (canvas.dataset.fallback = "true");
  const gl = canvas.getContext("webgl2", { antialias: false, depth: false, powerPreference: "low-power" });
  if (!gl) {
    fallback();
    return () => {};
  }
  const parallel = gl.getExtension("KHR_parallel_shader_compile");
  const program = gl.createProgram()!;
  const shaders = [
    [gl.VERTEX_SHADER, vertex],
    [gl.FRAGMENT_SHADER, fragment],
  ].map(([type, src]) => {
    const s = gl.createShader(type as number)!;
    gl.shaderSource(s, src as string);
    gl.compileShader(s);
    gl.attachShader(program, s);
    return s;
  });
  gl.linkProgram(program);

  const dark = matchMedia("(prefers-color-scheme: dark)");
  const still = matchMedia("(prefers-reduced-motion: reduce)");
  const target = { x: 0.62, y: 0.6, on: 0 };
  const pointer = { ...target };
  const t0 = performance.now();
  let frame = 0, last = -Infinity, failed = false;
  let u: Record<"res" | "time" | "pointer" | "pointerOn" | "scroll" | "dark", WebGLUniformLocation | null> | null = null;

  // Returns false until the program is ready; never blocks waiting for the compiler.
  const ready = () => {
    if (u) return true;
    if (failed) return false;
    if (parallel && !gl.getProgramParameter(program, parallel.COMPLETION_STATUS_KHR)) return false;
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      console.warn("liquid metal:", gl.getProgramInfoLog(program), ...shaders.map((s) => gl.getShaderInfoLog(s)));
      failed = true;
      fallback();
      return false;
    }
    gl.useProgram(program);
    const at = (name: string) => gl.getUniformLocation(program, name);
    u = { res: at("uRes"), time: at("uTime"), pointer: at("uPointer"), pointerOn: at("uPointerOn"), scroll: at("uScroll"), dark: at("uDark") };
    return true;
  };

  const resize = () => {
    const w = innerWidth, h = innerHeight;
    const k = Math.min(SCALE, Math.sqrt(MAX_PIXELS / (w * h)));
    canvas.width = Math.max(1, Math.round(w * k));
    canvas.height = Math.max(1, Math.round(h * k));
    gl.viewport(0, 0, canvas.width, canvas.height);
  };

  // Draws one frame; returns false if the program wasn't ready yet.
  const draw = (now: number) => {
    if (!ready() || !u) return false;
    const ease = still.matches ? 1 : 0.06;
    pointer.x += (target.x - pointer.x) * ease;
    pointer.y += (target.y - pointer.y) * ease;
    pointer.on += (target.on - pointer.on) * ease * 0.6;
    gl.uniform2f(u.res, canvas.width, canvas.height);
    gl.uniform1f(u.time, still.matches ? 40 : (now - t0) / 1000 + 40);
    gl.uniform2f(u.pointer, pointer.x, pointer.y);
    gl.uniform1f(u.pointerOn, still.matches ? 0 : pointer.on);
    gl.uniform1f(u.scroll, Math.min(scrollY / innerHeight, 1.5));
    gl.uniform1f(u.dark, dark.matches ? 1 : 0);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    return true;
  };

  const loop = (now: number) => {
    frame = requestAnimationFrame(loop);
    if (now - last < FRAME_MS) return;
    if (draw(now)) last = now;
  };

  // With reduced motion, draw only when something changes (retrying until the program is ready).
  const once = (now: number) => {
    if (!draw(now) && !failed) frame = requestAnimationFrame(once);
  };
  const redraw = () => {
    if (!still.matches) return; // the loop is already drawing
    cancelAnimationFrame(frame);
    frame = requestAnimationFrame(once);
  };
  const restart = () => {
    cancelAnimationFrame(frame);
    frame = requestAnimationFrame(still.matches ? once : loop);
  };
  const onMove = (e: PointerEvent) => {
    target.x = e.clientX / innerWidth;
    target.y = 1 - e.clientY / innerHeight;
    target.on = 1;
  };
  const onLeave = () => (target.on = 0);
  const onResize = () => {
    resize();
    redraw();
  };

  resize();
  restart();
  addEventListener("resize", onResize);
  addEventListener("scroll", redraw, { passive: true });
  addEventListener("pointermove", onMove, { passive: true });
  document.documentElement.addEventListener("pointerleave", onLeave);
  dark.addEventListener("change", redraw);
  still.addEventListener("change", restart);
  return () => {
    cancelAnimationFrame(frame);
    removeEventListener("resize", onResize);
    removeEventListener("scroll", redraw);
    removeEventListener("pointermove", onMove);
    document.documentElement.removeEventListener("pointerleave", onLeave);
    dark.removeEventListener("change", redraw);
    still.removeEventListener("change", restart);
    shaders.forEach((s) => gl.deleteShader(s));
    gl.deleteProgram(program);
  };
}
