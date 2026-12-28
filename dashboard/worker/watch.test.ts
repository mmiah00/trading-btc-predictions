import { describe, expect, it } from "vitest";
import { HISTORY_LATE_MS, KEEP_MS, Watch, kalshiMaintenance, type Saved } from "./watch.ts";

const T0 = Date.parse("2026-12-28T20:00:00Z"); // a Monday
const s = (n: number) => T0 + n * 1000;
const m = (n: number) => T0 + n * 60_000;

// A publisher sending a forecast every second and a tick every 10 seconds, from `from` to `to` seconds after T0.
function feed(w: Watch, from: number, to: number, engine = "ok") {
  for (let t = from; t <= to; t++) {
    w.forecast(s(t), engine);
    if (t % 10 === 0) w.tick(s(t));
    if (t % 300 === 0) w.history(s(t));
  }
}

const started = () => {
  const w = new Watch(undefined, T0);
  w.publisherConnected(T0);
  return w;
};
const kinds = (w: Watch, now: number) => w.status(now).incidents.map((i) => `${i.kind} ${i.start} ${i.end}`);

describe("the record of what visitors saw", () => {
  it("is empty while everything arrives on time", () => {
    const w = started();
    feed(w, 1, 600);
    w.check(s(600));
    expect(w.status(s(600)).incidents).toEqual([]);
    expect(w.status(s(600)).forecast).toBe("ok");
    expect(w.alert(s(600))).toEqual({ ok: true, problems: [] });
  });

  it("times a short gap from when the page would say Delayed until the next forecast", () => {
    const w = started();
    feed(w, 1, 100);
    feed(w, 112, 200); // 11 seconds without a forecast: Delayed from 105 s
    expect(kinds(w, s(200))).toContain("delayed 2026-12-28T20:01:45Z 2026-12-28T20:01:52Z");
    expect(w.alert(s(200)).ok).toBe(true);
  });

  it("opens a problem on the minute check, raises the alert after 3 minutes, and closes it when data returns", () => {
    const w = started();
    feed(w, 1, 150);
    w.publisherGone(s(150));
    w.check(m(4));
    expect(w.status(m(4)).forecast).toBe("delayed");
    expect(w.alert(m(4)).ok).toBe(true); // not yet 3 minutes
    w.check(m(6));
    const a = w.alert(m(6));
    expect(a.ok).toBe(false);
    expect(a.problems.join()).toMatch(/no forecast arriving .* since 2026-12-28T20:02:35Z; the publisher was not connected/);
    // The price stopped too, but 60 s later, so it hasn't been missing for 3 minutes yet: on the record, no alert.
    expect(a.problems.join()).not.toMatch(/no price arriving/);
    expect(w.status(m(6)).incidents.find((i) => i.kind === "price")).toMatchObject({ start: "2026-12-28T20:03:30Z", end: null });
    w.publisherConnected(m(7));
    feed(w, 420, 480);
    w.check(m(8));
    expect(w.alert(m(8)).ok).toBe(true);
    const st = w.status(m(8));
    expect(st.incidents.find((i) => i.kind === "delayed")).toMatchObject({ start: "2026-12-28T20:02:35Z", end: "2026-12-28T20:07:00Z" });
    expect(st.incidents.find((i) => i.kind === "disconnected")).toMatchObject({ start: "2026-12-28T20:02:30Z", end: "2026-12-28T20:07:00Z" });
    expect(st.lastTwoWeeks.delayed).toEqual({ count: 1, minutes: 4.4, unexplainedMinutes: 4.4 });
  });

  it("joins the same problem again within a minute into one", () => {
    const w = started();
    feed(w, 1, 100);
    feed(w, 120, 130);
    feed(w, 150, 200);
    const delayed = w.status(s(200)).incidents.filter((i) => i.kind === "delayed");
    expect(delayed).toHaveLength(1);
    expect(delayed[0]).toMatchObject({ start: "2026-12-28T20:01:45Z", end: "2026-12-28T20:02:30Z" });
  });

  it("records Offline and halted from the forecast's status; halted is expected", () => {
    const w = started();
    feed(w, 1, 100);
    feed(w, 101, 400, "off");
    feed(w, 401, 500);
    feed(w, 501, 900, "halted");
    w.check(s(900));
    const st = w.status(s(900));
    expect(st.incidents.find((i) => i.kind === "off")).toMatchObject({ start: "2026-12-28T20:01:41Z", end: "2026-12-28T20:06:41Z" });
    expect(st.incidents.find((i) => i.kind === "halted")).toMatchObject({ end: null, explained: expect.stringMatching(/release/) });
    expect(w.alert(s(900)).ok).toBe(true); // halted doesn't alert, and the Offline spell is over
    feed(w, 901, 1200, "off");
    w.check(s(1200));
    expect(w.alert(s(1200)).problems.join()).toMatch(/the forecast was off/);
  });

  it("calls the reports late as the page does, and on time again from the new file", () => {
    const w = started();
    feed(w, 1, 60);
    w.report("portfolio", m(-80));
    w.report("calibration", m(-60));
    w.check(m(1));
    expect(w.status(m(1)).incidents).toEqual([]);
    w.check(m(11));
    expect(w.status(m(11)).incidents.find((i) => i.kind === "portfolio")).toMatchObject({ start: "2026-12-28T20:10:00Z", end: null });
    w.report("portfolio", m(30));
    w.check(m(31));
    expect(w.status(m(31)).incidents.find((i) => i.kind === "portfolio")).toMatchObject({ end: "2026-12-28T20:30:00Z" });
    expect(w.status(m(31)).ages.portfolioMinutes).toBe(1);
  });

  it("notices the paper record stopping at an earlier hour", () => {
    const w = started();
    feed(w, 1, 60);
    w.report("portfolio", m(-50), m(-60)); // rebuilt at 19:10, through 19:00
    w.check(m(1));
    expect(w.status(m(1)).incidents).toEqual([]);
    w.report("portfolio", m(126), m(-60)); // still rebuilt on time, but still through 19:00 at 22:06
    w.check(m(127));
    expect(w.status(m(127)).incidents.find((i) => i.kind === "stalled")).toMatchObject({ start: "2026-12-28T22:00:00Z", end: null });
    expect(w.status(m(127)).incidents.some((i) => i.kind === "portfolio")).toBe(false);
    w.report("portfolio", m(186), m(180));
    w.check(m(187));
    expect(w.status(m(187)).incidents.find((i) => i.kind === "stalled")).toMatchObject({ end: "2026-12-28T23:06:00Z" });
  });

  it("notices the 24-hour line stopping", () => {
    const w = started();
    for (let t = 1; t <= 1500; t++) {
      w.forecast(s(t), "ok");
      if (t % 10 === 0) w.tick(s(t));
    }
    w.history(s(1));
    w.check(s(1500));
    expect(w.status(s(1500)).incidents.find((i) => i.kind === "history")).toMatchObject({ start: new Date(s(1) + HISTORY_LATE_MS).toISOString().replace(".000", "") });
  });

  it("counts refused messages together and keeps the alert up for 15 minutes", () => {
    const w = started();
    w.refused(s(0), "not valid JSON");
    for (let t = 1; t < 30; t++) w.refused(s(t), "fails the data contract: quantiles: quantiles must be in ascending order");
    const r = w.status(s(30)).incidents.filter((i) => i.kind === "refused");
    expect(r).toHaveLength(1);
    expect(r[0]).toMatchObject({ count: 30, cause: expect.stringMatching(/ascending/) });
    expect(w.alert(s(30)).problems.join()).toMatch(/^30 refused since 2026-12-28T20:00:00Z: fails the data contract/);
    expect(w.alert(m(16)).ok).toBe(true);
  });
});

