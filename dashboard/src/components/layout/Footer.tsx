import styles from "./Footer.module.css";

export function Footer({ sample }: { sample: boolean }) {
  return (
    <footer className={styles.footer}>
      <p>
        Informational only. This is a record of my own project, not advice to buy or sell anything. Past results do not
        predict future results.
      </p>
      <p className={styles.small}>
        {sample
          ? "Every number on this page is sample data made up for design."
          : "Bitcoin price: the middle of Kraken's, Gemini's and Bitstamp's prices, which the forecast is centered on. Settlement uses a separate index, which can differ slightly."}
      </p>
    </footer>
  );
}
