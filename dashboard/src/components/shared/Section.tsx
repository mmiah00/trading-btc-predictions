import { useEffect, useId, useRef, useState, type ReactNode } from "react";
import styles from "./Section.module.css";

type Props = { number: number; title: string; lede?: ReactNode; children: ReactNode };

// A numbered section that flows into view the first time it scrolls on screen.
export function Section({ number, title, lede, children }: Props) {
  const id = useId();
  const ref = useRef<HTMLElement>(null);
  const [shown, setShown] = useState(false);

  useEffect(() => {
    const el = ref.current;
    if (!el || typeof IntersectionObserver === "undefined") return setShown(true);
    const io = new IntersectionObserver(
      ([entry]) => {
        if (entry?.isIntersecting) {
          setShown(true);
          io.disconnect();
        }
      },
      { rootMargin: "0px 0px -12% 0px", threshold: 0.08 },
    );
    io.observe(el);
    return () => io.disconnect();
  }, []);

  return (
    <section ref={ref} className={styles.section} data-shown={shown} aria-labelledby={id}>
      <header className={styles.head}>
        <span className={`label ${styles.number}`}>{String(number).padStart(2, "0")}</span>
        <h2 id={id} className={styles.title}>{title}</h2>
      </header>
      {lede && <p className={styles.lede}>{lede}</p>}
      {children}
    </section>
  );
}