describe("explanations", () => {
  it("puts short problems just after a restart down to it, but not a long one", () => {
    const saved: Saved = { since: m(-600), starts: [m(-600)], incidents: [] };
    const w = new Watch(saved, T0);
    w.publisherConnected(s(3));
    feed(w, 8, 100);
    const short = w.status(s(100)).incidents.find((i) => i.kind === "delayed");
    expect(short).toMatchObject({ start: "2026-12-28T20:00:05Z", end: "2026-12-28T20:00:08Z", explained: expect.stringMatching(/restarted/) });

    const broken = new Watch(saved, T0); // a deploy that broke the publisher's connection
    broken.check(m(10));
    expect(broken.alert(m(10)).ok).toBe(false);
    expect(broken.status(m(10)).incidents.find((i) => i.kind === "delayed")?.explained).toBeUndefined();
  });

  it("carries an outage across the relay being unloaded with nothing connected, and raises the alert", () => {
    const w = started();
    feed(w, 1, 60);
    w.publisherGone(s(60));
    const roundTrip = (x: Watch) => JSON.parse(JSON.stringify(x.save())) as Saved;
    // Unloaded and started cold for each minute's check, as Cloudflare does when nothing is connected.
    let saved = roundTrip(w);
    for (const minute of [2, 3, 4, 5]) {
      const cold = new Watch(saved, m(minute), true);
      cold.check(m(minute));
      saved = roundTrip(cold);
    }
    const last = new Watch(saved, m(5), true);
    expect(last.save().starts).toEqual([T0]); // not counted as restarts
    const a = last.alert(m(5));
    expect(a.ok).toBe(false);
    expect(a.problems.join()).toMatch(/no forecast arriving .* since 2026-12-28T20:01:05Z; the publisher was not connected/);
    expect(last.status(m(5)).ages.forecastSeconds).toBe(240);
  });

  it("treats a new version as a restart even with the connections kept, so it doesn't invent a gap", () => {
    // What happened on December 28 at 20:55: the minute's save, then 40 s later a setting changed, which restarts the
    // relay with the publisher still connected; forecasts went on every second.
    const w = new Watch(undefined, T0, true, "v1");
    w.publisherConnected(T0);
    feed(w, 1, 65);
    const saved = JSON.parse(JSON.stringify(w.save())) as Saved;
    const next = new Watch(saved, s(105), false, "v2");
    next.publisherConnected(s(105));
    feed(next, 105, 200);
    expect(next.status(s(200)).incidents).toEqual([]);
    expect(next.save().starts).toEqual([T0, s(105)]);
    // The same version waking from hibernation carries on from the saved times: that gap was real.
    const woke = new Watch(saved, s(105), false, "v1");
    woke.publisherConnected(s(105));
    feed(woke, 105, 200);
    expect(woke.status(s(200)).incidents.find((i) => i.kind === "delayed")).toMatchObject({ start: "2026-12-28T20:01:10Z", end: "2026-12-28T20:01:45Z" });
  });

  it("doesn't count waking from hibernation as a restart", () => {
    const saved: Saved = { since: m(-600), starts: [m(-600)], incidents: [] };
    expect(new Watch(saved, T0, false).save().starts).toEqual([m(-600)]);
    expect(new Watch(saved, T0, true).save().starts).toEqual([m(-600), T0]);
  });

  it("knows Kalshi's Thursday maintenance, with the health check's margins", () => {
    expect(kalshiMaintenance(Date.parse("2026-12-31T08:00:00Z"))).toBe(true); // Thursday 3 AM EST
    expect(kalshiMaintenance(Date.parse("2026-12-31T07:56:00Z"))).toBe(true); // 2:56
    expect(kalshiMaintenance(Date.parse("2026-12-31T10:16:00Z"))).toBe(false); // 5:16
    expect(kalshiMaintenance(Date.parse("2027-01-01T08:00:00Z"))).toBe(false); // Friday
  });

  it("explains a forecast gap inside the maintenance window, but not one that runs past it", () => {
    const thu = Date.parse("2026-12-31T08:00:00Z");
    const w = new Watch({ since: thu - 86_400_000, starts: [thu - 86_400_000], incidents: [] }, thu - 60_000);
    w.publisherConnected(thu - 60_000);
    for (let t = thu - 60_000; t <= thu; t += 1000) {
      w.forecast(t, "ok");
      w.tick(t);
      w.history(t);
    }
    for (let t = thu; t <= thu + 3_600_000; t += 10_000) w.tick(t); // the exchanges carry on
    w.check(thu + 3_600_000);
    expect(w.alert(thu + 3_600_000).ok).toBe(true);
    expect(w.status(thu + 3_600_000).incidents.find((i) => i.kind === "delayed")?.explained).toMatch(/maintenance/);
    w.check(thu + 3 * 3_600_000); // 6 AM: still nothing
    expect(w.alert(thu + 3 * 3_600_000).ok).toBe(false);
  });
});

