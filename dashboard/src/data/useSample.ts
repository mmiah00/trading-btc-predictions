// Sample mode: a page state from public/fixtures, with the clock frozen at the
// moment that state describes. The live feed (milestone 5) replaces this.
import { useQuery } from "@tanstack/react-query";
import { z } from "zod";
import { emptyLive, replay, type Live } from "./live.ts";

export const fixturesBase = `${import.meta.env.BASE_URL}fixtures/`;

const Index = z.array(z.strictObject({ name: z.string(), label: z.string(), now: z.iso.datetime(), note: z.string() }));
export type SampleState = z.infer<typeof Index>[number];

async function getJson(url: string, signal: AbortSignal): Promise<unknown> {
  const res = await fetch(url, { signal, cache: "no-cache" });
  if (!res.ok) throw new Error(`${url}: HTTP ${res.status}`);
  if (!res.headers.get("content-type")?.includes("json")) throw new Error(`${url}: not a JSON file`);
  return res.json();
}

export function useSampleStates() {
  return useQuery({
    queryKey: ["sample", "index"],
    queryFn: async ({ signal }) => Index.parse(await getJson(`${fixturesBase}index.json`, signal)),
    staleTime: Infinity,
  });
}

export function useSampleLive(name: string | undefined) {
  return useQuery({
    queryKey: ["sample", name, "live"],
    enabled: name !== undefined,
    queryFn: async ({ signal }): Promise<Live> => {
      const messages = z.array(z.unknown()).parse(await getJson(`${fixturesBase}${name}/live.json`, signal));
      return { ...replay(messages, emptyLive), connected: true };
    },
    staleTime: Infinity,
  });
}
