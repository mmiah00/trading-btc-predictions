// The two report files from R. In sample mode `base` points at public/fixtures;
// later it points at the public R2 bucket. A file that fails the schema is an
// error, never shown. The portfolio is rebuilt after every hourly settlement,
// so it is checked every few minutes; calibration changes once a day.
import { useQuery } from "@tanstack/react-query";
import type { z } from "zod";
import { reportFiles } from "./schema.ts";

type Name = keyof typeof reportFiles;

const CHECK_EVERY: Record<Name, number> = { portfolio: 3 * 60_000, calibration: 60 * 60_000 };

export function useReport<K extends Name>(name: K, base: string | undefined) {
  return useQuery({
    queryKey: ["report", base, name],
    enabled: base !== undefined,
    queryFn: async ({ signal }): Promise<z.infer<(typeof reportFiles)[K]>> => {
      const res = await fetch(`${base}${name}.json`, { signal, cache: "no-cache" });
      if (!res.ok) throw new Error(`${name}.json: HTTP ${res.status}`);
      if (!res.headers.get("content-type")?.includes("json")) throw new Error(`${name}.json: not a JSON file`);
      return reportFiles[name].parse(await res.json()) as z.infer<(typeof reportFiles)[K]>;
    },
    staleTime: CHECK_EVERY[name],
    refetchInterval: CHECK_EVERY[name],
  });
}