describe("keeping it", () => {
  it("survives being saved and loaded, and finishes a problem left open", () => {
    const w = started();
    feed(w, 1, 60);
    w.check(m(5));
    const again = new Watch(JSON.parse(JSON.stringify(w.save())) as Saved, m(6));
    again.publisherConnected(m(6));
    feed(again, 361, 400);
    const d = again.status(s(400)).incidents.find((i) => i.kind === "delayed");
    expect(d).toMatchObject({ start: "2026-12-28T20:01:05Z", end: "2026-12-28T20:06:01Z" });
    expect(again.status(s(400)).watchingSince).toBe("2026-12-28T20:00:00Z");
  });

  it("reports changes only once", () => {
    const w = started();
    feed(w, 1, 100);
    feed(w, 120, 130);
    expect(w.takeChanged()).toBe(true);
    expect(w.takeChanged()).toBe(false);
  });

  it("forgets incidents and restarts after 30 days", () => {
    const old: Saved = { since: T0, starts: [T0], incidents: [{ kind: "delayed", start: s(105), end: s(120) }] };
    const later = T0 + KEEP_MS + 3_600_000;
    const w = new Watch(old, later - 1000);
    w.publisherConnected(later - 1000);
    w.forecast(later - 1000, "ok");
    w.tick(later - 1000);
    w.history(later - 1000);
    w.check(later);
    expect(w.save().incidents).toEqual([]);
    expect(w.save().starts).toEqual([later - 1000]);
    expect(w.save().since).toBe(T0);
  });
});
