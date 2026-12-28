import type { HTMLAttributes, PointerEvent } from "react";
import styles from "./Panel.module.css";

// Frosted glass with a chrome edge. A soft highlight follows the pointer; it is
// set through CSS variables, so moving the pointer never re-renders React.
export function Panel({ className, children, ...rest }: HTMLAttributes<HTMLDivElement>) {
  const onPointerMove = (e: PointerEvent<HTMLDivElement>) => {
    const el = e.currentTarget, box = el.getBoundingClientRect();
    el.style.setProperty("--mx", `${e.clientX - box.left}px`);
    el.style.setProperty("--my", `${e.clientY - box.top}px`);
  };
  return (
    <div {...rest} className={`${styles.panel} ${className ?? ""}`} onPointerMove={onPointerMove}>
      {children}
    </div>
  );
}
